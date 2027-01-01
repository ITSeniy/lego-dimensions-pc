#include "runtime/stutter_profiler.h"

#ifdef _WIN32
#include <Windows.h>
#else
#include <unistd.h>
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>

namespace runtime::stutter_profiler {
namespace {

constexpr int kBaselineWindow = 64;
constexpr int kMaxBursts = 500;
constexpr int kRecentProtected = 500;

// Fine-grained 64-bin histogram covering 0..2000+ ms for exact session-wide percentiles over 300k+ frames.
constexpr int kHistBins = 64;
constexpr double kHistEdges[kHistBins] = {
    1.0,  2.0,  2.5,  3.0,  3.5,  4.0,  4.5,  5.0,  5.5,  6.0,  6.5,  7.0,  7.5,  8.0,   8.5,   9.0,
    9.5,  10.0, 11.0, 12.0, 13.0, 14.0, 15.0, 16.0, 16.7, 17.5, 18.5, 20.0, 22.0, 25.0,  28.0,  31.0,
    33.3, 36.0, 40.0, 45.0, 50.0, 55.0, 60.0, 70.0, 80.0, 90.0, 100., 115., 130., 150.,  175.,  200.,
    250., 300., 350., 400., 500., 600., 750., 900., 1100, 1300, 1600, 2000, 3000, 5000., 10000, 1e9,
};

std::atomic<bool> g_recording{true};
std::atomic<bool> g_autosave{false};

struct PendingNext {
    u32 record_seq = 0;
    u8 filled = 0;
};

struct State {
    std::mutex event_mutex;
    Event frame_events[kMaxFrameEvents]{};
    u32 frame_event_count = 0;
    u32 frame_dropped_events = 0;
    std::chrono::steady_clock::time_point frame_start = std::chrono::steady_clock::now();

    std::mutex mutex;
    std::chrono::steady_clock::time_point session_start = std::chrono::steady_clock::now();
    bool session_started = false;

    u64 total_frames = 0;
    double sum_ms = 0.0;
    double max_ms = 0.0;
    u64 hist[kHistBins]{};

    // Rolling baseline (median of recent non-severe frames)
    std::array<double, kBaselineWindow> base_ring{};
    int base_count = 0;
    int base_pos = 0;
    double cached_baseline_ms = 8.0;

    // 3-frame pre-stutter history
    float prev_ms[3]{};
    u8 prev_count = 0;

    // Retroactive post-stutter next_ms[2] patchers (up to 4 active)
    PendingNext pending_next[4]{};
    u32 pending_next_count = 0;

    // Stutter counters & per-cause totals across the entire session (never evicted)
    u32 total_stutters = 0;
    u32 micro_count = 0;
    u32 mod_count = 0;
    u32 severe_count = 0;
    u32 freeze_count = 0;
    double total_spike_ms = 0.0;
    CauseStats cause_stats[static_cast<int>(RootCause::kCount)]{};

    // Detailed stutter records (bounded to kMaxStoredStutters)
    std::vector<StutterRecord> records;

    // Burst / cluster tracking
    std::vector<BurstSummary> bursts;
    u64 last_stutter_frame = 0;
    double last_stutter_sec = -100.0;
    u32 current_burst_id = 0;
    bool current_burst_active = false;

    // Minute-by-minute session timeline
    std::vector<MinuteBucket> minutes;

    // Compact live timeline strip for HUD
    std::array<TimelineBin, kTimelineStripBins> strip{};
    u64 strip_written = 0;

