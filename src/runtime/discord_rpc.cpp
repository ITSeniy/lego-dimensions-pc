#include "runtime/discord_rpc.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "hle/overrides/hle_toypad.h"
#include "hle/trophy_manager.h"
#include "runtime/mp_net.h"
#include "runtime/multiplayer.h"

namespace runtime::discord_rpc {

namespace {

constexpr const char* kDefaultAppId = "1442727526052007966";
constexpr const char* kDefaultCoverUrl =
    "https://raw.githubusercontent.com/NeverCookFirst/Xenia-Seamless-Toypad-Build/toypad/assets/discord_cover.png";
constexpr const char* kDefaultButtonLabel = "LEGO Dimensions PC Enhanced";
constexpr const char* kDefaultButtonUrl = "https://github.com/ITSeniy/lego-dimensions-pc";
constexpr int kMinUpdateIntervalSec = 5;

enum Opcode : uint32_t {
    kHandshake = 0,
    kFrame = 1,
    kClose = 2,
    kPing = 3,
    kPong = 4,
};

struct Config {
    std::string app_id = kDefaultAppId;
    std::string large_image = kDefaultCoverUrl;
    std::string button_label = kDefaultButtonLabel;
    std::string button_url = kDefaultButtonUrl;
    bool show_world = true;
    bool show_figures = true;
    bool show_trophies = true;
};

std::mutex g_mutex;
std::condition_variable g_cv;
std::thread g_thread;
bool g_running = false;
bool g_stop = false;
std::atomic<bool> g_enabled{true};
bool g_dirty = false;
Config g_cfg;
std::string g_current_area_display = "Main Menu";
std::unordered_map<uint32_t, std::string> g_figure_names;
int64_t g_start_timestamp = 0;

std::string ToLower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string JsonEscape(std::string_view in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (unsigned char c : in) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out += static_cast<char>(c);
            }
        }
    }
    return out;
}

std::string NarrowUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string ReadIniUtf8(const std::filesystem::path& ini, const wchar_t* key, const char* fallback) {
    wchar_t buf[512]{};
    const DWORD n = GetPrivateProfileStringW(L"launcher", key, L"", buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
    if (n == 0) return fallback ? std::string(fallback) : std::string();
    return NarrowUtf8(std::wstring(buf, n));
}

void LoadFigureNames(const std::filesystem::path& root) {
    const std::filesystem::path tsv = root / "tools" / "setup" / "toypad_portraits.tsv";
    std::ifstream in(tsv);
    if (!in) return;
    std::string line;
    std::unordered_map<uint32_t, std::string> map;
    map.reserve(320);
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        // Format: id <TAB> pt_name <TAB> en_name <TAB> ...
        const size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        const size_t t2 = line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        const size_t t3 = line.find('\t', t2 + 1);
        const uint32_t id = static_cast<uint32_t>(std::strtoul(line.c_str(), nullptr, 10));
        if (!id) continue;
        std::string en = line.substr(t2 + 1, t3 == std::string::npos ? std::string::npos : t3 - t2 - 1);
        while (!en.empty() && (en.back() == '\r' || en.back() == ' ')) en.pop_back();
        if (!en.empty()) {
            map[id] = std::move(en);
        }
    }
    std::lock_guard lock(g_mutex);
    g_figure_names = std::move(map);
}

std::string LookupFigureNameLocked(uint32_t id) {
    if (const auto it = g_figure_names.find(id); it != g_figure_names.end()) {
        return it->second;
    }
    return {};
}

