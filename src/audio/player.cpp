#include "audio/player.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

#include "core/log.hpp"

namespace lyren::audio {

    static constexpr size_t chunk = 4096; // frames per decode call

    template <class... Ts>
    struct Overloaded : Ts... {
        using Ts::operator()...;
    };

    Player::Player(Loop &loop, net::Http &http)
    : loop_(loop),
      http_(http),
      out_(wake_, {.drained =
                       [this](uint64_t seq) {
                           post([this, seq] {
                               if (seq != seek_seq_ || state_ != State::playing) {
                                   return;
                               }
                               state_ = State::ended;
                               out_.set_active(false, true);
                               push(CmdReleasePrev{gen_});
                               changed();
                           });
                       },
                   .transitioned =
                       [this](uint64_t gen) {
                           post([this, gen] {
                               if (state_ != State::playing && state_ != State::paused) {
                                   return;
                               }
                               if (gen == cancelled_next_gen_ && gen != 0) {
                                   // The realtime thread crossed the boundary right before clear_next reached the decoder.
                                   // Stop immediately and end the finished track so Playback advances using the updated queue/timer state.
                                   cancelled_next_gen_ = 0;
                                   state_ = State::ended;
                                   out_.set_active(false, true);
                                   push(CmdStop{});
                                   changed();
                                   return;
                               }
                               if (gen != next_gen_) {
                                   return;
                               }
                               std::optional<GaplessInfo> info;
                               {
                                   std::lock_guard lk(m_);
                                   if (gapless_ready_ && gapless_ready_->gen == gen) {
                                       info = std::move(gapless_ready_);
                                       gapless_ready_.reset();
                                   }
                               }
                               if (!info) {
                                   return;
                               }
                               next_spool_.reset();
                               gen_ = gen;
                               next_gen_ = 0;
                               cancelled_next_gen_ = 0;
                               format_ = info->format;
                               codec_ = info->codec;
                               duration_ = static_cast<double>(info->length) / info->format.rate;
                               last_pos_ = 0;
                               spool_ = std::move(info->spool);
                               cancel_swap();
                               push(CmdReleasePrev{gen});
                               if (on_gapless_advance) {
                                   on_gapless_advance();
                               }
                               changed();
                           });
                       },
                   .volume =
                       [this](float linear) {
                           post([this, v = std::cbrt(linear)] {
                               volume_ = v;
                               changed();
                           });
                       },
                   .error =
                       [this](uint64_t gen, std::string err) {
                           post([this, gen, err = std::move(err)] {
                               if ((gen != gen_ && gen != next_gen_) || state_ == State::idle || state_ == State::failed) {
                                   return;
                               }
                               log::warn("playback failed: {}", err);
                               const uint64_t cur_gen = gen_;
                               if (state_ == State::playing || state_ == State::paused) {
                                   last_pos_ = position();
                               }
                               cancel_next(nullptr, true);
                               cancel_swap();
                               if (spool_) {
                                   spool_->close();
                               }
                               state_ = State::failed;
                               error_ = err;
                               out_.set_active(false, true);
                               push(CmdStop{});
                               changed();
                               if (cur_gen == gen_) {
                                   spool_.reset();
                               }
                           });
                       },
                   .exclusive_fallback =
                       [this](uint64_t gen) {
                           post([this, gen] {
                               if ((gen != gen_ && gen != next_gen_) || state_ != State::playing) {
                                   return;
                               }
                               if (on_exclusive_fallback) {
                                   on_exclusive_fallback();
                               }
                           });
                       },
                   .devices_changed =
                       [this] {
                           post([this] {
                               if (on_devices_changed) {
                                   on_devices_changed();
                               }
                           });
                       }}) {
        opener_thread_ = std::jthread([this](std::stop_token st) {
            run_opener(st);
        });
        thread_ = std::jthread([this] {
            run();
        });
    }