    u32 dump_seq = 0;
};

State& GetState() {
    static State s;
    return s;
}

int HistBinFor(double ms) {
    for (int i = 0; i < kHistBins - 1; ++i) {
        if (ms <= kHistEdges[i]) {
            return i;
        }
    }
    return kHistBins - 1;
}

double HistPercentile(const u64* hist, u64 total, double p) {
    if (!total) return 0.0;
    const u64 target = static_cast<u64>(std::clamp(p, 0.0, 1.0) * static_cast<double>(total - 1));
    u64 acc = 0;
    for (int i = 0; i < kHistBins; ++i) {
        acc += hist[i];
        if (acc > target) {
            const double lo = i == 0 ? 0.0 : kHistEdges[i - 1];
            const double hi = i < kHistBins - 1 ? kHistEdges[i] : kHistEdges[kHistBins - 2];
            const u64 in_bin = hist[i];
            const double frac = in_bin > 1 ? static_cast<double>(target - (acc - in_bin)) / static_cast<double>(in_bin) : 0.5;
            return lo + (hi - lo) * frac;
        }
    }
    return kHistEdges[kHistBins - 2];
}

double ComputeBaselineLocked(const State& s, u32 fps_cap) {
    double med = 8.0;
    if (s.base_count > 0) {
        double tmp[kBaselineWindow];
        for (int i = 0; i < s.base_count; ++i) tmp[i] = s.base_ring[i];
        std::sort(tmp, tmp + s.base_count);
        med = tmp[s.base_count / 2];
    }
    if (fps_cap > 0) {
        const double cap_ms = 1000.0 / static_cast<double>(fps_cap);
        med = std::max(med, cap_ms);
    }
    return std::max(1.0, med);
}

Severity ClassifySeverity(double total_ms, double baseline_ms, u32 fps_cap) {
    const double cap_floor = fps_cap > 0 ? (1000.0 / static_cast<double>(fps_cap)) : 0.0;
    const double base = std::max(baseline_ms, cap_floor);
    const double spike = total_ms - base;
    if (total_ms >= 100.0 && spike >= 30.0) {
        return Severity::kFreeze;
    }
    if (total_ms >= std::max(33.3, base * 2.2 + 6.0) && spike >= 15.0) {
        return Severity::kSevere;
    }
    if (total_ms >= std::max(16.7, base * 1.65 + 4.0) && spike >= 8.0) {
        return Severity::kModerate;
    }
    // Catch high-FPS micro-stutters (e.g., 4.5ms baseline spiking to >=11.1ms) without tripping at 60/30 FPS caps.
    if (fps_cap == 0 && total_ms >= std::max(11.0, base * 1.8 + 3.0) && spike >= 6.0) {
        return Severity::kMicro;
    }
    return Severity::kNone;
}

void ClassifyRootCause(const perf_profiler::FrameSample& f, const FrameExtra& ex, const Event* events, u32 event_count,
                       double baseline_ms, RootCause* out_primary, RootCause* out_secondary) {
    double score[static_cast<int>(RootCause::kCount)]{};
    auto add = [&](RootCause c, double w) {
        if (w > 0.0) score[static_cast<int>(c)] += w;
    };

    // 1) Direct HitchClock categories (authoritative render-thread time)
    add(RootCause::kLiveShader, f.hitch_kind[9] * 1.15);                      // LiveShader
    add(RootCause::kPairLoad, (f.hitch_kind[2] + f.hitch_kind[8] + f.hitch_kind[4]) * 1.1); // Pairs + Pack + Extract
    add(RootCause::kPipelineCompile, (f.hitch_kind[0] + f.draw_frame[0]) * 1.1);            // Pipelines + wait_pipe
    add(RootCause::kTextureSync, (f.hitch_kind[1] + f.hitch_kind[3] + f.end_ms[2] + f.end_ms[3]) * 1.1);
    add(RootCause::kGeomPromote, f.hitch_kind[6] * 1.05);                     // Geometry
    add(RootCause::kTargetCreate, f.hitch_kind[7] * 1.1);                     // Targets
    add(RootCause::kDmaStall, f.hitch_kind[5] * 1.0);                         // DMA
    add(RootCause::kMutexContention, (f.hitch_kind[10] + f.draw_frame[1]) * 1.1); // Lock

    // 2) Forensic micro-events sharpen attribution (e.g., QueueWaitIdle, StaticReset, RingRejected, GeomRingCopy)
    double tex_wait_ev_ms = 0.0;
    double swp_rebuild_ev_ms = 0.0;
    for (u32 i = 0; i < event_count; ++i) {
        const Event& ev = events[i];
        switch (ev.kind) {
        case EventKind::kLiveCompile: add(RootCause::kLiveShader, ev.duration_ms * 0.5); break;
        case EventKind::kPairLoad:
        case EventKind::kShaderExtract: add(RootCause::kPairLoad, ev.duration_ms * 0.4); break;
        case EventKind::kPipelineCreate:
        case EventKind::kPipelineWait: add(RootCause::kPipelineCompile, ev.duration_ms * 0.4); break;
        case EventKind::kTextureSync:
        case EventKind::kTextureEvict: add(RootCause::kTextureSync, ev.duration_ms * 0.5); break;
        case EventKind::kTextureWait:
            tex_wait_ev_ms += ev.duration_ms;
            // In parallel/threaded mode, WaitFrameTextures runs outside end_ms[2] and has no HitchClock,
            // so weight the event directly when end_ms[2] didn't already account for it.
            add(RootCause::kTextureSync, ev.duration_ms * (f.end_ms[2] < 0.5 ? 1.15 : 0.5));
            break;
        case EventKind::kGeomPromote:
        case EventKind::kGeomRecheck: add(RootCause::kGeomPromote, ev.duration_ms * 0.5); break;
        case EventKind::kGeomRingCopy:
        case EventKind::kGeomResize: add(RootCause::kGeomRing, ev.duration_ms * 1.1); break;
        case EventKind::kStaticReset: add(RootCause::kGeomRing, std::max(8.0, static_cast<double>(ev.duration_ms) * 1.4)); break;
        case EventKind::kRingRejected: add(RootCause::kGeomRing, 6.0); break;
        case EventKind::kTargetCreate: add(RootCause::kTargetCreate, ev.duration_ms * 0.5); break;
        case EventKind::kDmaFlush: add(RootCause::kDmaStall, ev.duration_ms * 0.4); break;
        case EventKind::kMutexWait: add(RootCause::kMutexContention, ev.duration_ms * 0.5); break;
        case EventKind::kQueueWaitIdle: add(RootCause::kQueueWaitIdle, ev.duration_ms * 1.3); break;
        case EventKind::kGpuFenceWait: add(RootCause::kGpuStall, ev.duration_ms * 1.1); break;
        case EventKind::kSwapchainRebuild:
            swp_rebuild_ev_ms += ev.duration_ms;
            add(RootCause::kSwapchainRebuild, ev.duration_ms * 1.35);
            break;
        case EventKind::kSwapchainAcquire: add(RootCause::kPresentStall, ev.duration_ms * 1.1); break;
        case EventKind::kPresentStall: {
            // Under 60Hz VSync (baseline ~16.67ms), normal VBlank wait inside vkQueuePresent is not a stall;
            // only score the excess above one refresh period.
            const double vsync_floor = (baseline_ms >= 13.0) ? baseline_ms : 0.0;
            add(RootCause::kPresentStall, std::max(0.0, static_cast<double>(ev.duration_ms) - vsync_floor) * 1.1);
            break;
        }
        default: break;
        }
    }

    // 3) Stage-level attribution for spikes not covered by HitchClock
    if (ex.static_resets > 0 || ex.ring_rejected > 0) {
        add(RootCause::kGeomRing, 6.0 + f.submit_sub[2] * 0.7 + f.submit_lap[3] * 0.5);
    }
    if (f.ring_bytes >= (8ull << 20)) {
        add(RootCause::kGeomRing, std::max(0.0, f.submit_sub[2] - f.hitch_kind[6]) + f.submit_lap[3] * 0.4);
    }

    const double hitch_submit_sum = f.hitch_kind[0] + f.hitch_kind[1] + f.hitch_kind[2] + f.hitch_kind[3] + f.hitch_kind[4] +
                                    f.hitch_kind[5] + f.hitch_kind[6] + f.hitch_kind[7] + f.hitch_kind[8] + f.hitch_kind[9] +
                                    f.hitch_kind[10];
    const double unattr_submit = std::max(0.0, f.submit_ms - hitch_submit_sum - baseline_ms * 0.75);
    add(RootCause::kGnmSubmitCpu, unattr_submit * 0.85);

    const double vk_rec_excess = std::max(0.0, f.draw_frame[4] - baseline_ms * 0.85);
    add(RootCause::kVkRecord, vk_rec_excess * (f.render_wait_ms > 2.0 ? 1.1 : 0.7));

    const double gpu_wait = f.end_ms[1] + f.draw_frame[2];
    if (gpu_wait > 3.0 || (f.gpu_ms > baseline_ms * 1.8 && f.gpu_ms > f.total_ms * 0.65)) {
        add(RootCause::kGpuStall, std::max(gpu_wait, f.gpu_ms - baseline_ms));
    }

    // Under VSync (baseline >= 13ms), vkQueuePresent naturally waits up to ~baseline_ms for VBlank.
    // Only attribute PRESENT when acquire + present excess exceeds normal VBlank pacing.
    const double present_excess = (baseline_ms >= 13.0)
                                      ? (f.draw_frame[3] + std::max(0.0, f.draw_frame[6] - baseline_ms * 1.05))
                                      : (f.draw_frame[3] + f.draw_frame[6]);
    if (present_excess > 4.0) {
        add(RootCause::kPresentStall, present_excess * (f.fps_cap == 0 ? 0.95 : 0.6));
    }

    const double game_excess = std::max(0.0, f.game_ms - baseline_ms * 0.8);
    if (f.game_ms > f.submit_ms * 1.1 && game_excess > 3.0) {
        add(RootCause::kGameCpu, game_excess * 0.9);
    }

    // Wall-clock gap unexplained by Submit, WaitFrameTextures, DrawFrame, GPU, or Game CPU -> OS preemption / DWM.
    const double accounted = std::max({f.submit_ms + f.render_wait_ms + tex_wait_ev_ms, f.game_ms,
                                       f.end_ms[4] + swp_rebuild_ev_ms, f.gpu_ms});
    const double unexplained_gap = f.total_ms - accounted;
    if (unexplained_gap > 6.0 && unexplained_gap > f.total_ms * 0.35) {
        add(RootCause::kOsPreempt, unexplained_gap * 0.95);
    }

    RootCause best = RootCause::kUnknown;
    RootCause second = RootCause::kUnknown;
    double best_s = 1.0;
    double second_s = 1.0;
    for (int i = 1; i < static_cast<int>(RootCause::kCount); ++i) {
        if (score[i] > best_s) {
            second = best;
            second_s = best_s;
            best = static_cast<RootCause>(i);
            best_s = score[i];
        } else if (score[i] > second_s) {
            second = static_cast<RootCause>(i);
            second_s = score[i];
        }
    }
    *out_primary = best;
    *out_secondary = (second_s >= best_s * 0.35 && second_s >= 2.0) ? second : RootCause::kUnknown;
}

std::filesystem::path ReportDirectory() {
#ifdef _WIN32
    wchar_t module_path[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, module_path, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::filesystem::path(module_path).parent_path() / "logs";
    }
#else
    char exe_path[4096]{};
    const ssize_t len = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
    if (len > 0) {
        return std::filesystem::path(exe_path).parent_path() / "logs";
    }
#endif
    return std::filesystem::path("logs");
}

void FormatMmSs(double sec, char* out, size_t cap) {
    if (sec < 0.0) sec = 0.0;
    const u64 total_ms = static_cast<u64>(sec * 1000.0 + 0.5);
    const u64 mins = total_ms / 60000ull;
    const u64 secs = (total_ms % 60000ull) / 1000ull;
    const u64 ms = total_ms % 1000ull;
    std::snprintf(out, cap, "%02llu:%02llu.%03llu", static_cast<unsigned long long>(mins),
                  static_cast<unsigned long long>(secs), static_cast<unsigned long long>(ms));
}

} // namespace

void SetRecording(bool enabled) {
    g_recording.store(enabled, std::memory_order_relaxed);
}

bool IsRecording() {
    return g_recording.load(std::memory_order_relaxed);
}

void BeginFrame() {
    if (!g_recording.load(std::memory_order_relaxed)) return;
    State& s = GetState();
    std::lock_guard lock(s.event_mutex);
    s.frame_start = std::chrono::steady_clock::now();
}

void RecordEvent(EventKind kind, double duration_ms, u64 arg0, u64 arg1, u16 extra0, u32 extra1, const char* tag,
                 u8 thread_role) {
    if (!g_recording.load(std::memory_order_relaxed)) return;
    State& s = GetState();
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(s.event_mutex);
    const float off_ms = static_cast<float>(std::chrono::duration<double, std::milli>(now - s.frame_start).count());
    Event ev{};
    ev.kind = kind;
    ev.thread_role = thread_role;
    ev.extra0 = extra0;
    ev.extra1 = extra1;
    ev.duration_ms = static_cast<float>(duration_ms);
    ev.offset_in_frame_ms = off_ms >= 0.0f ? off_ms : 0.0f;
    ev.arg0 = arg0;
    ev.arg1 = arg1;
    if (tag && tag[0]) {
        std::strncpy(ev.tag, tag, sizeof(ev.tag) - 1);
        ev.tag[sizeof(ev.tag) - 1] = '\0';
    }
    if (s.frame_event_count < kMaxFrameEvents) {
        s.frame_events[s.frame_event_count++] = ev;
    } else {
        // Keep the slowest kMaxFrameEvents events of the frame.
        u32 min_idx = 0;
        float min_dur = s.frame_events[0].duration_ms;
        for (u32 i = 1; i < kMaxFrameEvents; ++i) {
            if (s.frame_events[i].duration_ms < min_dur) {
                min_dur = s.frame_events[i].duration_ms;
                min_idx = i;
            }
        }
        if (ev.duration_ms > min_dur) {
            s.frame_events[min_idx] = ev;
        }
        ++s.frame_dropped_events;
    }
}

std::string FormatEvent(const Event& ev) {
    char buf[192]{};
    const char* name = static_cast<int>(ev.kind) < static_cast<int>(EventKind::kCount)
                           ? kEventKindNames[static_cast<int>(ev.kind)]
                           : "EVENT";
    const char* thr = ev.thread_role == 1 ? "RT" : ev.thread_role == 2 ? "WK" : "GT";
    switch (ev.kind) {
    case EventKind::kPairLoad:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s vs=%016llx ps=%016llx %s%s%s", ev.duration_ms, thr, name,
                      static_cast<unsigned long long>(ev.arg0), static_cast<unsigned long long>(ev.arg1),
                      ev.extra0 ? "AOT" : "DISK", ev.tag[0] ? " " : "", ev.tag);
        break;
    case EventKind::kLiveCompile:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s vs=%016llx ps=%016llx", ev.duration_ms, thr, name,
                      static_cast<unsigned long long>(ev.arg0), static_cast<unsigned long long>(ev.arg1));
        break;
    case EventKind::kPipelineCreate:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s pair=%016llx %s %s", ev.duration_ms, thr, name,
                      static_cast<unsigned long long>(ev.arg0), ev.extra0 ? "GPL" : "MONO", ev.tag);
        break;
    case EventKind::kPipelineWait:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s pending=%llu", ev.duration_ms, thr, name,
                      static_cast<unsigned long long>(ev.arg0));
        break;
    case EventKind::kTextureSync:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s addr=0x%llx %ux%u fmt=0x%x %s (%.2fMB)", ev.duration_ms, thr, name,
                      static_cast<unsigned long long>(ev.arg0), static_cast<unsigned>(ev.extra0),
                      static_cast<unsigned>(ev.extra1 & 0xFFFFu), static_cast<unsigned>((ev.extra1 >> 16) & 0xFFu),
                      ev.tag[0] ? ev.tag : "sync", ev.arg1 / 1048576.0);
        break;
    case EventKind::kTextureWait:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s waiting=%llu", ev.duration_ms, thr, name,
                      static_cast<unsigned long long>(ev.arg0));
        break;
    case EventKind::kTextureEvict:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s evicted=%llu freed=%.1fMB", ev.duration_ms, thr, name,
                      static_cast<unsigned long long>(ev.arg0), ev.arg1 / 1048576.0);
        break;
    case EventKind::kGeomPromote:
    case EventKind::kGeomRecheck:
    case EventKind::kGeomRingCopy:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s addr=0x%llx bytes=%.2fMB%s%s", ev.duration_ms, thr, name,
                      static_cast<unsigned long long>(ev.arg0), ev.arg1 / 1048576.0, ev.tag[0] ? " " : "", ev.tag);
        break;
    case EventKind::kGeomResize:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s %s -> %.2fMB", ev.duration_ms, thr, name,
                      ev.tag[0] ? ev.tag : "buf", ev.arg0 / 1048576.0);
        break;
    case EventKind::kStaticReset:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s statics=%.1fMB", ev.duration_ms, thr, name, ev.arg0 / 1048576.0);
        break;
    case EventKind::kRingRejected:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s vtx=%.1fMB idx=%.1fMB draws=%u", ev.duration_ms, thr, name,
                      ev.arg0 / 1048576.0, ev.arg1 / 1048576.0, static_cast<unsigned>(ev.extra0));
        break;
    case EventKind::kTargetCreate:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s addr=0x%llx %ux%u fmt=%u", ev.duration_ms, thr, name,
                      static_cast<unsigned long long>(ev.arg0), static_cast<unsigned>(ev.extra0),
                      static_cast<unsigned>(ev.extra1 & 0xFFFFu), static_cast<unsigned>(ev.extra1 >> 16));
        break;
    case EventKind::kDmaFlush:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s jobs=%u bytes=%.2fMB %s", ev.duration_ms, thr, name,
                      static_cast<unsigned>(ev.extra0), ev.arg0 / 1048576.0, ev.extra1 ? "parallel" : "inline");
        break;
    case EventKind::kMutexWait:
    case EventKind::kQueueWaitIdle:
    case EventKind::kGpuFenceWait:
    case EventKind::kSwapchainAcquire:
    case EventKind::kSwapchainRebuild:
    case EventKind::kPresentStall:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s %s", ev.duration_ms, thr, name, ev.tag);
        break;
    case EventKind::kShaderExtract:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s stage=%u addr=0x%llx", ev.duration_ms, thr, name,
                      static_cast<unsigned>(ev.extra0), static_cast<unsigned long long>(ev.arg0));
        break;
    default:
        std::snprintf(buf, sizeof(buf), "[%5.2fms %s] %s %s", ev.duration_ms, thr, name, ev.tag);
        break;
    }
    return buf;
}

