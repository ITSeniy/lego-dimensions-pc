#include "trophy_manager.h"
#include "trophy_sounds.h"
#include "trophy_trp.h"
#include "trophy_popup.h"
#include "trophy_save.h"
#include "hle/overrides/hle_filesystem.h"
#include "common/trophy_sound_player.h"
#include "runtime/lang.h"
#include "hle_log.h"

#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#endif
#include <fstream>
#include <sstream>
#include <chrono>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <thread>
#include <atomic>

namespace hle::trophy {

TrophyManager& TrophyManager::Instance() {
    static TrophyManager s_instance;
    return s_instance;
}

TrophyManager::TrophyManager() = default;

void TrophyManager::Init(const std::filesystem::path& root_path, const std::filesystem::path& saves_dir) {
    {
        std::lock_guard lock(m_mutex);
        m_root_path = root_path;
        m_saves_dir = saves_dir;

        std::error_code ec;
        // Prefer assets/trophy/NPWR07423_00.xml
        auto dir = m_root_path / "assets" / "trophy";
        std::filesystem::create_directories(dir, ec);
        m_xml_path = dir / "NPWR07423_00.xml";

        m_initialized = true;
        LoadTrophyXml();
        std::string marker;
        std::ifstream(dir / ".retro_done") >> marker;
        m_retroactive_disabled = marker == "reset";
        // 3.0: os icones vem do trophy00.trp do jogo do jogador (atualizacao primeiro: traz os das DLCs)
        const auto icons = dir / "NPWR07423_00" / "Icons";
        if (trophy_trp::EnsureIcons(icons, {hle::fs::App0Patch(), hle::fs::App0()})) {
            log::Tagged("TROPHY", "trophy icons ready in %s", icons.string().c_str());
        } else {
            log::Tagged("TROPHY", "trophy icons not found (no sce_sys\\trophy\\trophy00.trp in the game folder)");
        }
    }
}

const TrophyDef* TrophyManager::FindDef(int trophy_id) const {
    size_t count = 0;
    const TrophyDef* defs = GetTrophyDefs(&count);
    for (size_t i = 0; i < count; ++i) {
        if (defs[i].id == trophy_id) {
            return &defs[i];
        }
    }
    return nullptr;
}

bool TrophyManager::IsUnlocked(int trophy_id) const {
    std::lock_guard lock(m_mutex);
    if (trophy_id < 0 || trophy_id >= 128) return false;
    const int word = trophy_id / 32;
    const int bit = trophy_id % 32;
    return (m_flags[word] & (1u << bit)) != 0;
}

uint64_t TrophyManager::GetTimestamp(int trophy_id) const {
    std::lock_guard lock(m_mutex);
    if (trophy_id < 0 || trophy_id >= 128) return 0;
    return m_timestamps[trophy_id];
}

void TrophyManager::GetProgress(int* unlocked, int* total, int* plat, int* gold, int* silver, int* bronze) const {
    std::lock_guard lock(m_mutex);
    size_t count = 0;
    const TrophyDef* defs = GetTrophyDefs(&count);
    int u = 0, p = 0, g = 0, s = 0, b = 0;
    for (size_t i = 0; i < count; ++i) {
        if (IsUnlocked(defs[i].id)) {
            ++u;
            if (defs[i].type == 'P') ++p;
            else if (defs[i].type == 'G') ++g;
            else if (defs[i].type == 'S') ++s;
            else if (defs[i].type == 'B') ++b;
        }
    }
    if (unlocked) *unlocked = u;
    if (total) *total = static_cast<int>(count);
    if (plat) *plat = p;
    if (gold) *gold = g;
    if (silver) *silver = s;
    if (bronze) *bronze = b;
}

void TrophyManager::GetUnlockState(uint32_t* flags, uint32_t* count) {
    std::lock_guard lock(m_mutex);
    if (!flags || !count) return;
    std::memcpy(flags, m_flags, sizeof(m_flags));

    // The game eboot uses *count as an upper bounds check in its internal UnlockTrophy method:
    //   0x55742f: cmp dword ptr [this + 0x2c], ecx   (cmp trophy_count, trophy_id)
    //   0x557432: jbe 0x557460                        (if trophy_count <= trophy_id: return 0 / fail)
    // Returning the count of unlocked trophies (e.g. 0 or 3) caused any trophy with ID >= count
    // to be rejected as out-of-bounds, preventing achievements from unlocking.
    // We must return the capacity / total trophy limit for this context (128).
    *count = 128;
}

bool TrophyManager::UnlockTrophy(int trophy_id, int* platinum_id) {
    SaveSnapshot snap;
    {
        std::lock_guard lock(m_mutex);
        if (!RecordUnlock(trophy_id, platinum_id)) return false;
        snap = CaptureSaveSnapshotLocked();
    }
    // Persist XML and trophies.dat off-thread without holding m_mutex so RenderThread never stalls
    // on MOVEFILE_WRITE_THROUGH disk flushes when a trophy unlocks.
    DispatchSaveAsync(std::move(snap));
    return true;
}

bool TrophyManager::RecordUnlock(int trophy_id, int* platinum_id) {
    if (trophy_id < 0 || trophy_id >= 128) return false;

    if (platinum_id) {
        *platinum_id = -1;
    }

    const int word = trophy_id / 32;
    const int bit = trophy_id % 32;
    if (m_flags[word] & (1u << bit)) {
        // Already unlocked
        return false;
    }

    m_flags[word] |= (1u << bit);
    const auto now = std::chrono::system_clock::now();
    m_timestamps[trophy_id] = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();

    const TrophyDef* def = FindDef(trophy_id);
    log::Tagged("TROPHY", "Unlocked [%c] ID=%d '%s'", def ? def->type : '?', trophy_id, def ? def->name_en : "");

    // Check platinum (if base game trophies 1..38 are all unlocked, unlock platinum ID 0)
    bool all_base = true;
    for (int i = 1; i <= 38; ++i) {
        const int w = i / 32;
        const int b = i % 32;
        if (!(m_flags[w] & (1u << b))) {
            all_base = false;
            break;
        }
    }

    m_toast_queue.push_back(trophy_id); // O som toca junto com o pop-up em Update().

    if (all_base && !(m_flags[0] & 1u)) {
        m_flags[0] |= 1u;
        m_timestamps[0] = m_timestamps[trophy_id];
        if (platinum_id) {
            *platinum_id = 0;
        }
        m_toast_queue.push_back(0);
        log::Tagged("TROPHY", "PLATINUM UNLOCKED!");
    }
    m_toast_work_pending.store(true, std::memory_order_release);

    return true;
}

namespace {

// 3.0: sino curto feito aqui mesmo (nao e o som de console nenhum), para os estilos sem som embutido (Wii U, Switch).
// notas: (frequencia, inicio em s); cada uma decai sozinha.
std::vector<unsigned char> Chime(std::initializer_list<std::pair<float, float>> notes, float seconds, float decay) {
    constexpr int kRate = 44100;
    const int frames = static_cast<int>(seconds * kRate);
    std::vector<float> mix(frames, 0.0f);
    for (const auto& [freq, start] : notes) {
        for (int i = static_cast<int>(start * kRate); i < frames; ++i) {
            const float t = static_cast<float>(i) / kRate - start;
            const float env = std::exp(-t * decay) * std::min(1.0f, t * 400.0f);
            mix[i] += env * (std::sin(6.2831853f * freq * t) + 0.25f * std::sin(6.2831853f * 2.0f * freq * t));
        }
    }
    std::vector<unsigned char> wav(44 + frames * 2);
    auto put32 = [&](size_t at, uint32_t v) { std::memcpy(&wav[at], &v, 4); };
    auto put16 = [&](size_t at, uint16_t v) { std::memcpy(&wav[at], &v, 2); };
    std::memcpy(&wav[0], "RIFF", 4), put32(4, static_cast<uint32_t>(36 + frames * 2)), std::memcpy(&wav[8], "WAVEfmt ", 8);
    put32(16, 16), put16(20, 1), put16(22, 1), put32(24, kRate), put32(28, kRate * 2), put16(32, 2), put16(34, 16);
    std::memcpy(&wav[36], "data", 4), put32(40, static_cast<uint32_t>(frames * 2));
    for (int i = 0; i < frames; ++i) {
        const float v = std::clamp(mix[i] * 0.28f, -1.0f, 1.0f);
        put16(44 + i * 2, static_cast<uint16_t>(static_cast<int16_t>(v * 32767.0f)));
    }
    return wav;
}

// mp3 (ou wav) por MCI numa thread propria: abre, toca ate o fim e fecha
#ifdef _WIN32
void PlayMci(const std::filesystem::path& path) {
    std::wstring raw = path.wstring();
    if (raw.empty()) {
        return;
    }
    // Prefer WinMM PlaySoundW directly for .wav files (avoids MCI command-string parsing altogether).
    std::wstring ext = path.extension().wstring();
    for (wchar_t& c : ext) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    if (ext == L".wav") {
        PlaySoundW(raw.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
        return;
    }
    // For non-WAV (e.g. MP3), resolve short 8.3 path when available and reject quotes/control chars to
    // prevent MCI command-string injection or parsing failures.
    wchar_t short_buf[MAX_PATH] = {};
    const DWORD n = GetShortPathNameW(raw.c_str(), short_buf, MAX_PATH);
    std::wstring safe = (n > 0 && n < MAX_PATH) ? std::wstring(short_buf, n) : raw;
    for (wchar_t c : safe) {
        if (c == L'"' || c == L'\r' || c == L'\n' || c == L'\0') {
            return;
        }
    }
    static std::atomic<int> s_counter{0};
    const std::wstring alias = L"ld_trophy_" + std::to_wstring(++s_counter);
    std::thread([safe, alias] {
        const std::wstring open = L"open \"" + safe + L"\" type mpegvideo alias " + alias;
        if (mciSendStringW(open.c_str(), nullptr, 0, nullptr) == 0) {
            mciSendStringW((L"play " + alias + L" wait").c_str(), nullptr, 0, nullptr);
            mciSendStringW((L"close " + alias).c_str(), nullptr, 0, nullptr);
        }
    }).detach();
}
#endif

} // namespace

void TrophyManager::PlayPreviewSound() {
    PlayTrophySound('G');
}

void TrophyManager::PlayTrophySound(char type) {
    std::string choice, style;
    std::filesystem::path root_path;
    {
        std::lock_guard lock(m_mutex);
        choice = m_sound_type;
        style = m_popup_style;
        root_path = m_root_path;
    }
    if (choice == "off" || choice == "desligado" || choice == "none") {
        return;
    }
    // 3.0: "auto" = o som do console do pop-up; PlayStation / Xbox / Steam forcam a familia
    std::string key = style;
    if (choice == "playstation" && style.rfind("ps", 0) != 0) key = "ps5";
    if (choice == "xbox" && style.rfind("xbox", 0) != 0) key = "xbox";
    if (choice == "steam") key = "steam";
    const std::string file = key == "xbox" ? "xboxone" : key;

    // 1) o som que o jogador colocou: assets\trophy\sounds\<estilo>_<grau>.wav / .mp3 (ex.: ps5_platinum), depois <estilo>
    std::error_code ec;
    const auto sounds = root_path / "assets" / "trophy" / "sounds";
    const char* tier = type == 'P' ? "_platinum" : type == 'G' ? "_gold" : type == 'S' ? "_silver" : "_bronze";
    for (const std::string& name : {file + tier, file}) {
        if (const auto wav = sounds / (name + ".wav"); std::filesystem::exists(wav, ec)) {
            trophy_sound::PlayWavFile(wav);
            return;
        }
#ifdef _WIN32
        if (const auto mp3 = sounds / (name + ".mp3"); std::filesystem::exists(mp3, ec)) {
            PlayMci(mp3);
            return;
        }
#endif
    }
    // 2) o som personalizado antigo (um para todos)
    if (const auto custom = root_path / "assets" / "custom_trophy" / "trophy.wav"; std::filesystem::exists(custom, ec)) {
        trophy_sound::PlayWavFile(custom);
        return;
    }
    // 3) os sons que ja vem no port
    const void* sound = kTrophySoundPlaystation;
    size_t sound_len = kTrophySoundPlaystation_len;
    if (key.rfind("xbox", 0) == 0) {
        sound = kTrophySoundXbox;
        sound_len = kTrophySoundXbox_len;
    } else if (key == "steam") {
        sound = kTrophySoundSteam;
        sound_len = kTrophySoundSteam_len;
    } else if (key == "wiiu") {
        static const auto s_wiiu = Chime({{1046.5f, 0.0f}, {1318.5f, 0.09f}, {1568.0f, 0.18f}, {2093.0f, 0.27f}}, 1.1f, 5.0f);
        sound = s_wiiu.data();
        sound_len = s_wiiu.size();
    } else if (key == "switch") {
        static const auto s_switch = Chime({{1318.5f, 0.0f}, {1975.5f, 0.075f}}, 0.55f, 9.0f);
        sound = s_switch.data();
        sound_len = s_switch.size();
    }
    trophy_sound::PlayWavMemory(sound, sound_len);
}

void TrophyManager::SetSoundType(const std::string& sound_name) {
    std::lock_guard lock(m_mutex);
    m_sound_type = sound_name;
}

std::string TrophyManager::GetSoundType() const {
    std::lock_guard lock(m_mutex);
    return m_sound_type;
}

void TrophyManager::CycleSoundType() {
    std::lock_guard lock(m_mutex);
    if (m_sound_type == "auto") m_sound_type = "playstation";
    else if (m_sound_type == "playstation") m_sound_type = "xbox";
    else if (m_sound_type == "xbox") m_sound_type = "steam";
    else if (m_sound_type == "steam") m_sound_type = "off";
    else m_sound_type = "auto";
}

void TrophyManager::SetPopupStyle(const std::string& style) {
    std::lock_guard lock(m_mutex);
    m_popup_style = style;
}

std::string TrophyManager::GetPopupStyle() const {
    std::lock_guard lock(m_mutex);
    return m_popup_style;
}

void TrophyManager::CyclePopupStyle() {
    std::lock_guard lock(m_mutex);
    static const char* const kOrder[] = {"ps5", "ps4", "ps3", "xbox", "xbox360", "wiiu", "steam", "switch"}; // trophy_popup
    size_t i = 0;
    while (i < 8 && m_popup_style != kOrder[i]) ++i;
    m_popup_style = kOrder[(i + 1) % 8];
}

void TrophyManager::Update(float delta_sec) {
    // Lock-free fast path on the 99.99% of frames with no active or queued trophy toast.
    if (!m_toast_work_pending.load(std::memory_order_acquire)) {
        return;
    }
    char play_sound_type = 0;
    {
        std::lock_guard lock(m_mutex);

        if (m_active_toast.active) {
            m_active_toast.time_remaining -= delta_sec;
            if (m_active_toast.time_remaining <= 0.0f) {
                m_active_toast.active = false;
                m_toast_cooldown = 0.25f; // Small pause between consecutive toasts
            }
        } else if (m_toast_cooldown > 0.0f) {
            m_toast_cooldown -= delta_sec;
        } else if (!m_toast_queue.empty()) {
            const int next_id = m_toast_queue.front();
            m_toast_queue.pop_front();

            const TrophyDef* def = FindDef(next_id);
            if (def) {
                m_active_toast.trophy_id = next_id;
                m_active_toast.type = def->type;
                m_active_toast.title = lang::Pt() ? def->name_pt : def->name_en;
                m_active_toast.desc = lang::Pt() ? def->desc_pt : def->desc_en;
                m_active_toast.popup_style = m_popup_style;
                m_active_toast.total_duration = hle::trophy_popup::Duration(m_popup_style, def->type); // 3.0: o tempo de cada console
                m_active_toast.time_remaining = m_active_toast.total_duration;
                m_active_toast.active = true;
                play_sound_type = def->type;
            }
        }
        m_has_active_toast.store(m_active_toast.active, std::memory_order_release);
        const bool more_work = m_active_toast.active || m_toast_cooldown > 0.0f || !m_toast_queue.empty();
        m_toast_work_pending.store(more_work, std::memory_order_release);
    }
    if (play_sound_type != 0) {
        // Dispatch sound filesystem checks / WinMM audio playback off the RenderThread.
        std::thread([this, play_sound_type] { PlayTrophySound(play_sound_type); }).detach();
    }
}

bool TrophyManager::HasActiveToast() const {
    return m_has_active_toast.load(std::memory_order_acquire);
}

ToastState TrophyManager::GetActiveToast() const {
    std::lock_guard lock(m_mutex);
    return m_active_toast;
}

void TrophyManager::ResetTrophies() {
    SaveSnapshot snap;
    {
        std::lock_guard lock(m_mutex);
        std::memset(m_flags, 0, sizeof(m_flags));
        std::memset(m_timestamps, 0, sizeof(m_timestamps));
        m_toast_queue.clear();
        m_active_toast.active = false;
        m_toast_cooldown = 0.0f;
        m_has_active_toast.store(false, std::memory_order_release);
        m_toast_work_pending.store(false, std::memory_order_release);

        // Respeita a redefinição explícita, mesmo se o jogador abrir o mesmo save.
        m_retroactive_disabled = true;
        auto marker = m_root_path / "assets" / "trophy" / ".retro_done";
        std::ofstream m(marker, std::ios::trunc);
        if (m) m << "reset\n";

        snap = CaptureSaveSnapshotLocked();
    }
    WriteSaveSnapshot(snap);
    log::Tagged("TROPHY", "All trophies reset to locked state.");
}

void TrophyManager::LoadTrophyXml() {
    std::error_code ec;
    if (std::filesystem::exists(m_xml_path, ec)) {
        std::ifstream file(m_xml_path);
        if (file) {
            std::string line;
            while (std::getline(file, line)) {
                auto pos = line.find("<trophy id=\"");
                if (pos == std::string::npos) continue;

                pos += 12;
                int id = std::atoi(line.c_str() + pos);
                if (id < 0 || id >= 128) continue;

                if (line.find("unlockstate=\"true\"") != std::string::npos) {
                    m_flags[id / 32] |= (1u << (id % 32));
                    auto ts_pos = line.find("timestamp=\"");
                    if (ts_pos != std::string::npos) {
                        uint64_t ts = std::strtoull(line.c_str() + ts_pos + 11, nullptr, 10);
                        if (ts > m_timestamps[id]) {
                            m_timestamps[id] = ts;
                        }
                    }
                }
            }
            log::Tagged("TROPHY", "Loaded trophy XML: %s", m_xml_path.string().c_str());
        }
    }

    // Always merge unlocked trophies and timestamps from trophies.dat if available
    const std::filesystem::path dat_paths[] = {
        m_root_path / "assets" / "trophy" / "trophies.dat",
        m_saves_dir / "trophies.dat",
        m_root_path / "assets" / "savedata0" / "trophies.dat"
    };
    for (const auto& p : dat_paths) {
        std::ifstream dat(p, std::ios::binary);
        if (!dat) continue;
        char magic[4] = {};
        dat.read(magic, 4);
        if (std::memcmp(magic, "LDT1", 4) == 0) {
            uint32_t c = 0;
            uint32_t file_flags[4] = {};
            uint64_t file_timestamps[128] = {};
            dat.read(reinterpret_cast<char*>(&c), 4);
            dat.read(reinterpret_cast<char*>(file_flags), sizeof(file_flags));
            dat.read(reinterpret_cast<char*>(file_timestamps), sizeof(file_timestamps));
            for (int i = 0; i < 4; ++i) {
                m_flags[i] |= file_flags[i];
            }
            for (int i = 0; i < 128; ++i) {
                if (file_timestamps[i] > m_timestamps[i]) {
                    m_timestamps[i] = file_timestamps[i];
                }
            }
            log::Tagged("TROPHY", "Loaded/merged trophies.dat from %s (%u in file)", p.string().c_str(), c);
        }
    }
}

TrophyManager::SaveSnapshot TrophyManager::CaptureSaveSnapshotLocked() {
    SaveSnapshot snap{};
    snap.gen = ++m_save_gen;
    snap.xml_path = m_xml_path;
    snap.root_path = m_root_path;
    snap.saves_dir = m_saves_dir;
    std::memcpy(snap.flags, m_flags, sizeof(snap.flags));
    std::memcpy(snap.timestamps, m_timestamps, sizeof(snap.timestamps));
    return snap;
}

void TrophyManager::DispatchSaveAsync(SaveSnapshot snap) {
    std::thread([snap = std::move(snap)] {
#ifdef _WIN32
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
        WriteSaveSnapshot(snap);
    }).detach();
}

void TrophyManager::WriteSaveSnapshot(const SaveSnapshot& snap) {
    static std::mutex s_save_io_mutex;
    static uint64_t s_written_gen = 0;
    std::lock_guard io_lock(s_save_io_mutex);
    if (snap.gen < s_written_gen) {
        return; // A newer unlock snapshot was already persisted.
    }

    auto atomic_replace = [](const std::filesystem::path& tmp, const std::filesystem::path& dst) {
#ifdef _WIN32
        if (!MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            std::error_code ec;
            std::filesystem::rename(tmp, dst, ec);
        }
#else
        std::error_code ec;
        std::filesystem::rename(tmp, dst, ec);
#endif
    };

    std::filesystem::path xml_tmp = snap.xml_path;
    xml_tmp += ".tmp";
    {
        std::ofstream out(xml_tmp, std::ios::binary | std::ios::trunc);
        if (!out) return;

        out << "<?xml version=\"1.0\"?>\n";
        out << "<trophyconf version=\"1.1\" platform=\"ps4\" policy=\"large\">\n";
        out << "\t<npcommid>NPWR07423_00</npcommid>\n";
        out << "\t<trophyset-version>01.09</trophyset-version>\n";
        out << "\t<parental-level license-area=\"default\">0</parental-level>\n";
        for (int g = 1; g <= 13; ++g) {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "%03d", g);
            out << "\t<group id=\"" << buf << "\" />\n";
        }

        size_t count = 0;
        const TrophyDef* defs = GetTrophyDefs(&count);
        for (size_t i = 0; i < count; ++i) {
            const auto& d = defs[i];
            char id_str[16];
            std::snprintf(id_str, sizeof(id_str), "%03d", d.id);
            const bool unlocked = (d.id >= 0 && d.id < 128) && ((snap.flags[d.id / 32] & (1u << (d.id % 32))) != 0);
            const char* pid = d.id == 0 ? "-1" : "000";

            out << "\t<trophy id=\"" << id_str << "\" hidden=\"no\" ttype=\"" << d.type << "\" pid=\"" << pid << "\"";
            if (unlocked) {
                out << " unlockstate=\"true\" timestamp=\"" << snap.timestamps[d.id] << "\"";
            }
            out << " />\n";
        }
        out << "</trophyconf>\n";
        out.flush();
        if (!out.good()) return;
    }
    atomic_replace(xml_tmp, snap.xml_path);

