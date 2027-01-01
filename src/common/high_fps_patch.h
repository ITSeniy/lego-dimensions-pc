#pragma once

#include <algorithm>
#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace high_fps_patch {

// Writable scratch buffer for x86-64 trampoline thunks placed within +/-2 GiB of
// the executable image. The caller is responsible for changing page permissions
// to RX and flushing the instruction cache once all patches have been emitted.
struct TrampolinePool {
    uint8_t* base = nullptr;
    size_t capacity = 0;
    size_t used = 0;

    uint8_t* Alloc(size_t bytes, size_t align = 16) {
        if (!base) return nullptr;
        const size_t aligned = (used + (align - 1)) & ~(align - 1);
        if (aligned > capacity || bytes > capacity - aligned) return nullptr;
        uint8_t* ptr = base + aligned;
        used = aligned + bytes;
        return ptr;
    }
};

struct PatchSite {
    size_t segment = 0;
    uint64_t offset = 0;
};

struct DtEmaResult {
    size_t count = 0;
    std::array<PatchSite, 2> sites{};
};

struct DynoOptions {
    bool contact_bias = true;
    bool joint_bias = true;
    bool soft_bias = true;
    bool min_dt_floor = true;
};

struct DynoResult {
    bool contact_bias = false;
    bool joint_bias = false;
    bool soft_bias = false;
    bool min_dt_floor = false;
    PatchSite contact_site{};
    PatchSite joint_site{};
    PatchSite soft_site{};
    PatchSite min_dt_site{};

    bool any() const { return contact_bias || joint_bias || soft_bias || min_dt_floor; }
};

namespace detail {

inline bool CanRel32(const uint8_t* from, const uint8_t* to) {
    const int64_t delta = static_cast<int64_t>(reinterpret_cast<intptr_t>(to)) -
                          static_cast<int64_t>(reinterpret_cast<intptr_t>(from + 5));
    return delta >= INT32_MIN && delta <= INT32_MAX;
}

inline void WriteRel32Jump(uint8_t* from, const uint8_t* to) {
    from[0] = 0xE9;
    const int32_t delta = static_cast<int32_t>(
        static_cast<int64_t>(reinterpret_cast<intptr_t>(to)) -
        static_cast<int64_t>(reinterpret_cast<intptr_t>(from + 5)));
    std::memcpy(from + 1, &delta, sizeof(delta));
}

inline bool CheckRipFloatConst(std::span<const uint8_t> seg, size_t disp_offset, size_t next_ip_offset,
                               uint32_t expected_bits) {
    if (disp_offset + 4 > seg.size()) return false;
    int32_t disp = 0;
    std::memcpy(&disp, seg.data() + disp_offset, sizeof(disp));
    const int64_t target = static_cast<int64_t>(next_ip_offset) + disp;
    if (target < 0 || static_cast<uint64_t>(target) + 4 > seg.size()) return false;
    uint32_t bits = 0;
    std::memcpy(&bits, seg.data() + target, sizeof(bits));
    return bits == expected_bits;
}

inline void WriteU32(uint8_t* dst, uint32_t val) {
    std::memcpy(dst, &val, sizeof(val));
}

// Find a unique exact byte sequence across executable segments.
// Returns nullptr if 0 or >1 matches are found.
template <size_t N>
uint8_t* FindUniqueExact(std::span<const std::span<uint8_t>> segments, const std::array<uint8_t, N>& pat,
                         PatchSite* out_site) {
    uint8_t* found = nullptr;
    PatchSite site{};
    for (size_t seg_idx = 0; seg_idx < segments.size(); ++seg_idx) {
        const auto seg = segments[seg_idx];
        if (seg.size() < N) continue;
        for (size_t off = 0; off <= seg.size() - N; ++off) {
            if (seg[off] != pat[0] || std::memcmp(seg.data() + off, pat.data(), N) != 0) continue;
            if (found) return nullptr;
            found = seg.data() + off;
            site = {seg_idx, static_cast<uint64_t>(off)};
        }
    }
    if (found && out_site) *out_site = site;
    return found;
}

} // namespace detail

