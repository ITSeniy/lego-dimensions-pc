#include "common/cutscene_patch.h"
#include "common/high_fps_patch.h"
#include "common/game_region.h"
#include <iostream>
#include <chrono>
#include <algorithm>
#include <stdexcept>

void check(bool value) { if (!value) throw std::runtime_error("region/patch check failed"); }
void sfo(const std::filesystem::path& root, const std::string& tid) {
    std::filesystem::create_directories(root / "sce_sys");
    std::array<unsigned char, 55> bytes{};
    const auto put = [&](size_t at, uint32_t value) { std::memcpy(bytes.data()+at, &value, 4); };
    std::memcpy(bytes.data(), "\0PSF", 4); put(4,0x101); put(8,36); put(12,45); put(16,1);
    bytes[22]=4; bytes[23]=2; put(24,10); put(28,10);
    std::memcpy(bytes.data()+36,"TITLE_ID",9); std::memcpy(bytes.data()+45,tid.c_str(),10);
    std::ofstream(root / "sce_sys" / "param.sfo", std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
}
int main() {
    const auto root = std::filesystem::temp_directory_path() / ("ld-region-unit-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        // 4.5: pacotes de DLC instalados (multiplayer: o mundo do dono da sala sem o save local liberar)
        {
            const auto game = root / "dlc-check" / "game";
            std::filesystem::create_directories(game / "sce_sys");
            const auto write_sfo = [](const std::filesystem::path& file, const std::vector<std::pair<std::string, std::string>>& kv) {
                std::filesystem::create_directories(file.parent_path());
                const size_t keys = 20 + 16 * kv.size();
                std::vector<unsigned char> bytes(keys, 0), values;
                for (size_t i = 0; i < kv.size(); ++i) {
                    const size_t row = 20 + 16 * i;
                    const uint16_t key_off = static_cast<uint16_t>(bytes.size() - keys);
                    const uint16_t format = kv[i].first == "CATEGORY" ? 0x0404 : 0x0204;
                    const uint32_t length = static_cast<uint32_t>(kv[i].second.size());
                    const uint32_t offset = static_cast<uint32_t>(values.size());
                    const uint32_t capacity = length + 1;
                    bytes.insert(bytes.end(), kv[i].first.begin(), kv[i].first.end());
                    bytes.push_back(0);
                    bytes.insert(bytes.end(), (4 - ((bytes.size() - keys) % 4)) % 4, 0); // chaves alinhadas
                    std::memcpy(bytes.data() + row, &key_off, 2);
                    std::memcpy(bytes.data() + row + 2, &format, 2);
                    std::memcpy(bytes.data() + row + 4, &length, 4);
                    std::memcpy(bytes.data() + row + 8, &capacity, 4);
                    std::memcpy(bytes.data() + row + 12, &offset, 4);
                    values.insert(values.end(), kv[i].second.begin(), kv[i].second.end());
                    values.push_back(0);
                }
                const uint32_t values_off = static_cast<uint32_t>(bytes.size());
                bytes.insert(bytes.end(), values.begin(), values.end());
                std::memcpy(bytes.data(), "\0PSF", 4);
                const auto put32 = [&](size_t at, uint32_t value) { std::memcpy(bytes.data() + at, &value, 4); };
                put32(4, 0x101); put32(8, static_cast<uint32_t>(keys)); put32(12, values_off); put32(16, static_cast<uint32_t>(kv.size()));
                std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            };
            write_sfo(game / "sce_sys" / "param.sfo", {{"TITLE_ID", "CUSA01176"}});
            check(game_region::SfoString(game / "sce_sys" / "param.sfo", "TITLE_ID") == "CUSA01176");
            check(game_region::SfoString(game / "sce_sys" / "param.sfo", "CATEGORY").empty());
            const auto addcont = root / "dlc-check" / "assets" / "addcont";
            write_sfo(addcont / "UP1018-CUSA01176_00-LEGODIMENSION0001" / "sce_sys" / "param.sfo",
                      {{"CATEGORY", "ac"}, {"CONTENT_ID", "UP1018-CUSA01176_00-LEGODIMENSION0001"}});
            write_sfo(addcont / "CUSA01176-PATCH" / "sce_sys" / "param.sfo",
                      {{"CATEGORY", "gd"}, {"CONTENT_ID", "UP1018-CUSA01176_00-PATCH0000000000"}});
            std::filesystem::create_directories(addcont / "CUSA01176-SEMPON" / "sce_sys");
            check(game_region::AddcontPacks(addcont).size() == 1);
            check(game_region::AddcontPacks(addcont).at(0).label == "LEGODIMENSION000"); // 16 caracteres, como o HLE
            check(game_region::AddcontPacks(root / "dlc-check" / "nao-existe").empty());
            check(game_region::HasAddcontContent(game, "")); // <jogo>/../assets/addcont
            const auto isolated = root / "dlc-vazio" / "game";
            write_sfo(isolated / "sce_sys" / "param.sfo", {{"TITLE_ID", "CUSA01176"}});
            check(!game_region::HasAddcontContent(isolated, root / "appdata-vazio")); // sem addcont em lugar nenhum
        }
        for (const std::string tid : {"CUSA01176","CUSA00935"}) {
            const auto dir = root / tid, game = dir / "renamed-game", patch = dir / (tid+"-patch");
            sfo(game,tid); sfo(patch,tid);
            check(game_region::TitleId(game)==tid && game_region::FindPatch(game)==patch);
            const auto opposite = tid=="CUSA01176" ? "CUSA00935" : "CUSA01176";
            sfo(patch,opposite); check(game_region::FindPatch(game).empty());
            const auto dlc = dir / "shadPS4" / "addcont" / tid;
            std::filesystem::create_directories(dlc);
            check(game_region::Addcont(game,dir)==dlc);
            std::filesystem::remove(dlc);
            std::filesystem::create_directories(dir/"shadPS4"/"addcont"/opposite);
            check(game_region::Addcont(game,dir).empty());
            std::ofstream(game/"sce_sys"/"param.sfo",std::ios::binary)<<"bad";
            check(game_region::TitleId(game).empty() && game_region::FindPatch(game).empty());
        }
        constexpr std::array<uint8_t,8> signature{0x8A,0x83,0xE8,0,0,0,0x24,1};
        std::array<uint8_t,64> bytes{};
        std::array<std::span<uint8_t>,2> segments{std::span(bytes).first(32),std::span(bytes).subspan(32)};
        check(!cutscene_patch::Apply(segments));
        // uma ocorrencia: troca a leitura final por "mov al, 1" (patch da versao inicial do port)
        std::copy(signature.begin(),signature.end(),bytes.begin()+24);
        {
            check(cutscene_patch::Apply(segments));
            check(bytes[24]==0xB0 && bytes[25]==1);
            check(bytes[26]==0x90 && bytes[31]==0x90);
        }
        // duas ocorrencias: ambiguo, nao mexe em nada
        std::copy(signature.begin(),signature.end(),bytes.begin());
        std::copy(signature.begin(),signature.end(),bytes.begin()+24);
        const auto before=bytes; check(!cutscene_patch::Apply(segments) && bytes==before);
        // padrao partido entre segmentos nao conta
        std::array<uint8_t,7> split{};
        std::copy(signature.begin(),signature.begin()+7,split.begin());
        const auto split_before=split;
        std::array<std::span<uint8_t>,2> split_segments{std::span(split).first(3),std::span(split).subspan(3)};
        check(!cutscene_patch::Apply(split_segments) && split==split_before);

        // EDL 60+ FPS cutscene smoothness patch (vaddss xmm1, xmm1 -> xmm4, [rip+disp32] == -1.0f)
        {
            constexpr std::array<uint8_t, 16> edl_head{
                0xC5, 0xE2, 0x5C, 0xC0, 0xC5, 0xFA, 0x59, 0xC2,
                0xC5, 0xCA, 0x58, 0xC0, 0xC5, 0xF2, 0x58, 0x0D,
            };
            constexpr std::array<uint8_t, 21> edl_tail{
                0x48, 0x89, 0xFB, 0xC5, 0xF8, 0x2E, 0xC1, 0x76, 0x0C,
                0xC5, 0xFA, 0x2C, 0xC8, 0xC5, 0xF8, 0x57, 0xC0, 0xC5, 0xFA, 0x2A, 0xC1,
            };
            auto place_pattern = [&](std::vector<uint8_t>& buf, size_t at, size_t const_at, uint32_t const_bits) {
                std::memcpy(buf.data() + at, edl_head.data(), edl_head.size());
                const int32_t disp = static_cast<int32_t>(static_cast<int64_t>(const_at) - static_cast<int64_t>(at + 20));
                std::memcpy(buf.data() + at + 16, &disp, sizeof(disp));
                std::memcpy(buf.data() + at + 20, edl_tail.data(), edl_tail.size());
                std::memcpy(buf.data() + const_at, &const_bits, sizeof(const_bits));
            };

            // No match -> false
            std::vector<uint8_t> buf(128, 0x90);
            std::array<std::span<uint8_t>, 1> segs{std::span(buf)};
            check(!cutscene_patch::ApplyEdlSmoothnessFix(segs));

            // Wrong RIP-relative constant (not -1.0f) -> rejected, untouched
            place_pattern(buf, 16, 96, 0x3F800000u); // +1.0f instead of -1.0f
            const auto wrong_before = buf;
            check(!cutscene_patch::ApplyEdlSmoothnessFix(segs) && buf == wrong_before);

            // Unique valid match -> patches 0xF2 -> 0xDA and reports vaddss offset (16 + 12 = 28)
            place_pattern(buf, 16, 96, 0xBF800000u); // -1.0f
            uint64_t patched_off = 0;
            check(cutscene_patch::ApplyEdlSmoothnessFix(segs, &patched_off));
            check(patched_off == 28);
            check(buf[16 + 13] == 0xDA);
            // Already patched -> second call finds no original pattern and leaves bytes intact
            const auto after_patch = buf;
            check(!cutscene_patch::ApplyEdlSmoothnessFix(segs) && buf == after_patch);

            // Ambiguous (two matches) -> rejected, untouched
            std::vector<uint8_t> dup(256, 0x90);
            place_pattern(dup, 16, 200, 0xBF800000u);
            place_pattern(dup, 80, 200, 0xBF800000u);
            const auto dup_before = dup;
            std::array<std::span<uint8_t>, 1> dup_segs{std::span(dup)};
            check(!cutscene_patch::ApplyEdlSmoothnessFix(dup_segs) && dup == dup_before);
        }

        // High-FPS stability patches (Fix #2: dt EMA, Fix #3: Dyno Baumgarte & min-dt, Fix #4: ButtonMash decay)
        {
            // --- Fix #2: Main-loop dt EMA ---
            constexpr std::array<uint8_t, 4> ema_head{0xC5, 0xF8, 0x2E, 0x05};
            constexpr std::array<uint8_t, 30> ema_mid{
                0x76, 0x0B,
                0xC4, 0xC1, 0x7A, 0x11, 0x85, 0x98, 0x05, 0x00, 0x00,
                0xEB, 0x22,
                0xC4, 0xC1, 0x7A, 0x10, 0x8D, 0x98, 0x05, 0x00, 0x00,
                0xC5, 0xFA, 0x5C, 0xD1,
                0xC5, 0xEA, 0x59, 0x15,
            };
            constexpr std::array<uint8_t, 13> ema_tail{
                0xC5, 0xF2, 0x58, 0xCA,
                0xC4, 0xC1, 0x7A, 0x11, 0x8D, 0x98, 0x05, 0x00, 0x00,
            };
            auto place_ema = [&](std::vector<uint8_t>& buf, size_t at, size_t c1_at, uint32_t c1, size_t c2_at, uint32_t c2) {
                std::memcpy(buf.data() + at, ema_head.data(), ema_head.size());
                const int32_t d1 = static_cast<int32_t>(static_cast<int64_t>(c1_at) - static_cast<int64_t>(at + 8));
                std::memcpy(buf.data() + at + 4, &d1, sizeof(d1));
                std::memcpy(buf.data() + at + 8, ema_mid.data(), ema_mid.size());
                const int32_t d2 = static_cast<int32_t>(static_cast<int64_t>(c2_at) - static_cast<int64_t>(at + 42));
                std::memcpy(buf.data() + at + 38, &d2, sizeof(d2));
                std::memcpy(buf.data() + at + 42, ema_tail.data(), ema_tail.size());
                std::memcpy(buf.data() + c1_at, &c1, sizeof(c1));
                std::memcpy(buf.data() + c2_at, &c2, sizeof(c2));
            };

            std::vector<uint8_t> buf(384, 0xCC);
            std::array<std::span<uint8_t>, 1> segs{std::span(buf)};
            check(!high_fps_patch::ApplyDtEmaFix(segs));

            // Wrong constant (0.5f instead of 0.2f) -> rejected, untouched
            place_ema(buf, 16, 300, 0x3DCCCCCDu, 304, 0x3F000000u);
            const auto wrong_ema = buf;
            check(!high_fps_patch::ApplyDtEmaFix(segs) && buf == wrong_ema);

            // Two valid inlined copies (as in CUSA01176) -> both patched to 90 90
            place_ema(buf, 16, 300, 0x3DCCCCCDu, 304, 0x3E4CCCCDu);
            place_ema(buf, 96, 300, 0x3DCCCCCDu, 304, 0x3E4CCCCDu);
            high_fps_patch::DtEmaResult ema_res{};
            check(high_fps_patch::ApplyDtEmaFix(segs, &ema_res));
            check(ema_res.count == 2 && ema_res.sites[0].offset == 24 && ema_res.sites[1].offset == 104);
            check(buf[24] == 0x90 && buf[25] == 0x90 && buf[104] == 0x90 && buf[105] == 0x90);
            // Idempotent: second call finds no unpatched copy
            const auto ema_after = buf;
            check(!high_fps_patch::ApplyDtEmaFix(segs) && buf == ema_after);

            // Three matches -> rejected as ambiguous, untouched
            std::vector<uint8_t> tri(384, 0xCC);
            place_ema(tri, 16, 300, 0x3DCCCCCDu, 304, 0x3E4CCCCDu);
            place_ema(tri, 96, 300, 0x3DCCCCCDu, 304, 0x3E4CCCCDu);
            place_ema(tri, 176, 300, 0x3DCCCCCDu, 304, 0x3E4CCCCDu);
            const auto tri_before = tri;
            std::array<std::span<uint8_t>, 1> tri_segs{std::span(tri)};
            check(!high_fps_patch::ApplyDtEmaFix(tri_segs) && tri == tri_before);

            // --- Fix #3 (Dyno) & Fix #4 (ButtonMash) ---
            std::vector<uint8_t> code(512, 0xCC);
            std::vector<uint8_t> tramp(512, 0x00);
            std::array<std::span<uint8_t>, 1> csegs{std::span(code)};
            high_fps_patch::TrampolinePool pool{tramp.data(), tramp.size(), 0};

            // Empty buffer -> nothing matched, pool untouched
            check(!high_fps_patch::ApplyDynoHighFpsFix(csegs, pool).any() && pool.used == 0);
            check(!high_fps_patch::ApplyButtonMashFix(csegs, pool) && pool.used == 0);

            // Place all 4 Dyno sites + ButtonMash site
            constexpr std::array<uint8_t, 32> dyno_contact{
                0xC5, 0xFA, 0x11, 0x4C, 0x30, 0x80,
                0xC5, 0xFA, 0x59, 0x4C, 0x30, 0xD8,
                0xC5, 0xFA, 0x11, 0x4C, 0x30, 0xD8,
                0xC5, 0xF2, 0x5C, 0xCF,
                0xC5, 0xF2, 0x59, 0xC8,
                0xC5, 0xFA, 0x11, 0x4C, 0x30, 0xD4,
            };
            constexpr std::array<uint8_t, 29> dyno_joint{
                0xC5, 0xFA, 0x10, 0x4D, 0x98,
                0xC5, 0xF2, 0x59, 0x83, 0xBC, 0x00, 0x00, 0x00,
                0xC5, 0xFA, 0x5C, 0xC3,
                0xC5, 0xFA, 0x59, 0xC1,
                0xC5, 0xFA, 0x11, 0x83, 0xB8, 0x00, 0x00, 0x00,
            };
            constexpr std::array<uint8_t, 21> dyno_soft{
                0xC5, 0xEA, 0x5C, 0xD3,
                0xC5, 0xF2, 0x59, 0xC8,
                0xC5, 0xF2, 0x5C, 0xCA,
                0xC5, 0xF2, 0x59, 0xC8,
                0xC5, 0xFA, 0x11, 0x48, 0x28,
            };
            constexpr std::array<uint8_t, 55> mash_pat{
                0xC4, 0xC1, 0x7A, 0x5C, 0x84, 0x24, 0xE8, 0x00, 0x00, 0x00,
                0xC4, 0xC1, 0x7A, 0x11, 0x84, 0x24, 0x08, 0x01, 0x00, 0x00,
                0x83, 0xFB, 0x01, 0x75, 0x47, 0x45, 0x84, 0xFF, 0x75, 0x35,
                0xC4, 0xC1, 0x7A, 0x10, 0x8C, 0x24, 0xD4, 0x00, 0x00, 0x00,
                0xC5, 0xF8, 0x57, 0xC0, 0xC5, 0xF8, 0x2E, 0xC8, 0x76, 0x2E,
                0xC5, 0xF2, 0x5C, 0x4D, 0xC4, // dt at [rbp - 0x3c]
            };
            std::memcpy(code.data() + 16, dyno_contact.data(), dyno_contact.size());
            std::memcpy(code.data() + 64, dyno_joint.data(), dyno_joint.size());
            std::memcpy(code.data() + 112, dyno_soft.data(), dyno_soft.size());
            // Place Dyno min-dt pattern at 160 with constants 0.1f @460 and 0.001f @464
            {
                constexpr std::array<uint8_t, 4> h{0xC5, 0xFA, 0x10, 0x0D};
                constexpr std::array<uint8_t, 10> m{0xC5, 0xF8, 0x2E, 0xC1, 0x77, 0x16, 0xC5, 0xFA, 0x10, 0x0D};
                constexpr std::array<uint8_t, 19> t{
                    0xC5, 0xF8, 0x2E, 0xC8, 0xC5, 0xF8, 0x28, 0xC8, 0x76, 0x04,
                    0xC5, 0xF0, 0x57, 0xC9, 0xC5, 0xFA, 0x11, 0x4D, 0xAC,
                };
                const size_t at = 160;
                std::memcpy(code.data() + at, h.data(), h.size());
                const int32_t d1 = static_cast<int32_t>(460 - static_cast<int64_t>(at + 8));
                std::memcpy(code.data() + at + 4, &d1, sizeof(d1));
                std::memcpy(code.data() + at + 8, m.data(), m.size());
                const int32_t d2 = static_cast<int32_t>(464 - static_cast<int64_t>(at + 22));
                std::memcpy(code.data() + at + 18, &d2, sizeof(d2));
                std::memcpy(code.data() + at + 22, t.data(), t.size());
                const uint32_t c01 = 0x3DCCCCCDu, c0001 = 0x3A83126Fu;
                std::memcpy(code.data() + 460, &c01, 4);
                std::memcpy(code.data() + 464, &c0001, 4);
            }
            std::memcpy(code.data() + 240, mash_pat.data(), mash_pat.size());

            auto follow_jmp = [](const uint8_t* at) -> const uint8_t* {
                check(at[0] == 0xE9);
                int32_t rel = 0;
                std::memcpy(&rel, at + 1, sizeof(rel));
                return at + 5 + rel;
            };

            const auto dyno_res = high_fps_patch::ApplyDynoHighFpsFix(csegs, pool);
            check(dyno_res.contact_bias && dyno_res.joint_bias && dyno_res.soft_bias && dyno_res.min_dt_floor);
            check(dyno_res.contact_site.offset == 22 && dyno_res.joint_site.offset == 69);
            check(dyno_res.soft_site.offset == 116 && dyno_res.min_dt_site.offset == 174);
            // Verify each call-site jmp lands inside trampoline pool and returns to the exact next instruction
            {
                const uint8_t* t_contact = follow_jmp(code.data() + 22);
                check(code[27] == 0x90);
                check(follow_jmp(t_contact + 49) == code.data() + 28);
                check(follow_jmp(t_contact + 60) == code.data() + 28);
                uint32_t c30 = 0;
                std::memcpy(&c30, t_contact + 68, 4);
                check(c30 == 0x41F00000u);

                const uint8_t* t_joint = follow_jmp(code.data() + 69);
                check(code[74] == 0x90 && code[75] == 0x90 && code[76] == 0x90);
                check(follow_jmp(t_joint + 25) == code.data() + 77);
                check(follow_jmp(t_joint + 38) == code.data() + 77);
                std::memcpy(&c30, t_joint + 44, 4);
                check(c30 == 0x41F00000u);

                const uint8_t* t_soft = follow_jmp(code.data() + 116);
                check(code[121] == 0x90 && code[122] == 0x90 && code[123] == 0x90);
                check(follow_jmp(t_soft + 16) == code.data() + 124);
                std::memcpy(&c30, t_soft + 24, 4);
                check(c30 == 0x41F00000u);

                const uint8_t* t_mindt = follow_jmp(code.data() + 174);
                check(code[179] == 0x90 && code[180] == 0x90 && code[181] == 0x90);
                check(follow_jmp(t_mindt + 8) == code.data() + 182);
                uint32_t c_floor = 0;
                std::memcpy(&c_floor, t_mindt + 16, 4);
                check(c_floor == 0x38D1B717u);
            }

            high_fps_patch::PatchSite mash_site{};
            check(high_fps_patch::ApplyButtonMashFix(csegs, pool, &mash_site));
            check(mash_site.offset == 240);
            {
                const uint8_t* t_mash = follow_jmp(code.data() + 240);
                for (size_t i = 245; i < 250; ++i) check(code[i] == 0x90);
                check(t_mash[4] == 0xC4); // extracted [rbp - 0x3c] displacement
                check(follow_jmp(t_mash + 35) == code.data() + 250);
                uint32_t c30 = 0, c1 = 0;
                std::memcpy(&c30, t_mash + 40, 4);
                std::memcpy(&c1, t_mash + 44, 4);
                check(c30 == 0x41F00000u && c1 == 0x3F800000u);
            }
            // Idempotent re-run finds no unpatched sites
            const size_t used_before = pool.used;
            check(!high_fps_patch::ApplyDynoHighFpsFix(csegs, pool).any());
            check(!high_fps_patch::ApplyButtonMashFix(csegs, pool));
            check(pool.used == used_before);
        }

        std::filesystem::remove_all(root);
        std::cout<<"Region discovery and cutscene patch checks passed\n";
        return 0;
    } catch (...) { std::filesystem::remove_all(root); throw; }
}
