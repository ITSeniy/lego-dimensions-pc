#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "runtime/gpu_profiler.h"

namespace {

int g_failures = 0;

void Check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

bool Near(double a, double b, double eps = 1e-3) {
    return std::fabs(a - b) <= eps;
}

} // namespace

int main() {
    using namespace runtime::gpu_profiler;

    SetGpuInfo("Test GPU RX 9000", "1002:7550 v1.0.0", true, true);
    SetEnabled(true);
    Check(IsEnabled(), "SetEnabled(true) enables profiler");
    Reset();

    // 1. Push 10 balanced/pixel-bound frames with passes, shader shares, and pipeline statistics.
    for (u64 f = 1; f <= 10; ++f) {
        FrameSample s{};
        s.frame_serial = f;
        s.total_gpu_ms = 10.0;
        s.cat_ms[kCatShadows] = 1.5;
        s.cat_ms[kCatGBuffer] = 3.0;
        s.cat_ms[kCatLighting] = 2.5;
        s.cat_ms[kCatHalfFx] = 1.0;
        s.cat_ms[kCatUpscaleAa] = 1.0;
        s.cat_ms[kCatPresentHdr] = 0.5;
        s.cat_ms[kCatBarrierGap] = 0.5;
        s.render_passes = 24;
        s.game_draws = 800;
        s.triangles = 500000;
        s.unique_pairs = 40;
        s.pipeline_binds = 180;
        s.ds_allocs = 200;
        s.ds_hits = 600;
        s.barriers_total = 48;
        s.barriers_all_cmd = 48;
        s.layout_transitions = 47;
        s.render_w = 1920;
        s.render_h = 1080;
        s.swap_w = 2560;
        s.swap_h = 1440;
        s.has_pstats = true;
        s.ia_primitives = 500000;
        s.vs_invocations = 1200000;
        s.clip_invocations = 500000;
        s.clip_primitives = 300000;
        s.fs_invocations = 6220800; // 3.0x overdraw at 1080p

        PassSample gbuf{};
        gbuf.pass_index = 0;
        gbuf.category = kCatGBuffer;
        gbuf.width = 1920;
        gbuf.height = 1080;
        gbuf.vk_format = 97; // RGBA16F
        gbuf.color_count = 3;
        gbuf.has_depth = true;
        gbuf.dominant_pair = 0x1111222233334444ull;
        gbuf.unique_pairs = 2;
        gbuf.draws = 400;
        gbuf.vertices = 900000;
        gbuf.triangles = 300000;
        gbuf.gpu_ms = 3.0;
        gbuf.has_pstats = true;
        gbuf.fs_invocations = 4147200; // 2.0x overdraw
        gbuf.pair_share_count = 2;
        gbuf.pair_shares[0] = {0x1111222233334444ull, 300, 700000, 230000};
        gbuf.pair_shares[1] = {0x5555666677778888ull, 100, 200000, 70000};
        s.passes.push_back(gbuf);

        PassSample light{};
        light.pass_index = 1;
        light.category = kCatLighting;
        light.width = 1920;
        light.height = 1080;
        light.vk_format = 97;
        light.color_count = 1;
        light.has_depth = true;
        light.dominant_pair = 0xAAAABBBBCCCCDDDDull;
        light.unique_pairs = 1;
        light.draws = 1;
        light.vertices = 3;
        light.triangles = 1;
        light.gpu_ms = 2.5;
        light.has_pstats = true;
        light.fs_invocations = 2073600; // 1.0x
        light.pair_share_count = 1;
        light.pair_shares[0] = {0xAAAABBBBCCCCDDDDull, 1, 3, 1};
        s.passes.push_back(light);

        PushFrame(std::move(s));
    }

    Snapshot snap = GetSnapshot();
    Check(snap.total_frames == 10, "total_frames == 10");
    Check(Near(snap.avg_gpu_ms, 10.0), "avg_gpu_ms == 10.0");
    Check(Near(snap.avg_scene_overdraw, 2.0, 0.01), "3D scene overdraw == 2.0x (excludes fullscreen lighting)");
    Check(Near(snap.avg_screen_overdraw, 3.0, 0.01), "total screen passes == 3.0x");
    Check(Near(snap.avg_clip_cull_pct, 40.0, 0.1), "clip cull == 40%");
    Check(snap.bottleneck == Bottleneck::kPixelShader, "pixel/shader bottleneck detected");
    Check(snap.top_pass_count == 2, "top_pass_count == 2");
    Check(snap.top_passes[0].category == kCatGBuffer && Near(snap.top_passes[0].avg_ms, 3.0), "top pass #0 is G-Buffer 3.0ms");
    Check(Near(snap.top_passes[0].avg_overdraw, 2.0, 0.01), "top pass #0 overdraw == 2.0x");
    Check(snap.top_shader_count == 3, "top_shader_count == 3");
    Check(snap.top_shaders[0].pair_key == 0xAAAABBBBCCCCDDDDull && snap.top_shaders[0].mostly_exact,
          "single-pair lighting shader is #1 and marked exact");
    Check(snap.top_shaders[1].pair_key == 0x1111222233334444ull && !snap.top_shaders[1].mostly_exact,
          "multi-pair gbuffer shader is marked estimated");

    // 2. Test Barrier Churn bottleneck classification
    Reset();
    for (u64 f = 1; f <= 5; ++f) {
        FrameSample s{};
        s.frame_serial = f;
        s.total_gpu_ms = 10.0;
        s.cat_ms[kCatBarrierGap] = 2.5; // 25% barrier gap
        s.cat_ms[kCatGBuffer] = 7.5;
        s.barriers_total = 160;
        s.barriers_all_cmd = 150;
        s.render_passes = 80;
        PushFrame(std::move(s));
    }
    snap = GetSnapshot();
    Check(snap.bottleneck == Bottleneck::kBarrierChurn, "barrier churn bottleneck detected");

    // 3. Test SaveReport creates a non-empty file
    std::string report_rel;
    const bool saved = SaveReport(&report_rel);
    Check(saved && !report_rel.empty(), "SaveReport succeeds");

    SetEnabled(false);
    Check(!IsEnabled(), "SetEnabled(false) disables profiler");

    if (g_failures == 0) {
        std::printf("gpu_profiler_test: ALL PASSED\n");
        return 0;
    }
    return 1;
}
