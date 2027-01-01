#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "hle/ngs2_voice_state.h"

namespace {

using namespace hle::ngs2;

int g_failures = 0;

#define CHECK(cond, msg)                                                                               \
    do {                                                                                               \
        if (!(cond)) {                                                                                 \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);                       \
            ++g_failures;                                                                              \
        }                                                                                              \
    } while (0)

SamplerVoiceState MakeVoice(u32 sample_rate = 48000, u32 channels = 1, float pitch = 1.0f) {
    SamplerVoiceState v{};
    v.in_use = true;
    v.playing = true;
    v.mix_active = true;
    v.sample_rate = sample_rate;
    v.channels = channels;
    v.pitch = pitch;
    v.gain_left[0] = 0.7071f;
    v.gain_right[0] = 0.7071f;
    v.port_volume = 1.0f;
    return v;
}

MixBlock MakeBlock(u64 frames, u64 data_size, float val = 0.5f, u64 passes = 1, bool with_pcm = true) {
    MixBlock b{};
    b.frames = frames;
    b.data_size = data_size;
    b.passes = passes;
    if (with_pcm) {
        b.pcm.assign(static_cast<size_t>(frames), val);
    }
    return b;
}

// 1. Two-block finite SFX (like 98% of LEGO Dimensions SFX: block 1 flags=1 CONTINUE, block 2 flags=2 FINAL).
// Must finish IMMEDIATELY on the exact render grain where the last sample is mixed (no 500ms zombie hold!).
void TestTwoBlockFiniteSfxImmediateFinish() {
    auto v = MakeVoice(48000, 1, 1.0f);
    // Block 1: flags = CONTINUE (0x01), REPLACE (0x00)
    v.expect_more_blocks = true;
    v.mix.push_back(MakeBlock(200, 400, 0.25f));
    ++v.block_submissions;
    // Block 2: flags = FINAL (0x00), ADD (0x02)
    v.expect_more_blocks = false;
    v.mix.push_back(MakeBlock(150, 300, 0.50f));
    ++v.block_submissions;
    // Even if asset declared slightly more samples (e.g. VAG -0x10 final packet strip):
    v.total_samples = 378;

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<float> l(256, 0.0f), r(256, 0.0f);

    // Grain 1: 256 samples mixed (all 200 of block 1 + 56 of block 2) -> still active
    auto r1 = StepSamplerVoice(v, l.data(), r.data(), 256, 48000, t0);
    CHECK(r1.outcome == StepOutcome::Active, "grain 1 should stay active");
    CHECK(r1.mixed_any, "grain 1 should mix audio");
    CHECK(v.decoded_samples == 256, "grain 1 decoded_samples should be 256");
    CHECK(v.decoded_bytes == 512, "grain 1 decoded_bytes should be 512");
    CHECK(ComputeSamplerStateFlags(v, true) == (kStateInUse | kStatePlaying), "grain 1 flags INUSE|PLAYING");

    // Grain 2: remaining 94 samples mixed -> finishes IMMEDIATELY on this grain!
    l.assign(256, 0.0f);
    r.assign(256, 0.0f);
    auto r2 = StepSamplerVoice(v, l.data(), r.data(), 256, 48000, t0 + std::chrono::milliseconds(5));
    CHECK(r2.outcome == StepOutcome::FinishedEndOfData, "grain 2 must finish immediately without starve grace");
    CHECK(r2.mixed_any, "grain 2 must mix the remaining 94 samples before finishing");
    CHECK(v.decoded_samples == 350, "exact decoded_samples == 350");
    CHECK(v.decoded_bytes == 700, "exact decoded_bytes == 700");
    CHECK(ComputeSamplerStateFlags(v, true) == 0, "state_flags must immediately be 0 (FREE)");
    CHECK(std::fabs(l[93]) > 0.1f, "last sample of SFX must actually be rendered");
    CHECK(std::fabs(l[94]) < 1e-6f, "samples after end of SFX must be silent");
}

// 2. Streaming voice (CONTINUE=1) that temporarily runs dry must stay INUSE|PLAYING|EMPTY,
// resume seamlessly when the next block arrives, and finish immediately after final block (CONTINUE=0).
void TestStreamingContinueAndFinish() {
    auto v = MakeVoice(48000, 1, 1.0f);
    v.expect_more_blocks = true; // flags = 0x01
    v.mix.push_back(MakeBlock(256, 512, 0.4f));
    ++v.block_submissions;

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<float> l(256, 0.0f), r(256, 0.0f);

    // Grain 1 consumes all 256 frames, queue empties while CONTINUE=1 -> stays INUSE|PLAYING|EMPTY
    auto r1 = StepSamplerVoice(v, l.data(), r.data(), 256, 48000, t0);
    CHECK(r1.outcome == StepOutcome::Starving, "CONTINUE=1 voice should enter starving on empty queue");
    CHECK(r1.entered_starve, "entered_starve should be true once");
    CHECK(v.decoded_bytes == 512, "decoded_bytes must reach 512 so game feeds next block");
    CHECK(ComputeSamplerStateFlags(v, true) == (kStateInUse | kStatePlaying | kStateEmpty),
          "starving stream must report INUSE|PLAYING|EMPTY");

    // 50ms later, still starving -> stays alive
    auto r2 = StepSamplerVoice(v, l.data(), r.data(), 256, 48000, t0 + std::chrono::milliseconds(50));
    CHECK(r2.outcome == StepOutcome::Starving, "CONTINUE=1 voice must stay alive within grace window");
    CHECK(!r2.entered_starve, "entered_starve must not re-fire");

    // Final block arrives with CONTINUE=0 (flags=0x02)
    v.expect_more_blocks = false;
    v.mix.push_back(MakeBlock(128, 256, 0.3f));
    v.starving = false;
    ++v.block_submissions;

    auto r3 = StepSamplerVoice(v, l.data(), r.data(), 256, 48000, t0 + std::chrono::milliseconds(60));
    CHECK(r3.outcome == StepOutcome::FinishedEndOfData, "final CONTINUE=0 block must finish immediately");
    CHECK(v.decoded_samples == 384, "decoded_samples == 384");
    CHECK(v.decoded_bytes == 768, "decoded_bytes == 768");
    CHECK(ComputeSamplerStateFlags(v, true) == 0, "state_flags == 0 after final block");
}

