#include "runtime/gpu_profiler.h"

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
#include <filesystem>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "runtime/hwmon.h"

namespace runtime::gpu_profiler {
namespace {

constexpr int kHistoryCapacity = 300;
constexpr int kAvgWindow = 60;

std::atomic<bool> g_ui_enabled{false};

bool EnvForceEnabled() {
    static const bool forced = [] {
        const char* env = std::getenv("LD_GPU_PROFILER");
        return env && env[0] != '0' && env[0] != '\0';
    }();
    return forced;
}

struct State {
    std::mutex mutex;
    std::string gpu_name;
    std::string driver_stamp;
    bool has_timestamps = false;
    bool has_pstats = false;
    std::array<FrameSample, kHistoryCapacity> ring{};
    u64 written = 0;
    u64 total_frames = 0;
    u64 frames_over_8 = 0;
    u64 frames_over_16 = 0;
    u64 frames_over_33 = 0;
    FrameSample worst{};
    double cat_peak[kCatCount]{};
    u32 dump_seq = 0;
};

State& GetState() {
    static State s;
    return s;
}

double Percentile(std::vector<double>& sorted, double p) {
    if (sorted.empty()) return 0.0;
    const double idx = std::clamp(p, 0.0, 1.0) * static_cast<double>(sorted.size() - 1);
    const size_t lo = static_cast<size_t>(idx);
    const size_t hi = std::min(lo + 1, sorted.size() - 1);
    const double frac = idx - static_cast<double>(lo);
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

struct PassSigKey {
    u32 category;
    u32 width;
    u32 height;
    u32 vk_format;
    u8 color_count;
    u8 flags; // bit0=has_depth, bit1=is_ui_sep
    u64 pair;
    bool operator==(const PassSigKey& o) const = default;
};

struct PassSigHash {
    size_t operator()(const PassSigKey& k) const noexcept {
        u64 h = 0xcbf29ce484222325ull;
        auto mix = [&](u64 v) { h = (h ^ v) * 0x100000001b3ull; };
        mix(k.category);
        mix((static_cast<u64>(k.width) << 32) | k.height);
        mix((static_cast<u64>(k.vk_format) << 16) | (static_cast<u64>(k.color_count) << 8) | k.flags);
        mix(k.pair);
        return static_cast<size_t>(h ^ (h >> 33));
    }
};

void ClassifyGpuBottleneck(const Snapshot& snap, Bottleneck* out_kind, const char** out_label, std::string* out_note) {
    const double tot = std::max(0.05, snap.avg_gpu_ms);
    if (snap.total_frames == 0) {
        *out_kind = Bottleneck::kLowLoad;
        *out_label = "WAITING GPU";
        *out_note = "Waiting for completed GPU timestamp frames.";
        return;
    }

    const double shadows_pct = 100.0 * snap.cat_avg_ms[kCatShadows] / tot;
    const double geom_pct = 100.0 * (snap.cat_avg_ms[kCatGBuffer] + snap.cat_avg_ms[kCatDepthPre]) / tot;
    const double shade_pct = 100.0 * (snap.cat_avg_ms[kCatLighting] + snap.cat_avg_ms[kCatScene3D] + snap.cat_avg_ms[kCatHalfFx]) / tot;
    const double post_up_pct = 100.0 * (snap.cat_avg_ms[kCatPostFx] + snap.cat_avg_ms[kCatUpscaleAa] + snap.cat_avg_ms[kCatPresentHdr]) / tot;
    const double copy_pct = 100.0 * snap.cat_avg_ms[kCatCopiesUploads] / tot;
    const double barrier_pct = 100.0 * snap.cat_avg_ms[kCatBarrierGap] / tot;

    char note[192];
    if (snap.avg_gpu_ms < 3.5) {
        *out_kind = Bottleneck::kLowLoad;
        *out_label = "LOW GPU LOAD";
        std::snprintf(note, sizeof(note), "GPU avg %.2f ms (plenty of headroom); check F7 for CPU/pacing.", snap.avg_gpu_ms);
        *out_note = note;
        return;
    }
    if (barrier_pct >= 18.0 || (snap.avg_barriers_all_cmd >= 120.0 && barrier_pct >= 10.0)) {
        *out_kind = Bottleneck::kBarrierChurn;
        *out_label = "BARRIER / SYNC";
        std::snprintf(note, sizeof(note), "%.0f%% in inter-pass gaps (%.0f ALL_CMD barriers, %.0f passes).",
                      barrier_pct, snap.avg_barriers_all_cmd, snap.avg_passes);
        *out_note = note;
        return;
    }
    if (copy_pct >= 15.0 || (snap.avg_feedback_copies >= 5.0 && copy_pct >= 8.0)) {
        *out_kind = Bottleneck::kBandwidthCopy;
        *out_label = "COPY / BANDWIDTH";
        std::snprintf(note, sizeof(note), "%.0f%% in copies/uploads (%.1f feedback copies, %.1f MB/f).",
                      copy_pct, snap.avg_feedback_copies, snap.avg_feedback_mb + snap.avg_upload_mb);
        *out_note = note;
        return;
    }
    if (shadows_pct >= 24.0) {
        *out_kind = Bottleneck::kShadows;
        *out_label = "SHADOW HEAVY";
        std::snprintf(note, sizeof(note), "Shadows consume %.0f%% (%.2f ms) of GPU frame time.",
                      shadows_pct, snap.cat_avg_ms[kCatShadows]);
        *out_note = note;
        return;
    }
    if (post_up_pct >= 34.0) {
        *out_kind = Bottleneck::kUpscalePost;
        *out_label = "UPSCALE / POST";
        std::snprintf(note, sizeof(note), "Upscale+Post+Present take %.0f%% (%.2f ms).",
                      post_up_pct, snap.cat_avg_ms[kCatPostFx] + snap.cat_avg_ms[kCatUpscaleAa] + snap.cat_avg_ms[kCatPresentHdr]);
        *out_note = note;
        return;
    }
    if (snap.has_pstats && snap.avg_scene_overdraw >= 3.5 && (shade_pct + geom_pct) >= 45.0) {
        *out_kind = Bottleneck::kOverdraw;
        *out_label = "OVERDRAW HEAVY";
        std::snprintf(note, sizeof(note), "3D scene overdraw %.1fx (total FS %.1fM / %.1fx screen passes).",
                      snap.avg_scene_overdraw, snap.avg_fs_invocations / 1e6, snap.avg_screen_overdraw);
        *out_note = note;
        return;
    }
    if ((geom_pct + shadows_pct) >= 52.0 &&
        (snap.avg_triangles >= 800'000.0 || (snap.has_pstats && snap.avg_ia_primitives >= 800'000.0))) {
        *out_kind = Bottleneck::kGeometry;
        *out_label = "GEOMETRY / VS";
        std::snprintf(note, sizeof(note), "G-Buf+DPRE+Shdw %.0f%% (%.2fM tris/f, G-Buf %.2f, DPRE %.2f, Shdw %.2f ms).",
                      geom_pct + shadows_pct, (snap.has_pstats ? snap.avg_ia_primitives : snap.avg_triangles) / 1e6,
                      snap.cat_avg_ms[kCatGBuffer], snap.cat_avg_ms[kCatDepthPre], snap.cat_avg_ms[kCatShadows]);
        *out_note = note;
        return;
    }
    if ((shade_pct + geom_pct) >= 58.0) {
        *out_kind = Bottleneck::kPixelShader;
        *out_label = "PIXEL / SHADER";
        std::snprintf(note, sizeof(note), "Shading+G-Buffer %.0f%% (G-Buf %.2f, Light %.2f, 3D %.2f, HalfFX %.2f ms).",
                      shade_pct + geom_pct, snap.cat_avg_ms[kCatGBuffer], snap.cat_avg_ms[kCatLighting],
                      snap.cat_avg_ms[kCatScene3D], snap.cat_avg_ms[kCatHalfFx]);
        *out_note = note;
        return;
    }

    *out_kind = Bottleneck::kBalanced;
    *out_label = "BALANCED GPU";
    std::snprintf(note, sizeof(note), "Balanced load: G-Buf %.0f%%, Shade %.0f%%, Shdw %.0f%%, Post/Up %.0f%%.",
                  geom_pct, shade_pct, shadows_pct, post_up_pct);
    *out_note = note;
}

Snapshot BuildSnapshotLocked(const State& s) {
    Snapshot out{};
    out.total_frames = s.total_frames;
    out.frames_over_8 = s.frames_over_8;
    out.frames_over_16 = s.frames_over_16;
    out.frames_over_33 = s.frames_over_33;
    for (int c = 0; c < kCatCount; ++c) {
        out.cat_worst_ms[c] = s.cat_peak[c];
    }

    const int count = static_cast<int>(std::min<u64>(s.written, kHistoryCapacity));
    if (count <= 0) {
        ClassifyGpuBottleneck(out, &out.bottleneck, &out.bottleneck_label, &out.diagnosis_note);
        return out;
    }

    const int avg_n = std::min(count, kAvgWindow);
    const double inv = 1.0 / static_cast<double>(avg_n);

    // Aggregate frame averages, pass signatures, and shader hotspots over the last `avg_n` frames.
    struct PassAcc {
        PassSigKey key{};
        u64 sample_rt_address = 0;
        double sum_ms = 0.0;
        double worst_ms = 0.0;
        double sum_draws = 0.0;
        double sum_tris = 0.0;
        double sum_barriers = 0.0;
        double sum_fs = 0.0;
        double sum_vs = 0.0;
        u32 total_occ = 0;
        bool has_pstats = false;
    };
    struct ShaderAcc {
        u64 pair_key = 0;
        Category primary_cat = kCatScene3D;
        u32 width = 0, height = 0;
        double best_cat_ms = -1.0;
        double sum_ms = 0.0;
        double sum_exact_ms = 0.0;
        double worst_ms = 0.0;
        double sum_draws = 0.0;
        double sum_tris = 0.0;
    };
    std::unordered_map<PassSigKey, PassAcc, PassSigHash> pass_map;
    std::unordered_map<u64, ShaderAcc> shader_map;
    pass_map.reserve(96);
    shader_map.reserve(128);

    std::unordered_map<PassSigKey, double, PassSigHash> frame_pass_ms;
    std::unordered_map<u64, double> frame_shader_ms;
    double sum_scene_fs = 0.0;

    for (int i = 0; i < avg_n; ++i) {
        const u64 seq = s.written - 1 - static_cast<u64>(i);
        const FrameSample& f = s.ring[seq % kHistoryCapacity];
        out.avg_gpu_ms += f.total_gpu_ms;
        out.avg_overlap_ms += f.overlap_ms;
        for (int c = 0; c < kCatCount; ++c) {
            out.cat_avg_ms[c] += f.cat_ms[c];
        }
        out.avg_passes += f.render_passes;
        out.avg_draws += f.game_draws;
        out.avg_triangles += static_cast<double>(f.triangles);
        out.avg_unique_pairs += f.unique_pairs;
        out.avg_pipeline_binds += f.pipeline_binds;
        out.avg_ds_allocs += f.ds_allocs;
        out.avg_ds_hits += f.ds_hits;
        out.avg_barriers += f.barriers_total;
        out.avg_barriers_all_cmd += f.barriers_all_cmd;
        out.avg_transitions += f.layout_transitions;
        out.avg_feedback_copies += f.feedback_copies;
        out.avg_feedback_mb += static_cast<double>(f.feedback_copy_bytes) / (1024.0 * 1024.0);
        out.avg_uploads += f.tex_uploads;
        out.avg_upload_mb += static_cast<double>(f.tex_upload_bytes) / (1024.0 * 1024.0);
        out.avg_ring_mb += static_cast<double>(f.ring_bytes) / (1024.0 * 1024.0);
        out.avg_readbacks += f.readbacks;
        out.avg_ia_vertices += static_cast<double>(f.ia_vertices);
        out.avg_ia_primitives += static_cast<double>(f.ia_primitives);
        out.avg_vs_invocations += static_cast<double>(f.vs_invocations);
        out.avg_clip_invocations += static_cast<double>(f.clip_invocations);
        out.avg_clip_primitives += static_cast<double>(f.clip_primitives);
        out.avg_fs_invocations += static_cast<double>(f.fs_invocations);
        out.avg_cs_invocations += static_cast<double>(f.cs_invocations);
        if (i == 0) {
            out.active_targets = f.active_targets;
            out.render_w = f.render_w;
            out.render_h = f.render_h;
            out.swap_w = f.swap_w;
            out.swap_h = f.swap_h;
            out.upscaler = f.upscaler;
            out.aa_mode = f.aa_mode;
            out.hdr_active = f.hdr_active;
            out.ui_sep_active = f.ui_sep_active;
            out.has_pstats = f.has_pstats;
            out.timestamps_overflow = f.timestamps_overflow;
        }

        frame_pass_ms.clear();
        frame_shader_ms.clear();
        for (const PassSample& p : f.passes) {
            if (p.gpu_ms <= 0.0 && p.draws == 0) continue;
            const PassSigKey key{
                static_cast<u32>(p.category),
                p.width,
                p.height,
                p.vk_format,
                p.color_count,
                static_cast<u8>((p.has_depth ? 1u : 0u) | (p.is_ui_sep ? 2u : 0u)),
                p.dominant_pair,
            };
            auto& acc = pass_map[key];
            if (acc.total_occ == 0) {
                acc.key = key;
                acc.sample_rt_address = p.rt_address;
            }
            acc.sum_ms += p.gpu_ms;
            acc.sum_draws += p.draws;
            acc.sum_tris += static_cast<double>(p.triangles);
            acc.sum_barriers += p.barriers_before;
            if (p.has_pstats) {
                acc.has_pstats = true;
                acc.sum_fs += static_cast<double>(p.fs_invocations);
                acc.sum_vs += static_cast<double>(p.vs_invocations);
                if (p.category == kCatGBuffer || p.category == kCatScene3D || p.category == kCatDepthPre) {
                    sum_scene_fs += static_cast<double>(p.fs_invocations);
                }
            }
            ++acc.total_occ;
            frame_pass_ms[key] += p.gpu_ms;

            // Attribute pass GPU time to shader pairs.
            const u32 share_count = std::min<u32>(p.pair_share_count, static_cast<u32>(std::size(p.pair_shares)));
            if (share_count > 0 && p.gpu_ms > 0.0) {
                const bool exact = (p.unique_pairs <= 1 && share_count == 1);
                double total_weight = 0.0;
                for (u32 j = 0; j < share_count; ++j) {
                    total_weight += static_cast<double>(p.pair_shares[j].vertices) + 64.0 * p.pair_shares[j].draws;
                }
                if (total_weight <= 0.0) total_weight = 1.0;
                for (u32 j = 0; j < share_count; ++j) {
                    const auto& sh = p.pair_shares[j];
                    if (sh.pair_key == 0) continue;
                    const double w = (static_cast<double>(sh.vertices) + 64.0 * sh.draws) / total_weight;
                    const double ms_attr = exact ? p.gpu_ms : (p.gpu_ms * w);
                    auto& sa = shader_map[sh.pair_key];
                    sa.pair_key = sh.pair_key;
                    sa.sum_ms += ms_attr;
                    if (exact) sa.sum_exact_ms += ms_attr;
                    sa.sum_draws += sh.draws;
                    sa.sum_tris += static_cast<double>(sh.triangles);
                    if (ms_attr > sa.best_cat_ms) {
                        sa.best_cat_ms = ms_attr;
                        sa.primary_cat = p.category;
                        sa.width = p.width;
                        sa.height = p.height;
                    }
                    frame_shader_ms[sh.pair_key] += ms_attr;
                }
            }
        }
        for (const auto& [k, fms] : frame_pass_ms) {
            auto it = pass_map.find(k);
            if (it != pass_map.end() && fms > it->second.worst_ms) {
                it->second.worst_ms = fms;
            }
        }
        for (const auto& [pk, sms] : frame_shader_ms) {
            auto it = shader_map.find(pk);
            if (it != shader_map.end() && sms > it->second.worst_ms) {
                it->second.worst_ms = sms;
            }
        }
    }

    out.avg_gpu_ms *= inv;
    out.avg_overlap_ms *= inv;
    for (int c = 0; c < kCatCount; ++c) out.cat_avg_ms[c] *= inv;
    out.avg_passes *= inv;
    out.avg_draws *= inv;
    out.avg_triangles *= inv;
    out.avg_unique_pairs *= inv;
    out.avg_pipeline_binds *= inv;
    out.avg_ds_allocs *= inv;
    out.avg_ds_hits *= inv;
    out.avg_barriers *= inv;
    out.avg_barriers_all_cmd *= inv;
    out.avg_transitions *= inv;
    out.avg_feedback_copies *= inv;
    out.avg_feedback_mb *= inv;
    out.avg_uploads *= inv;
    out.avg_upload_mb *= inv;
    out.avg_ring_mb *= inv;
    out.avg_readbacks *= inv;
    out.avg_ia_vertices *= inv;
    out.avg_ia_primitives *= inv;
    out.avg_vs_invocations *= inv;
    out.avg_clip_invocations *= inv;
    out.avg_clip_primitives *= inv;
    out.avg_fs_invocations *= inv;
    out.avg_cs_invocations *= inv;

    const double screen_pixels = std::max(1.0, static_cast<double>(out.render_w ? out.render_w : 1920u) *
                                                   static_cast<double>(out.render_h ? out.render_h : 1080u));
    if (out.has_pstats) {
        out.avg_scene_overdraw = (sum_scene_fs * inv) / screen_pixels;
        out.avg_screen_overdraw = out.avg_fs_invocations / screen_pixels;
        if (out.avg_clip_invocations > 1.0) {
            const double kept = std::clamp(out.avg_clip_primitives / out.avg_clip_invocations, 0.0, 1.0);
            out.avg_clip_cull_pct = (1.0 - kept) * 100.0;
        }
        if (out.avg_gpu_ms > 0.05) {
            out.est_gpix_per_sec = (out.avg_fs_invocations / 1e9) / (out.avg_gpu_ms / 1000.0);
        }
    }

    // Build top passes list
    std::vector<PassAggregate> passes_vec;
    passes_vec.reserve(pass_map.size());
    const double share_base = std::max(0.05, out.avg_gpu_ms);
    for (const auto& [k, a] : pass_map) {
        PassAggregate pa{};
        pa.category = static_cast<Category>(k.category);
        pa.width = k.width;
        pa.height = k.height;
        pa.vk_format = k.vk_format;
        pa.color_count = k.color_count;
        pa.has_depth = (k.flags & 1u) != 0;
        pa.is_ui_sep = (k.flags & 2u) != 0;
        pa.dominant_pair = k.pair;
        pa.sample_rt_address = a.sample_rt_address;
        pa.avg_ms = a.sum_ms * inv;
        pa.worst_ms = a.worst_ms;
        pa.share_pct = 100.0 * pa.avg_ms / share_base;
        pa.avg_draws = a.sum_draws * inv;
        pa.avg_triangles = a.sum_tris * inv;
        pa.avg_barriers = a.sum_barriers * inv;
        pa.has_pstats = a.has_pstats;
        pa.avg_fs_invocations = a.sum_fs * inv;
        pa.avg_vs_invocations = a.sum_vs * inv;
        pa.occurrences_per_frame = static_cast<u32>(static_cast<double>(a.total_occ) * inv + 0.5);
        if (pa.has_pstats && pa.width > 0 && pa.height > 0 && a.total_occ > 0) {
            const double px = static_cast<double>(pa.width) * static_cast<double>(pa.height) *
                              static_cast<double>(a.total_occ);
            pa.avg_overdraw = a.sum_fs / px;
        }
        passes_vec.push_back(pa);
    }
    std::sort(passes_vec.begin(), passes_vec.end(),
              [](const PassAggregate& x, const PassAggregate& y) { return x.avg_ms > y.avg_ms; });
    out.top_pass_count = static_cast<u32>(std::min<size_t>(passes_vec.size(), kMaxTopPasses));
    for (u32 i = 0; i < out.top_pass_count; ++i) {
        out.top_passes[i] = passes_vec[i];
    }

    // Build top shaders list
    std::vector<ShaderAggregate> shaders_vec;
    shaders_vec.reserve(shader_map.size());
    for (const auto& [pk, sa] : shader_map) {
        ShaderAggregate sh{};
        sh.pair_key = pk;
        sh.primary_category = sa.primary_cat;
        sh.width = sa.width;
        sh.height = sa.height;
        sh.avg_ms = sa.sum_ms * inv;
        sh.exact_ms = sa.sum_exact_ms * inv;
        sh.worst_ms = sa.worst_ms;
        sh.share_pct = 100.0 * sh.avg_ms / share_base;
        sh.avg_draws = sa.sum_draws * inv;
        sh.avg_triangles = sa.sum_tris * inv;
        sh.mostly_exact = sh.avg_ms > 0.0001 && (sh.exact_ms / sh.avg_ms) >= 0.75;
        shaders_vec.push_back(sh);
    }
    std::sort(shaders_vec.begin(), shaders_vec.end(),
              [](const ShaderAggregate& x, const ShaderAggregate& y) { return x.avg_ms > y.avg_ms; });
    out.top_shader_count = static_cast<u32>(std::min<size_t>(shaders_vec.size(), kMaxTopShaders));
    for (u32 i = 0; i < out.top_shader_count; ++i) {
        out.top_shaders[i] = shaders_vec[i];
    }

    // Percentiles across the full 300-frame history buffer
    std::vector<double> times;
    times.reserve(static_cast<size_t>(count));
    double max_hist = 0.0;
    for (int i = 0; i < count; ++i) {
        const u64 seq = s.written - static_cast<u64>(count) + static_cast<u64>(i);
        const double ms = s.ring[seq % kHistoryCapacity].total_gpu_ms;
        times.push_back(ms);
        max_hist = std::max(max_hist, ms);
    }
    std::sort(times.begin(), times.end());
    out.p50_gpu_ms = Percentile(times, 0.50);
    out.p95_gpu_ms = Percentile(times, 0.95);
    out.p99_gpu_ms = Percentile(times, 0.99);
    out.max_gpu_ms = std::max(s.worst.total_gpu_ms, max_hist);

    // 180-frame stacked GPU graph
    const int graph_n = std::min(count, kGraphFrames);
    out.graph_count = static_cast<u32>(graph_n);
    for (int i = 0; i < graph_n; ++i) {
        const u64 seq = s.written - static_cast<u64>(graph_n) + static_cast<u64>(i);
        const FrameSample& f = s.ring[seq % kHistoryCapacity];
        const double geom = f.cat_ms[kCatShadows] + f.cat_ms[kCatDepthPre] + f.cat_ms[kCatGBuffer] + f.cat_ms[kCatScene3D];
        const double lfx = f.cat_ms[kCatLighting] + f.cat_ms[kCatHalfFx];
        const double post = f.cat_ms[kCatPostFx] + f.cat_ms[kCatGameUi] + f.cat_ms[kCatUpscaleAa] + f.cat_ms[kCatPresentHdr];
        const double sync = f.cat_ms[kCatCopiesUploads] + f.cat_ms[kCatBarrierGap];
        out.graph[i] = {
            static_cast<float>(f.total_gpu_ms),
            static_cast<float>(geom),
            static_cast<float>(lfx),
            static_cast<float>(post),
            static_cast<float>(sync),
        };
    }

    ClassifyGpuBottleneck(out, &out.bottleneck, &out.bottleneck_label, &out.diagnosis_note);
    return out;
}

} // namespace

void SetEnabled(bool enabled) {
    g_ui_enabled.store(enabled, std::memory_order_relaxed);
}

bool IsEnabled() {
    return g_ui_enabled.load(std::memory_order_relaxed) || EnvForceEnabled();
}

void SetGpuInfo(const std::string& gpu_name, const std::string& driver_stamp, bool has_timestamps, bool has_pstats) {
    State& s = GetState();
    std::lock_guard lock(s.mutex);
    s.gpu_name = gpu_name;
    s.driver_stamp = driver_stamp;
    s.has_timestamps = has_timestamps;
    s.has_pstats = has_pstats;
}

const char* ShortFormatName(u32 vk_format) {
    // Matches VkFormat numeric enum values from vulkan_core.h
    switch (vk_format) {
    case 0:   return "NONE";
    case 9:   return "R8";
    case 16:  return "RG8";
    case 37:  return "RGBA8";
    case 43:  return "RGBA8S";
    case 44:  return "BGRA8";
    case 50:  return "BGRA8S";
    case 64:  return "A2RGB10";
    case 70:  return "R16";
    case 76:  return "R16F";
    case 77:  return "RG16";
    case 83:  return "RG16F";
    case 91:  return "RGBA16";
    case 97:  return "RGBA16F";
    case 100: return "R32F";
    case 109: return "RGBA32F";
    case 122: return "R11G11B10";
    case 126: return "D32F";
    case 129: return "D24S8";
    case 130: return "D32FS8";
    default:  return "FMT";
    }
}

void PushFrame(FrameSample&& sample) {
    State& s = GetState();
    std::lock_guard lock(s.mutex);
    ++s.total_frames;
    if (sample.total_gpu_ms > 8.33) ++s.frames_over_8;
    if (sample.total_gpu_ms > 16.67) ++s.frames_over_16;
    if (sample.total_gpu_ms > 33.33) ++s.frames_over_33;
    for (int c = 0; c < kCatCount; ++c) {
        if (sample.cat_ms[c] > s.cat_peak[c]) {
            s.cat_peak[c] = sample.cat_ms[c];
        }
    }
    if (sample.total_gpu_ms >= s.worst.total_gpu_ms) {
        s.worst = sample;
    }
    s.ring[s.written % kHistoryCapacity] = std::move(sample);
    ++s.written;
}

Snapshot GetSnapshot() {
    State& s = GetState();
    std::lock_guard lock(s.mutex);
    return BuildSnapshotLocked(s);
}

void Reset() {
    State& s = GetState();
    std::lock_guard lock(s.mutex);
    s.written = 0;
    s.total_frames = 0;
    s.frames_over_8 = 0;
    s.frames_over_16 = 0;
    s.frames_over_33 = 0;
    s.worst = FrameSample{};
    for (double& v : s.cat_peak) v = 0.0;
}

bool SaveReport(std::string* out_display_path) {
    Snapshot snap;
    FrameSample latest{};
    FrameSample worst{};
    std::vector<FrameSample> history;
    std::string gpu_name, driver_stamp;
    bool has_ts = false, has_ps = false;
    u32 seq = 0;
    {
        State& s = GetState();
        std::lock_guard lock(s.mutex);
        snap = BuildSnapshotLocked(s);
        worst = s.worst;
        gpu_name = s.gpu_name;
        driver_stamp = s.driver_stamp;
        has_ts = s.has_timestamps;
        has_ps = s.has_pstats;
        const int count = static_cast<int>(std::min<u64>(s.written, kHistoryCapacity));
        if (count > 0) {
            latest = s.ring[(s.written - 1) % kHistoryCapacity];
            history.reserve(static_cast<size_t>(count));
            for (int i = 0; i < count; ++i) {
                const u64 idx = s.written - static_cast<u64>(count) + static_cast<u64>(i);
                history.push_back(s.ring[idx % kHistoryCapacity]);
            }
        }
        seq = ++s.dump_seq;
    }

#ifdef _WIN32
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::filesystem::path dir = std::filesystem::path(exe).parent_path() / "logs";
#else
    char exe[4096] = {};
    const ssize_t exe_len = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    const std::filesystem::path dir = (exe_len > 0 ? std::filesystem::path(std::string(exe, static_cast<size_t>(exe_len))).parent_path()
                                                   : std::filesystem::current_path()) / "logs";
#endif
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    char fname[64];
    std::snprintf(fname, sizeof(fname), "gpu_profile_%02u.txt", seq);
    const std::filesystem::path path = dir / fname;

#ifdef _WIN32
    FILE* f = _wfopen(path.c_str(), L"w");
#else
    FILE* f = std::fopen(path.string().c_str(), "w");
#endif
    if (!f) return false;

    const auto hw = runtime::hwmon::Get();
    const char* const ups_names[] = {"NONE", "FSR1", "FSR2", "FSR3", "FSR4", "XESS", "DLSS"};
    const char* const aa_names[] = {"OFF", "TAA", "FSR3AA", "FSR4AA", "XESSAA", "SPATIAL", "DLAA"};

    std::fprintf(f, "=== LEGO Dimensions PC - GPU Profiler Report #%u ===\n", seq);
    std::fprintf(f, "GPU: %s | Driver: %s\n", gpu_name.empty() ? "Unknown" : gpu_name.c_str(),
                 driver_stamp.empty() ? "Unknown" : driver_stamp.c_str());
    std::fprintf(f, "Capabilities: Timestamps=%s | PipelineStats=%s | RenderRes=%ux%u | Swapchain=%ux%u\n",
                 has_ts ? "YES" : "NO", has_ps ? "YES" : "NO", snap.render_w, snap.render_h, snap.swap_w, snap.swap_h);
    std::fprintf(f, "Upscaler=%s | AA=%s | HDR=%s | UI-SEP=%s\n",
                 ups_names[std::min<u32>(snap.upscaler, 6)], aa_names[std::min<u32>(snap.aa_mode, 6)],
                 snap.hdr_active ? "ON" : "OFF", snap.ui_sep_active ? "ON" : "OFF");
    if (!hw.gpu_name.empty()) {
        std::fprintf(f, "Hardware Telemetry: Load=%d%% | Clock=%dMHz | Mem=%dMHz | Temp=%dC | Power=%.1fW | VRAM=%dMB\n",
                     hw.gpu_load, hw.gpu_clock, hw.mem_clock, hw.gpu_temp, hw.gpu_power, hw.vram_mb);
    }
    std::fprintf(f, "\nFrames Profiled: %llu (>8.3ms: %llu, >16.7ms: %llu, >33.3ms: %llu)\n",
                 static_cast<unsigned long long>(snap.total_frames), static_cast<unsigned long long>(snap.frames_over_8),
                 static_cast<unsigned long long>(snap.frames_over_16), static_cast<unsigned long long>(snap.frames_over_33));
    std::fprintf(f, "GPU Frame Time: AVG %.3f ms | P50 %.3f ms | P95 %.3f ms | P99 %.3f ms | MAX %.3f ms\n",
                 snap.avg_gpu_ms, snap.p50_gpu_ms, snap.p95_gpu_ms, snap.p99_gpu_ms, snap.max_gpu_ms);
    std::fprintf(f, "Diagnosis: [%s] %s\n\n", snap.bottleneck_label, snap.diagnosis_note.c_str());

    // Section 1: Category Breakdown
    std::fprintf(f, "--- GPU STAGE BREAKDOWN (60-frame rolling average) ---\n");
    std::fprintf(f, "%-16s %9s %9s %7s\n", "Stage", "Avg (ms)", "Peak (ms)", "Share");
    const double base = std::max(0.05, snap.avg_gpu_ms);
    for (int c = 0; c < kCatCount; ++c) {
        std::fprintf(f, "%-16s %9.3f %9.3f %6.1f%%\n", kCategoryNames[c], snap.cat_avg_ms[c], snap.cat_worst_ms[c],
                     100.0 * snap.cat_avg_ms[c] / base);
    }
    if (snap.avg_overlap_ms > 0.05) {
        std::fprintf(f, "(Note: avg GPU pass overlap = %.3f ms)\n", snap.avg_overlap_ms);
    }
    std::fprintf(f, "\n");

    // Section 2: Vulkan Overhead, Barriers & Hardware Pipeline Stats
    const double ds_total = snap.avg_ds_allocs + snap.avg_ds_hits;
    const double ds_hit_pct = ds_total > 0.5 ? (100.0 * snap.avg_ds_hits / ds_total) : 0.0;
    std::fprintf(f, "--- GPU WORKLOAD, BARRIERS & HARDWARE STATS (avg/frame) ---\n");
    std::fprintf(f, "  Render Passes      : %.1f | Game Draws: %.0f | Triangles: %.2fM | Unique Shader Pairs: %.0f\n",
                 snap.avg_passes, snap.avg_draws, snap.avg_triangles / 1e6, snap.avg_unique_pairs);
    std::fprintf(f, "  Pipeline Binds     : %.0f | DS Allocs: %.0f | DS Cache Hits: %.0f (%.1f%%)\n",
                 snap.avg_pipeline_binds, snap.avg_ds_allocs, snap.avg_ds_hits, ds_hit_pct);
    std::fprintf(f, "  Pipeline Barriers  : %.1f total (%.1f ALL_COMMANDS stalls, %.1f image transitions)\n",
                 snap.avg_barriers, snap.avg_barriers_all_cmd, snap.avg_transitions);
    std::fprintf(f, "  Copies & Bandwidth : Feedback Copies=%.1f (%.2f MB) | Tex Uploads=%.1f (%.2f MB) | Ring=%.2f MB | Readbacks=%.1f | RTs=%u\n",
                 snap.avg_feedback_copies, snap.avg_feedback_mb, snap.avg_uploads, snap.avg_upload_mb, snap.avg_ring_mb,
                 snap.avg_readbacks, snap.active_targets);
    if (snap.has_pstats) {
        std::fprintf(f, "  HW Pipeline Stats  : IA Verts=%.2fM | IA Prims=%.2fM | VS Invocs=%.2fM\n",
                     snap.avg_ia_vertices / 1e6, snap.avg_ia_primitives / 1e6, snap.avg_vs_invocations / 1e6);
        std::fprintf(f, "                     : Clip In=%.2fM -> Out=%.2fM (Culled %.1f%%)\n",
                     snap.avg_clip_invocations / 1e6, snap.avg_clip_primitives / 1e6, snap.avg_clip_cull_pct);
        std::fprintf(f, "                     : FS Invocs=%.2fM (3D Overdraw=%.2fx, Total Screen Passes=%.1fx, Throughput=%.2f GPix/s) | CS Invocs=%.2fM\n",
                     snap.avg_fs_invocations / 1e6, snap.avg_scene_overdraw, snap.avg_screen_overdraw, snap.est_gpix_per_sec,
                     snap.avg_cs_invocations / 1e6);
    } else {
        std::fprintf(f, "  HW Pipeline Stats  : Not supported by device\n");
    }
    std::fprintf(f, "\n");

    // Section 3: Top Slowest GPU Passes (60-frame rolling aggregate)
    std::fprintf(f, "--- TOP %u SLOWEST GPU PASSES (60-frame avg) ---\n", snap.top_pass_count);
    std::fprintf(f, "%2s %-5s %-11s %-9s %3s %5s %8s %4s %7s %7s %6s %5s  %-16s\n",
                 "#", "Cat", "Resolution", "Format", "MRT", "Draws", "Tris", "Bar", "Avg ms", "Wrs ms", "Share", "Ovd", "Dominant Pair");
    for (u32 i = 0; i < snap.top_pass_count; ++i) {
        const auto& p = snap.top_passes[i];
        char res[24], mrt[12];
        if (p.width && p.height) std::snprintf(res, sizeof(res), "%ux%u", p.width, p.height);
        else std::snprintf(res, sizeof(res), "-");
        std::snprintf(mrt, sizeof(mrt), "%u%s", p.color_count, p.has_depth ? "+D" : "");
        std::fprintf(f, "%2u %-5s %-11s %-9s %3s %5.0f %8.0f %4.1f %7.3f %7.3f %5.1f%% %4.1fx  %016llx\n",
                     i + 1, kCategoryShort[p.category], res, ShortFormatName(p.vk_format), mrt, p.avg_draws, p.avg_triangles,
                     p.avg_barriers, p.avg_ms, p.worst_ms, p.share_pct, p.avg_overdraw,
                     static_cast<unsigned long long>(p.dominant_pair));
    }
    std::fprintf(f, "\n");

    // Section 4: Top Hottest Shader Pairs
    std::fprintf(f, "--- TOP %u HOTTEST SHADER PAIRS (60-frame avg) ---\n", snap.top_shader_count);
    std::fprintf(f, "%2s %-16s %-5s %-11s %6s %9s %7s %7s %6s  %-5s\n",
                 "#", "Pair Hash", "Cat", "Resolution", "Draws", "Tris", "Avg ms", "Wrs ms", "Share", "Attr");
    for (u32 i = 0; i < snap.top_shader_count; ++i) {
        const auto& sh = snap.top_shaders[i];
        char res[24];
        if (sh.width && sh.height) std::snprintf(res, sizeof(res), "%ux%u", sh.width, sh.height);
        else std::snprintf(res, sizeof(res), "-");
        std::fprintf(f, "%2u %016llx %-5s %-11s %6.0f %9.0f %7.3f %7.3f %5.1f%%  %-5s\n",
                     i + 1, static_cast<unsigned long long>(sh.pair_key), kCategoryShort[sh.primary_category], res,
                     sh.avg_draws, sh.avg_triangles, sh.avg_ms, sh.worst_ms, sh.share_pct,
                     sh.mostly_exact ? "EXACT" : "EST");
    }
    std::fprintf(f, "\n");

    // Section 5: Chronological Pass Timeline (Latest Frame & Worst Frame)
    auto write_timeline = [&](const char* title, const FrameSample& fs) {
        std::fprintf(f, "--- %s (frame=%llu, total=%.3f ms, passes=%zu, barriers=%u/%u ALL_CMD) ---\n",
                     title, static_cast<unsigned long long>(fs.frame_serial), fs.total_gpu_ms, fs.passes.size(),
                     fs.barriers_total, fs.barriers_all_cmd);
        std::fprintf(f, "%3s %-5s %-11s %-9s %3s %5s %8s %3s %7s %6s %5s %8s  %-16s %-10s\n",
                     "Idx", "Cat", "Resolution", "Format", "MRT", "Draws", "Tris", "Bar", "GPU ms", "Gap ms", "Ovd", "FS Invoc", "Dom Pair", "RT Addr");
        for (const PassSample& p : fs.passes) {
            char res[24], mrt[12];
            if (p.width && p.height) std::snprintf(res, sizeof(res), "%ux%u", p.width, p.height);
            else std::snprintf(res, sizeof(res), "-");
            std::snprintf(mrt, sizeof(mrt), "%u%s", p.color_count, p.has_depth ? "+D" : "");
            const double ovd = (p.has_pstats && p.width && p.height)
                                   ? static_cast<double>(p.fs_invocations) / (static_cast<double>(p.width) * p.height)
                                   : 0.0;
            std::fprintf(f, "%3u %-5s %-11s %-9s %3s %5u %8llu %3u %7.3f %6.3f %4.1fx %8llu  %016llx %010llx\n",
                         p.pass_index, kCategoryShort[p.category], res, ShortFormatName(p.vk_format), mrt, p.draws,
                         static_cast<unsigned long long>(p.triangles), p.barriers_before, p.gpu_ms, p.pre_gap_ms, ovd,
                         static_cast<unsigned long long>(p.fs_invocations), static_cast<unsigned long long>(p.dominant_pair),
                         static_cast<unsigned long long>(p.rt_address));
        }
        std::fprintf(f, "\n");
    };
    if (!latest.passes.empty()) write_timeline("CHRONOLOGICAL PASS TIMELINE (LATEST FRAME)", latest);
    if (!worst.passes.empty() && worst.frame_serial != latest.frame_serial) {
        write_timeline("CHRONOLOGICAL PASS TIMELINE (WORST GPU FRAME)", worst);
    }

    // Section 6: Full CSV
    std::fprintf(f, "--- CSV (last %zu frames) ---\n", history.size());
    std::fprintf(f, "frame,total_gpu_ms,shadows,depth_pre,gbuffer,lighting,scene3d,half_fx,post_fx,game_ui,upscale_aa,present_hdr,copies_upld,barrier_gap,"
                    "passes,draws,triangles,barriers,barriers_all_cmd,feedback_copies,tex_uploads,fs_invocations,vs_invocations,ia_primitives\n");
    for (const FrameSample& h : history) {
        std::fprintf(f, "%llu,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%u,%u,%llu,%u,%u,%u,%u,%llu,%llu,%llu\n",
                     static_cast<unsigned long long>(h.frame_serial), h.total_gpu_ms,
                     h.cat_ms[0], h.cat_ms[1], h.cat_ms[2], h.cat_ms[3], h.cat_ms[4], h.cat_ms[5],
                     h.cat_ms[6], h.cat_ms[7], h.cat_ms[8], h.cat_ms[9], h.cat_ms[10], h.cat_ms[11],
                     h.render_passes, h.game_draws, static_cast<unsigned long long>(h.triangles),
                     h.barriers_total, h.barriers_all_cmd, h.feedback_copies, h.tex_uploads,
                     static_cast<unsigned long long>(h.fs_invocations), static_cast<unsigned long long>(h.vs_invocations),
                     static_cast<unsigned long long>(h.ia_primitives));
    }

    std::fclose(f);
#ifdef _WIN32
    std::printf("[GPU-PROFILER] saved report -> %ls\n", path.c_str());
#else
    std::printf("[GPU-PROFILER] saved report -> %s\n", path.c_str());
#endif
    std::fflush(stdout);
    if (out_display_path) {
        *out_display_path = std::string("logs/") + fname;
    }
    return true;
}

} // namespace runtime::gpu_profiler