std::string BuildFiguresSummaryLocked(bool in_menu, const std::array<hle::toypad::SlotInfo, hle::toypad::kSlotCount>& slots) {
    if (!g_cfg.show_figures) {
        return in_menu ? "In Main Menu" : "Exploring the Multiverse";
    }
    std::vector<std::string> chars;
    std::vector<std::string> vehicles;
    int total_on_pad = 0;
    for (const auto& s : slots) {
        if (s.pad < 1 || s.pad > hle::toypad::kPadCount || s.id == 0) continue;
        ++total_on_pad;
        std::string name = LookupFigureNameLocked(s.id);
        if (name.empty()) continue;
        auto& dst = (s.id < 1000) ? chars : vehicles;
        if (std::find(dst.begin(), dst.end(), name) == dst.end()) {
            dst.push_back(std::move(name));
        }
    }
    // Prefer character names; fall back to vehicles if only vehicles/gadgets are placed.
    const auto& list = !chars.empty() ? chars : vehicles;
    if (list.empty()) {
        if (total_on_pad > 0) {
            return std::to_string(total_on_pad) + "/7 on Toy Pad";
        }
        return in_menu ? "In Main Menu" : "Exploring the Multiverse";
    }
    std::string text;
    if (list.size() == 1) {
        text = "Playing as " + list[0];
    } else if (list.size() == 2) {
        text = "Playing as " + list[0] + " & " + list[1];
    } else {
        const std::string three = list[0] + ", " + list[1] + " & " + list[2];
        if (list.size() == 3 && three.size() <= 58) {
            text = three;
        } else {
            text = list[0] + ", " + list[1] + " +" + std::to_string(list.size() - 2);
        }
    }
    if (total_on_pad > 1) {
        const std::string suffix = " (" + std::to_string(total_on_pad) + "/7 on Toy Pad)";
        if (text.size() + suffix.size() <= 120) {
            text += suffix;
        }
    }
    return text;
}

struct ActivitySnapshot {
    std::string details;
    std::string state;
    std::string large_image;
    std::string large_text;
    std::string button_label;
    std::string button_url;
    int party_cur = 0;
    int party_max = 0;

    bool operator==(const ActivitySnapshot& o) const {
        return details == o.details && state == o.state && large_image == o.large_image &&
               large_text == o.large_text && button_label == o.button_label && button_url == o.button_url &&
               party_cur == o.party_cur && party_max == o.party_max;
    }
};

ActivitySnapshot CaptureSnapshot() {
    ActivitySnapshot snap;
    const auto slots = hle::toypad::Slots();
    std::string area;
    bool show_world = true;
    bool show_trophies = true;
    {
        std::lock_guard lock(g_mutex);
        area = g_current_area_display;
        snap.large_image = g_cfg.large_image;
        snap.button_label = g_cfg.button_label;
        snap.button_url = g_cfg.button_url;
        show_world = g_cfg.show_world;
        show_trophies = g_cfg.show_trophies;
        const bool in_menu = (area == "Main Menu");
        snap.details = (show_world && !area.empty()) ? area : "Playing LEGO Dimensions";
        snap.state = BuildFiguresSummaryLocked(in_menu, slots);
    }

    // Online multiplayer state (never exposes room code or password).
    if (runtime::multiplayer::Enabled()) {
        const auto net = runtime::mp_net::GetNetInfo();
        if (net.connected) {
            snap.party_cur = std::clamp(net.peers + 1, 1, 16);
            snap.party_max = 16;
            if (!snap.state.empty() && snap.state != "Exploring the Multiverse" && snap.state != "In Main Menu") {
                const std::string prefix = "Online Co-op \xE2\x80\xA2 ";
                if (prefix.size() + snap.state.size() <= 120) {
                    snap.state = prefix + snap.state;
                }
            } else {
                snap.state = "Online Co-op";
            }
        }
    }

    snap.large_text = "LEGO Dimensions PC Enhanced";
    if (show_trophies) {
        int unlocked = 0, total = 0;
        hle::trophy::TrophyManager::Instance().GetProgress(&unlocked, &total, nullptr, nullptr, nullptr, nullptr);
        if (total > 0 && unlocked > 0) {
            snap.large_text += " \xE2\x80\xA2 " + std::to_string(unlocked) + "/" + std::to_string(total) + " Trophies";
        }
    }
    return snap;
}