void PushFrame(const perf_profiler::FrameSample& sample, const FrameExtra& extra) {
    if (!g_recording.load(std::memory_order_relaxed)) return;
    State& s = GetState();

    // Grab and clear current frame's micro-events under the tiny event_mutex.
    Event local_events[kMaxFrameEvents]{};
    u32 local_event_count = 0;
    u32 local_dropped = 0;
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard elock(s.event_mutex);
        local_event_count = s.frame_event_count;
        local_dropped = s.frame_dropped_events;
        if (local_event_count > 0) {
            std::memcpy(local_events, s.frame_events, local_event_count * sizeof(Event));
        }
        s.frame_event_count = 0;
        s.frame_dropped_events = 0;
        s.frame_start = now;
    }

    std::lock_guard lock(s.mutex);
    if (!s.session_started) {
        s.session_started = true;
        s.session_start = now;
    }
    const double session_sec = std::chrono::duration<double>(now - s.session_start).count();

    ++s.total_frames;
    s.sum_ms += sample.total_ms;
    s.max_ms = std::max(s.max_ms, sample.total_ms);
    ++s.hist[HistBinFor(sample.total_ms)];

    // Retroactively patch `next_ms` on recently stored stutters.
    if (s.pending_next_count > 0) {
        u32 kept = 0;
        for (u32 i = 0; i < s.pending_next_count; ++i) {
            PendingNext& pn = s.pending_next[i];
            // Search near the back of records (almost always within last 4 elements).
            for (auto it = s.records.rbegin(); it != s.records.rend(); ++it) {
                if (it->seq == pn.record_seq) {
                    if (it->next_count < 2) {
                        it->next_ms[it->next_count++] = static_cast<float>(sample.total_ms);
                    }
                    break;
                }
                if (it->seq < pn.record_seq) break;
            }
            if (++pn.filled < 2) {
                s.pending_next[kept++] = pn;
            }
        }
        s.pending_next_count = kept;
    }

    // Update minute bucket.
    const u32 min_idx = static_cast<u32>(session_sec / 60.0);
    while (s.minutes.size() <= min_idx) {
        MinuteBucket mb{};
        mb.minute_index = static_cast<u32>(s.minutes.size());
        s.minutes.push_back(mb);
    }
    MinuteBucket& mb = s.minutes[min_idx];
    ++mb.frames;
    mb.sum_ms += sample.total_ms;
    mb.max_ms = std::max(mb.max_ms, sample.total_ms);

    const double baseline = ComputeBaselineLocked(s, sample.fps_cap);
    s.cached_baseline_ms = baseline;
    // Skip first 10 warmup frames after start/reset so the rolling baseline can stabilize
    // without emitting a false stutter on frame 2-3.
    constexpr u64 kWarmupFrames = 10;
    const Severity sev = (s.total_frames <= kWarmupFrames) ? Severity::kNone : ClassifySeverity(sample.total_ms, baseline, sample.fps_cap);

    // Feed non-severe frames into the rolling baseline so stutters don't drag the baseline up.
    if (sev < Severity::kModerate) {
        s.base_ring[static_cast<size_t>(s.base_pos)] = sample.total_ms;
        s.base_pos = (s.base_pos + 1) % kBaselineWindow;
        if (s.base_count < kBaselineWindow) ++s.base_count;
    }

    RootCause primary = RootCause::kUnknown;
    RootCause secondary = RootCause::kUnknown;
    if (sev != Severity::kNone) {
        // Sort captured events slowest-first.
        if (local_event_count > 1) {
            std::sort(local_events, local_events + local_event_count,
                      [](const Event& a, const Event& b) { return a.duration_ms > b.duration_ms; });
        }
        ClassifyRootCause(sample, extra, local_events, local_event_count, baseline, &primary, &secondary);

        const double spike_ms = std::max(0.0, sample.total_ms - baseline);
        ++s.total_stutters;
        s.total_spike_ms += spike_ms;
        switch (sev) {
        case Severity::kMicro: ++s.micro_count; ++mb.micro_count; break;
        case Severity::kModerate: ++s.mod_count; ++mb.mod_count; break;
        case Severity::kSevere: ++s.severe_count; ++mb.severe_count; break;
        case Severity::kFreeze: ++s.freeze_count; ++mb.freeze_count; break;
        default: break;
        }
        mb.total_spike_ms += spike_ms;
        ++mb.cause_counts[static_cast<int>(primary)];

        CauseStats& cs = s.cause_stats[static_cast<int>(primary)];
        cs.cause = primary;
        ++cs.count;
        cs.total_spike_ms += spike_ms;
        cs.max_ms = std::max(cs.max_ms, sample.total_ms);

        // Cluster consecutive/nearby stutters (within <= 15 frames) into Bursts.
        const bool same_burst = s.current_burst_active && sample.frame_index > s.last_stutter_frame &&
                                (sample.frame_index - s.last_stutter_frame <= 15);
        u32 burst_id = 0;
        if (same_burst && !s.bursts.empty()) {
            BurstSummary& b = s.bursts.back();
            burst_id = b.id;
            b.end_sec = session_sec;
            ++b.stutter_count;
            b.total_spike_ms += spike_ms;
            if (sample.total_ms > b.peak_ms) {
                b.peak_ms = sample.total_ms;
                b.primary_cause = primary;
                if (local_event_count > 0) {
                    const std::string desc = FormatEvent(local_events[0]);
                    std::strncpy(b.top_event_desc, desc.c_str(), sizeof(b.top_event_desc) - 1);
                    b.top_event_desc[sizeof(b.top_event_desc) - 1] = '\0';
                }
            }
        } else {
            ++s.current_burst_id;
            s.current_burst_active = true;
            burst_id = s.current_burst_id;
            BurstSummary b{};
            b.id = burst_id;
            b.start_sec = b.end_sec = session_sec;
            b.start_frame = sample.frame_index;
            b.stutter_count = 1;
            b.total_spike_ms = spike_ms;
            b.peak_ms = sample.total_ms;
            b.primary_cause = primary;
            if (local_event_count > 0) {
                const std::string desc = FormatEvent(local_events[0]);
                std::strncpy(b.top_event_desc, desc.c_str(), sizeof(b.top_event_desc) - 1);
                b.top_event_desc[sizeof(b.top_event_desc) - 1] = '\0';
            }
            if (s.bursts.size() >= kMaxBursts) {
                // Evict smallest single-frame burst outside the most recent 64 bursts.
                size_t drop_idx = 0;
                double drop_score = 1e18;
                const size_t limit = s.bursts.size() > 64 ? s.bursts.size() - 64 : 0;
                for (size_t i = 0; i < limit; ++i) {
                    if (s.bursts[i].total_spike_ms < drop_score) {
                        drop_score = s.bursts[i].total_spike_ms;
                        drop_idx = i;
                    }
                }
                if (limit > 0) {
                    s.bursts.erase(s.bursts.begin() + static_cast<ptrdiff_t>(drop_idx));
                }
            }
            s.bursts.push_back(b);
        }
        s.last_stutter_frame = sample.frame_index;
        s.last_stutter_sec = session_sec;

        StutterRecord rec{};
        rec.seq = s.total_stutters;
        rec.burst_id = burst_id;
        rec.session_sec = session_sec;
        rec.severity = sev;
        rec.cause = primary;
        rec.secondary_cause = secondary;
        rec.baseline_ms = baseline;
        rec.spike_ms = spike_ms;
        rec.ratio = baseline > 0.01 ? sample.total_ms / baseline : 1.0;
        rec.prev_count = s.prev_count;
        for (u8 i = 0; i < s.prev_count; ++i) rec.prev_ms[i] = s.prev_ms[i];
        rec.sample = sample;
        rec.extra = extra;
        rec.event_count = local_event_count;
        rec.dropped_events = local_dropped;
        if (local_event_count > 0) {
            std::memcpy(rec.events, local_events, local_event_count * sizeof(Event));
        }

        if (s.records.size() >= kMaxStoredStutters) {
            // Preserve the most recent kRecentProtected records; evict lowest-spike older record.
            const size_t limit = s.records.size() > kRecentProtected ? s.records.size() - kRecentProtected : 0;
            size_t drop_idx = 0;
            double drop_spike = 1e18;
            for (size_t i = 0; i < limit; ++i) {
                if (s.records[i].spike_ms < drop_spike) {
                    drop_spike = s.records[i].spike_ms;
                    drop_idx = i;
                }
            }
            if (limit > 0) {
                s.records.erase(s.records.begin() + static_cast<ptrdiff_t>(drop_idx));
            }
        }
        s.records.push_back(rec);

        if (s.pending_next_count < 4) {
            s.pending_next[s.pending_next_count++] = {rec.seq, 0};
        } else {
            s.pending_next[0] = s.pending_next[1];
            s.pending_next[1] = s.pending_next[2];
            s.pending_next[2] = s.pending_next[3];
            s.pending_next[3] = {rec.seq, 0};
        }
    }

    // Update live timeline strip (1 bar per frame for HUD).
    s.strip[s.strip_written % kTimelineStripBins] = {static_cast<float>(sample.total_ms), sev, primary};
    ++s.strip_written;

    // Shift 3-frame pre-history.
    if (s.prev_count < 3) {
        s.prev_ms[s.prev_count++] = static_cast<float>(sample.total_ms);
    } else {
        s.prev_ms[0] = s.prev_ms[1];
        s.prev_ms[1] = s.prev_ms[2];
        s.prev_ms[2] = static_cast<float>(sample.total_ms);
    }
}