// -----------------------------------------------------------------------------
// Fix #2: Main-loop EMA dt smoothing (CUSA01176 eboot+0x00c8cb59 & 0x00c8d208)
// -----------------------------------------------------------------------------
// TT Games smooths frame delta time with a per-frame (unscaled) 0.2 EMA:
//   if (scaled_dt <= 0.1f)
//       smoothed_dt += (scaled_dt - smoothed_dt) * 0.2f;
//   else
//       smoothed_dt = scaled_dt;
// Two problems at 60+/Unlocked FPS:
//   1. The EMA time constant depends on frame rate (5 frames = 167 ms at 30 FPS
//      vs 83 ms at 60 FPS vs 20 ms at 240 FPS).
//   2. After a hitch where scaled_dt hits the 0.1f clamp, smoothed_dt snaps to
//      0.1f and then decays slowly back toward real dt over ~10-20 subsequent
//      frames, injecting ~0.35s of phantom time into game/cutscene timers.
// NOP-ing the `jbe +11` (76 0B -> 90 90) makes smoothed_dt track scaled_dt
// directly (which is already clamped to <= 0.1f upstream). Both inlined copies
// in the main loop are patched atomically (accepts 1 or 2 valid matches).
inline bool ApplyDtEmaFix(std::span<const std::span<uint8_t>> segments, DtEmaResult* out = nullptr) {
    // +00 (8): c5 f8 2e 05 ?? ?? ?? ??        vucomiss xmm0, [rip+disp32] (0.1f)
    // +08 (2): 76 0b                          jbe +11  <-- PATCH -> 90 90
    // +10 (9): c4 c1 7a 11 85 98 05 00 00     vmovss [r13+0x598], xmm0
    // +19 (2): eb 22                          jmp +34
    // +21 (9): c4 c1 7a 10 8d 98 05 00 00     vmovss xmm1, [r13+0x598]
    // +30 (4): c5 fa 5c d1                    vsubss xmm2, xmm0, xmm1
    // +34 (8): c5 ea 59 15 ?? ?? ?? ??        vmulss xmm2, xmm2, [rip+disp32] (0.2f)
    // +42 (4): c5 f2 58 ca                    vaddss xmm1, xmm1, xmm2
    // +46 (9): c4 c1 7a 11 8d 98 05 00 00     vmovss [r13+0x598], xmm1
    constexpr std::array<uint8_t, 4> kHead{0xC5, 0xF8, 0x2E, 0x05};
    constexpr std::array<uint8_t, 30> kMid{
        0x76, 0x0B,
        0xC4, 0xC1, 0x7A, 0x11, 0x85, 0x98, 0x05, 0x00, 0x00,
        0xEB, 0x22,
        0xC4, 0xC1, 0x7A, 0x10, 0x8D, 0x98, 0x05, 0x00, 0x00,
        0xC5, 0xFA, 0x5C, 0xD1,
        0xC5, 0xEA, 0x59, 0x15,
    };
    constexpr std::array<uint8_t, 13> kTail{
        0xC5, 0xF2, 0x58, 0xCA,
        0xC4, 0xC1, 0x7A, 0x11, 0x8D, 0x98, 0x05, 0x00, 0x00,
    };
    constexpr size_t kDisp1Off = 4;
    constexpr size_t kMidOff = 8;
    constexpr size_t kDisp2Off = kMidOff + kMid.size(); // 38
    constexpr size_t kTailOff = kDisp2Off + 4;          // 42
    constexpr size_t kTotalSize = kTailOff + kTail.size(); // 55
    constexpr uint32_t kPointOneBits = 0x3DCCCCCDu; // 0.1f
    constexpr uint32_t kPointTwoBits = 0x3E4CCCCDu; // 0.2f

    std::array<uint8_t*, 2> found{};
    std::array<PatchSite, 2> sites{};
    size_t count = 0;

    for (size_t seg_idx = 0; seg_idx < segments.size(); ++seg_idx) {
        const auto seg = segments[seg_idx];
        if (seg.size() < kTotalSize) continue;
        for (size_t off = 0; off <= seg.size() - kTotalSize; ++off) {
            const uint8_t* p = seg.data() + off;
            if (p[0] != kHead[0] || std::memcmp(p, kHead.data(), kHead.size()) != 0) continue;
            if (std::memcmp(p + kMidOff, kMid.data(), kMid.size()) != 0) continue;
            if (std::memcmp(p + kTailOff, kTail.data(), kTail.size()) != 0) continue;
            if (!detail::CheckRipFloatConst(seg, off + kDisp1Off, off + kMidOff, kPointOneBits)) continue;
            if (!detail::CheckRipFloatConst(seg, off + kDisp2Off, off + kTailOff, kPointTwoBits)) continue;
            if (count >= found.size()) return false; // >2 matches: unexpected/ambiguous
            found[count] = seg.data() + off + kMidOff;
            sites[count] = {seg_idx, static_cast<uint64_t>(off + kMidOff)};
            ++count;
        }
    }
    if (count == 0) return false;
    for (size_t i = 0; i < count; ++i) {
        found[i][0] = 0x90;
        found[i][1] = 0x90;
    }
    if (out) {
        out->count = count;
        out->sites = sites;
    }
    return true;
}