    // Write binary trophies.dat atomically to all locations
    uint32_t total_unlocked = 0;
    for (int i = 0; i < 4; ++i) {
        uint32_t w = snap.flags[i];
        while (w) {
            total_unlocked += (w & 1);
            w >>= 1;
        }
    }

    const std::filesystem::path dat_paths[] = {
        snap.root_path / "assets" / "trophy" / "trophies.dat",
        snap.saves_dir / "trophies.dat",
        snap.root_path / "assets" / "savedata0" / "trophies.dat"
    };

    for (const auto& p : dat_paths) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        const std::filesystem::path tmp = p.wstring() + L".tmp";
        bool ok = false;
        {
            std::ofstream dat(tmp, std::ios::binary | std::ios::trunc);
            if (dat) {
                dat.write("LDT1", 4);
                dat.write(reinterpret_cast<const char*>(&total_unlocked), 4);
                dat.write(reinterpret_cast<const char*>(snap.flags), sizeof(snap.flags));
                dat.write(reinterpret_cast<const char*>(snap.timestamps), sizeof(snap.timestamps));
                dat.flush();
                ok = dat.good();
            }
        }
        if (ok) {
            atomic_replace(tmp, p);
        }
    }
    s_written_gen = snap.gen;
}

void TrophyManager::CheckRetroactiveSave(const std::filesystem::path& main_file) {
    {
        std::lock_guard lock(m_mutex);
        if (!m_initialized || m_retroactive_disabled || !m_checked_saves.insert(main_file).second) return;
    }

    const auto progress = ReadSaveTrophies(main_file);
    if (!progress) return;

    int unlocked = 0;
    SaveSnapshot snap;
    {
        std::lock_guard lock(m_mutex);
        if (m_retroactive_disabled) return;
        for (size_t id = 1; id < progress->size(); ++id) {
            if (progress->test(id) && RecordUnlock(static_cast<int>(id), nullptr)) ++unlocked;
        }
        if (unlocked) snap = CaptureSaveSnapshotLocked();
    }
    if (unlocked) DispatchSaveAsync(std::move(snap));
    log::Tagged("TROPHY", "Save check: %s, %d new trophy(s)",
                hle::fs::PathText(main_file.parent_path().filename()).c_str(), unlocked);
}

} // namespace hle::trophy
