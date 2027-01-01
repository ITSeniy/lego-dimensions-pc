#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <span>

namespace cutscene_patch {
// Adapted from JonyGOi commit 0aeb8b9. Scan only file-backed executable
// segments supplied by the loader. Missing/ambiguous matches leave all bytes
// unchanged; a fixed 48 MiB scan could read unmapped/non-code regions.
inline bool Apply(std::span<const std::span<uint8_t>> segments) {
    constexpr std::array<uint8_t, 8> original{0x8A,0x83,0xE8,0,0,0,0x24,1};
    constexpr std::array<uint8_t, 8> patched{0xB0,1,0x90,0x90,0x90,0x90,0x90,0x90};
    uint8_t* found = nullptr;
    for (const auto code : segments) {
        for (size_t offset = 0; offset <= code.size() && original.size() <= code.size() - offset; ++offset) {
            if (std::memcmp(code.data() + offset, original.data(), original.size())) continue;
            if (found) return false;
            found = code.data() + offset;
        }
    }
    if (!found) return false;
    std::memcpy(found, patched.data(), patched.size());
    return true;
}

// Fixes a TT Games NuCutscene EDL (Edit Decision List) bug that drops in-engine
// cutscenes to 30 FPS at >30 FPS frame rates (both 60 FPS and Unlocked).
//
// In NuCutscene's EDL evaluator (eboot+0x00C71EF0 in CUSA01176):
//   xmm0 = clip.start_frame + (timeline_frame - timeline_start) * speed  (source frame)
//   xmm4 = clip.end_frame + 1.0f                                         (source end excl.)
//   xmm1 = timeline_end                                                  (timeline end excl.)
// To prevent interpolating past the end of a clip into cut-out frames on the final
// 1/30s frame of an EDL segment, the code intends to truncate xmm0 to an integer when
// source_frame > (clip.end_frame + 1.0f) - 1.0f, i.e. xmm4 - 1.0f. Instead, it computes:
//   vaddss xmm1, xmm1, [rip + disp32]   ; timeline_end + (-1.0f)  (BUG: xmm1 != xmm4!)
//   vucomiss xmm0, xmm1                 ; compares source_frame against timeline_end - 1
// Whenever earlier EDL cuts make source_frame > timeline_end - 1, every frame of the
// segment gets truncated via vcvttss2si (30 FPS stepping), then returns to smooth
// 60/120+ FPS whenever a later clip's timeline_end moves ahead of source_frame again.
//
// Patching the VEX.vvvv nibble of `vaddss xmm1, xmm1, [rip+disp32]` (0xC5 0xF2 0x58 0x0D)
// to `vaddss xmm1, xmm4, [rip+disp32]` (0xC5 0xDA 0x58 0x0D) restores the intended
// source-space comparison while preserving the 1-frame end-of-clip cut guard.
// Pattern-matched across executable segments with the 4-byte RIP disp32 wildcarded
// (and verified to point at -1.0f when in-segment) for US/EU region safety.
inline bool ApplyEdlSmoothnessFix(std::span<const std::span<uint8_t>> segments,
                                  uint64_t* patched_offset = nullptr,
                                  size_t* patched_segment = nullptr) {
    // c5 e2 5c c0              vsubss xmm0, xmm3, xmm0
    // c5 fa 59 c2              vmulss xmm0, xmm0, xmm2
    // c5 ca 58 c0              vaddss xmm0, xmm6, xmm0
    // c5 f2 58 0d ?? ?? ?? ??  vaddss xmm1, xmm1, dword ptr [rip + disp32]  (-1.0f)
    // 48 89 fb                 mov rbx, rdi
    // c5 f8 2e c1              vucomiss xmm0, xmm1
    // 76 0c                    jbe +12
    // c5 fa 2c c8              vcvttss2si ecx, xmm0
    // c5 f8 57 c0              vxorps xmm0, xmm0, xmm0
    // c5 fa 2a c1              vcvtsi2ss xmm0, xmm0, ecx
    constexpr std::array<uint8_t, 16> head{
        0xC5, 0xE2, 0x5C, 0xC0,
        0xC5, 0xFA, 0x59, 0xC2,
        0xC5, 0xCA, 0x58, 0xC0,
        0xC5, 0xF2, 0x58, 0x0D,
    };
    constexpr std::array<uint8_t, 21> tail{
        0x48, 0x89, 0xFB,
        0xC5, 0xF8, 0x2E, 0xC1,
        0x76, 0x0C,
        0xC5, 0xFA, 0x2C, 0xC8,
        0xC5, 0xF8, 0x57, 0xC0,
        0xC5, 0xFA, 0x2A, 0xC1,
    };
    constexpr size_t kDispOffset = head.size();
    constexpr size_t kTailOffset = head.size() + 4;
    constexpr size_t kTotalSize = kTailOffset + tail.size();
    constexpr size_t kPatchByteOffset = 13; // VEX byte 1: 0xF2 (vvvv=~xmm1) -> 0xDA (vvvv=~xmm4)
    constexpr uint32_t kNegOneBits = 0xBF800000u; // -1.0f

    uint8_t* found = nullptr;
    uint64_t found_off = 0;
    size_t found_seg = 0;
    for (size_t seg_idx = 0; seg_idx < segments.size(); ++seg_idx) {
        const auto code = segments[seg_idx];
        if (code.size() < kTotalSize) continue;
        for (size_t offset = 0; offset <= code.size() - kTotalSize; ++offset) {
            const uint8_t* p = code.data() + offset;
            if (p[0] != head[0] || std::memcmp(p, head.data(), head.size()) != 0) continue;
            if (std::memcmp(p + kTailOffset, tail.data(), tail.size()) != 0) continue;
            // Verify the RIP-relative operand points to -1.0f when inside this segment.
            int32_t disp = 0;
            std::memcpy(&disp, p + kDispOffset, sizeof(disp));
            const int64_t target = static_cast<int64_t>(offset + kTailOffset) + disp;
            if (target < 0 || static_cast<uint64_t>(target) + 4 > code.size()) continue;
            uint32_t val_bits = 0;
            std::memcpy(&val_bits, code.data() + target, sizeof(val_bits));
            if (val_bits != kNegOneBits) continue;
            if (found) return false; // ambiguous
            found = code.data() + offset;
            found_off = static_cast<uint64_t>(offset + kPatchByteOffset - 1); // start of vaddss
            found_seg = seg_idx;
        }
    }
    if (!found) return false;
    found[kPatchByteOffset] = 0xDA; // vaddss xmm1, xmm4, dword ptr [rip + disp32]
    if (patched_offset) *patched_offset = found_off;
    if (patched_segment) *patched_segment = found_seg;
    return true;
}
} // namespace cutscene_patch