Snapshot GetSnapshot() {
    State& s = GetState();
    std::lock_guard lock(s.mutex);
    Snapshot out{};
    out.recording = g_recording.load(std::memory_order_relaxed);
    out.total_frames = s.total_frames;
    if (s.session_started) {
        out.session_sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - s.session_start).count();
    }
    const double avg_ms = s.total_frames ? (s.sum_ms / static_cast<double>(s.total_frames)) : 0.0;
    out.avg_fps = avg_ms > 0.001 ? 1000.0 / avg_ms : 0.0;
    out.baseline_ms = s.cached_baseline_ms;
    out.p50_ms = HistPercentile(s.hist, s.total_frames, 0.50);
    out.p95_ms = HistPercentile(s.hist, s.total_frames, 0.95);
    out.p99_ms = HistPercentile(s.hist, s.total_frames, 0.99);
    out.p999_ms = HistPercentile(s.hist, s.total_frames, 0.999);
    out.p9999_ms = HistPercentile(s.hist, s.total_frames, 0.9999);
    out.low1_fps = out.p99_ms > 0.001 ? 1000.0 / out.p99_ms : 0.0;
    out.low01_fps = out.p999_ms > 0.001 ? 1000.0 / out.p999_ms : 0.0;
    out.max_ms = s.max_ms;

    out.total_stutters = s.total_stutters;
    out.micro_count = s.micro_count;
    out.mod_count = s.mod_count;
    out.severe_count = s.severe_count;
    out.freeze_count = s.freeze_count;
    out.stored_count = static_cast<u32>(s.records.size());
    out.burst_count = static_cast<u32>(s.bursts.size());
    out.stutters_per_min = out.session_sec > 1.0 ? (static_cast<double>(s.total_stutters) * 60.0 / out.session_sec) : 0.0;
    out.total_spike_ms = s.total_spike_ms;
    out.time_in_stutter_pct = s.sum_ms > 0.1 ? (s.total_spike_ms * 100.0 / s.sum_ms) : 0.0;

    // Sort active causes by total_spike_ms descending.
    u32 n_causes = 0;
    for (int i = 0; i < static_cast<int>(RootCause::kCount); ++i) {
        if (s.cause_stats[i].count > 0) {
            CauseStats cs = s.cause_stats[i];
            cs.avg_ms = cs.total_spike_ms / static_cast<double>(cs.count);
            out.causes[n_causes++] = cs;
        }
    }
    std::sort(out.causes, out.causes + n_causes,
              [](const CauseStats& a, const CauseStats& b) { return a.total_spike_ms > b.total_spike_ms; });
    out.active_causes = n_causes;

    // Most recent stutters (newest first).
    const u32 rn = static_cast<u32>(std::min<size_t>(s.records.size(), kMaxHudRecent));
    for (u32 i = 0; i < rn; ++i) {
        out.recent[i] = s.records[s.records.size() - 1 - i];
    }
    out.recent_count = rn;

    // Most recent multi-frame bursts (newest first; fallback to any bursts).
    u32 bn = 0;
    for (auto it = s.bursts.rbegin(); it != s.bursts.rend() && bn < kMaxHudBursts; ++it) {
        if (it->stutter_count >= 2 || it->peak_ms >= 25.0) {
            out.recent_bursts[bn++] = *it;
        }
    }
    out.recent_burst_count = bn;

    // Live strip (oldest -> newest).
    const u32 sn = static_cast<u32>(std::min<u64>(s.strip_written, kTimelineStripBins));
    for (u32 i = 0; i < sn; ++i) {
        const u64 seq = s.strip_written - sn + i;
        out.strip[i] = s.strip[seq % kTimelineStripBins];
    }
    out.strip_count = sn;
    return out;
}

