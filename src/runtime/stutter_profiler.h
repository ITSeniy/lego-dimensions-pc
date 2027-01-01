#pragma once

#include <chrono>
#include <string>
#include <vector>

#include "common/types.h"
#include "runtime/perf_profiler.h"

namespace runtime::stutter_profiler {

constexpr int kMaxFrameEvents = 24;
constexpr int kMaxStoredStutters = 2000;
constexpr int kMaxHudRecent = 16;
constexpr int kMaxHudBursts = 8;
constexpr int kTimelineStripBins = 180;

enum class Severity : u8 {
    kNone = 0,
    kMicro = 1,    // noticeable relative spike (e.g. 4.5ms -> 14ms)
    kModerate = 2, // >= 16.7ms or >= 2x baseline + 5ms
    kSevere = 3,   // >= 33.3ms or >= 2.5x baseline + 8ms
    kFreeze = 4,   // >= 100ms
};

inline constexpr const char* kSeverityNames[5] = {"OK", "MICRO", "MOD", "SEVERE", "FREEZE"};

enum class EventKind : u8 {
    kPairLoad = 0,
    kLiveCompile,
    kPipelineCreate,
    kPipelineWait,
    kTextureSync,
    kTextureWait,
    kTextureEvict,
    kGeomPromote,
    kGeomRecheck,
    kGeomRingCopy,
    kGeomResize,
    kStaticReset,
    kRingRejected,
    kTargetCreate,
    kDmaFlush,
    kMutexWait,
    kQueueWaitIdle,
    kGpuFenceWait,
    kSwapchainAcquire,
    kSwapchainRebuild,
    kPresentStall,
    kShaderExtract,
    kCount,
};

inline constexpr const char* kEventKindNames[static_cast<int>(EventKind::kCount)] = {
    "PAIR_LOAD",    "LIVE_COMPILE", "PIPE_CREATE", "PIPE_WAIT",    "TEX_SYNC",       "TEX_WAIT",      "TEX_EVICT",
    "GEOM_PROMOTE", "GEOM_RECHECK", "GEOM_RING",   "GEOM_RESIZE",  "STATIC_RESET",   "RING_REJECTED", "TARGET_CREATE",
    "DMA_FLUSH",    "MUTEX_WAIT",   "QUEUE_IDLE",  "GPU_FENCE",    "SWP_ACQUIRE",    "SWP_REBUILD",   "PRESENT_STALL",
    "SHADER_EXTRACT",
};

enum class RootCause : u8 {
    kUnknown = 0,
    kLiveShader,
    kPairLoad,
    kPipelineCompile,
    kTextureSync,
    kGeomPromote,
    kGeomRing,
    kTargetCreate,
    kDmaStall,
    kMutexContention,
    kQueueWaitIdle,
    kGpuStall,
    kSwapchainRebuild,
    kPresentStall,
    kVkRecord,
    kGnmSubmitCpu,
    kGameCpu,
    kOsPreempt,
    kCount,
};

inline constexpr const char* kRootCauseNames[static_cast<int>(RootCause::kCount)] = {
    "UNATTRIBUTED", "LIVE_SHADER",   "PAIR_LOAD",      "PIPELINE",       "TEXTURE_SYNC", "GEOM_PROMOTE",
    "GEOM_RING",    "TARGET_CREATE", "DMA_STALL",      "MUTEX_LOCK",     "QUEUE_IDLE",   "GPU_STALL",
    "SWP_REBUILD",  "PRESENT",       "VK_RECORD",      "GNM_SUBMIT_CPU", "GAME_CPU",     "OS_PREEMPT",
};

struct Event {
    EventKind kind = EventKind::kPairLoad;
    u8 thread_role = 0; // 0 = submit/game thread, 1 = render thread (DrawFrame), 2 = worker
    u16 extra0 = 0;
    u32 extra1 = 0;
    float duration_ms = 0.0f;
    float offset_in_frame_ms = 0.0f;
    u64 arg0 = 0;
    u64 arg1 = 0;
    char tag[20]{};
};

struct FrameExtra {
    u32 hitch_count[perf_profiler::kHitchKinds]{};
    u32 submits = 0;
    u32 ring_rejected = 0;
    u32 static_resets = 0;
    u32 geom_deferred = 0;
    u32 geom_rechecks_deferred = 0;
    u32 vram_used_mb = 0;
    u64 statics_bytes = 0;
    u32 active_targets = 0;
    u32 active_textures = 0;
    u32 active_pipelines = 0;
};

struct StutterRecord {
    u32 seq = 0;
    u32 burst_id = 0;
    double session_sec = 0.0;
    Severity severity = Severity::kNone;
    RootCause cause = RootCause::kUnknown;
    RootCause secondary_cause = RootCause::kUnknown;
    double baseline_ms = 0.0;
    double spike_ms = 0.0;
    double ratio = 1.0;
    float prev_ms[3]{};
    u8 prev_count = 0;
    float next_ms[2]{};
    u8 next_count = 0;
    perf_profiler::FrameSample sample{};
    FrameExtra extra{};
    Event events[kMaxFrameEvents]{};
    u32 event_count = 0;
    u32 dropped_events = 0;
};

struct CauseStats {
    RootCause cause = RootCause::kUnknown;
    u32 count = 0;
    double total_spike_ms = 0.0;
    double max_ms = 0.0;
    double avg_ms = 0.0;
};

struct BurstSummary {
    u32 id = 0;
    double start_sec = 0.0;
    double end_sec = 0.0;
    u64 start_frame = 0;
    u32 stutter_count = 0;
    double total_spike_ms = 0.0;
    double peak_ms = 0.0;
    RootCause primary_cause = RootCause::kUnknown;
    char top_event_desc[96]{};
};

struct MinuteBucket {
    u32 minute_index = 0;
    u64 frames = 0;
    double sum_ms = 0.0;
    double max_ms = 0.0;
    u32 micro_count = 0;
    u32 mod_count = 0;
    u32 severe_count = 0;
    u32 freeze_count = 0;
    double total_spike_ms = 0.0;
    u32 cause_counts[static_cast<int>(RootCause::kCount)]{};
};

struct TimelineBin {
    float max_ms = 0.0f;
    Severity worst_sev = Severity::kNone;
    RootCause cause = RootCause::kUnknown;
};

struct Snapshot {
    bool recording = true;
    double session_sec = 0.0;
    u64 total_frames = 0;
    double avg_fps = 0.0;
    double baseline_ms = 0.0;
    double p50_ms = 0.0;
    double p95_ms = 0.0;
    double p99_ms = 0.0;
    double p999_ms = 0.0;
    double p9999_ms = 0.0;
    double low1_fps = 0.0;
    double low01_fps = 0.0;
    double max_ms = 0.0;

