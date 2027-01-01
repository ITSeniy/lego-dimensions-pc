#include "runtime/stutter_profiler.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

int g_failures = 0;

void Check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

runtime::perf_profiler::FrameSample MakeSmoothFrame(u64 idx, double ms, u32 cap = 0) {
    runtime::perf_profiler::FrameSample f{};
    f.frame_index = idx;
    f.total_ms = ms;
    f.game_ms = ms * 0.4;
    f.submit_ms = ms * 0.85;
    f.draw_frame[4] = ms * 0.5;
    f.gpu_ms = ms * 0.75;
    f.draws = 2000;
    f.passes = 70;
    f.pm4_packets = 48000;
    f.ring_bytes = 2ull << 20;
    f.fps_cap = cap;
    f.threaded = true;
    return f;
}

} // namespace

int main() {
    using namespace runtime::stutter_profiler;
    Reset();

    // 0. Warmup frames (first 10 frames after Reset) must not emit false stutters.
    PushFrame(MakeSmoothFrame(1, 1.8), FrameExtra{});
    PushFrame(MakeSmoothFrame(2, 1.8), FrameExtra{});
    PushFrame(MakeSmoothFrame(3, 16.7), FrameExtra{});
    auto snap0 = GetSnapshot();
    Check(snap0.total_stutters == 0, "warmup frame 3 (16.7ms after 1.8ms) ignored");

    // 1. Smooth 220 FPS baseline (4.5 ms) — zero stutters expected.
    for (u64 i = 4; i <= 80; ++i) {
        FrameExtra ex{};
        PushFrame(MakeSmoothFrame(i, 4.5 + (i % 3) * 0.1), ex);
    }
    auto snap = GetSnapshot();
    Check(snap.total_frames == 80, "80 smooth frames counted");
    Check(snap.total_stutters == 0, "no stutters on smooth 4.5ms baseline");
    Check(std::fabs(snap.baseline_ms - 4.6) < 0.3, "baseline tracks ~4.6ms");

    // 2. Micro-stutter at 220 FPS (14.5 ms) caused by geometry promotion + event capture.
    RecordEvent(EventKind::kGeomPromote, 8.2, 0x1040000000ull, 12ull << 20, 0, 0, nullptr, 0);
    RecordEvent(EventKind::kMutexWait, 1.1, 0, 0, 0, 0, "g.mutex", 0);
    {
        auto f = MakeSmoothFrame(81, 14.5);
        f.submit_ms = 13.8;
        f.hitch_kind[6] = 8.2; // Geometry
        FrameExtra ex{};
        ex.hitch_count[6] = 2;
        PushFrame(f, ex);
    }
    // Two smooth follow-up frames to test retroactive next_ms[2] patching.
    PushFrame(MakeSmoothFrame(82, 4.7), FrameExtra{});
    PushFrame(MakeSmoothFrame(83, 4.4), FrameExtra{});

    snap = GetSnapshot();
    Check(snap.total_stutters == 1, "micro-stutter detected at 14.5ms over 4.6ms baseline");
    Check(snap.micro_count == 1, "classified as MICRO");
    Check(snap.recent_count == 1, "recent holds the stutter");
    Check(snap.recent[0].cause == RootCause::kGeomPromote, "primary cause is GEOM_PROMOTE");
    Check(snap.recent[0].event_count == 2, "both micro-events attached");
    Check(snap.recent[0].events[0].kind == EventKind::kGeomPromote, "events sorted slowest-first");
    Check(snap.recent[0].prev_count == 3, "3 pre-stutter frames captured");
    Check(snap.recent[0].next_count == 2 && std::fabs(snap.recent[0].next_ms[0] - 4.7f) < 0.05f,
          "2 post-stutter frames retroactively patched");

    // 3. Multi-frame burst (shader pair load + live compile freeze > 100ms), well after frame 81.
    for (u64 i = 84; i < 110; ++i) PushFrame(MakeSmoothFrame(i, 4.5), FrameExtra{});
    RecordEvent(EventKind::kPairLoad, 28.0, 0xAAAABBBBull, 0xCCCCDDDDull, 1, 0, nullptr, 0);
    {
        auto f = MakeSmoothFrame(110, 36.0);
        f.submit_ms = 34.0;
        f.hitch_kind[2] = 28.0; // Pairs
        PushFrame(f, FrameExtra{});
    }
    RecordEvent(EventKind::kLiveCompile, 145.0, 0x11112222ull, 0x33334444ull, 0, 0, "ok", 0);
    {
        auto f = MakeSmoothFrame(112, 162.0);
        f.submit_ms = 158.0;
        f.hitch_kind[9] = 145.0; // LiveShader
        PushFrame(f, FrameExtra{});
    }
    snap = GetSnapshot();
    Check(snap.total_stutters == 3, "3 total stutters after burst");
    Check(snap.severe_count == 1 && snap.freeze_count == 1, "severe + freeze counts match");
    Check(snap.burst_count == 2, "frames 110 and 112 clustered into 1 burst (+ frame 81 burst)");
    Check(snap.recent_burst_count >= 1 && snap.recent_bursts[0].stutter_count == 2, "burst has 2 stutters");
    Check(snap.recent[0].cause == RootCause::kLiveShader, "freeze attributed to LIVE_SHADER");

    // 4. 60 FPS cap: 17.2ms must NOT trigger a stutter; 42ms MUST trigger MOD/SEVERE.
    for (u64 i = 120; i < 140; ++i) {
        PushFrame(MakeSmoothFrame(i, 17.2, 60), FrameExtra{});
    }
    snap = GetSnapshot();
    Check(snap.total_stutters == 3, "60 FPS cap 17.2ms frames do not falsely trigger stutters");

    RecordEvent(EventKind::kQueueWaitIdle, 22.0, 0, 0, 0, 0, "vkQueueWaitIdle", 1);
    {
        auto f = MakeSmoothFrame(145, 42.0, 60);
        f.draw_frame[6] = 2.0;
        PushFrame(f, FrameExtra{});
    }
    snap = GetSnapshot();
    Check(snap.total_stutters == 4, "42ms frame at 60 FPS cap triggers stutter");
    Check(snap.recent[0].cause == RootCause::kQueueWaitIdle, "queue wait idle attributed correctly");

    // 4b. 60 Hz VSync (cap=0, baseline~16.67ms): normal 16ms vkQueuePresent must NOT steal attribution from TEX_WAIT.
    Reset();
    for (u64 i = 1; i <= 40; ++i) {
        auto f = MakeSmoothFrame(i, 16.67, 0);
        f.gpu_ms = 2.0;
        f.draw_frame[6] = 15.8;
        PushFrame(f, FrameExtra{});
    }
    RecordEvent(EventKind::kTextureWait, 27.0, 0, 0, 0, 0, "WaitFrameTex", 0);
    {
        auto f = MakeSmoothFrame(41, 42.6, 0);
        f.game_ms = 3.0;
        f.submit_ms = 15.5;
        f.gpu_ms = 1.85;
        f.draw_frame[6] = 15.8;
        PushFrame(f, FrameExtra{});
    }
    snap = GetSnapshot();
    Check(snap.total_stutters == 1, "single TEX_WAIT stutter detected on 60Hz VSync baseline");
    Check(snap.recent[0].cause == RootCause::kTextureSync, "VSync 15.8ms present does not mask TEX_WAIT");

    // 4c. Swapchain rebuild attribution.
    for (u64 i = 42; i <= 60; ++i) {
        auto f = MakeSmoothFrame(i, 16.67, 0);
        f.gpu_ms = 2.0;
        PushFrame(f, FrameExtra{});
    }
    RecordEvent(EventKind::kSwapchainRebuild, 46.5, 1, 0, 0, 0, "out_of_date", 1);
    {
        auto f = MakeSmoothFrame(61, 47.8, 0);
        f.game_ms = 1.2;
        f.submit_ms = 1.3;
        f.gpu_ms = 5.7;
        f.render_wait_ms = 46.4;
        f.end_ms[4] = 47.8;
        f.draw_frame[6] = 0.17;
        PushFrame(f, FrameExtra{});
    }
    snap = GetSnapshot();
    Check(snap.recent[0].cause == RootCause::kSwapchainRebuild, "swapchain rebuild attributed to SWP_REBUILD");

    // 5. Report generation check.
    std::string saved_rel;
    Check(SaveReport(&saved_rel), "SaveReport succeeded");
    Check(!saved_rel.empty(), "SaveReport returned display path");

    // 6. Stress test bounded retention (> kMaxStoredStutters = 2000) keeps worst & recent.
    Reset();
    for (u64 i = 1; i <= 70; ++i) PushFrame(MakeSmoothFrame(i, 4.5), FrameExtra{});
    // Inject one giant 400ms freeze early on.
    RecordEvent(EventKind::kStaticReset, 380.0, 512ull << 20, 0, 0, 0, "static_reset", 1);
    PushFrame(MakeSmoothFrame(71, 400.0), FrameExtra{});
    // Then 2200 smaller 20ms stutters.
    for (u64 i = 72; i < 72 + 2200; ++i) {
        PushFrame(MakeSmoothFrame(i, 20.0), FrameExtra{});
    }
    snap = GetSnapshot();
    Check(snap.total_stutters == 2201, "all 2201 stutters counted in session totals");
    Check(snap.stored_count == static_cast<u32>(kMaxStoredStutters), "stored records bounded to kMaxStoredStutters");
    Check(snap.max_ms >= 399.0, "session max_ms preserved");
    Check(snap.freeze_count == 1, "early 400ms freeze still counted");

    if (g_failures > 0) {
        std::fprintf(stderr, "stutter_profiler_test: %d FAILED\n", g_failures);
        return 1;
    }
    std::printf("stutter_profiler_test: ALL PASSED\n");
    return 0;
}
