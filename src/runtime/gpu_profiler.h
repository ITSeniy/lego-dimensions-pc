#pragma once

#include <string>
#include <vector>

#include "common/types.h"

namespace runtime::gpu_profiler {

constexpr int kGraphFrames = 180;
constexpr int kMaxTopPasses = 20;
constexpr int kMaxTopShaders = 16;

enum Category : u32 {
    kCatShadows = 0,
    kCatDepthPre,
    kCatGBuffer,
    kCatLighting,
    kCatScene3D,
    kCatHalfFx,
    kCatPostFx,
    kCatGameUi,
    kCatUpscaleAa,
    kCatPresentHdr,
    kCatCopiesUploads,
    kCatBarrierGap,
    kCatCount,
};

inline constexpr const char* kCategoryNames[kCatCount] = {
    "SHADOWS",       "DEPTH PREPASS", "G-BUFFER (MRT)", "LIGHTING / DEF",
    "3D SCENE / FX", "SSAO / HALF-FX","TONEMAP / POST", "GAME UI / HUD",
    "UPSCALE / AA",  "PRESENT / HDR", "COPIES / UPLD",  "BARRIERS / GAP",
};

inline constexpr const char* kCategoryShort[kCatCount] = {
    "SHDW", "DPRE", "GBUF", "LGHT", "3D", "HALF", "POST", "UI", "UPSC", "PRES", "COPY", "SYNC",
};

enum class Bottleneck : u32 {
    kLowLoad = 0,
    kBalanced,
    kPixelShader,
    kOverdraw,
    kShadows,
    kGeometry,
    kUpscalePost,
    kBandwidthCopy,
    kBarrierChurn,
};

struct PassSample {
    u32 pass_index = 0;       // chronological order inside the frame
    Category category = kCatScene3D;
    u32 width = 0;
    u32 height = 0;
    u32 vk_format = 0;        // raw VkFormat numeric value for readable formatting
    u8 color_count = 0;
    bool has_depth = false;
    bool depth_write = false;
    bool is_ui_sep = false;
    bool is_compute_or_copy = false;
    u64 rt_address = 0;
    u64 dominant_pair = 0;
    u32 unique_pairs = 0;
    u32 draws = 0;
    u64 vertices = 0;
    u64 triangles = 0;
    u32 instances = 0;
    u32 pipeline_binds = 0;
    u32 ds_allocs = 0;
    u32 ds_hits = 0;
    u32 barriers_before = 0;
    u32 clears = 0;
    double gpu_ms = 0.0;
    double pre_gap_ms = 0.0;  // GPU time between previous span end and this span start
    // Hardware VK_QUERY_TYPE_PIPELINE_STATISTICS (valid when has_pstats is true)
    bool has_pstats = false;
    u64 ia_vertices = 0;
    u64 ia_primitives = 0;
    u64 vs_invocations = 0;
    u64 clip_invocations = 0;
    u64 clip_primitives = 0;
    u64 fs_invocations = 0;
    u64 cs_invocations = 0;
    // Up to 8 shader pairs contributing to this pass (for shader hotspot attribution)
    struct PairShare {
        u64 pair_key = 0;
        u32 draws = 0;
        u64 vertices = 0;
        u64 triangles = 0;
    };
    u32 pair_share_count = 0;
    PairShare pair_shares[8]{};
};

struct FrameSample {
    u64 frame_serial = 0;
    double total_gpu_ms = 0.0;
    double cat_ms[kCatCount]{};
    double overlap_ms = 0.0;  // sum(spans) - total_gpu_ms when positive
    // Frame workload & Vulkan overhead counters
    u32 render_passes = 0;
    u32 game_draws = 0;
    u32 overlay_draws = 0;
    u64 vertices = 0;
    u64 triangles = 0;
    u32 unique_pairs = 0;
    u32 pipeline_binds = 0;
    u32 ds_allocs = 0;
    u32 ds_hits = 0;
    u32 barriers_total = 0;
    u32 barriers_all_cmd = 0;
    u32 layout_transitions = 0;
    u32 feedback_copies = 0;
    u64 feedback_copy_bytes = 0;
    u32 tex_uploads = 0;
    u64 tex_upload_bytes = 0;
    u32 readbacks = 0;
    u64 ring_bytes = 0;
    u32 active_targets = 0;
    u32 render_w = 0, render_h = 0;
    u32 swap_w = 0, swap_h = 0;
    u32 upscaler = 0;
    u32 aa_mode = 0;
    bool hdr_active = false;
    bool ui_sep_active = false;
    bool has_pstats = false;
    bool timestamps_overflow = false;
    // Aggregated hardware pipeline statistics across measured passes
    u64 ia_vertices = 0;
    u64 ia_primitives = 0;
    u64 vs_invocations = 0;
    u64 clip_invocations = 0;
    u64 clip_primitives = 0;
    u64 fs_invocations = 0;
    u64 cs_invocations = 0;
    // Per-pass breakdown for this frame
    std::vector<PassSample> passes;
};

struct PassAggregate {
    Category category = kCatScene3D;
    u32 width = 0;
    u32 height = 0;
    u32 vk_format = 0;
    u8 color_count = 0;
    bool has_depth = false;
    bool is_ui_sep = false;
    u64 dominant_pair = 0;
    u64 sample_rt_address = 0;
    double avg_ms = 0.0;      // per-frame average GPU ms across the rolling window
    double worst_ms = 0.0;    // worst single-frame GPU ms in the rolling window
    double share_pct = 0.0;
    double avg_draws = 0.0;
    double avg_triangles = 0.0;
    double avg_barriers = 0.0;
    double avg_fs_invocations = 0.0;
    double avg_vs_invocations = 0.0;
    double avg_overdraw = 0.0; // FS invocations / (width * height)
    bool has_pstats = false;
    u32 occurrences_per_frame = 0;
};

struct ShaderAggregate {
    u64 pair_key = 0;
    Category primary_category = kCatScene3D;
    u32 width = 0;
    u32 height = 0;
    double avg_ms = 0.0;
    double exact_ms = 0.0;    // portion from single-pair passes (100% exact)
    double worst_ms = 0.0;
    double share_pct = 0.0;
    double avg_draws = 0.0;
    double avg_triangles = 0.0;
    bool mostly_exact = false;
};

struct GraphBar {
    float total_ms = 0.0f;
    float geom_ms = 0.0f;     // Shadows + DepthPre + GBuffer + Scene3D
    float light_fx_ms = 0.0f; // Lighting + HalfFx
    float post_up_ms = 0.0f;  // PostFx + GameUi + UpscaleAa + PresentHdr
    float copy_sync_ms = 0.0f;// Copies/Uploads + Barrier/Gap
};

struct Snapshot {
    u64 total_frames = 0;
    u64 frames_over_8 = 0;
    u64 frames_over_16 = 0;
    u64 frames_over_33 = 0;
    double avg_gpu_ms = 0.0;
    double p50_gpu_ms = 0.0;
    double p95_gpu_ms = 0.0;
    double p99_gpu_ms = 0.0;
    double max_gpu_ms = 0.0;
    double cat_avg_ms[kCatCount]{};
    double cat_worst_ms[kCatCount]{};
    // Rolling averages of frame-level counters
    double avg_passes = 0.0;
    double avg_draws = 0.0;
    double avg_triangles = 0.0;
    double avg_unique_pairs = 0.0;
    double avg_pipeline_binds = 0.0;
    double avg_ds_allocs = 0.0;
    double avg_ds_hits = 0.0;
    double avg_barriers = 0.0;
    double avg_barriers_all_cmd = 0.0;
    double avg_transitions = 0.0;
    double avg_feedback_copies = 0.0;
    double avg_feedback_mb = 0.0;
    double avg_uploads = 0.0;
    double avg_upload_mb = 0.0;
    double avg_ring_mb = 0.0;
    double avg_readbacks = 0.0;
    double avg_overlap_ms = 0.0;
    u32 active_targets = 0;
    u32 render_w = 0, render_h = 0;
    u32 swap_w = 0, swap_h = 0;
    u32 upscaler = 0;
    u32 aa_mode = 0;
    bool hdr_active = false;
    bool ui_sep_active = false;
    bool has_pstats = false;
    bool timestamps_overflow = false;
    // Rolling hardware pipeline statistics
    double avg_ia_vertices = 0.0;
    double avg_ia_primitives = 0.0;
    double avg_vs_invocations = 0.0;
    double avg_clip_invocations = 0.0;
    double avg_clip_primitives = 0.0;
    double avg_fs_invocations = 0.0;
    double avg_cs_invocations = 0.0;
    double avg_scene_overdraw = 0.0;  // 3D geometry/scene FS invocations / screen pixels (excludes fullscreen post/UI)
    double avg_screen_overdraw = 0.0; // Total frame FS invocations / screen pixels (fullscreen pass equivalents)
    double avg_clip_cull_pct = 0.0;
    double est_gpix_per_sec = 0.0;
    // Diagnosis
    Bottleneck bottleneck = Bottleneck::kLowLoad;
    const char* bottleneck_label = "WAITING GPU";
    std::string diagnosis_note;
    // Top tables
    PassAggregate top_passes[kMaxTopPasses]{};
    u32 top_pass_count = 0;
    ShaderAggregate top_shaders[kMaxTopShaders]{};
    u32 top_shader_count = 0;
    // Graph
    GraphBar graph[kGraphFrames]{};
    u32 graph_count = 0;
};

void SetEnabled(bool enabled);
bool IsEnabled();
void SetGpuInfo(const std::string& gpu_name, const std::string& driver_stamp, bool has_timestamps, bool has_pstats);
const char* ShortFormatName(u32 vk_format);

void PushFrame(FrameSample&& sample);
Snapshot GetSnapshot();
void Reset();
bool SaveReport(std::string* out_display_path = nullptr);

} // namespace runtime::gpu_profiler