std::string BuildSetActivityJson(const ActivitySnapshot& snap, uint32_t pid, uint64_t nonce) {
    std::string act = "{\"type\":0,\"details\":\"" + JsonEscape(snap.details) + "\",\"state\":\"" +
                      JsonEscape(snap.state) + "\",\"timestamps\":{\"start\":" +
                      std::to_string(g_start_timestamp) + "}";
    if (!snap.large_image.empty()) {
        act += ",\"assets\":{\"large_image\":\"" + JsonEscape(snap.large_image) + "\",\"large_text\":\"" +
               JsonEscape(snap.large_text) + "\"}";
    }
    if (snap.party_cur > 0 && snap.party_max > 0) {
        act += ",\"party\":{\"id\":\"ldpc-online\",\"size\":[" + std::to_string(snap.party_cur) + "," +
               std::to_string(snap.party_max) + "]}";
    }
    if (!snap.button_label.empty() && !snap.button_url.empty()) {
        act += ",\"buttons\":[{\"label\":\"" + JsonEscape(snap.button_label) + "\",\"url\":\"" +
               JsonEscape(snap.button_url) + "\"}]";
    }
    act += "}";
    return "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(pid) + ",\"activity\":" + act +
           "},\"nonce\":\"ldpc-" + std::to_string(nonce) + "\"}";
}

bool WriteAll(HANDLE pipe, const void* data, DWORD bytes) {
    const auto* p = static_cast<const uint8_t*>(data);
    DWORD left = bytes;
    while (left > 0) {
        DWORD written = 0;
        if (!WriteFile(pipe, p, left, &written, nullptr) || written == 0) {
            return false;
        }
        p += written;
        left -= written;
    }
    return true;
}

bool SendFrame(HANDLE pipe, Opcode op, const std::string& json) {
    const uint32_t header[2] = {static_cast<uint32_t>(op), static_cast<uint32_t>(json.size())};
    return WriteAll(pipe, header, sizeof(header)) &&
           (json.empty() || WriteAll(pipe, json.data(), static_cast<DWORD>(json.size())));
}

// Non-blocking poll + read of one complete IPC frame if available.
// Returns: 1 = frame read, 0 = no data yet, -1 = pipe broken/error.
int TryReadFrame(HANDLE pipe, uint32_t* out_op, std::string* out_payload) {
    DWORD avail = 0;
    if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) {
        return -1;
    }
    if (avail < 8) {
        return 0;
    }
    uint32_t header[2] = {};
    DWORD got = 0;
    if (!ReadFile(pipe, header, 8, &got, nullptr) || got != 8) {
        return -1;
    }
    const uint32_t len = header[1];
    if (len > (1u << 20)) {
        return -1;
    }
    std::string payload(len, '\0');
    DWORD offset = 0;
    while (offset < len) {
        DWORD chunk = 0;
        if (!ReadFile(pipe, payload.data() + offset, len - offset, &chunk, nullptr) || chunk == 0) {
            return -1;
        }
        offset += chunk;
    }
    if (out_op) *out_op = header[0];
    if (out_payload) *out_payload = std::move(payload);
    return 1;
}

HANDLE ConnectDiscordPipe(const std::string& app_id) {
    for (int i = 0; i < 10; ++i) {
        const std::wstring name = L"\\\\.\\pipe\\discord-ipc-" + std::to_wstring(i);
        HANDLE pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) continue;
        const std::string hs = "{\"v\":1,\"client_id\":\"" + JsonEscape(app_id) + "\"}";
        if (!SendFrame(pipe, kHandshake, hs)) {
            CloseHandle(pipe);
            continue;
        }
        // Wait up to 2.5 s for READY frame without blocking shutdown.
        for (int wait = 0; wait < 50; ++wait) {
            {
                std::lock_guard lock(g_mutex);
                if (g_stop || !g_enabled.load(std::memory_order_relaxed)) {
                    CloseHandle(pipe);
                    return INVALID_HANDLE_VALUE;
                }
            }
            uint32_t op = 0;
            std::string reply;
            const int r = TryReadFrame(pipe, &op, &reply);
            if (r < 0) {
                CloseHandle(pipe);
                pipe = INVALID_HANDLE_VALUE;
                break;
            }
            if (r > 0) {
                if (op == kFrame) {
                    return pipe;
                }
                if (op == kClose) {
                    CloseHandle(pipe);
                    pipe = INVALID_HANDLE_VALUE;
                    break;
                }
            }
            Sleep(50);
        }
        if (pipe != INVALID_HANDLE_VALUE) {
            // Timed out waiting for READY; try next slot.
            CloseHandle(pipe);
        }
    }
    return INVALID_HANDLE_VALUE;
}