// 3. Infinite loop block (passes == 0) keeps playing until EXIT_LOOP, then finishes cleanly.
void TestInfiniteLoopAndExitLoop() {
    auto v = MakeVoice(48000, 1, 1.0f);
    v.expect_more_blocks = false;
    v.mix.push_back(MakeBlock(100, 200, 0.2f, /*passes=*/0));
    ++v.block_submissions;

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<float> l(256, 0.0f), r(256, 0.0f);

    auto r1 = StepSamplerVoice(v, l.data(), r.data(), 256, 48000, t0);
    CHECK(r1.outcome == StepOutcome::Active, "looping voice stays active across passes");
    CHECK(v.decoded_samples == 256, "looping decoded_samples advances continuously");
    CHECK(v.decoded_bytes == 512, "looping decoded_bytes advances across passes");

    // Send EXIT_LOOP -> finishes current pass (remaining 44 samples) then ends!
    v.mix_exit_loop = true;
    auto r2 = StepSamplerVoice(v, l.data(), r.data(), 256, 48000, t0 + std::chrono::milliseconds(5));
    CHECK(r2.outcome == StepOutcome::FinishedEndOfData, "EXIT_LOOP must finish at end of current pass");
    CHECK(v.decoded_samples == 300, "exact 3 full passes (300 samples) before exit");
    CHECK(v.decoded_bytes == 600, "exact 3 full passes (600 bytes) before exit");
}

// 4. --no-audio mode (nullptr left/right, empty pcm) still advances state identically.
void TestMutedModeLockstep() {
    auto v = MakeVoice(44100, 1, 1.0f);
    v.expect_more_blocks = false;
    v.mix.push_back(MakeBlock(441, 882, 0.0f, 1, /*with_pcm=*/false));
    ++v.block_submissions;

    const auto t0 = std::chrono::steady_clock::now();
    auto r1 = StepSamplerVoice(v, nullptr, nullptr, 256, 48000, t0);
    CHECK(r1.outcome == StepOutcome::Active, "muted grain 1 active");
    CHECK(!r1.mixed_any, "muted grain mixes no PCM");
    CHECK(v.decoded_samples > 230 && v.decoded_samples < 240, "muted grain 1 advances ~235 samples at 44.1kHz");

    auto r2 = StepSamplerVoice(v, nullptr, nullptr, 256, 48000, t0 + std::chrono::milliseconds(5));
    CHECK(r2.outcome == StepOutcome::FinishedEndOfData, "muted grain 2 finishes cleanly");
    CHECK(v.decoded_samples == 441, "muted exact decoded_samples");
    CHECK(v.decoded_bytes == 882, "muted exact decoded_bytes");
}

// 5. Abandoned CONTINUE=1 stream hits safety timeout after kStreamStarveGrace (2000ms) with finished_dry=true.
void TestAbandonedStreamTimeout() {
    auto v = MakeVoice(48000, 1, 1.0f);
    v.expect_more_blocks = true;
    v.mix.push_back(MakeBlock(64, 128, 0.1f));
    ++v.block_submissions;

    const auto t0 = std::chrono::steady_clock::now();
    std::vector<float> l(256, 0.0f), r(256, 0.0f);

    auto r1 = StepSamplerVoice(v, l.data(), r.data(), 256, 48000, t0);
    CHECK(r1.outcome == StepOutcome::Starving, "enters starving");
    auto r2 = StepSamplerVoice(v, l.data(), r.data(), 256, 48000, t0 + std::chrono::milliseconds(1500));
    CHECK(r2.outcome == StepOutcome::Starving, "still within 2000ms stream safety timeout");
    auto r3 = StepSamplerVoice(v, l.data(), r.data(), 256, 48000, t0 + std::chrono::milliseconds(2100));
    CHECK(r3.outcome == StepOutcome::FinishedStarvedOut, "abandoned stream terminates after safety timeout");
    CHECK(v.finished_dry, "finished_dry set so late block can still revive");
}

} // namespace

int main() {
    TestTwoBlockFiniteSfxImmediateFinish();
    TestStreamingContinueAndFinish();
    TestInfiniteLoopAndExitLoop();
    TestMutedModeLockstep();
    TestAbandonedStreamTimeout();

    if (g_failures == 0) {
        std::printf("audio_voice_test: ALL PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "audio_voice_test: %d FAILED\n", g_failures);
    return 1;
}