// -----------------------------------------------------------------------------
// Fix #3: Dyno physics solver stability at 60+/Unlocked FPS
// -----------------------------------------------------------------------------
// TT Games' Dyno solver computes Baumgarte position-error bias velocity as:
//   bias_vel = erp * penetration_error * inv_dt
//   rhs      = (bias_vel - J * v) * inv_dt
// At 30 FPS (inv_dt = 30), the quadratic inv_dt^2 term is bounded, so pushed
// crates and jointed bodies resolve penetration smoothly. At 60/120/240 FPS,
// inv_dt^2 grows 4x/16x/64x, injecting huge corrective impulses that pop crates
// through walls or destabilize joints.
//
// Capping ONLY the Baumgarte penetration-error bias_vel factor to min(inv_dt, 30.0f)
// while keeping the real inv_dt for:
//   - the outer velocity-to-force conversion `(bias_vel - J*v) * inv_dt`,
//   - speculative separated contacts (`lo >= 0` and `bias <= 0`, where `bias = -gap`
//     must be divided by real `dt` or moving crates/statues get braked to `30 / FPS`),
//   - friction/surface-velocity rows (`row[+0xA0] != nullptr`, where `bias = v_surf * dt`),
//   - soft/spring rows (`CFM = row[+0xA8] != 0`, where `ERP` already scales with `dt`),
// preserves exact bit-for-bit behavior at <=30 FPS, keeps full crate push speed at
// 60+/Unlocked FPS, and prevents penetration spikes from clipping crates through rails.
//
// In addition, DynoWorld::Update zeroes dt whenever dt < 0.001f (1000 FPS),
// freezing physics completely on fast GPUs in Unlocked mode. Lowering that
// floor to 0.0001f (10,000 FPS) keeps the zero/negative-dt divide-by-zero guard
// while preventing high-FPS physics freezes.
inline DynoResult ApplyDynoHighFpsFix(std::span<const std::span<uint8_t>> segments, TrampolinePool& pool,
                                      DynoOptions opts = {}) {
    constexpr uint32_t kThirtyFloatBits = 0x41F00000u;     // 30.0f
    constexpr uint32_t kPointOneBits = 0x3DCCCCCDu;        // 0.1f
    constexpr uint32_t kOneMsBits = 0x3A83126Fu;           // 0.001f
    constexpr uint32_t kZeroPointOneMsBits = 0x38D1B717u;  // 0.0001f

    DynoResult result{};

    // --- 3A: Contact/Joint row Baumgarte bias (CUSA01176 eboot+0x01eb890d) ---
    // +00 (6): c5 fa 11 4c 30 80  vmovss [rax+rsi-0x80], xmm1
    // +06 (6): c5 fa 59 4c 30 d8  vmulss xmm1, xmm0, [rax+rsi-0x28]  <-- PATCH (6B)
    // +12 (6): c5 fa 11 4c 30 d8  vmovss [rax+rsi-0x28], xmm1        <-- RETURN
    // +18 (4): c5 f2 5c cf        vsubss xmm1, xmm1, xmm7
    // +22 (4): c5 f2 59 c8        vmulss xmm1, xmm1, xmm0
    // +26 (6): c5 fa 11 4c 30 d4  vmovss [rax+rsi-0x2c], xmm1
    // Row layout (rsi = row_offset + 0xAC):
    //   [rax+rsi-0x0c] = row+0xA0 (friction normal-row ptr: non-null => surface_vel*dt)
    //   [rax+rsi-0x04] = row+0xA8 (CFM: non-zero => spring ERP already scaled by dt)
    //   [rax+rsi-0xa0] = row+0x0C (lo limit: <0 => bilateral joint, >=0 => unilateral contact)
    //   [rax+rsi-0x28] = row+0x84 (bias: for unilateral contacts, >0 = penetration, <=0 = speculative gap)
    if (opts.contact_bias) {
        constexpr std::array<uint8_t, 32> kPat{
            0xC5, 0xFA, 0x11, 0x4C, 0x30, 0x80,
            0xC5, 0xFA, 0x59, 0x4C, 0x30, 0xD8,
            0xC5, 0xFA, 0x11, 0x4C, 0x30, 0xD8,
            0xC5, 0xF2, 0x5C, 0xCF,
            0xC5, 0xF2, 0x59, 0xC8,
            0xC5, 0xFA, 0x11, 0x4C, 0x30, 0xD4,
        };
        PatchSite site{};
        if (uint8_t* match = detail::FindUniqueExact(segments, kPat, &site)) {
            uint8_t* patch_at = match + 6;
            const uint8_t* ret_at = match + 12;
            const size_t saved_used = pool.used;
            if (uint8_t* thunk = pool.Alloc(72, 16)) {
                if (detail::CanRel32(patch_at, thunk) &&
                    detail::CanRel32(thunk + 49, ret_at) &&
                    detail::CanRel32(thunk + 60, ret_at)) {
                    // +00 (6): cmp  qword ptr [rax + rsi - 0x0c], 0          ; friction row?
                    // +06 (2): jne  +0x2e (-> +54 use_full)
                    // +08 (8): test dword ptr [rax + rsi - 0x04], 0x7fffffff ; soft/spring CFM != 0?
                    // +16 (2): jne  +0x24 (-> +54 use_full)
                    // +18 (8): cmp  dword ptr [rax + rsi - 0xa0], 0          ; bilateral joint (lo < 0)?
                    // +26 (2): jl   +0x07 (-> +35 use_capped)
                    // +28 (5): cmp  dword ptr [rax + rsi - 0x28], 0          ; unilateral speculative gap (bias <= 0)?
                    // +33 (2): jle  +0x13 (-> +54 use_full)
                    // +35 (8): vminss xmm1, xmm0, dword ptr [rip + 0x19]     ; -> +68 (30.0f)
                    // +43 (6): vmulss xmm1, xmm1, dword ptr [rax + rsi - 0x28]
                    // +49 (5): jmp  ret_at
                    // +54 (6): vmulss xmm1, xmm0, dword ptr [rax + rsi - 0x28]
                    // +60 (5): jmp  ret_at
                    // +65 (3): int3 pad
                    // +68 (4): float 30.0f
                    constexpr std::array<uint8_t, 49> kCappedPart{
                        0x48, 0x83, 0x7C, 0x30, 0xF4, 0x00,
                        0x75, 0x2E,
                        0xF7, 0x44, 0x30, 0xFC, 0xFF, 0xFF, 0xFF, 0x7F,
                        0x75, 0x24,
                        0x83, 0xBC, 0x30, 0x60, 0xFF, 0xFF, 0xFF, 0x00,
                        0x7C, 0x07,
                        0x83, 0x7C, 0x30, 0xD8, 0x00,
                        0x7E, 0x13,
                        0xC5, 0xFA, 0x5D, 0x0D, 0x19, 0x00, 0x00, 0x00,
                        0xC5, 0xF2, 0x59, 0x4C, 0x30, 0xD8,
                    };
                    constexpr std::array<uint8_t, 6> kFullPart{
                        0xC5, 0xFA, 0x59, 0x4C, 0x30, 0xD8,
                    };
                    std::memcpy(thunk, kCappedPart.data(), kCappedPart.size());
                    detail::WriteRel32Jump(thunk + 49, ret_at);
                    std::memcpy(thunk + 54, kFullPart.data(), kFullPart.size());
                    detail::WriteRel32Jump(thunk + 60, ret_at);
                    thunk[65] = thunk[66] = thunk[67] = 0xCC;
                    detail::WriteU32(thunk + 68, kThirtyFloatBits);
                    detail::WriteRel32Jump(patch_at, thunk);
                    patch_at[5] = 0x90;
                    result.contact_bias = true;
                    result.contact_site = {site.segment, site.offset + 6};
                } else {
                    pool.used = saved_used;
                }
            }
        }
    }

    // --- 3B: Particle/Cloth-to-RigidBody Baumgarte bias (CUSA01176 eboot+0x01eb8d05) ---
    // +00 (5): c5 fa 10 4d 98           vmovss xmm1, [rbp-0x68]
    // +05 (8): c5 f2 59 83 bc 00 00 00  vmulss xmm0, xmm1, [rbx+0xbc]  <-- PATCH (8B)
    // +13 (4): c5 fa 5c c3              vsubss xmm0, xmm0, xmm3        <-- RETURN
    // +17 (4): c5 fa 59 c1              vmulss xmm0, xmm0, xmm1
    // +21 (8): c5 fa 11 83 b8 00 00 00  vmovss [rbx+0xb8], xmm0
    // Only cap positive penetration bias (`[rbx+0xbc] > 0`); keep full `inv_dt` for
    // negative speculative contact gaps (`0x01eba0ac`).
    if (opts.joint_bias) {
        constexpr std::array<uint8_t, 29> kPat{
            0xC5, 0xFA, 0x10, 0x4D, 0x98,
            0xC5, 0xF2, 0x59, 0x83, 0xBC, 0x00, 0x00, 0x00,
            0xC5, 0xFA, 0x5C, 0xC3,
            0xC5, 0xFA, 0x59, 0xC1,
            0xC5, 0xFA, 0x11, 0x83, 0xB8, 0x00, 0x00, 0x00,
        };
        PatchSite site{};
        if (uint8_t* match = detail::FindUniqueExact(segments, kPat, &site)) {
            uint8_t* patch_at = match + 5;
            const uint8_t* ret_at = match + 13;
            const size_t saved_used = pool.used;
            if (uint8_t* thunk = pool.Alloc(48, 16)) {
                if (detail::CanRel32(patch_at, thunk) &&
                    detail::CanRel32(thunk + 25, ret_at) &&
                    detail::CanRel32(thunk + 38, ret_at)) {
                    // +00 (7): cmp  dword ptr [rbx + 0xbc], 0
                    // +07 (2): jle  +0x15 (-> +30 use_full)
                    // +09 (8): vminss xmm0, xmm1, dword ptr [rip + 0x1b] -> +44 (30.0f)
                    // +17 (8): vmulss xmm0, xmm0, dword ptr [rbx + 0xbc]
                    // +25 (5): jmp  ret_at
                    // +30 (8): vmulss xmm0, xmm1, dword ptr [rbx + 0xbc]
                    // +38 (5): jmp  ret_at
                    // +43 (1): int3 pad
                    // +44 (4): float 30.0f
                    constexpr std::array<uint8_t, 25> kCappedPart{
                        0x83, 0xBB, 0xBC, 0x00, 0x00, 0x00, 0x00,
                        0x7E, 0x15,
                        0xC5, 0xF2, 0x5D, 0x05, 0x1B, 0x00, 0x00, 0x00,
                        0xC5, 0xFA, 0x59, 0x83, 0xBC, 0x00, 0x00, 0x00,
                    };
                    constexpr std::array<uint8_t, 8> kFullPart{
                        0xC5, 0xF2, 0x59, 0x83, 0xBC, 0x00, 0x00, 0x00,
                    };
                    std::memcpy(thunk, kCappedPart.data(), kCappedPart.size());
                    detail::WriteRel32Jump(thunk + 25, ret_at);
                    std::memcpy(thunk + 30, kFullPart.data(), kFullPart.size());
                    detail::WriteRel32Jump(thunk + 38, ret_at);
                    thunk[43] = 0xCC;
                    detail::WriteU32(thunk + 44, kThirtyFloatBits);
                    detail::WriteRel32Jump(patch_at, thunk);
                    patch_at[5] = patch_at[6] = patch_at[7] = 0x90;
                    result.joint_bias = true;
                    result.joint_site = {site.segment, site.offset + 5};
                } else {
                    pool.used = saved_used;
                }
            }
        }
    }

    // --- 3D: Soft/limit constraint Baumgarte bias (CUSA01176 eboot+0x01eb8efc) ---
    // +00 (4): c5 ea 5c d3       vsubss xmm2, xmm2, xmm3
    // +04 (4): c5 f2 59 c8       vmulss xmm1, xmm1, xmm0   <-- PATCH (8B = +04..+11)
    // +08 (4): c5 f2 5c ca       vsubss xmm1, xmm1, xmm2
    // +12 (4): c5 f2 59 c8       vmulss xmm1, xmm1, xmm0   <-- RETURN
    // +16 (5): c5 fa 11 48 28    vmovss [rax+0x28], xmm1
    // Note: xmm3 is dead right after +00 (`vsubss xmm2, xmm2, xmm3`) and overwritten
    // unconditionally right after +16 (`vmulss xmm3, xmm1, xmm5`).
    if (opts.soft_bias) {
        constexpr std::array<uint8_t, 21> kPat{
            0xC5, 0xEA, 0x5C, 0xD3,
            0xC5, 0xF2, 0x59, 0xC8,
            0xC5, 0xF2, 0x5C, 0xCA,
            0xC5, 0xF2, 0x59, 0xC8,
            0xC5, 0xFA, 0x11, 0x48, 0x28,
        };
        PatchSite site{};
        if (uint8_t* match = detail::FindUniqueExact(segments, kPat, &site)) {
            uint8_t* patch_at = match + 4;
            const uint8_t* ret_at = match + 12;
            const size_t saved_used = pool.used;
            if (uint8_t* thunk = pool.Alloc(28, 16)) {
                if (detail::CanRel32(patch_at, thunk) && detail::CanRel32(thunk + 16, ret_at)) {
                    // +00 (8): vminss xmm3, xmm0, dword ptr [rip + 16] -> +24 (30.0f)
                    // +08 (4): vmulss xmm1, xmm1, xmm3
                    // +12 (4): vsubss xmm1, xmm1, xmm2
                    // +16 (5): jmp ret_at
                    // +21 (3): int3 pad
                    // +24 (4): float 30.0f
                    constexpr std::array<uint8_t, 16> kCode{
                        0xC5, 0xFA, 0x5D, 0x1D, 0x10, 0x00, 0x00, 0x00,
                        0xC5, 0xF2, 0x59, 0xCB,
                        0xC5, 0xF2, 0x5C, 0xCA,
                    };
                    std::memcpy(thunk, kCode.data(), kCode.size());
                    detail::WriteRel32Jump(thunk + 16, ret_at);
                    thunk[21] = thunk[22] = thunk[23] = 0xCC;
                    detail::WriteU32(thunk + 24, kThirtyFloatBits);
                    detail::WriteRel32Jump(patch_at, thunk);
                    patch_at[5] = patch_at[6] = patch_at[7] = 0x90;
                    result.soft_bias = true;
                    result.soft_site = {site.segment, site.offset + 4};
                } else {
                    pool.used = saved_used;
                }
            }
        }
    }

    // --- 3C: DynoWorld::Update min-dt zeroing floor (CUSA01176 eboot+0x01ea90dd) ---
    // +00 (8): c5 fa 10 0d ?? ?? ?? ??  vmovss xmm1, [rip+disp32] (0.1f)
    // +08 (4): c5 f8 2e c1              vucomiss xmm0, xmm1
    // +12 (2): 77 16                    ja +22
    // +14 (8): c5 fa 10 0d ?? ?? ?? ??  vmovss xmm1, [rip+disp32] (0.001f) <-- PATCH (8B)
    // +22 (4): c5 f8 2e c8              vucomiss xmm1, xmm0                <-- RETURN
    // +26 (4): c5 f8 28 c8              vmovaps xmm1, xmm0
    // +30 (2): 76 04                    jbe +4
    // +32 (4): c5 f0 57 c9              vxorps xmm1, xmm1, xmm1
    // +36 (5): c5 fa 11 4d ac           vmovss [rbp-0x54], xmm1
    if (opts.min_dt_floor) {
        constexpr std::array<uint8_t, 4> kHead{0xC5, 0xFA, 0x10, 0x0D};
        constexpr std::array<uint8_t, 10> kMid{
            0xC5, 0xF8, 0x2E, 0xC1,
            0x77, 0x16,
            0xC5, 0xFA, 0x10, 0x0D,
        };
        constexpr std::array<uint8_t, 19> kTail{
            0xC5, 0xF8, 0x2E, 0xC8,
            0xC5, 0xF8, 0x28, 0xC8,
            0x76, 0x04,
            0xC5, 0xF0, 0x57, 0xC9,
            0xC5, 0xFA, 0x11, 0x4D, 0xAC,
        };
        constexpr size_t kDisp1Off = 4;
        constexpr size_t kMidOff = 8;
        constexpr size_t kDisp2Off = kMidOff + kMid.size(); // 18
        constexpr size_t kTailOff = kDisp2Off + 4;          // 22
        constexpr size_t kTotalSize = kTailOff + kTail.size(); // 41

        uint8_t* found = nullptr;
        PatchSite site{};
        bool ambiguous = false;
        for (size_t seg_idx = 0; seg_idx < segments.size() && !ambiguous; ++seg_idx) {
            const auto seg = segments[seg_idx];
            if (seg.size() < kTotalSize) continue;
            for (size_t off = 0; off <= seg.size() - kTotalSize; ++off) {
                const uint8_t* p = seg.data() + off;
                if (p[0] != kHead[0] || std::memcmp(p, kHead.data(), kHead.size()) != 0) continue;
                if (std::memcmp(p + kMidOff, kMid.data(), kMid.size()) != 0) continue;
                if (std::memcmp(p + kTailOff, kTail.data(), kTail.size()) != 0) continue;
                if (!detail::CheckRipFloatConst(seg, off + kDisp1Off, off + kMidOff, kPointOneBits)) continue;
                if (!detail::CheckRipFloatConst(seg, off + kDisp2Off, off + kTailOff, kOneMsBits)) continue;
                if (found) {
                    ambiguous = true;
                    break;
                }
                found = seg.data() + off;
                site = {seg_idx, static_cast<uint64_t>(off + 14)};
            }
        }
        if (found && !ambiguous) {
            uint8_t* patch_at = found + 14;
            const uint8_t* ret_at = found + 22;
            const size_t saved_used = pool.used;
            if (uint8_t* thunk = pool.Alloc(20, 16)) {
                if (detail::CanRel32(patch_at, thunk) && detail::CanRel32(thunk + 8, ret_at)) {
                    // +00 (8): vmovss xmm1, dword ptr [rip + 8] -> +16 (0.0001f)
                    // +08 (5): jmp ret_at
                    // +13 (3): int3 pad
                    // +16 (4): float 0.0001f
                    constexpr std::array<uint8_t, 8> kCode{
                        0xC5, 0xFA, 0x10, 0x0D, 0x08, 0x00, 0x00, 0x00,
                    };
                    std::memcpy(thunk, kCode.data(), kCode.size());
                    detail::WriteRel32Jump(thunk + 8, ret_at);
                    thunk[13] = thunk[14] = thunk[15] = 0xCC;
                    detail::WriteU32(thunk + 16, kZeroPointOneMsBits);
                    detail::WriteRel32Jump(patch_at, thunk);
                    patch_at[5] = patch_at[6] = patch_at[7] = 0x90;
                    result.min_dt_floor = true;
                    result.min_dt_site = site;
                } else {
                    pool.used = saved_used;
                }
            }
        }
    }

    return result;
}

