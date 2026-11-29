#include "audio/output.hpp"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/props.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "core/log.hpp"

namespace lyren::audio {

    // PipeWire's stream callbacks; all but process run on PipeWire's main thread with its lock held.
    struct StreamEvents {
        static Output *self(void *ud) {
            return static_cast<Output *>(ud);
        }

        // The volume control only exists once the format is negotiated; setting it earlier is silently dropped.
        static void state_changed(void *ud, pw_stream_state, pw_stream_state state, const char *err) {
            auto *o = self(ud);
            if (state == PW_STREAM_STATE_ERROR) {
                o->stream_error_.store(true, std::memory_order_release);
                o->wake_.fetch_add(1, std::memory_order_release);
                o->wake_.notify_one();
                if (o->ev_.error) {
                    o->ev_.error(o->generation_, err && *err ? err : "PipeWire stream error");
                }
                return;
            }
            if (state != PW_STREAM_STATE_PAUSED && state != PW_STREAM_STATE_STREAMING) {
                return;
            }
            o->apply_volume();
            o->volume_ready_.store(true, std::memory_order_release);
        }

        static void control_info(void *ud, uint32_t id, const pw_stream_control *c) {
            auto *o = self(ud);
            if (id != SPA_PROP_channelVolumes || !c->n_values || !o->ev_.volume || !o->volume_ready_) {
                return;
            }
            // Our own changes echo back, late ones while a slider is dragged; only report the ones made elsewhere.
            float v = *std::max_element(c->values, c->values + c->n_values);
            if (std::abs(v - o->volume_) < 1e-3f || std::chrono::steady_clock::now() - o->volume_set_ < std::chrono::milliseconds(300)) {
                return;
            }
            o->volume_ = v;
            o->ev_.volume(v);
        }

        static void process(void *ud) {
            self(ud)->process();
        }

        static void drained(void *ud) {
            if (self(ud)->ev_.drained) {
                self(ud)->ev_.drained(self(ud)->drain_sequence_.load(std::memory_order_acquire));
            }
        }

        struct DeactivateMsg {
            uint64_t stream_id = 0;
        };
        struct TransitionMsg {
            uint64_t stream_id = 0;
            uint64_t generation = 0;
        };

        static int deactivate_stream(spa_loop *, bool, uint32_t, const void *data, size_t size, void *ud) {
            auto *o = self(ud);
            if (size != sizeof(DeactivateMsg)) {
                return 0;
            }
            DeactivateMsg msg{};
            std::memcpy(&msg, data, sizeof msg);
            if (o->stream_ && msg.stream_id == o->stream_id_ && !o->active_.load(std::memory_order_acquire) && o->pause_ramp_.load(std::memory_order_acquire)) {
                o->pause_ramp_.store(false, std::memory_order_release);
                o->stream_active_.store(false, std::memory_order_release);
                pw_stream_set_active(o->stream_, false);
            }
            return 0;
        }

        static int notify_transition(spa_loop *, bool, uint32_t, const void *data, size_t size, void *ud) {
            auto *o = self(ud);
            if (size != sizeof(TransitionMsg)) {
                return 0;
            }
            TransitionMsg msg{};
            std::memcpy(&msg, data, sizeof msg);
            if (!o->stream_ || msg.stream_id != o->stream_id_) {
                return 0;
            }
            o->generation_ = msg.generation;
            if (o->ev_.transitioned) {
                o->ev_.transitioned(msg.generation);
            }
            return 0;
        }

        static constexpr pw_stream_events events = {
            .version = PW_VERSION_STREAM_EVENTS,
            .state_changed = state_changed,
            .control_info = control_info,
            .process = process,
            .drained = drained,
        };
    };

    Output::Output(std::atomic<uint32_t> &wake, Events events)
    : wake_(wake),
      ev_(std::move(events)) {
        pw_init(nullptr, nullptr);
        loop_ = pw_thread_loop_new("lyren-pw", nullptr);
        pw_thread_loop_start(loop_);
    }

