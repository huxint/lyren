#include "audio/player.hpp"

#include <algorithm>
#include <cmath>

#include "core/log.hpp"

namespace lyren::audio {

    static constexpr size_t chunk = 4096; // frames per decode call

    Player::Player(Loop &loop, net::Http &http)
    : loop_(loop),
      http_(http),
      out_(wake_, {.drained =
                       [this](uint64_t seq) {
                           loop_.post([this, seq] {
                               if (seq != seek_seq_ || state_ != State::playing) {
                                   return;
                               }
                               state_ = State::ended;
                               out_.set_active(false, true);
                               changed();
                           });
                       },
                   .transitioned =
                       [this](uint64_t gen) {
                           loop_.post([this, gen] {
                               if (state_ != State::playing) {
                                   return;
                               }
                               if (gen == cancelled_next_gen_ && gen != 0) {
                                   // The realtime thread crossed the boundary right before clear_next reached the decoder.
                                   // Stop immediately and end the finished track so Playback advances using the updated queue/timer state.
                                   cancelled_next_gen_ = 0;
                                   state_ = State::ended;
                                   out_.set_active(false, true);
                                   push({.kind = Cmd::stop, .gen = gen_});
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
                               gen_ = gen;
                               next_gen_ = 0;
                               cancelled_next_gen_ = 0;
                               format_ = info->format;
                               codec_ = info->codec;
                               duration_ = static_cast<double>(info->length) / info->format.rate;
                               last_pos_ = 0;
                               spool_ = std::move(info->spool);
                               key_ = info->key;
                               if (on_gapless_advance) {
                                   on_gapless_advance();
                               }
                               changed();
                           });
                       },
                   .volume =
                       [this](float linear) {
                           loop_.post([this, v = std::cbrt(linear)] {
                               volume_ = v;
                               changed();
                           });
                       },
                   .error =
                       [this](uint64_t gen, std::string err) {
                           loop_.post([this, gen, err = std::move(err)] {
                               if ((gen != gen_ && gen != next_gen_) || state_ == State::idle || state_ == State::failed) {
                                   return;
                               }
                               log::warn("playback failed: {}", err);
                               if (spool_) {
                                   spool_->close();
                               }
                               next_gen_ = 0;
                               state_ = State::failed;
                               error_ = err;
                               out_.set_active(false, true);
                               push({.kind = Cmd::stop, .gen = gen_});
                               changed();
                           });
                       }}) {
        thread_ = std::thread([this] {
            run();
        });
    }

    Player::~Player() {
        if (spool_) {
            spool_->close();
        }
        push({.kind = Cmd::quit});
        thread_.join();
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

    void Player::open(std::shared_ptr<Spool> spool, bool play, std::optional<crypto::Aes128Key> key) {
        // Closing wakes the decoder thread if it is waiting for the old track's bytes.
        if (spool_) {
            spool_->close();
        }
        spool_ = std::move(spool);
        key_ = key;
        gen_ = ++next_gen_id_;
        next_gen_ = 0;
        cancelled_next_gen_ = 0;
        ++seek_seq_;
        {
            std::lock_guard lk(m_);
            gapless_ready_.reset();
        }
        state_ = State::loading;
        want_play_ = play;
        duration_ = last_pos_ = 0;
        codec_ = {};
        error_.clear();
        out_.set_active(false);
        push({.kind = Cmd::open, .gen = gen_, .spool = spool_, .seq = seek_seq_, .key = key});
        changed();
    }

    void Player::queue_next(NextTrack next) {
        if (!next.spool || state_ == State::idle || state_ == State::failed) {
            return;
        }
        clear_next();
        next_gen_ = ++next_gen_id_;
        push({.kind = Cmd::queue_next, .gen = next_gen_, .spool = std::move(next.spool), .seq = seek_seq_, .key = next.key, .gain = next.gain});
    }

    void Player::clear_next() {
        if (next_gen_ == 0) {
            return;
        }
        const uint64_t g = std::exchange(next_gen_, 0);
        cancelled_next_gen_ = g;
        {
            std::lock_guard lk(m_);
            if (gapless_ready_ && gapless_ready_->gen == g) {
                gapless_ready_.reset();
            }
        }
        push({.kind = Cmd::clear_next, .gen = g, .seq = seek_seq_});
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
        if (state_ == State::idle || state_ == State::failed) {
            return;
        }
        seconds = std::max(0.0, duration_ > 0 ? std::min(seconds, duration_) : seconds);
        if (next_gen_ != 0) {
            cancelled_next_gen_ = std::exchange(next_gen_, 0);
            std::lock_guard lk(m_);
            gapless_ready_.reset();
        }
        push({.kind = Cmd::seek, .gen = gen_, .spool = spool_, .seconds = seconds, .seq = ++seek_seq_, .key = key_});
        if (state_ == State::ended) {
            state_ = State::paused;
        }
        changed();
    }

    void Player::stop() {
        if (spool_) {
            spool_->close();
        }
        spool_.reset();
        key_.reset();
        gen_ = ++next_gen_id_;
        next_gen_ = 0;
        cancelled_next_gen_ = 0;
        {
            std::lock_guard lk(m_);
            gapless_ready_.reset();
        }
        state_ = State::idle;
        duration_ = last_pos_ = 0;
        out_.set_active(false);
        push({.kind = Cmd::stop, .gen = gen_});
        changed();
    }

    void Player::set_volume(float v) {
        volume_ = std::clamp(v, 0.f, 1.f);
        out_.set_volume(volume_ * volume_ * volume_);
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
        double p = static_cast<double>(out_.position()) / format_.rate;
        // Latency estimates jitter by a few milliseconds; never step backwards because of that.
        if (p < last_pos_ && last_pos_ - p < 0.25) {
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
        uint64_t gen = 0, sequence = 0;
        uint64_t prev_gen = 0, prev_seq = 0;
        struct Queued {
            uint64_t gen = 0;
            uint64_t seq = 0;
            std::shared_ptr<Spool> spool;
            std::optional<crypto::Aes128Key> key;
            float gain = 1.f;
        };
        std::optional<Queued> queued;
        bool done = true;
        std::vector<float> buf;
        auto fail = [this](uint64_t gen, std::string error) {
            loop_.post([this, gen, error = std::move(error)] {
                if (gen != gen_) {
                    return;
                }
                log::warn("playback failed: {}", error);
                state_ = State::failed;
                error_ = error;
                out_.set_active(false, true);
                changed();
            });
        };

        for (;;) {
            uint32_t seen = wake_.load(std::memory_order_acquire);
            std::vector<Cmd> cmds;
            {
                std::lock_guard lk(m_);
                cmds.swap(cmds_);
            }
            for (size_t i = 0; i < cmds.size(); ++i) {
                Cmd &c = cmds[i];
                if (c.kind == Cmd::quit) {
                    return;
                }
                if (c.kind == Cmd::stop) {
                    dec.reset(), spool.reset(), queued.reset(), prev_gen = 0, done = true;
                } else if (c.kind == Cmd::queue_next) {
                    if (gen != 0) {
                        queued = Queued{.gen = c.gen, .seq = c.seq, .spool = std::move(c.spool), .key = c.key, .gain = c.gain};
                    }
                } else if (c.kind == Cmd::clear_next) {
                    if (queued && queued->gen == c.gen) {
                        queued.reset();
                    } else if (prev_gen != 0 && gen == c.gen) {
                        // Already spliced into the ring; cancel the boundary so track A drains cleanly instead.
                        out_.cancel_boundary(c.gen, prev_seq);
                        dec.reset();
                        spool.reset();
                        gen = prev_gen;
                        sequence = prev_seq;
                        prev_gen = 0;
                        done = true;
                    }
                } else if (c.kind == Cmd::open) {
                    dec.reset(), queued.reset(), prev_gen = 0, done = true;
                    spool = std::move(c.spool), gen = c.gen;
                    std::string error;
                    dec = open_decoder(*spool, error, c.key);
                    if (!dec) {
                        if (!spool->closed() && spool->error().empty()) {
                            spool->invalidate_cache();
                        }
                        if (!spool->closed()) {
                            fail(gen, std::move(error));
                        }
                        continue;
                    }
                    if (auto started = out_.start(dec->format, gen); !started) {
                        dec.reset();
                        fail(gen, std::move(started.error()));
                        continue;
                    }
                    sequence = c.seq;
                    done = false;
                    buf.resize(chunk * dec->format.channels);
                    log::debug("open: {} {} Hz {} ch, {} frames", dec->codec, dec->format.rate, dec->format.channels, dec->length);
                    loop_.post([this, gen, f = dec->format, len = dec->length, codec = dec->codec] {
                        if (gen != gen_) {
                            return;
                        }
                        format_ = f, codec_ = codec;
                        duration_ = static_cast<double>(len) / f.rate;
                        if (state_ == State::loading) {
                            state_ = want_play_ ? State::playing : State::paused;
                            out_.set_active(want_play_);
                        }
                        changed();
                    });
                } else if (c.kind == Cmd::seek) {
                    // While the slider is dragged only the newest of a burst matters.
                    bool superseded = i + 1 < cmds.size() && cmds[i + 1].kind == Cmd::seek;
                    if (superseded) {
                        continue;
                    }
                    queued.reset();
                    if (c.gen != gen && c.gen == prev_gen && c.spool) {
                        // The decoder had already spliced ahead to the next track; reopen the audible track to seek it.
                        std::string error;
                        auto reopened = open_decoder(*c.spool, error, c.key);
                        if (reopened) {
                            dec = std::move(reopened);
                            spool = std::move(c.spool);
                            gen = c.gen;
                            prev_gen = 0;
                        } else {
                            // Cancel the spliced boundary so output does not silently advance into the discarded next track.
                            out_.cancel_boundary(gen, prev_seq);
                            dec.reset();
                            spool.reset();
                            gen = prev_gen;
                            sequence = prev_seq;
                            prev_gen = 0;
                            done = true;
                            fail(gen, error.empty() ? "Could not resume audio after seeking" : std::move(error));
                            continue;
                        }
                    }
                    if (!dec || c.gen != gen) {
                        continue;
                    }
                    uint64_t frame = static_cast<uint64_t>(c.seconds * dec->format.rate);
                    if (dec->length) {
                        frame = std::min(frame, dec->length);
                    }
                    // There is no sample to seek to at EOF. Flush and drain that position directly.
                    auto seek = [&](uint64_t target) {
                        dec->error.clear();
                        return (dec->length && target == dec->length) || dec->seek(target);
                    };
                    bool positioned = seek(frame);
                    if (!positioned) {
                        // A failed seek can move the decoder. Re-establish the audible position before feeding more samples.
                        const uint64_t audible = out_.position();
                        log::warn("seek to frame {} failed, resuming at {}", frame, audible);
                        frame = audible;
                        positioned = seek(frame);
                    }
                    done = !positioned || (dec->length && frame == dec->length);
                    if (positioned) {
                        sequence = c.seq;
                        out_.flush(frame);
                        if (done) {
                            out_.finish(sequence);
                        }
                    }
                    loop_.post([this, gen, seq = c.seq, positioned, at = static_cast<double>(frame) / dec->format.rate] {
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
                }
            }

            if (done) {
                wake_.wait(seen, std::memory_order_acquire);
                continue;
            }
            size_t space = out_.space();
            if (space < out_.capacity() / 4) {
                // The realtime thread bumps wake_ once a quarter of the ring is free again.
                out_.set_waiting(true);
                if (out_.space() < out_.capacity() / 4) {
                    wake_.wait(seen, std::memory_order_acquire);
                }
                out_.set_waiting(false);
                continue;
            }
            size_t n = dec->read(buf.data(), std::min(space, chunk));
            if (!n) {
                std::string e = spool->error();
                if (e.empty() && !spool->closed()) {
                    e = std::move(dec->error);
                    if (!e.empty()) {
                        spool->invalidate_cache();
                    }
                }
                if (e.empty() && !spool->closed() && queued && out_.can_mark_boundary()) {
                    Queued next = std::move(*queued);
                    queued.reset();
                    std::string next_err;
                    auto next_dec = open_decoder(*next.spool, next_err, next.key);
                    if (next_dec && next_dec->format == dec->format) {
                        {
                            std::lock_guard lk(m_);
                            gapless_ready_ = GaplessInfo{
                                .gen = next.gen,
                                .format = next_dec->format,
                                .length = next_dec->length,
                                .codec = next_dec->codec,
                                .spool = next.spool,
                                .key = next.key,
                            };
                        }
                        if (out_.mark_boundary(next.gen, next.gain)) {
                            log::debug("gapless splice: {} {} Hz {} ch, {} frames", next_dec->codec, next_dec->format.rate, next_dec->format.channels, next_dec->length);
                            prev_gen = gen;
                            prev_seq = sequence;
                            dec = std::move(next_dec);
                            spool = std::move(next.spool);
                            gen = next.gen;
                            sequence = next.seq;
                            continue;
                        }
                        std::lock_guard lk(m_);
                        gapless_ready_.reset();
                    } else if (!next_dec && !next.spool->closed() && next.spool->error().empty()) {
                        next.spool->invalidate_cache();
                    }
                }
                done = true;
                out_.finish(sequence);
                if (!e.empty()) {
                    fail(gen, std::move(e));
                }
                continue;
            }
            out_.write(buf.data(), n);
        }
    }

} // namespace lyren::audio