void WorkerMain() {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    ActivitySnapshot last_sent;
    bool have_sent = false;
    uint64_t nonce = 0;
    auto last_send_time = std::chrono::steady_clock::now() - std::chrono::seconds(60);
    auto last_connect_try = std::chrono::steady_clock::now() - std::chrono::seconds(60);
    const uint32_t pid = static_cast<uint32_t>(GetCurrentProcessId());
    bool logged_connected = false;

    auto close_pipe = [&]() {
        if (pipe != INVALID_HANDLE_VALUE) {
            SendFrame(pipe, kClose, "{}");
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
        }
        have_sent = false;
    };

    for (;;) {
        std::string app_id;
        {
            std::unique_lock lock(g_mutex);
            if (g_stop) break;
            app_id = g_cfg.app_id;
            const auto wait_ms = (pipe != INVALID_HANDLE_VALUE) ? std::chrono::milliseconds(1500)
                                                                : std::chrono::milliseconds(3000);
            g_cv.wait_for(lock, wait_ms, [] { return g_stop || g_dirty; });
            g_dirty = false;
            if (g_stop) break;
        }

        if (!g_enabled.load(std::memory_order_relaxed)) {
            if (pipe != INVALID_HANDLE_VALUE) {
                close_pipe();
                std::printf("[DISCORD] Rich Presence disabled (disconnected)\n");
            }
            continue;
        }

        const auto now = std::chrono::steady_clock::now();
        if (pipe == INVALID_HANDLE_VALUE) {
            if (now - last_connect_try < std::chrono::seconds(5)) {
                continue;
            }
            last_connect_try = now;
            pipe = ConnectDiscordPipe(app_id);
            if (pipe != INVALID_HANDLE_VALUE && !logged_connected) {
                logged_connected = true;
                std::printf("[DISCORD] Rich Presence connected\n");
            }
            if (pipe == INVALID_HANDLE_VALUE) {
                continue;
            }
        }

        // Drain incoming frames (handle PING / CLOSE).
        bool broken = false;
        for (int drain = 0; drain < 8; ++drain) {
            uint32_t op = 0;
            std::string payload;
            const int r = TryReadFrame(pipe, &op, &payload);
            if (r < 0) {
                broken = true;
                break;
            }
            if (r == 0) break;
            if (op == kPing) {
                if (!SendFrame(pipe, kPong, payload)) {
                    broken = true;
                    break;
                }
            } else if (op == kClose) {
                broken = true;
                break;
            }
        }
        if (broken) {
            close_pipe();
            continue;
        }

        const ActivitySnapshot snap = CaptureSnapshot();
        const bool elapsed_ok = !have_sent || (now - last_send_time >= std::chrono::seconds(kMinUpdateIntervalSec));
        if ((!have_sent || !(snap == last_sent)) && elapsed_ok) {
            const std::string json = BuildSetActivityJson(snap, pid, ++nonce);
            if (!SendFrame(pipe, kFrame, json)) {
                close_pipe();
                continue;
            }
            last_sent = snap;
            have_sent = true;
            last_send_time = now;
        }
    }

    close_pipe();
}

} // namespace

