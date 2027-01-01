#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

namespace hle::ngs2 {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s64 = std::int64_t;

// libSceNgs2 sampler voice state flags (SceNgs2VoiceState::stateFlags)
constexpr u32 kStateInUse = 0x01;
constexpr u32 kStatePlaying = 0x02;
constexpr u32 kStatePaused = 0x04;
constexpr u32 kStateEmpty = 0x20;

// SceNgs2SamplerWaveformBlocksParam::flags (verified from eboot+0x813135..0x81315a):
//   bit 0 (0x01): CONTINUE — more blocks will follow (looping or non-final stream chunk).
//                 When 0, the voice terminates immediately once the queued blocks finish.
//   bit 1 (0x02): ADD      — append to the existing block queue instead of replacing it.
constexpr u32 kBlocksFlagContinue = 0x01;
constexpr u32 kBlocksFlagAdd = 0x02;

// Safety grace timeout ONLY for streams that explicitly declared CONTINUE (0x01)
// and then stopped receiving data (e.g., an abandoned stream or long I/O stall).
constexpr auto kStreamStarveGrace = std::chrono::milliseconds(2000);

struct MixBlock {
    std::vector<float> pcm; // interleaved, `channels` per frame (empty when muted / decode failed)
    u64 data_size = 0;      // encoded guest bytes represented by this block
    u64 frames = 0;         // decoded input frames per pass
    u64 passes = 1;         // 1 + numRepeats; 0 = repeat forever until EXIT_LOOP / STOP
    u64 done = 0;           // completed passes
    u64 consumed_samples = 0; // frames already credited to decoded_samples in the current pass
    u64 consumed_bytes = 0;   // bytes already credited to decoded_bytes in the current pass
};

struct SamplerVoiceState {
    std::deque<MixBlock> mix;
    double mix_position = 0.0;  // fractional frame offset within the current pass of mix.front()
    bool mix_active = false;
    bool mix_exit_loop = false; // EXIT_LOOP (0x10000004): stop repeating current infinite block
    float gain_left[8] = {};
    float gain_right[8] = {};
    float port_volume = 1.0f;
    float vag_history[8][4] = {};
    float mix_prev[8] = {}; // last sample of previous block for cross-block Hermite interpolation

    bool in_use = false;
    bool playing = false;
    bool paused = false;
    u32 waveform_type = 0;
    u32 channels = 2;
    u32 sample_rate = 48000;
    float pitch = 1.0f;

    u64 decoded_samples = 0;
    u64 decoded_bytes = 0;
    u64 total_samples = 0; // informational asset sample count declared by the game