    u32 total_stutters = 0;
    u32 micro_count = 0;
    u32 mod_count = 0;
    u32 severe_count = 0;
    u32 freeze_count = 0;
    u32 stored_count = 0;
    u32 burst_count = 0;
    double stutters_per_min = 0.0;
    double total_spike_ms = 0.0;
    double time_in_stutter_pct = 0.0;

    CauseStats causes[static_cast<int>(RootCause::kCount)]{};
    u32 active_causes = 0;

    StutterRecord recent[kMaxHudRecent]{};
    u32 recent_count = 0;

    BurstSummary recent_bursts[kMaxHudBursts]{};
    u32 recent_burst_count = 0;

    TimelineBin strip[kTimelineStripBins]{};
    u32 strip_count = 0;
};

// Always-on lightweight recording (toggleable if desired; zero allocations on smooth frames).
void SetRecording(bool enabled);
bool IsRecording();

// Mark the wall-clock start of the current frame interval (for event offset_in_frame_ms).
void BeginFrame();

// Record a cold-path or thresholded micro-event into the current frame's scratch buffer.
// Thread-safe; cheap when called only for events >= 0.25 ms or rare state transitions.
void RecordEvent(EventKind kind, double duration_ms, u64 arg0 = 0, u64 arg1 = 0, u16 extra0 = 0, u32 extra1 = 0,
                 const char* tag = nullptr, u8 thread_role = 0);

// RAII timer that records an event only if elapsed >= min_ms.
class EventScope {
public:
    EventScope(EventKind kind, double min_ms, u64 arg0 = 0, u64 arg1 = 0, u16 extra0 = 0, u32 extra1 = 0,
               const char* tag = nullptr, u8 thread_role = 0)
        : kind_(kind),
          min_ms_(min_ms),
          arg0_(arg0),
          arg1_(arg1),
          extra0_(extra0),
          extra1_(extra1),
          tag_(tag),
          thread_role_(thread_role),
          active_(IsRecording()),
          start_(active_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}
    ~EventScope() {
        if (!active_) return;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count();
        if (ms >= min_ms_) {
            RecordEvent(kind_, ms, arg0_, arg1_, extra0_, extra1_, tag_, thread_role_);
        }
    }
    void SetArgs(u64 a0, u64 a1 = 0, u16 e0 = 0, u32 e1 = 0) {
        arg0_ = a0;
        arg1_ = a1;
        extra0_ = e0;
        extra1_ = e1;
    }
    void Cancel() { active_ = false; }
    EventScope(const EventScope&) = delete;
    EventScope& operator=(const EventScope&) = delete;

private:
    EventKind kind_;
    double min_ms_;
    u64 arg0_, arg1_;
    u16 extra0_;
    u32 extra1_;
    const char* tag_;
    u8 thread_role_;
    bool active_;
    std::chrono::steady_clock::time_point start_;
};

// Feed completed frame metrics and evaluate whether a stutter occurred.
void PushFrame(const perf_profiler::FrameSample& sample, const FrameExtra& extra);

// Human-readable one-line description of an event (used in HUD and text reports).
std::string FormatEvent(const Event& ev);

// Snapshot for F12 HUD overlay.
Snapshot GetSnapshot();

// Reset all recorded stutters, histograms, and session timers.
void Reset();

// Write full 30+ minute forensic stutter report to logs/stutter_profile_XX.txt.
bool SaveReport(std::string* out_display_path = nullptr);

// Optional auto-save on clean exit (enabled via --stutter-autosave or LD_STUTTER_AUTOSAVE=1).
void SetAutoSaveOnExit(bool enabled);
void FlushAutoSaveOnExit();

} // namespace runtime::stutter_profiler