std::string ResolveAreaDisplayName(const std::string& area, const std::string& lower_path) {
    const std::string a = ToLower(area);
    const std::string p = ToLower(lower_path);

    // Ignore transient loading screens, upgrade UI, builder/test scenes, and cutscene containers.
    if (a.find("loadingscreen") != std::string::npos || p.find("\\loadingscreen\\") != std::string::npos ||
        p.find("\\builder\\") != std::string::npos || p.find("\\shortcuts\\") != std::string::npos ||
        p.find("\\upgradetree\\") != std::string::npos || p.find("\\vfx\\") != std::string::npos ||
        p.find("\\cutscenecontainerlevels\\") != std::string::npos || p.find("\\portaltestarea\\") != std::string::npos ||
        a == "teaser" || a == "demoarea") {
        return {};
    }

    // Specific menus / intros / minigames
    if (a == "titles" || a == "loading_screen_startup" || p.find("\\titles\\") != std::string::npos) {
        return "Main Menu";
    }
    if (a == "mainintro" || a == "hub_prologue" || p.find("\\mainintro\\") != std::string::npos ||
        p.find("\\hub_prologue\\") != std::string::npos) {
        return "Opening Prologue";
    }
    if (a == "opus_credits" || p.find("\\opus_credits\\") != std::string::npos) {
        return "Credits";
    }
    if (a == "bmo" || p.find("\\minigame\\bmo\\") != std::string::npos) {
        return "BMO Minigame";
    }
    if (a == "bennyhack" || p.find("\\minigame\\bennyhack\\") != std::string::npos) {
        return "Space Hacking Minigame";
    }
    if (a == "tardisinterior" || p.find("tardisinterior") != std::string::npos) {
        return "The TARDIS";
    }

    // Extract category & top-level folder after "\levels\" when available (covers all sub-events/puzzles in a world).
    std::string cat, folder;
    if (const size_t pos = p.find("\\levels\\"); pos != std::string::npos) {
        const size_t c0 = pos + 8;
        const size_t c1 = p.find('\\', c0);
        if (c1 != std::string::npos) {
            cat = p.substr(c0, c1 - c0);
            const size_t f0 = c1 + 1;
            const size_t f1 = p.find('\\', f0);
            folder = (f1 != std::string::npos) ? p.substr(f0, f1 - f0) : p.substr(f0);
        }
    }
    const std::string& key = !folder.empty() ? folder : a;

    // 1) Battle Arenas (all 16 Year 2 arenas)
    if (cat == "battlearena" || key.find("battlearena") != std::string::npos) {
        static constexpr std::pair<std::string_view, std::string_view> kArenas[] = {
            {"adventuretime", "Battle Arena: Adventure Time"},
            {"ateam", "Battle Arena: The A-Team"},
            {"ghostbusters", "Battle Arena: Ghostbusters (2016)"},
            {"harrypotter", "Battle Arena: Harry Potter"},
            {"mi_battlearena", "Battle Arena: Mission: Impossible"},
            {"et_battlearena", "Battle Arena: E.T."},
            {"fb_battlearena", "Battle Arena: Fantastic Beasts"},
            {"gremlins", "Battle Arena: Gremlins"},
            {"sonic", "Battle Arena: Sonic the Hedgehog"},
            {"knightrider", "Battle Arena: Knight Rider"},
            {"legobatman", "Battle Arena: The LEGO Batman Movie"},
            {"legocity", "Battle Arena: LEGO City"},
            {"goonies", "Battle Arena: The Goonies"},
            {"pp_battlearena", "Battle Arena: The Powerpuff Girls"},
            {"beetlejuice", "Battle Arena: Beetlejuice"},
            {"teentitansgo", "Battle Arena: Teen Titans Go!"},
        };
        for (const auto& [needle, label] : kArenas) {
            if (key.find(needle) != std::string::npos) return std::string(label);
        }
        return "Battle Arena";
    }

    // 2) Exact folder / area matches (Vorton, all 30 Adventure Worlds, 14 Story Levels, 10 Level Packs, 18 Story Pack Levels)
    static constexpr std::pair<std::string_view, std::string_view> kExact[] = {
        // Hub / Vorton
        {"vorton", "Vorton"},
        {"vorton_opus", "Vorton"},
        {"hub", "Vorton"},
        {"hubs", "Vorton"},
        {"hubarea", "Vorton"},
        {"portalroom", "Vorton"},
        {"hub_postthetri", "Vorton"},

        // 14 Base Story Levels + Bonus
        {"1wizardofoz", "Story: Follow the LEGO Brick Road"},
        {"2thesimpsons", "Story: Meltdown at Sector 7-G"},
        {"3chensisland", "Story: Elements of Surprise"},
        {"4doctorwho", "Story: A Dalektable Adventure"},
        {"5metropolis", "Story: Painting the Town Black"},
        {"6thewildwest", "Story: Once Upon a Time Machine in the West"},
        {"7aperturelabs", "Story: GLaD to See You"},
        {"8middleearth", "Story: Riddle-earth"},
        {"9ghostbusters", "Story: The Phantom Zone"},
        {"10retrogames", "Story: All Your Bricks Are Belong to Us"},
        {"11scoobydoo", "Story: Mystery Mansion Mash-Up"},
        {"12foundationprime", "Story: Prime Time"},
        {"13thetri", "Story: The End is Tri"},
        {"15finaldimension", "Story: The Final Dimension"},
        {"bonus1", "Bonus Level: Mystery Dimension"},

        // Year 1 & Year 2 Level Packs
        {"lp1_bttf", "Level Pack: Back to the Future"},
        {"lp2_thesimpsons", "Level Pack: The Simpsons"},
        {"lp3_aperturescience", "Level Pack: Portal 2"},
        {"lp4_drwho", "Level Pack: Doctor Who"},
        {"lp5_ghostbusters", "Level Pack: Ghostbusters"},
        {"lp6_retro", "Level Pack: Midway Arcade"},
        {"opus_adventuretime", "Level Pack: Adventure Time"},
        {"opus_missionimpossible", "Level Pack: Mission: Impossible"},
        {"opus_sonic", "Level Pack: Sonic the Hedgehog"},
        {"opus_goonies", "Level Pack: The Goonies"},

        // Story Pack: Ghostbusters (2016)
        {"opus_gb_1mansion", "Ghostbusters (2016): Paranormal Beginnings"},
        {"opus_gb_2subway", "Ghostbusters (2016): Ghostbusting!"},
        {"opus_gb_3mercado", "Ghostbusters (2016): The Mercado"},
        {"opus_gb_4cityfight", "Ghostbusters (2016): Breaking the Barrier"},
        {"opus_gb_5timessquare", "Ghostbusters (2016): Times Square"},
        {"opus_gb_6mercadoext", "Ghostbusters (2016): Battle for Times Square"},

        // Story Pack: Fantastic Beasts
        {"opus_fb_1bank", "Fantastic Beasts: Accruing Interest"},
        {"opus_fb_2shed", "Fantastic Beasts: A Case of the Beasts"},
        {"opus_fb_3centralpark", "Fantastic Beasts: Central Park"},
        {"opus_fb_4macusa", "Fantastic Beasts: MACUSA"},
        {"opus_fb_5blindpig", "Fantastic Beasts: The Blind Pig"},
        {"opus_fb_6subway", "Fantastic Beasts: Obscurus"},

        // Story Pack: The LEGO Batman Movie
        {"opus_lbm_1energyplant", "LEGO Batman Movie: The Energy Plant"},
        {"opus_lbm_2fortressofsol", "LEGO Batman Movie: Fortress of Solitude"},
        {"opus_lbm_3arkhamattack", "LEGO Batman Movie: Attack on Arkham"},
        {"opus_lbm_4ubervillians", "LEGO Batman Movie: The Phantom Zone"},
        {"opus_lbm_5makeachange", "LEGO Batman Movie: Wayne Manor"},
        {"opus_lbm_6finalshowdown", "LEGO Batman Movie: The Final Showdown"},

        // Year 1 Adventure Worlds (14)
        {"hub_dc", "DC Comics World"},
        {"hub_lotr_05", "The Lord of the Rings World"},
        {"hub_legomovie", "The LEGO Movie World"},
        {"hub_oz", "The Wizard of Oz World"},
        {"hub_simpsons", "The Simpsons World"},
        {"hub_ninjago", "Ninjago World"},
        {"hub_drwho", "Doctor Who World"},
        {"hub_bttf", "Back to the Future World"},
        {"hub_bttf_past", "Back to the Future World (1955)"},
        {"hub_bttf_present", "Back to the Future World (1985)"},
        {"hub_bttf_future", "Back to the Future World (2015)"},
        {"hub_portal", "Portal 2 World"},
        {"hub_scoobydoo", "Scooby-Doo World"},
        {"hub_jurassic", "Jurassic World"},
        {"hub_chima", "Legends of Chima World"},
        {"hub_ghostbusters", "Ghostbusters World"},
        {"hub_retro", "Midway Arcade World"},

        // Year 2 Adventure Worlds (16)
        {"hub_adventuretime", "Adventure Time World"},
        {"hub_ateam", "The A-Team World"},
        {"hub_opus_ghostbusters", "Ghostbusters (2016) World"},
        {"hub_harrypotter", "Harry Potter World"},
        {"hub_opus_mi", "Mission: Impossible World"},
        {"hub_opus_et", "E.T. World"},
        {"hub_opus_fantasticbeasts", "Fantastic Beasts World"},
        {"hub_opus_gremlins", "Gremlins World"},
        {"hub_opus_sonic", "Sonic the Hedgehog World"},
        {"hub_opus_knightrider", "Knight Rider World"},
        {"hub_opus_legobatman", "The LEGO Batman Movie World"},
        {"hub_opus_legocity", "LEGO City World"},
        {"hub_goonies", "The Goonies World"},
        {"hub_opus_powerpuffgirls", "The Powerpuff Girls World"},
        {"hub_opus_beetlejuice", "Beetlejuice World"},
        {"hub_opus_teentitansgo", "Teen Titans Go! World"},
    };
    for (const auto& [k, label] : kExact) {
        if (key == k || a == k) {
            return std::string(label);
        }
    }

    // Prefix fallback when only `area` is supplied without full path (e.g. "opus_adventuretimea2").
    for (const auto& [k, label] : kExact) {
        if (k.size() >= 6 && a.size() > k.size() && a.compare(0, k.size(), k) == 0) {
            return std::string(label);
        }
    }

    return {};
}