    Player::~Player() {
        lifetime_.request_stop();
        cancel_next(nullptr, true);
        cancel_swap();
        if (spool_) {
            spool_->close();
        }
        {
            std::lock_guard lk(opener_m_);
            opener_req_.reset();
            if (opener_active_spool_) {
                opener_active_spool_->close();
            }
        }
        opener_thread_.request_stop();
        opener_cv_.notify_all();
        if (opener_thread_.joinable()) {
            opener_thread_.join();
        }
        push(CmdQuit{});
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    void Player::run_opener(std::stop_token stop) {
        for (;;) {
            OpenReq req;
            {
                std::unique_lock lk(opener_m_);
                opener_active_spool_.reset();
                if (!opener_cv_.wait(lk, stop, [this] {
                        return opener_req_.has_value();
                    })) {
                    return;
                }
                req = std::move(*opener_req_);
                opener_req_.reset();
                opener_active_spool_ = req.spool;
            }
            if (req.swap) {
                if (swap_gen_.load(std::memory_order_acquire) != req.gen) {
                    continue;
                }
                auto opened = open_decoder(*req.spool, req.key);
                if (!opened) {
                    if (swap_gen_.load(std::memory_order_acquire) == req.gen) {
                        if (!req.spool->closed() && req.spool->error().empty()) {
                            req.spool->invalidate_cache();
                        }
                        std::string err = opened.error();
                        post([this, sgen = req.gen, err = std::move(err)]() mutable {
                            uint64_t expected = sgen;
                            swap_gen_.compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
                            if (pending_swap_gen_ == sgen) {
                                pending_swap_gen_ = 0;
                                swap_spool_.reset();
                                if (auto cb = std::exchange(swap_done_, nullptr)) {
                                    cb(false, std::move(err));
                                }
                            }
                        });
                    }
                    continue;
                }
                auto dec = std::move(*opened);
                if (req.preseek_at > 0.0 && dec->format.rate > 0) {
                    uint64_t frame = static_cast<uint64_t>(req.preseek_at * dec->format.rate);
                    if (dec->length > 0) {
                        frame = std::min(frame, dec->length);
                    }
                    if ((!dec->length || frame < dec->length) && dec->seek(frame)) {
                        // Touch a few frames so lazy-seek containers (MP4/AAC) pull bytes around preseek_at into the Spool.
                        std::array<float, 256> warm{};
                        dec->read(warm.data(), warm.size() / std::max(1u, dec->format.channels));
                    }
                }
                if (swap_gen_.load(std::memory_order_acquire) == req.gen) {
                    push(CmdSwapReady{req.gen, req.target_gen, std::move(req.spool), std::move(dec), req.key, req.gain, req.offset_delta});
                }
                continue;
            }
            if (next_gen_.load(std::memory_order_acquire) != req.gen) {
                continue;
            }
            auto opened = open_decoder(*req.spool, req.key);
            if (next_gen_.load(std::memory_order_acquire) == req.gen) {
                if (!opened && !req.spool->closed() && req.spool->error().empty()) {
                    req.spool->invalidate_cache();
                }
                push(CmdNextReady{req.gen, opened ? std::move(*opened) : nullptr});
            }
        }
    }

    uint64_t Player::cancel_next(const Spool *keep_open, bool discard) {
        const auto gen = next_gen_.exchange(0, std::memory_order_acq_rel);
        if (!gen) {
            return 0;
        }
        {
            std::lock_guard lk(m_);
            discard |= gapless_ready_.has_value();
            gapless_ready_.reset();
        }
        bool still_opening = false;
        {
            std::lock_guard lk(opener_m_);
            if (opener_req_ && opener_req_->gen == gen) {
                opener_req_.reset();
            }
            still_opening = opener_active_spool_ && opener_active_spool_.get() == next_spool_.get();
        }
        if (next_spool_ && next_spool_.get() != keep_open && (discard || still_opening)) {
            next_spool_->close();
        }
        next_spool_.reset();
        return gen;
    }

    void Player::push(Cmd c) {
        {
            std::lock_guard lk(m_);
            cmds_.push_back(std::move(c));
        }
        wake_.fetch_add(1, std::memory_order_release);
        wake_.notify_one();
    }

    void Player::changed() {
        if (on_change) {
            on_change();
        }
    }

    void Player::cancel_swap() {
        const uint64_t gen = swap_gen_.exchange(0, std::memory_order_acq_rel);
        pending_swap_gen_ = 0;
        swap_done_ = nullptr;
        if (!gen) {
            swap_spool_.reset();
            return;
        }
        {
            std::lock_guard lk(opener_m_);
            if (opener_req_ && opener_req_->swap && opener_req_->gen == gen) {
                opener_req_.reset();
            }
        }
        if (swap_spool_) {
            swap_spool_->close();
            swap_spool_.reset();
        }
    }

    void Player::swap_stream(StreamSwap next) {
        cancel_swap();
        if (!next.spool || (state_ != State::playing && state_ != State::paused)) {
            if (next.on_done) {
                next.on_done(false, "No active stream");
            }
            return;
        }
        clear_next();
        const uint64_t sgen = ++next_gen_id_;
        pending_swap_gen_ = sgen;
        swap_spool_ = next.spool;
        swap_done_ = std::move(next.on_done);
        swap_gen_.store(sgen, std::memory_order_release);
        {
            std::lock_guard lk(opener_m_);
            opener_req_ = OpenReq{
                .gen = sgen,
                .target_gen = gen_,
                .spool = std::move(next.spool),
                .key = next.key,
                .swap = true,
                .gain = next.gain,
                .preseek_at = std::isfinite(next.preseek_at) && next.preseek_at > 0.0 ? next.preseek_at : 0.0,
                .offset_delta = std::isfinite(next.offset_delta) ? next.offset_delta : 0.0,
            };
        }
        opener_cv_.notify_one();
    }

    void Player::open(std::shared_ptr<Spool> spool, bool play, std::optional<crypto::Aes128Key> key, double start_at) {
        // Closing wakes both the decoder thread and any background next-track opener waiting for old bytes.
        cancel_next(spool.get(), true);
        cancel_swap();
        if (spool_ && spool_.get() != spool.get()) {
            spool_->close();
        }
        spool_ = std::move(spool);
        gen_ = ++next_gen_id_;
        cancelled_next_gen_ = 0;
        ++seek_seq_;
        state_ = State::loading;
        want_play_ = play;
        const double initial = std::isfinite(start_at) && start_at > 0.0 ? start_at : 0.0;
        duration_ = 0;
        last_pos_ = initial;
        format_ = {};
        codec_ = {};
        error_.clear();
        out_.set_active(false);
        push(CmdOpen{gen_, spool_, seek_seq_, key, initial});
        changed();
    }

    void Player::queue_next(NextTrack next) {
        if (!next.spool || state_ == State::idle || state_ == State::failed) {
            return;
        }
        clear_next();
        next_gen_ = ++next_gen_id_;
        next_spool_ = next.spool;
        const float cf = std::isfinite(next.crossfade_seconds) ? std::clamp(next.crossfade_seconds, 0.f, 12.f) : 0.f;
        push(CmdQueueNext{next_gen_, next.spool, seek_seq_, next.key, next.gain, cf});

        // Pre-open the next track on the reusable opener worker so slow network headers/tails never stall playback or the UI thread.
        {
            std::lock_guard lk(opener_m_);
            opener_req_ = OpenReq{.gen = next_gen_.load(std::memory_order_relaxed), .spool = std::move(next.spool), .key = next.key};
        }
        opener_cv_.notify_one();
    }

    void Player::clear_next() {
        if (const auto gen = cancel_next()) {
            cancelled_next_gen_ = gen;
            push(CmdClearNext{gen});
        }
    }

    void Player::play() {
        want_play_ = true;
        if (state_ == State::ended) {
            seek(0);
        }
        if (state_ == State::paused) {
            state_ = State::playing;
            out_.set_active(true);
        }
        changed();
    }

    void Player::pause() {
        want_play_ = false;
        if (state_ == State::playing) {
            state_ = State::paused;
            out_.set_active(false);
        }
        changed();
    }

    void Player::seek(double seconds) {
        if (state_ == State::idle || state_ == State::failed || !std::isfinite(seconds)) {
            return;
        }
        const double max_sec = duration_ > 0 ? duration_ : 1e9;
        seconds = std::clamp(seconds, 0.0, max_sec);
        cancel_next();
        cancelled_next_gen_ = 0;
        push(CmdSeek{gen_, seconds, ++seek_seq_});
        if (state_ == State::ended) {
            state_ = State::paused;
        }
        changed();
    }

    void Player::stop() {
        cancel_next(nullptr, true);
        cancel_swap();
        if (spool_) {
            spool_->close();
        }
        spool_.reset();
        gen_ = ++next_gen_id_;
        cancelled_next_gen_ = 0;
        state_ = State::idle;
        duration_ = last_pos_ = 0;
        format_ = {};
        codec_ = {};
        out_.set_active(false);
        push(CmdStop{});
        changed();
    }

    void Player::set_volume(float v) {
        volume_ = std::clamp(v, 0.f, 1.f);
        out_.set_volume(volume_ * volume_ * volume_);
    }

    void Player::set_speed(float speed) {
        speed = clamp_speed(speed);
        if (std::abs(speed - speed_) < 1e-4f) {
            return;
        }
        speed_ = speed;
        if (const auto gen = cancel_next()) {
            cancelled_next_gen_ = gen;
        }
        push(CmdSetSpeed{gen_, speed});
    }

    double Player::position() {
        if (state_ == State::idle || state_ == State::loading) {
            return 0;
        }
        if (state_ == State::failed) {
            return last_pos_;
        }
        if (state_ == State::ended) {
            return duration_;
        }
        const uint32_t rate = active_rate_.load(std::memory_order_acquire);
        const uint32_t eff_rate = rate ? rate : format_.rate;
        if (!eff_rate) {
            return last_pos_;
        }
        double p = static_cast<double>(out_.position()) / eff_rate;
        // Latency estimates jitter by a few milliseconds; never step backwards because of that.
        const double jitter = 0.25 * std::max(1.0, static_cast<double>(speed_));
        if (p < last_pos_ && last_pos_ - p < jitter) {
            p = last_pos_;
        }
        last_pos_ = p;
        return duration_ > 0 ? std::min(p, duration_) : p;
    }

    bool Player::buffering() const {
        return state_ == State::playing && spool_ && spool_->waiting() && out_.queued() < format_.rate / 4;
    }

    void Player::run() {
        std::unique_ptr<Decoder> dec;
        std::shared_ptr<Spool> spool;
        std::optional<crypto::Aes128Key> active_key;
        uint64_t gen = 0, sequence = 0;
        uint64_t decoded_frames = 0;
        struct PrevTrack {
            uint64_t gen = 0;
            uint64_t seq = 0;
            std::shared_ptr<Spool> spool;
            std::optional<crypto::Aes128Key> key;
            float gain = 1.f;
            bool crossfade = false;
        };
        struct Queued {
            uint64_t gen = 0;
            uint64_t seq = 0;
            std::shared_ptr<Spool> spool;
            std::unique_ptr<Decoder> dec;
            std::optional<crypto::Aes128Key> key;
            float gain = 1.f;
            float crossfade = 0.f;
        };
        struct FadeOut {
            std::unique_ptr<Decoder> dec;
            std::shared_ptr<Spool> spool;
            uint64_t pos = 0;
            uint64_t total = 0;
            float gain_ratio = 1.f;
        };
        std::optional<PrevTrack> prev;
        std::optional<Queued> queued;
        std::optional<FadeOut> fade_out;
        Tempo tempo;
        float speed = 1.f;
        bool tempo_flushed = false;
        std::vector<float> pcm_a, pcm_b;
        bool done = true;
        auto fail = [&](uint64_t g, std::string error) {
            dec.reset(), spool.reset(), active_key.reset(), prev.reset(), fade_out.reset(), tempo.release();
            post([this, gen = g, error = std::move(error)] {
                if (gen != gen_) {
                    return;
                }
                log::warn("playback failed: {}", error);
                if (state_ == State::playing || state_ == State::paused) {
                    last_pos_ = position();
                }
                state_ = State::failed;
                error_ = error;
                if (spool_) {
                    spool_->close();
                }
                out_.set_active(false, true);
                changed();
                if (gen == gen_) {
                    spool_.reset();
                }
            });
        };

        auto drain_tempo = [&](size_t max_space) -> size_t {
            size_t written = 0;
            for (;;) {
                if (tempo.boundary_ready()) {
                    if (!out_.can_mark_boundary()) {
                        break;
                    }
                    const auto b = *tempo.pop_boundary();
                    out_.mark_boundary(b.generation, b.gain);
                    continue;
                }
                const size_t want = std::min(max_space - written, tempo.available());
                if (!want) {
                    break;
                }
                written += out_.fill(tempo, want);
            }
            return written;
        };

        auto splice_next = [&](Queued &next, bool crossfade) -> bool {
            const uint64_t rem_a = dec->length > decoded_frames ? dec->length - decoded_frames : 0;
            if (tempo.bypass() ? !out_.can_mark_boundary() : !tempo.can_mark_boundary()) {
                return false;
            }
            {
                std::lock_guard lk(m_);
                if (next.gen != next_gen_) {
                    return false;
                }
                gapless_ready_ = GaplessInfo{
                    .gen = next.gen,
                    .format = next.dec->format,
                    .length = next.dec->length,
                    .codec = next.dec->codec,
                    .spool = next.spool,
                };
            }
            if (tempo.bypass()) {
                out_.mark_boundary(next.gen, next.gain);
            } else {
                tempo.mark_boundary(next.gen, next.gain);
            }
            const float prev_gain = cur_gain_.load(std::memory_order_relaxed);
            prev = PrevTrack{
                .gen = gen,
                .seq = sequence,
                .spool = spool,
                .key = active_key,
                .gain = prev_gain,
                .crossfade = crossfade,
            };
            if (crossfade) {
                const float ratio = next.gain > 1e-4f ? std::clamp(prev_gain / next.gain, 0.05f, 20.f) : 1.f;
                log::debug("crossfade splice ({:.1f}s): {} {} Hz {} ch, {} frames", static_cast<double>(rem_a) / dec->format.rate, next.dec->codec, next.dec->format.rate,
                           next.dec->format.channels, next.dec->length);
                fade_out = FadeOut{.dec = std::move(dec), .spool = std::move(spool), .pos = 0, .total = rem_a, .gain_ratio = ratio};
            } else {
                log::debug("gapless splice: {} {} Hz {} ch, {} frames", next.dec->codec, next.dec->format.rate, next.dec->format.channels, next.dec->length);
            }
            cur_gain_.store(next.gain, std::memory_order_relaxed);
            dec = std::move(next.dec);
            spool = std::move(next.spool);
            active_key = next.key;
            gen = next.gen;
            sequence = next.seq;
            decoded_frames = 0;
            return true;
        };

        auto restore_prev = [&] {
            std::unique_ptr<Decoder> restored;
            if (fade_out) {
                restored = std::move(fade_out->dec);
            } else if (auto opened = open_decoder(*prev->spool, prev->key)) {
                restored = std::move(*opened);
            }
            if (!restored) {
                return false;
            }
            dec = std::move(restored);
            spool = prev->spool;
            active_key = prev->key;
            gen = prev->gen;
            sequence = prev->seq;
            cur_gain_.store(prev->gain, std::memory_order_relaxed);
            out_.set_gain(prev->gain);
            prev.reset();
            fade_out.reset();
            return true;
        };

        auto reposition = [&](uint64_t &frame) {
            if (dec->length) {
                frame = std::min(frame, dec->length);
            }
            const bool eof = dec->length && frame == dec->length;
            dec->error.clear();
            if (!eof && !dec->seek(frame)) {
                return false;
            }
            decoded_frames = frame;
            tempo.configure(dec->format.rate, dec->format.channels, speed);
            tempo_flushed = false;
            done = eof;
            out_.set_speed(speed);
            out_.flush(frame);
            if (eof) {
                out_.finish(sequence);
            }
            return true;
        };

        auto drain_at_boundary = [&] {
            fade_out.reset();
            dec.reset();
            spool.reset();
            active_key.reset();
            tempo.reset();
            gen = prev->gen;
            sequence = prev->seq;
            // A seek during this drain still needs the audible track's spool and key.
            decoded_frames = 0;
            tempo_flushed = false;
            done = true;
        };

        auto handle_seek_or_speed = [&](uint64_t cmd_gen, bool seeking, double seconds, uint64_t cmd_seq, float new_speed) {
            if (!seeking) {
                speed = new_speed;
            }
            queued.reset();
            if (prev && cmd_gen == prev->gen) {
                if (!seeking) {
                    if (!dec) {
                        return;
                    }
                    out_.cancel_boundary(gen, prev->seq);
                    if (!tempo.has_boundary(gen) && !out_.has_boundary(gen)) {
                        // The realtime thread already crossed into the next track; let .transitioned end track A cleanly.
                        drain_at_boundary();
                        return;
                    }
                }
                if (!restore_prev()) {
                    out_.cancel_boundary(gen, prev->seq);
                    done = true;
                    fail(cmd_gen, "Could not resume audio after seeking");
                    return;
                }
            }
            fade_out.reset();
            if (!dec || cmd_gen != gen) {
                return;
            }
            // Read the audible position under the previous speed. A failed seek can also move the decoder.
            uint64_t frame = seeking ? static_cast<uint64_t>(seconds * dec->format.rate) : out_.position();
            if (seeking) {
                sequence = cmd_seq;
            }
            bool positioned = reposition(frame);
            if (!positioned && seeking) {
                log::warn("seek to frame {} failed, resuming at the audible position", frame);
                frame = out_.position();
                positioned = reposition(frame);
            }
            if (!positioned) {
                done = true;
            }
            if (!seeking) {
                if (!positioned) {
                    fail(gen, "Could not resume audio after changing speed");
                }
                return;
            }
            post([this, gen, seq = cmd_seq, positioned, at = static_cast<double>(frame) / dec->format.rate] {
                if (gen != gen_ || seq != seek_seq_ || state_ == State::failed) {
                    return;
                }
                last_pos_ = at;
                if (!positioned) {
                    state_ = State::failed;
                    error_ = "Could not resume audio after seeking";
                    out_.set_active(false, true);
                } else if (on_seeked) {
                    on_seeked(at);
                }
                changed();
            });
        };

        std::vector<Cmd> cmds;
        for (;;) {
            uint32_t seen = wake_.load(std::memory_order_acquire);
            cmds.clear();
            {
                std::lock_guard lk(m_);
                cmds.swap(cmds_);
            }
            for (size_t i = 0; i < cmds.size(); ++i) {
                Cmd &cmd = cmds[i];
                if (std::holds_alternative<CmdQuit>(cmd)) {
                    return;
                }
                std::visit(Overloaded{
                               [](CmdQuit &) {},
                               [&](CmdStop &) {
                                   dec.reset(), spool.reset(), active_key.reset(), prev.reset(), queued.reset(), fade_out.reset(), tempo.release();
                                   pcm_a.clear(), pcm_a.shrink_to_fit(), pcm_b.clear(), pcm_b.shrink_to_fit();
                                   out_.release();
                                   active_rate_.store(0, std::memory_order_release);
                                   decoded_frames = 0, tempo_flushed = false, done = true;
                               },
                               [&](CmdReleasePrev &c) {
                                   if (prev && gen == c.gen) {
                                       prev.reset();
                                   }
                               },
                               [&](CmdQueueNext &c) {
                                   if (gen != 0) {
                                       queued =
                                           Queued{.gen = c.gen, .seq = c.seq, .spool = std::move(c.spool), .dec = nullptr, .key = c.key, .gain = c.gain, .crossfade = c.crossfade};
                                   }
                               },
                               [&](CmdNextReady &c) {
                                   if (queued && queued->gen == c.gen) {
                                       if (c.dec && dec && c.dec->format == dec->format) {
                                           queued->dec = std::move(c.dec);
                                       } else {
                                           queued.reset();
                                       }
                                   }
                               },
                               [&](CmdSwapReady &c) {
                                   auto fail_swap = [&](std::string err) {
                                       uint64_t expected = c.swap_gen;
                                       if (swap_gen_.compare_exchange_strong(expected, 0, std::memory_order_acq_rel)) {
                                           post([this, sgen = c.swap_gen, err = std::move(err)]() mutable {
                                               if (pending_swap_gen_ == sgen) {
                                                   pending_swap_gen_ = 0;
                                                   swap_spool_.reset();
                                                   if (auto cb = std::exchange(swap_done_, nullptr)) {
                                                       cb(false, std::move(err));
                                                   }
                                               }
                                           });
                                       }
                                   };
                                   if (swap_gen_.load(std::memory_order_acquire) != c.swap_gen || !c.dec || !dec || gen != c.target_gen) {
                                       return;
                                   }
                                   const double live_sec = dec->format.rate > 0 ? static_cast<double>(out_.position()) / dec->format.rate : 0.0;
                                   const double target_sec = std::max(0.0, live_sec + c.offset_delta);
                                   uint64_t target_frame = c.dec->format.rate > 0 ? static_cast<uint64_t>(target_sec * c.dec->format.rate) : 0;
                                   if (c.dec->length > 0) {
                                       target_frame = std::min(target_frame, c.dec->length);
                                   }
                                   const bool eof = c.dec->length > 0 && target_frame == c.dec->length;
                                   c.dec->error.clear();
                                   if (!eof && !c.dec->seek(target_frame)) {
                                       return fail_swap("Could not seek audio stream");
                                   }
                                   uint64_t expected = c.swap_gen;
                                   if (!swap_gen_.compare_exchange_strong(expected, 0, std::memory_order_acq_rel)) {
                                       return;
                                   }
                                   const bool format_changed = c.dec->format != dec->format;
                                   if (format_changed) {
                                       if (auto started = out_.start(c.dec->format, gen); !started) {
                                           // Restore failed stream cleanly on error.
                                           dec.reset();
                                           fail(gen, std::move(started.error()));
                                           return;
                                       }
                                   }
                                   prev.reset(), queued.reset(), fade_out.reset();
                                   if (spool && spool.get() != c.spool.get()) {
                                       spool->close();
                                   }
                                   dec = std::move(c.dec);
                                   spool = std::move(c.spool);
                                   active_key = c.key;
                                   decoded_frames = target_frame;
                                   cur_gain_.store(c.gain, std::memory_order_relaxed);
                                   out_.set_gain(c.gain);
                                   active_rate_.store(dec->format.rate, std::memory_order_release);
                                   tempo.configure(dec->format.rate, dec->format.channels, speed);
                                   tempo_flushed = false;
                                   done = eof;
                                   out_.set_speed(speed);
                                   out_.flush(target_frame);
                                   if (eof) {
                                       out_.finish(sequence);
                                   }
                                   const double actual_at = dec->format.rate > 0 ? static_cast<double>(target_frame) / dec->format.rate : 0.0;
                                   log::debug("hot-swap: {} {} Hz {} ch at {:.2f}s", dec->codec, dec->format.rate, dec->format.channels, actual_at);
                                   post([this, sgen = c.swap_gen, tgen = c.target_gen, new_spool = spool, f = dec->format, len = dec->length, codec = dec->codec, actual_at] {
                                       if (gen_ != tgen) {
                                           return;
                                       }
                                       spool_ = std::move(new_spool);
                                       format_ = f;
                                       codec_ = codec;
                                       duration_ = f.rate > 0 ? static_cast<double>(len) / f.rate : 0.0;
                                       last_pos_ = actual_at;
                                       if (pending_swap_gen_ == sgen) {
                                           pending_swap_gen_ = 0;
                                           swap_spool_.reset();
                                           if (auto cb = std::exchange(swap_done_, nullptr)) {
                                               cb(true, {});
                                           }
                                       }
                                       if (on_seeked) {
                                           on_seeked(actual_at);
                                       }
                                       changed();
                                   });
                               },
                               [&](CmdClearNext &c) {
                                   if (queued && queued->gen == c.gen) {
                                       queued.reset();
                                   } else if (prev && gen == c.gen) {
                                       out_.cancel_boundary(c.gen, prev->seq);
                                       if ((prev->crossfade || !tempo.bypass()) && (tempo.has_boundary(c.gen) || out_.has_boundary(c.gen))) {
                                           // A pre-spliced crossfade (or stretched tail) has not reached track A's true EOF yet:
                                           // restore track A at the audible position and discard the mixed suffix so track A plays to its real end.
                                           uint64_t audible = out_.position();
                                           if (restore_prev()) {
                                               if (!reposition(audible)) {
                                                   done = true;
                                                   fail(gen, "Could not resume audio after seeking");
                                               }
                                               return;
                                           }
                                       }
                                       // Pure gapless boundary at track A's real EOF (or already crossed / recovery fallback): drain cleanly at the boundary.
                                       drain_at_boundary();
                                   }
                               },
                               [&](CmdOpen &c) {
                                   dec.reset(), prev.reset(), queued.reset(), fade_out.reset(), decoded_frames = 0, tempo_flushed = false, done = true;
                                   spool = std::move(c.spool), active_key = c.key, gen = c.gen;
                                   auto opened = open_decoder(*spool, c.key);
                                   if (!opened) {
                                       if (!spool->closed() && spool->error().empty()) {
                                           spool->invalidate_cache();
                                       }
                                       if (!spool->closed()) {
                                           fail(gen, std::move(opened.error()));
                                       }
                                       return;
                                   }
                                   dec = std::move(*opened);
                                   if (auto started = out_.start(dec->format, gen); !started) {
                                       dec.reset();
                                       fail(gen, std::move(started.error()));
                                       return;
                                   }
                                   active_rate_.store(dec->format.rate, std::memory_order_release);
                                   tempo.configure(dec->format.rate, dec->format.channels, speed);
                                   out_.set_speed(speed);
                                   sequence = c.seq;
                                   done = false;
                                   double target_at = c.start_at;
                                   bool explicit_seek = target_at > 0.0;
                                   while (i + 1 < cmds.size() && std::holds_alternative<CmdSeek>(cmds[i + 1]) && std::get<CmdSeek>(cmds[i + 1]).gen == gen) {
                                       const auto &sk = std::get<CmdSeek>(cmds[++i]);
                                       target_at = sk.seconds;
                                       sequence = sk.seq;
                                       explicit_seek = true;
                                   }
                                   uint64_t initial_frame = 0;
                                   bool sought = false;
                                   if (explicit_seek && dec->format.rate > 0) {
                                       uint64_t frame = static_cast<uint64_t>(std::max(0.0, target_at) * dec->format.rate);
                                       if (reposition(frame)) {
                                           initial_frame = frame;
                                           sought = true;
                                       } else {
                                           log::warn("initial seek to {:.2f}s failed, starting from beginning", target_at);
                                           uint64_t zero = 0;
                                           if (!reposition(zero)) {
                                               done = true;
                                               fail(gen, "Could not seek audio stream");
                                               return;
                                           }
                                           sought = true;
                                       }
                                   }
                                   log::debug("open: {} {} Hz {} ch, {} frames", dec->codec, dec->format.rate, dec->format.channels, dec->length);
                                   const double initial_at = dec->format.rate > 0 ? static_cast<double>(initial_frame) / dec->format.rate : 0.0;
                                   post([this, gen, seq = sequence, f = dec->format, len = dec->length, codec = dec->codec, initial_at, sought] {
                                       if (gen != gen_) {
                                           return;
                                       }
                                       format_ = f, codec_ = codec;
                                       duration_ = static_cast<double>(len) / f.rate;
                                       last_pos_ = initial_at;
                                       if (state_ == State::loading) {
                                           state_ = want_play_ ? State::playing : State::paused;
                                           out_.set_active(want_play_);
                                       }
                                       if (sought && seq == seek_seq_ && on_seeked) {
                                           on_seeked(initial_at);
                                       }
                                       changed();
                                   });
                               },
                               [&](CmdSeek &c) {
                                   if (i + 1 < cmds.size() && std::holds_alternative<CmdSeek>(cmds[i + 1])) {
                                       return;
                                   }
                                   handle_seek_or_speed(c.gen, true, c.seconds, c.seq, speed);
                               },
                               [&](CmdSetSpeed &c) {
                                   if (i + 1 < cmds.size() && std::holds_alternative<CmdSetSpeed>(cmds[i + 1])) {
                                       return;
                                   }
                                   handle_seek_or_speed(c.gen, false, 0.0, 0, c.speed);
                               },
                           },
                           cmd);
            }

            if (done) {
                wake_.wait(seen, std::memory_order_acquire);
                continue;
            }
            // Arm the realtime wakeup, then re-check the condition to avoid sleeping past a notification.
            auto wait_while = [&](size_t want_space, auto blocked) {
                if (!blocked()) {
                    return false;
                }
                out_.set_waiting(want_space);
                if (blocked()) {
                    wake_.wait(seen, std::memory_order_acquire);
                }
                out_.set_waiting(0);
                return true;
            };
            const size_t min_space = std::max<size_t>(1, out_.capacity() / 4);
            size_t space;
            if (wait_while(min_space, [&] {
                    space = out_.space();
                    return space < min_space;
                })) {
                continue;
            }
            if (tempo.available() || tempo.boundary_ready()) {
                drain_tempo(space);
                if (tempo.boundary_ready()) {
                    wait_while(std::numeric_limits<size_t>::max(), [&] {
                        return !out_.can_mark_boundary();
                    });
                }
                continue;
            }
            if (tempo_flushed) {
                done = true;
                out_.finish(sequence);
                continue;
            }

            auto waiting_for_opener = [&] {
                const size_t half = std::max<size_t>(1, out_.capacity() / 2);
                return !queued->dec && wait_while(half, [&] {
                    return out_.queued() > out_.capacity() - half;
                });
            };
            size_t want_src = tempo.bypass() ? std::min(space, chunk) : chunk;
            if (!fade_out && queued && queued->crossfade > 0 && dec->length > decoded_frames) {
                uint64_t fade = std::min<uint64_t>(static_cast<uint64_t>(queued->crossfade * dec->format.rate), dec->length / 3);
                if (queued->dec && queued->dec->length) {
                    fade = std::min(fade, queued->dec->length / 3);
                }
                const uint64_t remaining = dec->length - decoded_frames;
                if (remaining > fade) {
                    want_src = std::min<uint64_t>(want_src, remaining - fade);
                } else if (waiting_for_opener()) {
                    continue;
                } else if (queued->dec && splice_next(*queued, true)) {
                    queued.reset();
                    continue;
                }
            }

            size_t decoded_now = 0;
            if (!fade_out && tempo.bypass()) {
                decoded_now = out_.fill(*dec, want_src);
            } else {
                const size_t ch = dec->format.channels;
                pcm_b.resize(want_src * ch);
                decoded_now = dec->read(pcm_b.data(), want_src);
                if (decoded_now > 0 && fade_out) {
                    const size_t rem = static_cast<size_t>(std::min<uint64_t>(decoded_now, fade_out->total - fade_out->pos));
                    pcm_a.resize(rem * ch);
                    const size_t got_a = fade_out->dec->read(pcm_a.data(), rem);
                    std::fill(pcm_a.begin() + static_cast<ptrdiff_t>(got_a * ch), pcm_a.end(), 0.f);
                    const double step = (std::numbers::pi * 0.5) / static_cast<double>(fade_out->total);
                    const double start_angle = (static_cast<double>(fade_out->pos) + 0.5) * step;
                    double c = std::cos(start_angle), s = std::sin(start_angle);
                    const double dc = std::cos(step), ds = std::sin(step);
                    for (size_t i = 0; i < rem; ++i) {
                        const float wa = static_cast<float>(c) * fade_out->gain_ratio;
                        const float wb = static_cast<float>(s);
                        for (size_t k = i * ch, end = k + ch; k < end; ++k) {
                            pcm_b[k] = pcm_a[k] * wa + pcm_b[k] * wb;
                        }
                        const double nc = c * dc - s * ds;
                        s = s * dc + c * ds;
                        c = nc;
                    }
                    fade_out->pos += rem;
                    if (fade_out->pos >= fade_out->total) {
                        fade_out.reset();
                        pcm_a.clear();
                        pcm_a.shrink_to_fit();
                    }
                }
                if (decoded_now > 0) {
                    if (tempo.bypass()) {
                        out_.write(pcm_b.data(), decoded_now);
                    } else {
                        tempo.push(pcm_b.data(), decoded_now);
                        drain_tempo(space);
                    }
                }
            }

            decoded_frames += decoded_now;
            if (decoded_now == 0) {
                fade_out.reset();
                std::string e = spool->error();
                if (e.empty() && !spool->closed()) {
                    e = std::move(dec->error);
                    if (!e.empty()) {
                        spool->invalidate_cache();
                    }
                }
                if (e.empty() && !spool->closed() && queued) {
                    if (waiting_for_opener()) {
                        continue;
                    }
                    if (queued->dec) {
                        if (tempo.bypass() && !out_.can_mark_boundary()) {
                            if (wait_while(std::numeric_limits<size_t>::max(), [&] {
                                    return !out_.can_mark_boundary();
                                })) {
                                continue;
                            }
                        }
                        if (splice_next(*queued, false)) {
                            queued.reset();
                            continue;
                        }
                        queued.reset();
                    }
                }
                if (!tempo.bypass() && e.empty()) {
                    tempo.finish();
                    tempo_flushed = true;
                    if (tempo.available() > 0 || tempo.boundary_ready()) {
                        continue;
                    }
                }
                done = true;
                out_.finish(sequence);
                if (!e.empty()) {
                    fail(gen, std::move(e));
                }
                continue;
            }
        }
    }

} // namespace lyren::audio