void Reset() {
    State& s = GetState();
    {
        std::lock_guard elock(s.event_mutex);
        s.frame_event_count = 0;
        s.frame_dropped_events = 0;
        s.frame_start = std::chrono::steady_clock::now();
    }
    std::lock_guard lock(s.mutex);
    s.session_start = std::chrono::steady_clock::now();
    s.session_started = true;
    s.total_frames = 0;
    s.sum_ms = 0.0;
    s.max_ms = 0.0;
    std::memset(s.hist, 0, sizeof(s.hist));
    s.base_count = 0;
    s.base_pos = 0;
    s.cached_baseline_ms = 8.0;
    s.prev_count = 0;
    s.pending_next_count = 0;
    s.total_stutters = 0;
    s.micro_count = 0;
    s.mod_count = 0;
    s.severe_count = 0;
    s.freeze_count = 0;
    s.total_spike_ms = 0.0;
    for (auto& cs : s.cause_stats) cs = {};
    s.records.clear();
    s.bursts.clear();
    s.last_stutter_frame = 0;
    s.last_stutter_sec = -100.0;
    s.current_burst_id = 0;
    s.current_burst_active = false;
    s.minutes.clear();
    s.strip_written = 0;
}

bool SaveReport(std::string* out_display_path) {
    State& s = GetState();
    Snapshot snap{};
    std::vector<StutterRecord> records;
    std::vector<BurstSummary> bursts;
    std::vector<MinuteBucket> minutes;
    u32 seq_num = 0;
    {
        std::lock_guard lock(s.mutex);
        seq_num = ++s.dump_seq;
        records = s.records;
        bursts = s.bursts;
        minutes = s.minutes;
    }
    snap = GetSnapshot();

    const std::filesystem::path dir = ReportDirectory();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    char filename[64];
    std::snprintf(filename, sizeof(filename), "stutter_profile_%02u.txt", seq_num);
    const std::filesystem::path full_path = dir / filename;

    std::FILE* f = nullptr;
#ifdef _WIN32
    f = _wfopen(full_path.c_str(), L"w");
#else
    f = std::fopen(full_path.c_str(), "w");
#endif
    if (!f) {
        return false;
    }

    char dur_buf[32]{};
    FormatMmSs(snap.session_sec, dur_buf, sizeof(dur_buf));
    std::fprintf(f, "=== LEGO Dimensions PC - Stutter Hunter Forensic Report #%u ===\n", seq_num);
    std::fprintf(f, "Session Duration : %s (%.1f s) | Total Frames: %llu | Avg FPS: %.1f | Baseline: %.2f ms\n", dur_buf,
                 snap.session_sec, static_cast<unsigned long long>(snap.total_frames), snap.avg_fps, snap.baseline_ms);
    std::fprintf(f, "Frame Percentiles: P50=%.2fms | P95=%.2fms | P99=%.2fms (1%% Low: %.1f FPS) | P99.9=%.2fms (0.1%% Low: %.1f FPS) | P99.99=%.2fms | MAX=%.2fms\n",
                 snap.p50_ms, snap.p95_ms, snap.p99_ms, snap.low1_fps, snap.p999_ms, snap.low01_fps, snap.p9999_ms, snap.max_ms);
    std::fprintf(f, "Stutter Summary  : Total=%u (%.2f/min) | MICRO=%u | MOD=%u | SEVERE=%u | FREEZE(>100ms)=%u | Stored=%u | Bursts=%u\n",
                 snap.total_stutters, snap.stutters_per_min, snap.micro_count, snap.mod_count, snap.severe_count,
                 snap.freeze_count, snap.stored_count, snap.burst_count);
    std::fprintf(f, "Time Lost        : %.1f ms total spike time (%.2f%% of session frame time)\n\n",
                 snap.total_spike_ms, snap.time_in_stutter_pct);

    // 1. Root-cause breakdown table
    std::fprintf(f, "--- ROOT CAUSE BREAKDOWN (sorted by total spike time lost) ---\n");
    std::fprintf(f, "%-16s %7s %7s %11s %9s %9s\n", "Cause", "Count", "Share", "Lost (ms)", "AvgSpk", "Max (ms)");
    for (u32 i = 0; i < snap.active_causes; ++i) {
        const CauseStats& cs = snap.causes[i];
        const double share = snap.total_stutters ? (100.0 * cs.count / snap.total_stutters) : 0.0;
        std::fprintf(f, "%-16s %7u %6.1f%% %11.1f %9.2f %9.2f\n", kRootCauseNames[static_cast<int>(cs.cause)], cs.count,
                     share, cs.total_spike_ms, cs.avg_ms, cs.max_ms);
    }

    // 2. Minute-by-minute timeline (great for 30+ minute sessions)
    std::fprintf(f, "\n--- MINUTE-BY-MINUTE TIMELINE (%zu minutes) ---\n", minutes.size());
    std::fprintf(f, "%-7s %8s %7s %7s | %5s %4s %4s %4s | %9s | %s\n", "Minute", "Frames", "AvgMs", "MaxMs", "Micro", "Mod",
                 "Sev", "Frz", "Lost(ms)", "Dominant Cause");
    for (const MinuteBucket& mb : minutes) {
        const double avg = mb.frames ? (mb.sum_ms / static_cast<double>(mb.frames)) : 0.0;
        RootCause dom = RootCause::kUnknown;
        u32 dom_n = 0;
        for (int c = 0; c < static_cast<int>(RootCause::kCount); ++c) {
            if (mb.cause_counts[c] > dom_n) {
                dom_n = mb.cause_counts[c];
                dom = static_cast<RootCause>(c);
            }
        }
        std::fprintf(f, "%02u-%02um  %8llu %7.2f %7.2f | %5u %4u %4u %4u | %9.1f | %s (%u)\n", mb.minute_index,
                     mb.minute_index + 1, static_cast<unsigned long long>(mb.frames), avg, mb.max_ms, mb.micro_count,
                     mb.mod_count, mb.severe_count, mb.freeze_count, mb.total_spike_ms,
                     dom_n ? kRootCauseNames[static_cast<int>(dom)] : "-", dom_n);
    }

    // 3. Multi-frame bursts / episodes (top 30 by total spike ms)
    std::vector<BurstSummary> multi_bursts;
    for (const BurstSummary& b : bursts) {
        if (b.stutter_count >= 2 || b.peak_ms >= 25.0) multi_bursts.push_back(b);
    }
    std::sort(multi_bursts.begin(), multi_bursts.end(),
              [](const BurstSummary& a, const BurstSummary& b) { return a.total_spike_ms > b.total_spike_ms; });
    const size_t top_b = std::min<size_t>(multi_bursts.size(), 30);
    std::fprintf(f, "\n--- TOP %zu STUTTER BURSTS / EPISODES (out of %zu notable) ---\n", top_b, multi_bursts.size());
    for (size_t i = 0; i < top_b; ++i) {
        const BurstSummary& b = multi_bursts[i];
        char t0[24]{};
        FormatMmSs(b.start_sec, t0, sizeof(t0));
        std::fprintf(f, "Burst #%3u [%s] frame=%llu | %2u stutters | lost=%7.1fms | peak=%7.2fms | cause=%-14s | %s\n",
                     b.id, t0, static_cast<unsigned long long>(b.start_frame), b.stutter_count, b.total_spike_ms, b.peak_ms,
                     kRootCauseNames[static_cast<int>(b.primary_cause)], b.top_event_desc[0] ? b.top_event_desc : "-");
    }

    // 4. Top 35 Worst Stutters — Full Forensic Dossiers
    std::vector<const StutterRecord*> worst;
    worst.reserve(records.size());
    for (const auto& r : records) worst.push_back(&r);
    std::sort(worst.begin(), worst.end(),
              [](const StutterRecord* a, const StutterRecord* b) { return a->sample.total_ms > b->sample.total_ms; });
    const size_t top_n = std::min<size_t>(worst.size(), 35);
    std::fprintf(f, "\n--- TOP %zu WORST STUTTERS (FULL FORENSIC DOSSIERS) ---\n", top_n);
    for (size_t idx = 0; idx < top_n; ++idx) {
        const StutterRecord& r = *worst[idx];
        const auto& s0 = r.sample;
        const auto& ex = r.extra;
        char tbuf[24]{};
        FormatMmSs(r.session_sec, tbuf, sizeof(tbuf));
        std::fprintf(f, "\n#%zu [seq=%u t=%s frame=%llu burst=#%u] TOTAL=%.2fms (base=%.2fms, +%.2fms, %.1fx) [%s]\n",
                     idx + 1, r.seq, tbuf, static_cast<unsigned long long>(s0.frame_index), r.burst_id, s0.total_ms,
                     r.baseline_ms, r.spike_ms, r.ratio, kSeverityNames[static_cast<int>(r.severity)]);
        if (r.secondary_cause != RootCause::kUnknown) {
            std::fprintf(f, "  Cause    : %s (secondary: %s)\n", kRootCauseNames[static_cast<int>(r.cause)],
                         kRootCauseNames[static_cast<int>(r.secondary_cause)]);
        } else {
            std::fprintf(f, "  Cause    : %s\n", kRootCauseNames[static_cast<int>(r.cause)]);
        }
        std::fprintf(f, "  Context  : prev=[");
        for (u8 i = 0; i < r.prev_count; ++i) std::fprintf(f, "%s%.1f", i ? ", " : "", r.prev_ms[i]);
        std::fprintf(f, "] -> THIS=%.2f -> next=[", s0.total_ms);
        for (u8 i = 0; i < r.next_count; ++i) std::fprintf(f, "%s%.1f", i ? ", " : "", r.next_ms[i]);
        std::fprintf(f, "] | cap=%u threaded=%d\n", s0.fps_cap, s0.threaded ? 1 : 0);

        const double other_sub = std::max(0.0, s0.submit_ms - (s0.submit_lap[0] + s0.submit_lap[1] + s0.submit_lap[2] + s0.submit_lap[3]));
        std::fprintf(f, "  CPU      : game=%.2f submit=%.2f (state=%.2f pair=%.2f geom=%.2f const=%.2f tex=%.2f queue=%.2f other=%.2f) rt_wait=%.2f\n",
                     s0.game_ms, s0.submit_ms, s0.submit_lap[0], s0.submit_lap[1], s0.submit_sub[2], s0.submit_sub[3],
                     s0.submit_sub[4], s0.submit_lap[3], other_sub, s0.render_wait_ms);
        const double end_tot = s0.end_ms[0] + s0.end_ms[1] + s0.end_ms[2] + s0.end_ms[3] + s0.end_ms[4];
        std::fprintf(f, "  FrameEnd : total=%.2f (rb=%.2f wprev=%.2f wtex=%.2f utex=%.2f df=%.2f [wpipe=%.2f lock=%.2f fence=%.2f acq=%.2f rec=%.2f sub=%.2f pres=%.2f])\n",
                     end_tot, s0.end_ms[0], s0.end_ms[1], s0.end_ms[2], s0.end_ms[3], s0.end_ms[4],
                     s0.draw_frame[0], s0.draw_frame[1], s0.draw_frame[2], s0.draw_frame[3], s0.draw_frame[4],
                     s0.draw_frame[5], s0.draw_frame[6]);
        std::fprintf(f, "  GPU      : total=%.2f (uploads=%.2f scene=%.2f upscale=%.2f present=%.2f)\n",
                     s0.gpu_ms, s0.gpu_sub[0], s0.gpu_sub[1], s0.gpu_sub[2], s0.gpu_sub[3]);
        std::fprintf(f, "  Workload : draws=%u passes=%u pm4=%u submits=%u ring=%.2fMB pending_tex=%u new_tex=%u/%u new_pipe=%u ring_rej=%u static_rst=%u\n",
                     s0.draws, s0.passes, s0.pm4_packets, ex.submits, s0.ring_bytes / 1048576.0, s0.pending_tex_draws,
                     s0.new_tex_sync, s0.new_tex_async, s0.new_pipes, ex.ring_rejected, ex.static_resets);
        std::fprintf(f, "  State    : vram=%uMB statics=%.1fMB targets=%u textures=%u pipelines=%u geom_def=%u/%u | workers(ms): detile=%.2f tex=%.2f pipe=%.2f lock=%.2f\n",
                     ex.vram_used_mb, ex.statics_bytes / 1048576.0, ex.active_targets, ex.active_textures, ex.active_pipelines,
                     ex.geom_deferred, ex.geom_rechecks_deferred, s0.worker_ms[0], s0.worker_ms[1], s0.worker_ms[2],
                     s0.worker_ms[3]);

        std::fprintf(f, "  Hitches  :");
        bool any_hitch = false;
        for (int k = 0; k < perf_profiler::kHitchKinds; ++k) {
            if (s0.hitch_kind[k] >= 0.05 || ex.hitch_count[k] > 0) {
                std::fprintf(f, " %s=%.2f(%ux)", perf_profiler::kHitchKindNames[k], s0.hitch_kind[k], ex.hitch_count[k]);
                any_hitch = true;
            }
        }
        if (!any_hitch) std::fprintf(f, " none");
        std::fprintf(f, "\n");

        if (r.event_count > 0) {
            std::fprintf(f, "  Events (%u captured, %u dropped):\n", r.event_count, r.dropped_events);
            for (u32 ei = 0; ei < r.event_count; ++ei) {
                const std::string desc = FormatEvent(r.events[ei]);
                std::fprintf(f, "    %2u. %s\n", ei + 1, desc.c_str());
            }
        } else {
            std::fprintf(f, "  Events   : none captured (check Game CPU, GPU fence/present, or OS preemption)\n");
        }
    }

    // 5. Complete chronological CSV of ALL stored stutters
    std::fprintf(f, "\n--- ALL STORED STUTTERS CSV (%zu rows) ---\n", records.size());
    std::fprintf(f, "seq,time_s,frame,burst,sev,cause,cause2,total_ms,base_ms,spike_ms,game_ms,submit_ms,sub_pair,sub_geom,sub_const,sub_tex,sub_queue,rt_wait,df_rec,df_fence,df_pres,gpu_ms,draws,passes,ring_mb,h_pipe,h_tex,h_pair,h_detile,h_dma,h_geom,h_target,h_live,h_lock,events,top_event\n");
    for (const StutterRecord& r : records) {
        const auto& s0 = r.sample;
        std::string top_ev = r.event_count > 0 ? FormatEvent(r.events[0]) : "-";
        std::replace(top_ev.begin(), top_ev.end(), ',', ';');
        std::fprintf(f,
                     "%u,%.3f,%llu,%u,%s,%s,%s,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%u,%u,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%u,%s\n",
                     r.seq, r.session_sec, static_cast<unsigned long long>(s0.frame_index), r.burst_id,
                     kSeverityNames[static_cast<int>(r.severity)], kRootCauseNames[static_cast<int>(r.cause)],
                     kRootCauseNames[static_cast<int>(r.secondary_cause)], s0.total_ms, r.baseline_ms, r.spike_ms,
                     s0.game_ms, s0.submit_ms, s0.submit_lap[1], s0.submit_sub[2], s0.submit_sub[3], s0.submit_sub[4],
                     s0.submit_lap[3], s0.render_wait_ms, s0.draw_frame[4], s0.draw_frame[2], s0.draw_frame[6], s0.gpu_ms,
                     s0.draws, s0.passes, s0.ring_bytes / 1048576.0, s0.hitch_kind[0], s0.hitch_kind[1], s0.hitch_kind[2],
                     s0.hitch_kind[3], s0.hitch_kind[5], s0.hitch_kind[6], s0.hitch_kind[7], s0.hitch_kind[9],
                     s0.hitch_kind[10], r.event_count, top_ev.c_str());
    }

    std::fclose(f);
    std::printf("[STUTTER-PROFILER] saved forensic report (%zu stutters) -> %s\n", records.size(), full_path.string().c_str());
    if (out_display_path) {
        *out_display_path = std::string("logs/") + filename;
    }
    return true;
}

void SetAutoSaveOnExit(bool enabled) {
    g_autosave.store(enabled, std::memory_order_relaxed);
}

void FlushAutoSaveOnExit() {
    static const bool env_auto = [] {
        const char* v = std::getenv("LD_STUTTER_AUTOSAVE");
        return v && v[0] != '0';
    }();
    if (!g_autosave.load(std::memory_order_relaxed) && !env_auto) return;
    const Snapshot snap = GetSnapshot();
    if (snap.total_frames >= 60 && snap.total_stutters > 0) {
        SaveReport(nullptr);
    }
}

} // namespace runtime::stutter_profiler