    Output::~Output() {
        pw_thread_loop_lock(loop_);
        ++stream_id_;
        active_stream_id_.store(stream_id_, std::memory_order_release);
        if (stream_) {
            spa_hook_remove(&listener_);
            pw_stream_destroy(stream_);
            stream_ = nullptr;
        }
        if (core_) {
            pw_core_disconnect(core_);
            core_ = nullptr;
        }
        if (context_) {
            pw_context_destroy(context_);
            context_ = nullptr;
        }
        pw_thread_loop_unlock(loop_);
        pw_thread_loop_stop(loop_);
        pw_thread_loop_destroy(loop_);
        pw_deinit();
    }

    Result<void> Output::start(Format f, uint64_t generation) {
        if (f.channels > SPA_AUDIO_MAX_CHANNELS) {
            return std::unexpected("This audio file has more channels than PipeWire supports");
        }
        pw_thread_loop_lock(loop_);
        if (stream_ && !stream_error_.load(std::memory_order_acquire) && f == fmt_) {
            generation_ = generation;
            ++stream_id_;
            active_stream_id_.store(stream_id_, std::memory_order_release);
            pw_thread_loop_unlock(loop_);
            flush(0);
            return {};
        }
        ++stream_id_;
        active_stream_id_.store(stream_id_, std::memory_order_release);
        if (stream_) {
            // No process callback runs after this returns, so the ring can be rebuilt directly.
            spa_hook_remove(&listener_);
            pw_stream_destroy(stream_);
            stream_ = nullptr;
        }
        if (stream_error_.exchange(false, std::memory_order_acq_rel)) {
            if (core_) {
                pw_core_disconnect(core_);
                core_ = nullptr;
            }
            if (context_) {
                pw_context_destroy(context_);
                context_ = nullptr;
            }
        }
        if (!core_) {
            context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
            if (!context_) {
                pw_thread_loop_unlock(loop_);
                return std::unexpected("PipeWire context creation failed");
            }
            core_ = pw_context_connect(context_, nullptr, 0);
            if (!core_) {
                log::error("cannot connect to PipeWire");
                pw_context_destroy(context_);
                context_ = nullptr;
                pw_thread_loop_unlock(loop_);
                return std::unexpected("PipeWire is not running");
            }
        }
        generation_ = generation;
        fmt_ = f;
        volume_ready_ = false;
        cap_ = f.rate;
        ring_ = std::make_unique_for_overwrite<float[]>(cap_ * f.channels);
        last_frame_.assign(f.channels, 0.f);
        w_ = 0, r_ = 0, drop_to_ = 0, base_ = 0, played_ = 0, eos_ = UINT64_MAX;
        boundary_write_ = 0, boundary_read_ = 0;
        cancel_boundary_gen_ = 0, cancel_boundary_seq_ = 0;
        flush_seen_ = flush_seq_.load(), flush_applied_ = flush_seen_;
        draining_ = false;
        drained_state_ = false;
        flush_fading_ = false;
        pause_ramp_ = false;
        ramp_.configure(f.rate, 10);
        ramp_.value = 0.f;
        meter_.reset(f.rate);
        publish({});

        // state.restore-props=false keeps WirePlumber from restoring an old volume over ours.
        pw_properties *props =
            pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE, "Music", PW_KEY_APP_NAME, "Lyren", PW_KEY_APP_ICON_NAME, "lyren",
                              PW_KEY_NODE_NAME, "lyren", PW_KEY_NODE_LATENCY, "2048/48000", "state.restore-props", "false", PW_KEY_MEDIA_NAME, name_.c_str(), nullptr);
        stream_ = pw_stream_new(core_, "Lyren", props);
        if (!stream_) {
            pw_thread_loop_unlock(loop_);
            return std::unexpected("Could not create PipeWire audio stream");
        }
        pw_stream_add_listener(stream_, &listener_, &StreamEvents::events, this);
        alignas(SPA_POD_ALIGN) std::array<uint8_t, 1024> buf;
        spa_pod_builder b = SPA_POD_BUILDER_INIT(buf.data(), buf.size());
        spa_audio_info_raw info{.format = SPA_AUDIO_FORMAT_F32, .rate = f.rate, .channels = f.channels};
        if (f.channels == 1) {
            info.position[0] = SPA_AUDIO_CHANNEL_MONO;
        } else if (f.channels == 2) {
            info.position[0] = SPA_AUDIO_CHANNEL_FL, info.position[1] = SPA_AUDIO_CHANNEL_FR;
        } else {
            info.flags = SPA_AUDIO_FLAG_UNPOSITIONED;
        }
        std::array<const spa_pod *, 1> params = {spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info)};
        auto flags = PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS;
        const bool want_active = active_.load(std::memory_order_acquire);
        stream_active_.store(want_active, std::memory_order_release);
        if (!want_active) {
            flags = flags | PW_STREAM_FLAG_INACTIVE;
        }
        if (pw_stream_connect(stream_, PW_DIRECTION_OUTPUT, PW_ID_ANY, pw_stream_flags(flags), params.data(), static_cast<uint32_t>(params.size())) < 0) {
            spa_hook_remove(&listener_);
            pw_stream_destroy(stream_);
            stream_ = nullptr;
            stream_active_.store(false, std::memory_order_release);
            pw_thread_loop_unlock(loop_);
            return std::unexpected("Could not connect PipeWire audio stream");
        }
        pw_thread_loop_unlock(loop_);
        log::debug("pipewire stream: {} Hz, {} ch", f.rate, f.channels);
        return {};
    }

    void Output::flush(uint64_t first_frame) {
        eos_.store(UINT64_MAX, std::memory_order_relaxed);
        cancel_boundary_gen_.store(0, std::memory_order_relaxed);
        drop_to_.store(w_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        base_.store(first_frame, std::memory_order_relaxed);
        flush_seq_.fetch_add(1, std::memory_order_release);
        pw_thread_loop_lock(loop_);
        if (stream_) {
            // While actively streaming, let process() run a short fade-out -> jump -> fade-in to avoid clicks.
            // When inactive or drained, flush PipeWire directly so playback can resume cleanly.
            if (!stream_active_.load(std::memory_order_acquire) || drained_state_.load(std::memory_order_acquire)) {
                pw_stream_flush(stream_, false);
                const bool want = active_.load(std::memory_order_acquire);
                pause_ramp_.store(false, std::memory_order_release);
                stream_active_.store(want, std::memory_order_release);
                pw_stream_set_active(stream_, want);
            }
        }
        pw_thread_loop_unlock(loop_);
    }

    size_t Output::space() const {
        // While an active stream is fading out before applying a flush, pause producer writes so ring slots being faded cannot be overwritten.
        if (stream_active_.load(std::memory_order_acquire) && flush_applied_.load(std::memory_order_acquire) != flush_seq_.load(std::memory_order_acquire)) {
            return 0;
        }
        const uint64_t used = w_.load(std::memory_order_relaxed) - r_.load(std::memory_order_acquire);
        return used >= cap_ ? 0 : cap_ - static_cast<size_t>(used);
    }

    size_t Output::queued() const {
        return static_cast<size_t>(w_.load(std::memory_order_acquire) - r_.load(std::memory_order_acquire));
    }

    size_t Output::decode(Decoder &decoder, size_t frames) {
        const uint64_t w = w_.load(std::memory_order_relaxed);
        const size_t at = static_cast<size_t>(w % cap_);
        const size_t n = decoder.read(ring_.get() + at * fmt_.channels, std::min(frames, cap_ - at));
        w_.store(w + n, std::memory_order_release);
        return n;
    }

    void Output::finish(uint64_t sequence) {
        eos_sequence_.store(sequence, std::memory_order_relaxed);
        eos_.store(w_.load(std::memory_order_relaxed), std::memory_order_release);
    }

    bool Output::can_mark_boundary() const {
        if (flush_applied_.load(std::memory_order_acquire) != flush_seq_.load(std::memory_order_acquire)) {
            return false;
        }
        return boundary_write_.load(std::memory_order_relaxed) - boundary_read_.load(std::memory_order_acquire) < boundary_slots;
    }

    bool Output::mark_boundary(uint64_t generation, float next_gain) {
        const uint32_t bw = boundary_write_.load(std::memory_order_relaxed);
        if (bw - boundary_read_.load(std::memory_order_acquire) >= boundary_slots) {
            return false;
        }
        boundaries_[bw % boundary_slots] = {.pos = w_.load(std::memory_order_relaxed), .generation = generation, .gain = next_gain};
        boundary_write_.store(bw + 1, std::memory_order_release);
        return true;
    }

    void Output::cancel_boundary(uint64_t generation, uint64_t drain_sequence) {
        cancel_boundary_seq_.store(drain_sequence, std::memory_order_relaxed);
        cancel_boundary_gen_.store(generation, std::memory_order_release);
    }

    void Output::process() {
        pw_buffer *b = pw_stream_dequeue_buffer(stream_);
        if (!b) {
            return;
        }
        spa_data &d = b->buffer->datas[0];
        const size_t ch = fmt_.channels, stride = ch * sizeof(float);
        uint64_t n = d.maxsize / stride;
        if (b->requested) {
            n = std::min<uint64_t>(n, b->requested);
        }
        auto *dst = static_cast<float *>(d.data);

        if (!volume_ready_.load(std::memory_order_acquire)) {
            // Nothing is audible before our volume is in place.
            std::fill_n(dst, static_cast<size_t>(n) * ch, 0.f);
            d.chunk->offset = 0, d.chunk->stride = static_cast<int32_t>(stride), d.chunk->size = static_cast<uint32_t>(n * stride);
            b->size = n;
            pw_stream_queue_buffer(stream_, b);
            return;
        }

        auto apply_flush = [&](uint32_t s) {
            flush_seen_ = s;
            r_.store(drop_to_.load(std::memory_order_relaxed), std::memory_order_release);
            played_.store(base_.load(std::memory_order_relaxed), std::memory_order_relaxed);
            boundary_read_.store(boundary_write_.load(std::memory_order_acquire), std::memory_order_release);
            draining_ = false;
            drained_state_.store(false, std::memory_order_release);
            flush_fading_ = false;
            ramp_.value = 0.f;
            std::ranges::fill(last_frame_, 0.f);
            meter_.reset(fmt_.rate);
            flush_applied_.store(s, std::memory_order_release);
        };

        auto copy_ring = [&](uint64_t r, uint64_t count, float *out, float g) {
            for (uint64_t done = 0; done < count;) {
                const size_t at = static_cast<size_t>((r + done) % cap_);
                const size_t run = std::min<size_t>(static_cast<size_t>(count - done), cap_ - at);
                const float *src = ring_.get() + at * ch;
                float *dst = out + done * ch;
                if (g == 1.f) {
                    std::copy_n(src, run * ch, dst);
                } else {
                    std::transform(src, src + run * ch, dst, [g](float sample) {
                        return sample * g;
                    });
                }
                done += run;
            }
            if (count > 0) {
                std::copy_n(out + (count - 1) * ch, ch, last_frame_.data());
            }
        };

        if (const uint32_t s = flush_seq_.load(std::memory_order_acquire); s != flush_seen_) {
            if (ramp_.value <= 0.f || draining_ || !active_.load(std::memory_order_acquire)) {
                apply_flush(s);
            } else {
                flush_fading_ = true;
            }
        }

        uint64_t offset = 0;
        uint64_t audible_frames = 0;
        bool boundary_drain = false;
        uint64_t boundary_drain_seq = 0;

        // Smooth fade-out before applying a seek/flush so waveforms never snap across a jump.
        if (flush_fading_ && offset < n) {
            const uint64_t rem = n - offset;
            const uint64_t r = r_.load(std::memory_order_relaxed);
            const uint64_t drop_to = drop_to_.load(std::memory_order_relaxed);
            const uint64_t avail = drop_to > r ? drop_to - r : 0;
            const uint64_t need_fade = static_cast<uint64_t>(std::ceil(ramp_.value / std::max(ramp_.step, 1e-6f)));
            const uint64_t fade_cap = std::min(rem, std::max<uint64_t>(1, need_fade));
            const uint64_t from_ring = std::min(fade_cap, avail);
            float *out = dst + offset * ch;
            copy_ring(r, from_ring, out, gain_.load(std::memory_order_relaxed));
            for (uint64_t i = from_ring; i < fade_cap; ++i) {
                std::copy_n(last_frame_.data(), ch, out + i * ch);
            }
            const size_t faded = ramp_.fade_out(out, static_cast<size_t>(fade_cap), ch);
            const uint64_t consumed = std::min<uint64_t>(faded, from_ring);
            r_.store(r + consumed, std::memory_order_release);
            offset += faded;
            if (ramp_.value <= 0.f) {
                apply_flush(flush_seq_.load(std::memory_order_acquire));
            }
        }

        // Smooth fade-out when pausing; once silent, request stream deactivation on PipeWire's main loop.
        if (pause_ramp_.load(std::memory_order_acquire) && !active_.load(std::memory_order_acquire)) {
            if (ramp_.value > 0.f && offset < n) {
                const uint64_t rem = n - offset;
                const uint64_t r = r_.load(std::memory_order_relaxed);
                const uint64_t w = w_.load(std::memory_order_acquire);
                const uint64_t avail = w > r ? w - r : 0;
                const uint64_t need_fade = static_cast<uint64_t>(std::ceil(ramp_.value / std::max(ramp_.step, 1e-6f)));
                const uint64_t fade_cap = std::min(rem, std::max<uint64_t>(1, need_fade));
                const uint64_t from_ring = std::min(fade_cap, avail);
                float *out = dst + offset * ch;
                copy_ring(r, from_ring, out, gain_.load(std::memory_order_relaxed));
                for (uint64_t i = from_ring; i < fade_cap; ++i) {
                    std::copy_n(last_frame_.data(), ch, out + i * ch);
                }
                const size_t faded = ramp_.fade_out(out, static_cast<size_t>(fade_cap), ch);
                const uint64_t consumed = std::min<uint64_t>(faded, from_ring);
                r_.store(r + consumed, std::memory_order_release);
                played_.store(played_.load(std::memory_order_relaxed) + consumed, std::memory_order_release);
                played_ns_.fetch_add(consumed * 1000000000 / fmt_.rate, std::memory_order_relaxed);
                offset += faded;
            }
            if (offset < n) {
                std::fill_n(dst + offset * ch, static_cast<size_t>(n - offset) * ch, 0.f);
            }
            publish({});
            d.chunk->offset = 0;
            d.chunk->stride = static_cast<int32_t>(stride);
            d.chunk->size = static_cast<uint32_t>(n * stride);
            b->size = n;
            pw_stream_queue_buffer(stream_, b);
            if (ramp_.value <= 0.f) {
                const StreamEvents::DeactivateMsg msg{.stream_id = active_stream_id_.load(std::memory_order_acquire)};
                pw_loop_invoke(pw_thread_loop_get_loop(loop_), StreamEvents::deactivate_stream, 0, &msg, sizeof msg, false, this);
            }
            if (waiting_.load(std::memory_order_relaxed) && space() >= cap_ / 4) {
                wake_.fetch_add(1, std::memory_order_release);
                wake_.notify_one();
            }
            return;
        }

        // Normal streaming with gapless boundary crossing and fade-in from 0 after start/resume/seek.
        while (offset < n && !flush_fading_) {
            const uint64_t r = r_.load(std::memory_order_relaxed);
            const uint64_t w = w_.load(std::memory_order_acquire);
            uint64_t want = std::min<uint64_t>(n - offset, w - r);
            const uint32_t br = boundary_read_.load(std::memory_order_relaxed);
            const uint32_t bw = boundary_write_.load(std::memory_order_acquire);
            if (br != bw) {
                const Boundary bnd = boundaries_[br % boundary_slots];
                if (cancel_boundary_gen_.load(std::memory_order_acquire) == bnd.generation) {
                    if (r >= bnd.pos) {
                        boundary_read_.store(br + 1, std::memory_order_release);
                        boundary_drain = true;
                        boundary_drain_seq = cancel_boundary_seq_.load(std::memory_order_relaxed);
                        break;
                    }
                    want = std::min<uint64_t>(want, bnd.pos - r);
                    if (want > 0) {
                        float *out = dst + offset * ch;
                        copy_ring(r, want, out, gain_.load(std::memory_order_relaxed));
                        ramp_.apply(out, static_cast<size_t>(want), ch, 1.f);
                        r_.store(r + want, std::memory_order_release);
                        played_.store(played_.load(std::memory_order_relaxed) + want, std::memory_order_release);
                        played_ns_.fetch_add(want * 1000000000 / fmt_.rate, std::memory_order_relaxed);
                        offset += want;
                        audible_frames += want;
                    }
                    if (r + want >= bnd.pos) {
                        boundary_read_.store(br + 1, std::memory_order_release);
                        boundary_drain = true;
                        boundary_drain_seq = cancel_boundary_seq_.load(std::memory_order_relaxed);
                        break;
                    }
                    if (want == 0) {
                        break;
                    }
                    continue;
                }
                if (bnd.pos <= r) {
                    boundary_read_.store(br + 1, std::memory_order_release);
                    gain_.store(bnd.gain, std::memory_order_relaxed);
                    base_.store(0, std::memory_order_relaxed);
                    played_.store(0, std::memory_order_release);
                    const StreamEvents::TransitionMsg msg{.stream_id = active_stream_id_.load(std::memory_order_acquire), .generation = bnd.generation};
                    pw_loop_invoke(pw_thread_loop_get_loop(loop_), StreamEvents::notify_transition, 0, &msg, sizeof msg, false, this);
                    continue;
                }
                if (bnd.pos < r + want) {
                    want = bnd.pos - r;
                }
            }
            if (want == 0) {
                break;
            }
            float *out = dst + offset * ch;
            copy_ring(r, want, out, gain_.load(std::memory_order_relaxed));
            ramp_.apply(out, static_cast<size_t>(want), ch, 1.f);
            r_.store(r + want, std::memory_order_release);
            played_.store(played_.load(std::memory_order_relaxed) + want, std::memory_order_release);
            played_ns_.fetch_add(want * 1000000000 / fmt_.rate, std::memory_order_relaxed);
            offset += want;
            audible_frames += want;
        }

        if (offset < n) {
            std::fill_n(dst + offset * ch, static_cast<size_t>(n - offset) * ch, 0.f);
        }
        publish(meter_.measure(dst, static_cast<size_t>(audible_frames), ch));

        d.chunk->offset = 0;
        d.chunk->stride = static_cast<int32_t>(stride);
        d.chunk->size = static_cast<uint32_t>(n * stride);
        b->size = n;
        pw_stream_queue_buffer(stream_, b);

        const uint64_t cur_r = r_.load(std::memory_order_relaxed);
        if (!draining_ && (boundary_drain || (offset < n && cur_r == eos_.load(std::memory_order_acquire)))) {
            draining_ = true;
            drained_state_.store(true, std::memory_order_release);
            drain_sequence_.store(boundary_drain ? boundary_drain_seq : eos_sequence_.load(std::memory_order_relaxed), std::memory_order_release);
            pw_stream_flush(stream_, true);
        }
        if (waiting_.load(std::memory_order_relaxed) && space() >= cap_ / 4) {
            wake_.fetch_add(1, std::memory_order_release);
            wake_.notify_one();
        }
    }

    void Output::publish(Levels l) {
        level_[0].store(l.all, std::memory_order_relaxed), level_[1].store(l.low, std::memory_order_relaxed);
        level_[2].store(l.mid, std::memory_order_relaxed), level_[3].store(l.high, std::memory_order_relaxed);
    }

    void Output::set_active(bool on, bool immediate) {
        active_.store(on, std::memory_order_release);
        pw_thread_loop_lock(loop_);
        if (on) {
            pause_ramp_.store(false, std::memory_order_release);
            if (stream_ && !stream_active_.load(std::memory_order_acquire)) {
                stream_active_.store(true, std::memory_order_release);
                pw_stream_set_active(stream_, true);
            }
        } else {
            if (!stream_ || immediate || !stream_active_.load(std::memory_order_acquire) || !volume_ready_.load(std::memory_order_acquire) ||
                drained_state_.load(std::memory_order_acquire)) {
                pause_ramp_.store(false, std::memory_order_release);
                stream_active_.store(false, std::memory_order_release);
                if (stream_) {
                    pw_stream_set_active(stream_, false);
                }
            } else {
                // Keep the stream running for ~10 ms while process() fades the audio down to silence.
                pause_ramp_.store(true, std::memory_order_release);
            }
        }
        pw_thread_loop_unlock(loop_);
        if (!on) {
            publish({});
        }
    }

    void Output::set_volume(float linear) {
        pw_thread_loop_lock(loop_);
        volume_ = linear;
        if (stream_ && volume_ready_) {
            apply_volume();
        }
        pw_thread_loop_unlock(loop_);
    }

    void Output::set_name(std::string name) {
        pw_thread_loop_lock(loop_);
        name_ = std::move(name);
        if (stream_) {
            spa_dict_item item = SPA_DICT_ITEM_INIT(PW_KEY_MEDIA_NAME, name_.c_str());
            spa_dict dict = SPA_DICT_INIT(&item, 1);
            pw_stream_update_properties(stream_, &dict);
        }
        pw_thread_loop_unlock(loop_);
    }

    void Output::apply_volume() {
        std::array<float, SPA_AUDIO_MAX_CHANNELS> v;
        std::fill_n(v.begin(), fmt_.channels, volume_);
        volume_set_ = std::chrono::steady_clock::now();
        pw_stream_set_control(stream_, SPA_PROP_channelVolumes, fmt_.channels, v.data(), 0);
        log::debug("stream volume {:.3f}", volume_);
    }

    uint64_t Output::position() {
        pw_thread_loop_lock(loop_);
        pw_time t{};
        bool ok = stream_ && pw_stream_get_time_n(stream_, &t, sizeof t) == 0 && t.rate.denom;
        uint64_t now = ok ? pw_stream_get_nsec(stream_) : 0;
        double rate = fmt_.rate;
        pw_thread_loop_unlock(loop_);
        if (flush_applied_.load(std::memory_order_acquire) != flush_seq_.load(std::memory_order_acquire)) {
            return base_.load();
        }
        double played = static_cast<double>(played_.load(std::memory_order_acquire));
        if (!ok) {
            return static_cast<uint64_t>(played);
        }
        // Frames handed to PipeWire minus what is still queued, in the resampler and on the way to the device, plus
        // what the device played since the last graph cycle.
        double delay = static_cast<double>(std::max<int64_t>(t.delay, 0)) * t.rate.num * rate / t.rate.denom;
        double since =
            active_ && t.now ? std::clamp(static_cast<double>(static_cast<int64_t>(now - static_cast<uint64_t>(t.now))) * 1e-9 * rate, 0.0, static_cast<double>(t.size)) : 0;
        const double audible = played - static_cast<double>(t.queued) - static_cast<double>(t.buffered) - delay + since;
        return static_cast<uint64_t>(std::max(static_cast<double>(base_.load()), std::min(audible, played)));
    }

    double Output::latency_ms() {
        pw_thread_loop_lock(loop_);
        pw_time t{};
        const bool ok = stream_ && pw_stream_get_time_n(stream_, &t, sizeof t) == 0 && t.rate.denom > 0 && fmt_.rate > 0;
        const double rate = fmt_.rate;
        pw_thread_loop_unlock(loop_);
        if (!ok) {
            return -1.0;
        }
        const double graph_delay_s = static_cast<double>(std::max<int64_t>(t.delay, 0)) * t.rate.num / t.rate.denom;
        const double stream_buf_s = static_cast<double>(t.queued + t.buffered) / rate;
        return (graph_delay_s + stream_buf_s) * 1000.0;
    }

} // namespace lyren::audio