void Start(const std::filesystem::path& root) {
    const std::filesystem::path ini = root / "launcher.ini";
    const bool enabled = GetPrivateProfileIntW(L"launcher", L"discord_rpc", 1, ini.c_str()) != 0;

    Config cfg;
    cfg.app_id = ReadIniUtf8(ini, L"discord_app_id", kDefaultAppId);
    cfg.large_image = ReadIniUtf8(ini, L"discord_large_image", kDefaultCoverUrl);
    cfg.button_label = ReadIniUtf8(ini, L"discord_button_label", kDefaultButtonLabel);
    cfg.button_url = ReadIniUtf8(ini, L"discord_button_url", kDefaultButtonUrl);
    cfg.show_world = GetPrivateProfileIntW(L"launcher", L"discord_show_world", 1, ini.c_str()) != 0;
    cfg.show_figures = GetPrivateProfileIntW(L"launcher", L"discord_show_figures", 1, ini.c_str()) != 0;
    cfg.show_trophies = GetPrivateProfileIntW(L"launcher", L"discord_show_trophies", 1, ini.c_str()) != 0;

    LoadFigureNames(root);

    std::lock_guard lock(g_mutex);
    if (g_running) return;
    g_cfg = std::move(cfg);
    g_enabled.store(enabled, std::memory_order_relaxed);
    g_start_timestamp = static_cast<int64_t>(std::time(nullptr));
    g_stop = false;
    g_dirty = true;
    g_running = true;
    g_thread = std::thread(WorkerMain);
}

void Stop() {
    {
        std::lock_guard lock(g_mutex);
        if (!g_running) return;
        g_stop = true;
        g_dirty = true;
    }
    g_cv.notify_all();
    if (g_thread.joinable()) {
        g_thread.join();
    }
    std::lock_guard lock(g_mutex);
    g_running = false;
}

void SetEnabled(bool enabled) {
    g_enabled.store(enabled, std::memory_order_relaxed);
    {
        std::lock_guard lock(g_mutex);
        g_dirty = true;
    }
    g_cv.notify_all();
}

bool IsEnabled() {
    return g_enabled.load(std::memory_order_relaxed);
}

void OnArea(const std::string& area, const std::string& lower_path) {
    std::string display = ResolveAreaDisplayName(area, lower_path);
    if (display.empty()) return;
    bool changed = false;
    {
        std::lock_guard lock(g_mutex);
        if (g_current_area_display != display) {
            g_current_area_display = std::move(display);
            g_dirty = true;
            changed = true;
        }
    }
    if (changed) {
        g_cv.notify_all();
    }
}

void NotifyStateChanged() {
    {
        std::lock_guard lock(g_mutex);
        g_dirty = true;
    }
    g_cv.notify_all();
}

} // namespace runtime::discord_rpc