    u32 block_submissions = 0;
    bool expect_more_blocks = false; // last kParamSamplerBlocks had kBlocksFlagContinue
    bool starving = false;
    bool finished_dry = false; // timed out while CONTINUE=1; late blocks can revive it
    std::chrono::steady_clock::time_point starve_since{};
    std::chrono::steady_clock::time_point play_start{};
    std::chrono::steady_clock::time_point last_block{};
    std::chrono::steady_clock::time_point last_query{};
    std::chrono::steady_clock::time_point last_log{};
    u32 last_logged_flags = 0xFFFFFFFF;
    u64 queries = 0;
};

inline void ResetMixQueue(SamplerVoiceState& voice) {
    voice.mix.clear();
    voice.mix_position = 0.0;
    voice.mix_exit_loop = false;
    std::memset(voice.vag_history, 0, sizeof(voice.vag_history));
    std::memset(voice.mix_prev, 0, sizeof(voice.mix_prev));
}

inline u32 ComputeSamplerStateFlags(const SamplerVoiceState& voice, bool is_sampler_rack) {
    if (!voice.in_use) {
        return 0;
    }
    u32 flags = kStateInUse;
    if (voice.playing) {
        flags |= voice.paused ? kStatePaused : kStatePlaying;
    }
    if (is_sampler_rack && voice.mix.empty()) {
        flags |= kStateEmpty;
    }
    return flags;
}

enum class StepOutcome {
    Idle,
    Active,
    Starving,
    FinishedEndOfData,
    FinishedStarvedOut,
};

struct StepResult {
    StepOutcome outcome = StepOutcome::Idle;
    bool mixed_any = false;
    bool entered_starve = false;
};

// Advance a single sampler voice by `frames` output frames at `output_rate` Hz.
// When `left`/`right` are non-null and the front block carries decoded PCM, mixes
// interpolated audio into `left`/`right` in lockstep with `decoded_samples` and
// `decoded_bytes`, eliminating clock drift and premature cutoffs.
inline StepResult StepSamplerVoice(SamplerVoiceState& voice, float* left, float* right, u32 frames,
                                   u32 output_rate, std::chrono::steady_clock::time_point now) {
    StepResult result{};
    if (!voice.in_use || !voice.playing || voice.paused) {
        return result;
    }

    const u32 channels = std::clamp<u32>(voice.channels, 1, 8);
    const double step = output_rate ? (static_cast<double>(voice.sample_rate) * voice.pitch / output_rate) : 0.0;

    auto credit_pass_remainder = [&](MixBlock& block) {
        if (block.frames > block.consumed_samples) {
            voice.decoded_samples += block.frames - block.consumed_samples;
            block.consumed_samples = block.frames;
        }
        if (block.data_size > block.consumed_bytes) {
            voice.decoded_bytes += block.data_size - block.consumed_bytes;
            block.consumed_bytes = block.data_size;
        }
    };

    auto advance_block_queue = [&]() {
        while (!voice.mix.empty()) {
            MixBlock& block = voice.mix.front();
            if (block.frames && voice.mix_position < static_cast<double>(block.frames)) {
                break;
            }
            credit_pass_remainder(block);
            if (block.frames) {
                voice.mix_position -= static_cast<double>(block.frames);
                ++block.done;
            }
            const bool done_with_block =
                !block.frames || (block.passes ? block.done >= block.passes : voice.mix_exit_loop);
            if (done_with_block) {
                if (!block.pcm.empty() && block.frames) {
                    for (u32 c = 0; c < channels; ++c) {
                        voice.mix_prev[c] = block.pcm[(block.frames - 1) * channels + c];
                    }
                }
                if (!block.passes) {
                    voice.mix_exit_loop = false;
                }
                voice.mix.pop_front();
                if (voice.mix_position < 0.0 || voice.mix.empty()) {
                    voice.mix_position = std::max(0.0, voice.mix_position);
                }
            } else {
                // Starting another loop pass of the same block.
                block.consumed_samples = 0;
                block.consumed_bytes = 0;
            }
        }
    };

    bool consumed_any = false;
    for (u32 i = 0; i < frames; ++i) {
        advance_block_queue();
        if (voice.mix.empty()) {
            voice.mix_position = 0.0;
            break;
        }
        const MixBlock& block = voice.mix.front();
        if (left && right && !block.pcm.empty()) {
            const u64 index = static_cast<u64>(voice.mix_position);
            const float t = static_cast<float>(voice.mix_position - static_cast<double>(index));
            const bool looping = !(block.passes ? block.done + 1 >= block.passes : voice.mix_exit_loop);
            const MixBlock* following = looping ? &block : (voice.mix.size() > 1 ? &voice.mix[1] : nullptr);
            auto at = [&](s64 k, u32 c) -> float {
                if (k < 0) {
                    return block.done ? block.pcm[(block.frames - 1) * channels + c] : voice.mix_prev[c];
                }
                if (static_cast<u64>(k) < block.frames) {
                    return block.pcm[static_cast<u64>(k) * channels + c];
                }
                const u64 beyond = static_cast<u64>(k) - block.frames;
                if (following && !following->pcm.empty() && beyond < following->frames) {
                    return following->pcm[beyond * channels + c];
                }
                return block.pcm[(block.frames - 1) * channels + c];
            };
            float l = 0.0f;
            float r = 0.0f;
            for (u32 c = 0; c < channels; ++c) {
                const s64 k = static_cast<s64>(index);
                const float y0 = at(k - 1, c);
                const float y1 = at(k, c);
                const float y2 = at(k + 1, c);
                const float y3 = at(k + 2, c);
                const float c1 = 0.5f * (y2 - y0);
                const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
                const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
                const float sample = ((c3 * t + c2) * t + c1) * t + y1;
                l += sample * voice.gain_left[c];
                r += sample * voice.gain_right[c];
            }
            left[i] += l * voice.port_volume;
            right[i] += r * voice.port_volume;
            result.mixed_any = true;
        }
        voice.mix_position += step;
        consumed_any = true;
    }

    // Drain any block that completed on the final sample of this render grain.
    advance_block_queue();

    // Credit partial progress within the active front block so decoded_samples and
    // decoded_bytes stay in exact sync with audio playback on every 5.33 ms grain.
    if (!voice.mix.empty()) {
        MixBlock& front = voice.mix.front();
        const u64 pos_int = std::min<u64>(static_cast<u64>(voice.mix_position), front.frames);
        if (pos_int > front.consumed_samples) {
            voice.decoded_samples += pos_int - front.consumed_samples;
            front.consumed_samples = pos_int;
        }
        const u64 target_bytes =
            front.frames ? (front.data_size * pos_int / front.frames) : front.data_size;
        if (target_bytes > front.consumed_bytes) {
            voice.decoded_bytes += target_bytes - front.consumed_bytes;
            front.consumed_bytes = target_bytes;
        }
        voice.starving = false;
        result.outcome = StepOutcome::Active;
        return result;
    }

    voice.mix_position = 0.0;

    // Queue is now empty.
    // If the game explicitly marked the last submission as FINAL (!expect_more_blocks),
    // terminate the voice IMMEDIATELY so its slot & polyphony budget are freed at once
    // (fixes issue #55 rhythmic audio cutouts caused by 500 ms zombie voices).
    if (!voice.expect_more_blocks && (consumed_any || voice.block_submissions > 0)) {
        voice.in_use = false;
        voice.playing = false;
        voice.paused = false;
        voice.mix_active = false;
        voice.starving = false;
        voice.finished_dry = false;
        result.outcome = StepOutcome::FinishedEndOfData;
        return result;
    }

    // Streaming voice expecting more blocks (kBlocksFlagContinue == 1) or waiting for initial blocks:
    // keep INUSE|PLAYING|EMPTY while waiting, with a safety timeout for abandoned streams.
    if (!voice.starving) {
        voice.starving = true;
        voice.starve_since = now;
        result.entered_starve = true;
        result.outcome = StepOutcome::Starving;
        return result;
    }
    if (now - voice.starve_since < kStreamStarveGrace) {
        result.outcome = StepOutcome::Starving;
        return result;
    }

    voice.in_use = false;
    voice.playing = false;
    voice.paused = false;
    voice.mix_active = false;
    voice.starving = false;
    voice.finished_dry = true;
    result.outcome = StepOutcome::FinishedStarvedOut;
    return result;
}

} // namespace hle::ngs2