// -----------------------------------------------------------------------------
// Fix #4: MechInputButtonMashAddOn::Update per-frame decay (CUSA01176 0x00ecb04b)
// -----------------------------------------------------------------------------
// Button-mash QTEs (pushables, super-strength pulls, obstacle mashes) subtract
// a raw per-frame decay constant `[r12 + 0xe8]` from progress `[r12 + 0x108]`
// without multiplying by `dt`:
//   progress -= decay;   // 2x faster drain at 60 FPS, 4x at 120 FPS!
// Scaling the decay by `min(dt * 30.0f, 1.0f)` restores exact 30 FPS mash
// difficulty at 60+/Unlocked FPS (and prevents >1x drain on frame hitches).
// The stack displacement of `dt` (`[rbp + disp8]`) is read directly from the
// nearby `vsubss xmm1, xmm1, [rbp + disp8]` instruction for region safety.
inline bool ApplyButtonMashFix(std::span<const std::span<uint8_t>> segments, TrampolinePool& pool,
                               PatchSite* out_site = nullptr) {
    // +00 (10): c4 c1 7a 5c 84 24 e8 00 00 00  vsubss xmm0, xmm0, [r12+0xe8]  <-- PATCH (10B)
    // +10 (10): c4 c1 7a 11 84 24 08 01 00 00  vmovss [r12+0x108], xmm0       <-- RETURN
    // +20 (3):  83 fb 01                       cmp ebx, 1
    // +23 (2):  75 47                          jne +0x47
    // +25 (3):  45 84 ff                       test r15b, r15b
    // +28 (2):  75 35                          jne +0x35
    // +30 (10): c4 c1 7a 10 8c 24 d4 00 00 00  vmovss xmm1, [r12+0xd4]
    // +40 (4):  c5 f8 57 c0                    vxorps xmm0, xmm0, xmm0
    // +44 (4):  c5 f8 2e c8                    vucomiss xmm1, xmm0
    // +48 (2):  76 2e                          jbe +0x2e
    // +50 (4):  c5 f2 5c 4d                    vsubss xmm1, xmm1, [rbp + disp8] (dt)
    // +54 (1):  ??                             disp8 (0xc4 == -0x3c in CUSA01176)
    constexpr std::array<uint8_t, 54> kHead{
        0xC4, 0xC1, 0x7A, 0x5C, 0x84, 0x24, 0xE8, 0x00, 0x00, 0x00,
        0xC4, 0xC1, 0x7A, 0x11, 0x84, 0x24, 0x08, 0x01, 0x00, 0x00,
        0x83, 0xFB, 0x01,
        0x75, 0x47,
        0x45, 0x84, 0xFF,
        0x75, 0x35,
        0xC4, 0xC1, 0x7A, 0x10, 0x8C, 0x24, 0xD4, 0x00, 0x00, 0x00,
        0xC5, 0xF8, 0x57, 0xC0,
        0xC5, 0xF8, 0x2E, 0xC8,
        0x76, 0x2E,
        0xC5, 0xF2, 0x5C, 0x4D,
    };
    constexpr size_t kTotalSize = kHead.size() + 1;
    constexpr uint32_t kThirtyFloatBits = 0x41F00000u; // 30.0f
    constexpr uint32_t kOneFloatBits = 0x3F800000u;    // 1.0f

    uint8_t* found = nullptr;
    PatchSite site{};
    for (size_t seg_idx = 0; seg_idx < segments.size(); ++seg_idx) {
        const auto seg = segments[seg_idx];
        if (seg.size() < kTotalSize) continue;
        for (size_t off = 0; off <= seg.size() - kTotalSize; ++off) {
            const uint8_t* p = seg.data() + off;
            if (p[0] != kHead[0] || std::memcmp(p, kHead.data(), kHead.size()) != 0) continue;
            if (found) return false; // ambiguous
            found = seg.data() + off;
            site = {seg_idx, static_cast<uint64_t>(off)};
        }
    }
    if (!found) return false;

    const uint8_t dt_disp8 = found[kHead.size()];
    uint8_t* patch_at = found;
    const uint8_t* ret_at = found + 10;
    const size_t saved_used = pool.used;
    uint8_t* thunk = pool.Alloc(48, 16);
    if (!thunk) return false;
    if (!detail::CanRel32(patch_at, thunk) || !detail::CanRel32(thunk + 35, ret_at)) {
        pool.used = saved_used;
        return false;
    }

    // xmm1 is provably dead after `vmovss [r12+0x108], xmm0` on every outgoing path.
    // +00 (5):  vmovss xmm1, dword ptr [rbp + dt_disp8]
    // +05 (8):  vmulss xmm1, xmm1, dword ptr [rip + 27] -> +40 (30.0f)
    // +13 (8):  vminss xmm1, xmm1, dword ptr [rip + 23] -> +44 (1.0f)
    // +21 (10): vmulss xmm1, xmm1, dword ptr [r12 + 0xe8]
    // +31 (4):  vsubss xmm0, xmm0, xmm1
    // +35 (5):  jmp ret_at
    // +40 (4):  float 30.0f
    // +44 (4):  float 1.0f
    const std::array<uint8_t, 35> kCode{
        0xC5, 0xFA, 0x10, 0x4D, dt_disp8,
        0xC5, 0xF2, 0x59, 0x0D, 0x1B, 0x00, 0x00, 0x00,
        0xC5, 0xF2, 0x5D, 0x0D, 0x17, 0x00, 0x00, 0x00,
        0xC4, 0xC1, 0x72, 0x59, 0x8C, 0x24, 0xE8, 0x00, 0x00, 0x00,
        0xC5, 0xFA, 0x5C, 0xC1,
    };
    std::memcpy(thunk, kCode.data(), kCode.size());
    detail::WriteRel32Jump(thunk + 35, ret_at);
    detail::WriteU32(thunk + 40, kThirtyFloatBits);
    detail::WriteU32(thunk + 44, kOneFloatBits);

    detail::WriteRel32Jump(patch_at, thunk);
    std::fill(patch_at + 5, patch_at + 10, uint8_t{0x90});
    if (out_site) *out_site = site;
    return true;
}

} // namespace high_fps_patch
