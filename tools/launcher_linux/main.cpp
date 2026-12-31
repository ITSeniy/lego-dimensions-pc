// Native Linux Launcher for LEGO Dimensions PC — 1:1 visual & functional parity with Windows launcher.cpp.
// Custom-drawn 960x600 console-style UI (inspired by the inFAMOUS Second Son PC port launcher by Castlesea,
// GPL-2.0-or-later): frameless dark window, game backdrop (sce_sys/pic1.png), game NuFont (font_nxg.ft2 DXT5),
// yellow PLAY bar with pulsing glow, sliding highlight bar, 6 Settings tabs with "< value >" rows,
// full keyboard + mouse + SDL3 controller navigation, Mods/Tools popups, 78-trophy viewer with icons &
// SDL3 sound previews, Multiplayer Quick-Play & Room modals, Player Nicknames, PKG extractor, Save Transfer,
// Prepare / Precompile Shaders, Toy Pad auto-launch & game process watcher.
#include "common/game_region.h"
#include "common/nu_font.h"
#include "common/toypad_process.h"
#include "common/trophy_sound_player.h"
#include "hle/trophy_defs.h"
#include "hle/trophy_trp.h"

#include <SDL3/SDL.h>

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QTableWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

// ---- Design palette & geometry (exact match with tools/dist/ui.h and launcher.cpp) ----
constexpr int kW = 960, kH = 600, kBar = 30;
constexpr int kPackVersion = 78;

const QColor kBg(17, 19, 28);
const QColor kPanel(27, 30, 43);
const QColor kField(36, 40, 56);
const QColor kBorder(56, 62, 84);
const QColor kText(236, 238, 246);
const QColor kMuted(150, 158, 182);
const QColor kAccent(255, 200, 20);
const QColor kAccentDark(232, 168, 0);
const QColor kBlue(70, 170, 255);
const QColor kGreen(80, 210, 130);
const QColor kRed(255, 100, 100);
const QColor kAmber(255, 180, 60);

const char* const kDefaultMpServer = "wss://lego-dimensions-mp-server.onrender.com";

// ---- Language (PT / EN, exact parity with ui::Pt / ui::T) ----
bool g_pt_lang = false;

bool DetectSystemPt() {
    if (const char* env = std::getenv("LD_LANG"); env && *env) {
        return std::strncmp(env, "pt", 2) == 0 || std::strncmp(env, "PT", 2) == 0;
    }
    for (const char* v : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        if (const char* val = std::getenv(v); val && *val) {
            return std::strncmp(val, "pt", 2) == 0 || std::strncmp(val, "PT", 2) == 0;
        }
    }
    return false;
}

inline bool Pt() { return g_pt_lang; }
inline QString T(const char* pt, const char* en) { return QString::fromUtf8(Pt() ? pt : en); }

QString LogText(const QString& text) {
    if (Pt()) return text;
    static const std::pair<const char*, const char*> kMap[] = {
        {"ERRO ", "ERROR "}, {"AVISO ", "WARNING "}, {"INSTALADO ", "INSTALLED "},
        {"GRAVADO ", "WRITTEN "}, {"ATUALIZADO ", "UPDATED "}, {"PRONTO ", "READY "},
    };
    for (const auto& [src, dst] : kMap) {
        const QString s = QString::fromUtf8(src);
        if (text.startsWith(s)) return QString::fromUtf8(dst) + text.mid(s.size());
    }
    return text;
}

// ---- Option tables (exact match with launcher.cpp + Linux DLSS 4 / DLAA) ----
const std::vector<QString> kResolutions = {
    "nativa",
    "1280x720", "1366x768", "1600x900", "1920x1080", "2560x1440", "3200x1800", "3840x2160", "5120x2880", "6144x3456", "7680x4320",
    "1280x800", "1440x900", "1680x1050", "1920x1200", "2560x1600", "2880x1800", "3840x2400",
    "2560x1080", "3440x1440", "3840x1600", "5120x2160", "3840x1080", "5120x1440", "7680x2160",
    "1024x768", "1600x1200",
};
const std::vector<QString> kRenderScales = {"50", "67", "75", "85", "100", "125", "150", "200"};
const std::vector<QString> kFpsModes = {"30", "60", "livre", "livre_sem_vsync"};
const std::vector<QString> kUpscalers = {"off", "fsr1", "dlss"};
const std::vector<QString> kAntiAliasing = {"off", "taa", "dlaa", "spatial"};
const std::vector<QString> kAnisotropyLevels = {"0", "2", "4", "8", "16"};
const std::vector<QString> kTargetResolutions = {
    "auto", "1280x720", "1600x900", "1920x1080", "2560x1080", "2560x1440", "3440x1440", "3840x2160", "5120x2880", "6144x3456", "7680x4320",
};
const std::vector<QString> kAspectModes = {"encher", "16x9"};
const std::vector<QString> kBlankFreqs = {"900", "600", "300", "120", "60"};
const std::vector<QString> kPopupStyles = {"ps5", "ps4", "ps3", "xbox", "xbox360", "wiiu", "steam", "switch"};
const std::vector<QString> kTrophySounds = {"auto", "playstation", "xbox", "steam", "desligado"};

struct LabeledChoice {
    const char* code;
    const char* pt;
    const char* en;
};

const std::vector<LabeledChoice> kLanguages = {
    {"auto", "Automático (Sistema)", "Automatic (System)"},
    {"pt", "Português (Brasil)", "Português (Brasil)"},
    {"en", "English", "English"},
    {"es", "Español (Castellano)", "Español (Castellano)"},
    {"es-mx", "Español (Latinoamérica)", "Español (Latinoamérica)"},
    {"fr", "Français", "Français"},
    {"de", "Deutsch", "Deutsch"},
    {"it", "Italiano", "Italiano"},
    {"nl", "Nederlands", "Nederlands"},
    {"da", "Dansk", "Dansk"},
};

const std::vector<LabeledChoice> kIconChoices = {
    {"auto", "Automático", "Automatic"}, {"ps4", "PS4", "PS4"}, {"ps3", "PS3", "PS3"},
    {"360", "Xbox 360", "Xbox 360"}, {"xboxone", "Xbox One", "Xbox One"}, {"wiiu", "Wii U", "Wii U"},
    {"keyboard", "Teclado", "Keyboard"},
};

const std::vector<LabeledChoice> kGplChoices = {
    {"auto", "Automático", "Automatic"}, {"ligado", "Ligado", "On"}, {"desligado", "Desligado", "Off"},
};

QString StepVec(const std::vector<QString>& list, const QString& val, int step) {
    if (list.empty()) return val;
    size_t idx = 0;
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i] == val) { idx = i; break; }
    }
    const size_t n = list.size();
    return list[(idx + n + (step < 0 ? n - 1 : 1)) % n];
}

QString StepChoice(const std::vector<LabeledChoice>& list, const QString& val, int step) {
    size_t idx = 0;
    for (size_t i = 0; i < list.size(); ++i) {
        if (val == list[i].code) { idx = i; break; }
    }
    const size_t n = list.size();
    return QString::fromUtf8(list[(idx + n + (step < 0 ? n - 1 : 1)) % n].code);
}

const LabeledChoice& FindChoice(const std::vector<LabeledChoice>& list, const QString& code) {
    for (const auto& c : list) {
        if (code == c.code) return c;
    }
    return list.front();
}

// ---- UTF-8 INI helper preserving exact Windows [launcher] schema ----
class IniFile {
    struct CiLess {
        bool operator()(const std::string& a, const std::string& b) const {
            const size_t n = std::min(a.size(), b.size());
            for (size_t i = 0; i < n; ++i) {
                const unsigned char ca = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(a[i])));
                const unsigned char cb = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(b[i])));
                if (ca != cb) return ca < cb;
            }
            return a.size() < b.size();
        }
    };

    static std::string Trim(std::string_view s) {
        size_t b = 0;
        while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
        size_t e = s.size();
        while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
        return std::string(s.substr(b, e - b));
    }

public:
    explicit IniFile(const fs::path& p) : path_(p) { Reload(); }

    void Reload() {
        sections_.clear();
        std::ifstream in(path_, std::ios::binary);
        if (!in) return;
        std::string line, cur = "launcher";
        bool first_line = true;
        while (std::getline(in, line)) {
            if (first_line) {
                first_line = false;
                if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
                    static_cast<unsigned char>(line[1]) == 0xBB && static_cast<unsigned char>(line[2]) == 0xBF) {
                    line.erase(0, 3);
                }
            }
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const std::string trimmed = Trim(line);
            if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#') continue;
            if (trimmed.front() == '[' && trimmed.back() == ']') {
                const std::string sec = Trim(std::string_view(trimmed).substr(1, trimmed.size() - 2));
                if (!sec.empty()) cur = sec;
                continue;
            }
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = Trim(std::string_view(line).substr(0, eq));
            if (key.empty()) continue;
            sections_[cur][key] = line.substr(eq + 1);
        }
    }

    QString Get(const QString& key, const QString& fallback = {}, const std::string& sec = "launcher") const {
        auto sit = sections_.find(sec);
        if (sit == sections_.end()) return fallback;
        auto it = sit->second.find(key.toStdString());
        if (it == sit->second.end()) return fallback;
        return QString::fromUtf8(it->second.c_str());
    }

    void Set(const QString& key, const QString& val, const std::string& sec = "launcher") {
        sections_[sec][key.toStdString()] = val.toStdString();
    }

    bool Save() const {
        std::error_code ec;
        if (!path_.parent_path().empty()) fs::create_directories(path_.parent_path(), ec);
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        auto write_sec = [&](const std::string& name, const std::map<std::string, std::string, CiLess>& kv) {
            out << "[" << name << "]\n";
            for (const auto& [k, v] : kv) out << k << "=" << v << "\n";
            out << "\n";
        };
        if (auto it = sections_.find("launcher"); it != sections_.end()) {
            write_sec("launcher", it->second);
        }
        for (const auto& [name, kv] : sections_) {
            if (CiLess()(name, "launcher") || CiLess()("launcher", name)) write_sec(name, kv);
        }
        return out.good();
    }

private:
    fs::path path_;
    std::map<std::string, std::map<std::string, std::string, CiLess>, CiLess> sections_;
};

QString CleanPathStr(QString s) {
    s = s.trimmed();
    while (!s.isEmpty() && (s.endsWith('/') || s.endsWith('\\') || s.endsWith('"'))) s.chop(1);
    while (!s.isEmpty() && s.startsWith('"')) s.remove(0, 1);
    return s;
}

QString NativeResolution() {
    if (QScreen* sc = QGuiApplication::primaryScreen()) {
        const QSize sz = sc->size() * sc->devicePixelRatio();
        return QString("%1x%2").arg(sz.width()).arg(sz.height());
    }
    return "1920x1080";
}

bool CpuHasAvx512() {
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
    return __builtin_cpu_supports("avx512f") != 0;
#else
    return false;
#endif
}

QString NewRoomCode() {
    static const char kChars[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    std::random_device rd;
    QString code;
    for (int i = 0; i < 8; ++i) code.append(QChar(kChars[rd() % 32]));
    return code;
}

QString CleanRoom(const QString& room) {
    QString out;
    for (QChar ch : room) {
        const QChar u = ch.toUpper();
        if ((u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9')) out.append(u);
    }
    if (out.size() > 12) out.truncate(12);
    return out;
}

// ---- Game NuFont (.ft2 DXT5) decoder & renderer (exact match with launcher.cpp) ----
enum Tint { kTintWhite, kTintYellow, kTintDim, kTintCount };

struct LegoFont : nu_font::NuFont {
    QImage atlases[kTintCount];
};

void DecodeDxt5(const uint8_t* src, int w, int h, uint32_t* out) {
    for (int by = 0; by < h / 4; ++by) {
        for (int bx = 0; bx < w / 4; ++bx, src += 16) {
            uint8_t alpha[8] = {src[0], src[1]};
            if (alpha[0] > alpha[1]) {
                for (int i = 1; i < 7; ++i) alpha[i + 1] = uint8_t(((7 - i) * alpha[0] + i * alpha[1]) / 7);
            } else {
                for (int i = 1; i < 5; ++i) alpha[i + 1] = uint8_t(((5 - i) * alpha[0] + i * alpha[1]) / 5);
                alpha[6] = 0;
                alpha[7] = 255;
            }
            uint64_t abits = 0;
            for (int i = 0; i < 6; ++i) abits |= uint64_t(src[2 + i]) << (8 * i);
            const uint16_t c0 = src[8] | (src[9] << 8), c1 = src[10] | (src[11] << 8);
            const uint32_t cbits = src[12] | (src[13] << 8) | (src[14] << 16) | (uint32_t(src[15]) << 24);
            int rgb[4][3];
            for (int i = 0; i < 2; ++i) {
                const uint16_t c = i ? c1 : c0;
                rgb[i][0] = ((c >> 11) & 31) * 255 / 31;
                rgb[i][1] = ((c >> 5) & 63) * 255 / 63;
                rgb[i][2] = (c & 31) * 255 / 31;
            }
            for (int k = 0; k < 3; ++k) {
                rgb[2][k] = (2 * rgb[0][k] + rgb[1][k]) / 3;
                rgb[3][k] = (rgb[0][k] + 2 * rgb[1][k]) / 3;
            }
            for (int p = 0; p < 16; ++p) {
                const int* c = rgb[(cbits >> (2 * p)) & 3];
                const uint32_t a = alpha[(abits >> (3 * p)) & 7];
                out[(by * 4 + p / 4) * w + bx * 4 + p % 4] =
                    (a << 24) | (uint32_t(c[0]) << 16) | (uint32_t(c[1]) << 8) | uint32_t(c[2]);
            }
        }
    }
}

std::unique_ptr<LegoFont> ParseLegoFont(const std::vector<uint8_t>& data) {
    auto font = std::make_unique<LegoFont>();
    if (!nu_font::Parse(data, font.get())) return nullptr;
    std::vector<uint32_t> argb(size_t(font->width) * font->height);
    DecodeDxt5(data.data() + font->blocks, font->width, font->height, argb.data());
    const QColor tints[kTintCount] = {QColor(255, 255, 255), kAccent, QColor(150, 152, 160)};
    for (int t = 0; t < kTintCount; ++t) {
        QImage img(font->width, font->height, QImage::Format_ARGB32);
        const uint32_t tr = tints[t].red(), tg = tints[t].green(), tb = tints[t].blue();
        for (int y = 0; y < font->height; ++y) {
            auto* row = reinterpret_cast<uint32_t*>(img.scanLine(y));
            for (int x = 0; x < font->width; ++x) {
                const uint32_t p = argb[size_t(y) * font->width + x];
                row[x] = (p & 0xFF000000u) |
                         ((((p >> 16) & 255) * tr / 255) << 16) |
                         ((((p >> 8) & 255) * tg / 255) << 8) |
                         ((p & 255) * tb / 255);
            }
        }
        font->atlases[t] = img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    }
    return font;
}

// ---- Dark modal stylesheet shared across all sub-dialogs ----
const char* kDarkDialogQss =
    "QDialog, QWidget { background-color: #11131c; color: #eceef6; font-family: 'Noto Sans', 'DejaVu Sans', sans-serif; font-size: 10pt; }"
    "QLabel#Title { color: #ffc814; font-size: 15pt; font-weight: 800; }"
    "QLabel#Hint { color: #969eb6; font-size: 9.5pt; }"
    "QLabel#FieldLabel { color: #969eb6; font-size: 8.5pt; font-weight: 700; }"
    "QLineEdit, QComboBox { background-color: #242838; border: 1px solid #383e54; border-radius: 7px; padding: 7px 10px; color: #eceef6; }"
    "QLineEdit:focus, QComboBox:focus { border: 1.5px solid #ffc814; }"
    "QPushButton { background-color: #242838; border: 1px solid #383e54; border-radius: 8px; padding: 9px 18px; color: #eceef6; font-weight: 600; }"
    "QPushButton:hover { background-color: #30364a; border-color: #969eb6; }"
    "QPushButton#Primary { background-color: #ffc814; color: #1c1600; border: none; font-weight: 800; }"
    "QPushButton#Primary:hover { background-color: #ffd646; }"
    "QTableWidget { background-color: #171a26; alternate-background-color: #1c2030; border: 1px solid #383e54; gridline-color: #272d40; color: #eceef6; }"
    "QTableWidget::item:selected { background-color: #2a3a5c; }"
    "QHeaderView::section { background-color: #1b1e2b; color: #ffc814; border: none; border-bottom: 1px solid #383e54; padding: 6px; font-weight: 700; }";

// ---- SDL3 Gamepad poller (Xbox, DualShock 4, DualSense, Switch Pro) ----
struct PadSnapshot {
    uint32_t buttons = 0; // bit0=Up, bit1=Down, bit2=Left, bit3=Right, bit4=A, bit5=B, bit6=Start, bit7=LB, bit8=RB
};

class SdlPad {
public:
    SdlPad() {
        SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
        if (SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
            inited_ = true;
            RefreshDevices();
        }
    }
    ~SdlPad() {
        for (SDL_Gamepad* g : pads_) SDL_CloseGamepad(g);
        pads_.clear();
        if (inited_) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    }

    PadSnapshot Poll() {
        PadSnapshot out{};
        if (!inited_) return out;
        SDL_UpdateGamepads();
        if (++scan_div_ % 90 == 0) RefreshDevices();
        constexpr int kStick = 16000;
        for (SDL_Gamepad* g : pads_) {
            if (!SDL_GamepadConnected(g)) continue;
            const int lx = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX);
            const int ly = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY);
            if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_UP) || ly < -kStick) out.buttons |= (1u << 0);
            if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_DOWN) || ly > kStick) out.buttons |= (1u << 1);
            if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_LEFT) || lx < -kStick) out.buttons |= (1u << 2);
            if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || lx > kStick) out.buttons |= (1u << 3);
            if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_SOUTH)) out.buttons |= (1u << 4);
            if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_EAST)) out.buttons |= (1u << 5);
            if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_START)) out.buttons |= (1u << 6);
            if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) out.buttons |= (1u << 7);
            if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) out.buttons |= (1u << 8);
        }
        return out;
    }

private:
    void RefreshDevices() {
        for (auto it = pads_.begin(); it != pads_.end();) {
            if (!SDL_GamepadConnected(*it)) {
                SDL_CloseGamepad(*it);
                it = pads_.erase(it);
            } else {
                ++it;
            }
        }
        int count = 0;
        if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
            for (int i = 0; i < count; ++i) {
                bool have = false;
                for (SDL_Gamepad* g : pads_) {
                    if (SDL_GetGamepadID(g) == ids[i]) { have = true; break; }
                }
                if (!have) {
                    if (SDL_Gamepad* g = SDL_OpenGamepad(ids[i])) pads_.push_back(g);
                }
            }
            SDL_free(ids);
        }
    }

    bool inited_ = false;
    int scan_div_ = 0;
    std::vector<SDL_Gamepad*> pads_;
};

// ---- Main Launcher Window (exact 1:1 960x600 custom-drawn UI) ----
class LauncherWindow : public QWidget {
    Q_OBJECT
public:
    enum class Screen { kMain, kSettings };
    enum SettingsTab { kTabFiles, kTabDisplay, kTabGraphics, kTabGame, kTabTrophies, kTabAdvanced, kTabCount };
    enum class Task { kPrepare, kCheck, kUpdate, kPkg, kDub };
    enum class RowKind { kFolder, kChoice, kAction };
    enum class DubState { kOff, kOn, kPending };

    enum Hot {
        kHotNone, kHotClose, kHotMinimize, kHotPlay, kHotMpPlay, kHotShaders, kHotPrepare, kHotSettings, kHotMods, kHotTools, kHotQuit,
        kHotBack, kHotTabs,
        kHotTab0 = 20, kHotRow0 = 100, kHotLeft0 = 200, kHotRight0 = 300
    };

    struct Spot {
        QRectF rect;
        int id;
    };

    struct Row {
        int tab;
        RowKind kind;
        QString label, hint, value;
        std::function<void(int)> change;
    };

    struct StatusInfo {
        QString game, patch, dlcs, shaders;
        QColor game_c, patch_c, dlcs_c, shaders_c;
    };

    LauncherWindow(const fs::path& explicit_root, bool self_test)
        : self_test_(self_test) {
        setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
        setAttribute(Qt::WA_OpaquePaintEvent, true);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setWindowTitle("LEGO Dimensions PC");

        exe_dir_ = fs::path(QCoreApplication::applicationDirPath().toStdString());
        repo_dir_ = DetectRepoDir();
        root_dir_ = DetectRootDir(explicit_root);
        dev_tree_ = fs::is_regular_file(repo_dir_ / "CMakeLists.txt") && fs::is_directory(repo_dir_ / "src");

        if (fs::is_regular_file(repo_dir_ / "tools" / "dist" / "app_256.png")) {
            setWindowIcon(QIcon(QString::fromStdString((repo_dir_ / "tools" / "dist" / "app_256.png").string())));
        }

        // Fit 960x600 cleanly to work area on small screens (exact FitWindow behavior)
        if (QScreen* sc = QGuiApplication::primaryScreen()) {
            const QRect avail = sc->availableGeometry();
            const float fit = std::min(float(avail.width() - 40) / kW, float(avail.height() - 40) / kH);
            scale_ = fit < 1.0f ? std::max(0.5f, fit) : 1.0f;
            const int ww = int(kW * scale_ + 0.5f);
            const int wh = int(kH * scale_ + 0.5f);
            setFixedSize(ww, wh);
            move(avail.left() + (avail.width() - ww) / 2, avail.top() + (avail.height() - wh) / 2);
        } else {
            setFixedSize(kW, kH);
        }

        // Language init from launcher.ini (unless self_test)
        if (!self_test_) {
            const IniFile ini(IniPath());
            const QString lang = ini.Get("idioma", "en");
            if (lang == "pt") g_pt_lang = true;
            else if (lang == "auto") g_pt_lang = DetectSystemPt();
            else g_pt_lang = false;
        } else {
            g_pt_lang = false;
        }

        version_ = ReadVersion();
        net_ = new QNetworkAccessManager(this);
        clock_.start();

        if (!self_test_) {
            LoadSettings();
            WakeMpServer();
            EnsureTrophyIcons();

            // 60 Hz animation & SDL3 controller timer (matches Windows kPadTimer = 16ms)
            anim_timer_ = new QTimer(this);
            connect(anim_timer_, &QTimer::timeout, this, &LauncherWindow::OnTick);
            anim_timer_->start(16);

            // Process watcher (500 ms: restores launcher & closes Toy Pad when game exits)
            watch_timer_ = new QTimer(this);
            connect(watch_timer_, &QTimer::timeout, this, &LauncherWindow::WatchGameProcess);
            watch_timer_->start(500);

            // Background update check on startup (only for non-dev installed builds)
            QTimer::singleShot(1000, this, [this] {
                if (!busy_ && !dev_tree_) CheckUpdate(false);
            });
        }
    }

    ~LauncherWindow() override {
        trophy_sound::Stop();
        TerminateActiveTask();
    }

    int RunSelfTest(const fs::path& report_path) {
        std::vector<std::string> failures;
        auto check = [&](bool ok, const std::string& msg) { if (!ok) failures.push_back(msg); };
        check(LogText("INSTALADO Example") == "INSTALLED Example", "mod protocol display translation");
        check(LogText("/tmp/ERRO folder") == "/tmp/ERRO folder", "path changed by log translation");
        check(SaveFolderLabel("") == SaveFolderLabel("savedata0") &&
              SaveFolderLabel("?") == SaveFolderLabel("savedata0"), "invalid save label fallback");
        // Test synthetic NuFont DXT5 parsing
        {
            std::vector<uint8_t> blob(0x40, 0);
            auto be32 = [&](uint32_t v) { for (int s = 24; s >= 0; s -= 8) blob.push_back(uint8_t(v >> s)); };
            auto bef = [&](float f) { uint32_t v; std::memcpy(&v, &f, 4); be32(v); };
            std::memcpy(blob.data() + 8, "TNFN", 4);
            blob.resize(0x36);
            blob.insert(blob.end(), {'R', 'O', 'T', 'V'});
            be32(2);
            bef(0); bef(0); bef(4);
            bef(4); bef(0); bef(3);
            blob.insert(blob.end(), {'R', 'O', 'T', 'V'});
            be32(2);
            blob.insert(blob.end(), {0, 'A', 0, 0, 0, 'B', 0, 1});
            const uint32_t line_bits = 0x41000000;
            for (int i = 0; i < 4; ++i) blob[0x36 - 0x14 + i] = uint8_t(line_bits >> (24 - 8 * i));
            const size_t dds = blob.size();
            for (int i = 0; i < 4; ++i) blob[i] = uint8_t((dds - 4) >> (24 - 8 * i));
            std::vector<uint8_t> header(128, 0);
            std::memcpy(header.data(), "DDS ", 4);
            header[12] = 8; header[16] = 8;
            std::memcpy(header.data() + 84, "DXT5", 4);
            blob.insert(blob.end(), header.begin(), header.end());
            const uint8_t white[16] = {255, 255, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0};
            const uint8_t clear[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
            blob.insert(blob.end(), std::begin(white), std::end(white));
            blob.insert(blob.end(), std::begin(clear), std::end(clear));
            blob.insert(blob.end(), std::begin(white), std::end(white));
            blob.insert(blob.end(), std::begin(clear), std::end(clear));
            auto f = ParseLegoFont(blob);
            check(f != nullptr, "game font parse");
            if (f) {
                check(f->glyphs.size() == 2 && f->chars.count(L'B') && f->chars[L'B'] == 1, "game font glyph table");
                check(f->line == 8.0f && f->width == 8 && f->height == 8, "game font sheet size");
                check(qAlpha(f->atlases[kTintWhite].pixel(0, 0)) == 255 && qAlpha(f->atlases[kTintWhite].pixel(4, 0)) == 0, "game font DXT5 decode");
            }
            blob[9] = 'X';
            check(ParseLegoFont(blob) == nullptr, "game font rejects foreign file");
        }

        QImage canvas(width(), height(), QImage::Format_ARGB32);
        auto test_layout = [&](Screen sc, int tab, bool busy, const char* name) {
            screen_ = sc;
            tab_ = tab;
            busy_ = busy;
            focus_ = FocusOrder().front();
            {
                QPainter p(&canvas);
                PaintUi(p, width(), height(), 0.0f);
            }
            const QRectF client(0, 0, width(), height());
            for (const auto& s : spots_) {
                check(client.contains(s.rect.topLeft()) && s.rect.right() <= width() + 0.5 && s.rect.bottom() <= height() + 0.5,
                      std::string("spot outside window: ") + name + " " + std::to_string(s.id));
            }
            if (sc == Screen::kSettings) {
                for (int t = 0; t < kTabCount; ++t) {
                    const auto it = std::find_if(spots_.begin(), spots_.end(), [&](const Spot& s) { return s.id == kHotTab0 + t; });
                    if (it == spots_.end()) { check(false, std::string("tab not drawn: ") + name); continue; }
                    const int hit = HitTest(it->rect.center().x(), it->rect.center().y());
                    check(hit == kHotTab0 + t, std::string("tab click hit wrong tab: ") + name + " " + std::to_string(t));
                }
            }
            const auto order = FocusOrder();
            for (int id : order) {
                const auto it = std::find_if(spots_.begin(), spots_.end(), [&](const Spot& s) { return s.id == id; });
                check(it != spots_.end(), std::string("focus item not drawn: ") + name + " " + std::to_string(id));
                if (it == spots_.end() || id == kHotTabs) continue;
                for (int other : order) {
                    if (other == id || other == kHotTabs) continue;
                    const auto jt = std::find_if(spots_.begin(), spots_.end(), [&](const Spot& s) { return s.id == other; });
                    if (jt != spots_.end()) {
                        const QRectF inter = it->rect.intersected(jt->rect);
                        if (inter.width() > 1.0 && inter.height() > 1.0) {
                            check(false, std::string("overlapping items: ") + name + " " + std::to_string(id) + " " + std::to_string(other));
                        }
                    }
                }
            }
            std::vector<int> seen{focus_};
            for (size_t i = 1; i < order.size(); ++i) {
                Navigate(1);
                seen.push_back(focus_);
            }
            std::sort(seen.begin(), seen.end());
            check(std::unique(seen.begin(), seen.end()) - seen.begin() == std::ptrdiff_t(order.size()),
                  std::string("focus does not visit every item: ") + name);
        };
        test_layout(Screen::kMain, 0, false, "main");
        test_layout(Screen::kMain, 0, true, "main busy");
        for (int t = 0; t < kTabCount; ++t) test_layout(Screen::kSettings, t, false, ("settings " + std::to_string(t)).c_str());

        std::ofstream out(report_path, std::ios::trunc);
        if (!out) return 2;
        out << "{\"passed\":" << (failures.empty() ? "true" : "false") << ",\"pages\":" << (2 + kTabCount)
            << ",\"scale\":" << scale_ << ",\"failures\":[";
        for (size_t i = 0; i < failures.size(); ++i) out << (i ? "," : "") << '"' << failures[i] << '"';
        out << "]}\n";
        return failures.empty() ? 0 : 1;
    }

    int SaveScreenshots(const fs::path& dir) {
        LoadSettings();
        LoadLegoFont();
        RefreshSettingsData();
        std::error_code ec;
        fs::create_directories(dir, ec);
        QImage canvas(width(), height(), QImage::Format_ARGB32);
        int saved = 0;
        for (int page = -1; page < kTabCount; ++page) {
            screen_ = page < 0 ? Screen::kMain : Screen::kSettings;
            tab_ = std::max(page, 0);
            underline_w_ = 0.0f;
            if (page < 0) {
                focus_ = kHotPlay;
            } else {
                const auto order = FocusOrder();
                focus_ = order.size() > 1 ? order[1] : order.front();
            }
            FixFocus();
            bar_placed_ = false;
            for (int pass = 0; pass < 2; ++pass) {
                bar_alpha_ = 1.0f;
                QPainter p(&canvas);
                PaintUi(p, width(), height(), 0.0f);
            }
            const fs::path file = dir / (page < 0 ? std::string("main.png") : ("settings_" + std::to_string(page) + ".png"));
            if (canvas.save(QString::fromStdString(file.string()), "PNG")) ++saved;
        }
        return saved == 1 + kTabCount ? 0 : 1;
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const qint64 now_ms = clock_.elapsed();
        const float dt = last_paint_ms_ ? std::clamp(float(now_ms - last_paint_ms_) / 1000.0f, 0.0f, 0.05f) : 0.0f;
        last_paint_ms_ = now_ms;
        QPainter p(this);
        PaintUi(p, width(), height(), dt);
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        if (dragging_) {
            move((ev->globalPosition() - drag_offset_).toPoint());
            return;
        }
        const int hit = HitTest(ev->position().x(), ev->position().y());
        if (hit != hover_) {
            hover_ = hit;
            update();
        }
        setCursor(hit != kHotNone && hit != kHotTabs ? Qt::PointingHandCursor : Qt::ArrowCursor);
    }

    void leaveEvent(QEvent*) override {
        hover_ = kHotNone;
        update();
    }

    void mousePressEvent(QMouseEvent* ev) override {
        if (ev->button() != Qt::LeftButton) return;
        const int hit = HitTest(ev->position().x(), ev->position().y());
        if (ev->position().y() < S(kBar) && hit != kHotClose && hit != kHotMinimize) {
            dragging_ = true;
            drag_offset_ = ev->globalPosition() - frameGeometry().topLeft();
            return;
        }
        pad_used_ = false;
        if (hit != kHotNone && hit != kHotClose && hit != kHotMinimize && !(hit >= kHotLeft0 && hit < kHotRight0 + 100)) {
            const auto order = FocusOrder();
            if (std::find(order.begin(), order.end(), hit) != order.end()) focus_ = hit;
        }
        if (hit != kHotNone) Activate(hit);
    }

    void mouseReleaseEvent(QMouseEvent*) override {
        dragging_ = false;
    }

    void keyPressEvent(QKeyEvent* ev) override {
        pad_used_ = false;
        switch (ev->key()) {
        case Qt::Key_Up: Navigate(-1); break;
        case Qt::Key_Down: Navigate(1); break;
        case Qt::Key_Tab: Navigate(ev->modifiers() & Qt::ShiftModifier ? -1 : 1); break;
        case Qt::Key_Backtab: Navigate(-1); break;
        case Qt::Key_Left: Cycle(-1); break;
        case Qt::Key_Right: Cycle(1); break;
        case Qt::Key_PageUp: if (screen_ == Screen::kSettings) SwitchTab(-1); break;
        case Qt::Key_PageDown: if (screen_ == Screen::kSettings) SwitchTab(1); break;
        case Qt::Key_Return:
        case Qt::Key_Enter:
        case Qt::Key_Space: Activate(focus_); break;
        case Qt::Key_Escape:
        case Qt::Key_Backspace: Back(); break;
        default: QWidget::keyPressEvent(ev); break;
        }
    }

    void closeEvent(QCloseEvent* ev) override {
        if (busy_) {
            const auto ans = QMessageBox::question(
                this, "LEGO Dimensions PC",
                T("A preparação ainda está rodando. Fechar mesmo assim?", "The preparation is still running. Close anyway?"));
            if (ans != QMessageBox::Yes) {
                ev->ignore();
                return;
            }
            TerminateActiveTask();
        }
        trophy_sound::Stop();
        SaveSettings();
        ev->accept();
    }

private:
    void TerminateActiveTask() {
        if (!active_proc_) return;
        QProcess* proc = active_proc_;
        active_proc_ = nullptr;
        if (proc->state() != QProcess::NotRunning) {
            const qint64 pid = proc->processId();
            if (pid > 0) ::kill(-static_cast<pid_t>(pid), SIGTERM);
            proc->terminate();
            if (!proc->waitForFinished(1500)) {
                if (pid > 0) ::kill(-static_cast<pid_t>(pid), SIGKILL);
                proc->kill();
                proc->waitForFinished(500);
            }
        }
    }

    float S(float v) const { return v * scale_; }
    QRectF U(float x, float y, float w, float h) const { return QRectF(S(x), S(y), S(w), S(h)); }

    fs::path IniPath() const { return root_dir_ / "launcher.ini"; }
    fs::path ModsDir() const { return root_dir_ / "mods"; }
    fs::path LogsDir() const { return dev_tree_ ? (repo_dir_ / "build-linux" / "logs") : (root_dir_ / "logs"); }

    fs::path DetectRepoDir() const {
        std::error_code ec;
        if (fs::is_directory(exe_dir_.parent_path() / "tools" / "setup", ec)) return exe_dir_.parent_path();
        if (fs::is_directory(exe_dir_ / "tools" / "setup", ec)) return exe_dir_;
        return exe_dir_.parent_path();
    }

    fs::path DetectRootDir(const fs::path& explicit_root) const {
        std::error_code ec;
        if (!explicit_root.empty()) return explicit_root;
        if (!self_test_) {
            QSettings prefs("LegoDimensionsPC", "LinuxLauncher");
            const QString saved = prefs.value("root_dir").toString();
            if (!saved.isEmpty() && fs::is_directory(saved.toStdString(), ec)) return saved.toStdString();
        }
        if (fs::is_regular_file(exe_dir_ / "launcher.ini", ec)) return exe_dir_;
        if (fs::is_regular_file(repo_dir_ / "launcher.ini", ec)) return repo_dir_;
        const fs::path docs = fs::path(QDir::homePath().toStdString()) / "Documents" / "LEGO Dimensions PC";
        if (fs::is_directory(docs, ec)) return docs;
        return repo_dir_;
    }

    fs::path FindToypadBinary() const {
        std::error_code ec;
        for (const fs::path& c : {
                 root_dir_ / "tools" / "LegoToypad",
                 repo_dir_ / "tools" / "LegoToypad",
                 repo_dir_.parent_path() / "LegoToypad" / "build" / "LegoToypad",
                 exe_dir_ / "LegoToypad",
                 repo_dir_ / "build-linux" / "LegoToypad",
                 root_dir_ / "build-linux" / "LegoToypad",
                 root_dir_ / "LegoToypad",
             }) {
            if (fs::is_regular_file(c, ec) && ::access(c.string().c_str(), X_OK) == 0) return c;
        }
        return {};
    }

    fs::path FindBinary(const char* name) const {
        std::error_code ec;
        for (const fs::path& c : {exe_dir_ / name, repo_dir_ / "build-linux" / name,
                                  root_dir_ / "build-linux" / name, root_dir_ / "tools" / name, root_dir_ / name}) {
            if (fs::is_regular_file(c, ec) && ::access(c.string().c_str(), X_OK) == 0) return c;
        }
        return {};
    }

    fs::path FindSetupScript(const char* name) const {
        std::error_code ec;
        for (const fs::path& c : {repo_dir_ / "tools" / "setup" / name, root_dir_ / "tools" / "setup" / name}) {
            if (fs::is_regular_file(c, ec)) return c;
        }
        return {};
    }

    QString ReadVersion() const {
        const fs::path vp = dev_tree_ ? (repo_dir_ / "tools" / "dist" / "VERSION") : (root_dir_ / "version.txt");
        std::ifstream in(vp);
        std::string text;
        std::getline(in, text);
        while (!text.empty() && (text.back() == '\r' || text.back() == ' ')) text.pop_back();
        return QString::fromStdString(text.empty() ? "?" : text) + (dev_tree_ ? " dev" : "");
    }

    // ---- Game / patch / DLC / preparation checks ----
    bool Prepared() const {
        std::error_code ec;
        return fs::is_regular_file(root_dir_ / "assets" / "decrypted_elfs" / "eboot.bin.elf", ec);
    }

    bool AotReady() const {
        std::error_code ec;
        return fs::is_regular_file(root_dir_ / "assets" / "shaders_aot" / "aot_pairs.pak", ec);
    }

    bool NeedsPrepare() const { return !Prepared() || !AotReady(); }

    int PreparedValue(const char* key) const {
        std::ifstream in(root_dir_ / "assets" / "preparado.txt");
        std::string line;
        const std::string prefix = std::string(key) + "=";
        while (std::getline(in, line)) {
            if (line.rfind(prefix, 0) == 0) return std::atoi(line.c_str() + prefix.size());
        }
        return 0;
    }

    bool GameFolderOk() const {
        std::error_code ec;
        if (game_dir_.isEmpty()) return false;
        const fs::path g(game_dir_.toStdString());
        return fs::is_regular_file(g / "eboot.bin", ec) && fs::is_regular_file(g / "sce_sys" / "param.sfo", ec);
    }

    static bool HasPatchDats(const fs::path& dir) {
        std::error_code ec;
        for (fs::directory_iterator chunk(dir / "data", ec), end; !ec && chunk != end; chunk.increment(ec)) {
            std::error_code ec2;
            for (fs::directory_iterator f(chunk->path(), ec2), e2; !ec2 && f != e2; f.increment(ec2)) {
                const std::string n = f->path().filename().string();
                if (n.size() > 5 && strncasecmp(n.c_str(), "PATCH", 5) == 0) return true;
            }
        }
        return false;
    }

    static int CountDlcs(const QString& dir) {
        if (dir.isEmpty()) return 0;
        return static_cast<int>(game_region::AddcontPacks(dir.toStdString()).size());
    }

    fs::path FindDlc(const fs::path& game) const {
        if (game.empty()) return {};
        const std::string tid = game_region::TitleId(game);
        const std::string name = game.filename().string();
        std::vector<fs::path> candidates = {
            game / "dlcs", game / "Dlcs",
            game.parent_path() / "dlcs" / name, game.parent_path() / "Dlcs" / name,
            game.parent_path() / "addcont" / name, game / "addcont" / name,
        };
        if (!tid.empty()) {
            candidates.push_back(game.parent_path() / "addcont" / tid);
            candidates.push_back(game / "addcont" / tid);
            candidates.push_back(root_dir_ / "game_files" / "addcont" / tid);
        } else {
            candidates.push_back(root_dir_ / "game_files" / "addcont" / "CUSA01176");
            candidates.push_back(root_dir_ / "game_files" / "addcont" / "CUSA00935");
        }
        for (const auto& c : candidates) {
            if (CountDlcs(QString::fromStdString(c.string())) > 0) return c;
        }
        return {};
    }

    QString ResolveFolderFromIni(const QString& raw, const std::vector<const char*>& fallbacks) const {
        std::error_code ec;
        const QString cleaned = CleanPathStr(raw);
        if (!cleaned.isEmpty() && fs::is_directory(cleaned.toStdString(), ec)) return cleaned;
        for (const char* rel : fallbacks) {
            const fs::path cand = root_dir_ / rel;
            if (fs::is_directory(cand, ec)) return QString::fromStdString(cand.string());
        }
        return {};
    }

    // ---- Artwork & Game Font (.ft2) ----
    void LoadArt(const fs::path& game) {
        art_ = QImage();
        std::error_code ec;
        if (!game.empty()) {
            for (const char* name : {"pic1.png", "pic0.png", "icon0.png"}) {
                const fs::path p = game / "sce_sys" / name;
                if (fs::is_regular_file(p, ec)) {
                    QImage img(QString::fromStdString(p.string()));
                    if (!img.isNull()) { art_ = std::move(img); break; }
                }
            }
        }
        backdrop_ = QImage();
        EnsureLegoFont();
        update();
    }

    void LoadLegoFont() {
        lego_font_.reset();
        std::error_code ec;
        for (const fs::path& path : {root_dir_ / "assets" / "launcher" / "font.ft2",
                                     repo_dir_ / "assets" / "launcher" / "font.ft2"}) {
            const auto sz = fs::file_size(path, ec);
            if (ec || sz == 0 || sz > 4 * 1024 * 1024) continue;
            std::ifstream in(path, std::ios::binary);
            std::vector<uint8_t> data(static_cast<size_t>(sz));
            if (!in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(sz))) continue;
            if (auto f = ParseLegoFont(data)) {
                lego_font_ = std::move(f);
                return;
            }
        }
    }

    void EnsureLegoFont() {
        if (font_running_ || self_test_ || lego_font_ || !GameFolderOk()) return;
        LoadLegoFont();
        if (lego_font_) return;
        const fs::path script = FindSetupScript("launcher_art.py");
        if (script.empty()) return;
        font_running_ = true;
        auto* proc = new QProcess(this);
        QStringList args = {QString::fromStdString(script.string()), "--app0", game_dir_,
                            "--out", QString::fromStdString((root_dir_ / "assets" / "launcher").string())};
        if (!patch_dir_.isEmpty()) args << "--patch" << patch_dir_;
        connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this, [this, proc](int, QProcess::ExitStatus) {
            font_running_ = false;
            proc->deleteLater();
            LoadLegoFont();
            update();
        });
        connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError err) {
            if (err == QProcess::FailedToStart) {
                font_running_ = false;
                proc->deleteLater();
            }
        });
        proc->start("python3", args);
    }

    void BuildBackdrop(int w, int h) {
        backdrop_ = QImage(w, h, QImage::Format_ARGB32_Premultiplied);
        QPainter p(&backdrop_);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.fillRect(0, 0, w, h, QColor(7, 9, 18));
        const float bar = S(kBar);
        if (!art_.isNull()) {
            const float iw = float(art_.width()), ih = float(art_.height());
            const float area = h - bar;
            const float k = std::max(w / iw, area / ih);
            p.drawImage(QRectF(w - iw * k, bar + (area - ih * k) / 2.0f, iw * k, ih * k), art_);
        }
        QLinearGradient shade(0, 0, w * 0.62, 0);
        shade.setColorAt(0.0, QColor(6, 8, 16, 245));
        shade.setColorAt(0.45, QColor(6, 8, 16, 205));
        shade.setColorAt(1.0, QColor(6, 8, 16, 0));
        p.fillRect(QRectF(0, bar, w * 0.62 + 1.0, h - bar), shade);

        QLinearGradient floor_g(0, h * 0.70, 0, h);
        floor_g.setColorAt(0.0, QColor(0, 0, 0, 0));
        floor_g.setColorAt(1.0, QColor(0, 0, 0, 200));
        p.fillRect(QRectF(0, h * 0.70, w, h * 0.30 + 1.0), floor_g);

        p.fillRect(QRectF(0, 0, w, bar), QColor(5, 6, 12, 235));
    }

    float LegoTextWidth(const QString& text, float size_u) const {
        if (!lego_font_) {
            QFont f("Noto Sans");
            f.setPixelSize(std::max(1, int(S(size_u * 0.56f))));
            f.setBold(true);
            return float(QFontMetricsF(f).horizontalAdvance(text));
        }
        const float k = S(size_u) / lego_font_->line;
        const float overlap = lego_font_->line * 0.05f;
        float w = 0.0f;
        for (QChar qc : text) {
            const wchar_t c = static_cast<wchar_t>(qc.unicode());
            if (c <= 32) { w += lego_font_->line * 0.28f * k; continue; }
            auto it = lego_font_->chars.find(c);
            w += (it == lego_font_->chars.end()) ? (lego_font_->line * 0.3f * k) : ((lego_font_->glyphs[it->second].w - overlap) * k);
        }
        return w;
    }

    void DrawLegoText(QPainter& p, const QString& text, float x, float y, float size_u, int tint) const {
        if (!lego_font_ || lego_font_->atlases[tint].isNull()) {
            QFont f("Noto Sans");
            f.setPixelSize(std::max(1, int(S(size_u * 0.56f))));
            f.setBold(true);
            const QColor colors[kTintCount] = {kText, kAccent, kMuted};
            p.setFont(f);
            p.setPen(colors[tint]);
            p.drawText(QRectF(x, y, 2000, S(size_u)), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, text);
            return;
        }
        const float k = S(size_u) / lego_font_->line;
        const float overlap = lego_font_->line * 0.05f;
        const QImage& atlas = lego_font_->atlases[tint];
        for (QChar qc : text) {
            const wchar_t c = static_cast<wchar_t>(qc.unicode());
            if (c <= 32) { x += lego_font_->line * 0.28f * k; continue; }
            auto it = lego_font_->chars.find(c);
            if (it == lego_font_->chars.end()) { x += lego_font_->line * 0.3f * k; continue; }
            const auto& g = lego_font_->glyphs[it->second];
            p.drawImage(QRectF(x, y, g.w * k, S(size_u)), atlas, QRectF(g.x, g.y, g.w, lego_font_->line));
            x += (g.w - overlap) * k;
        }
    }

    void DrawPlainText(QPainter& p, const QString& text, const QRectF& box, float size_u, const QColor& color,
                       bool bold = false, Qt::Alignment align = Qt::AlignLeft | Qt::AlignTop, bool wrap = false, bool path_elide = false) const {
        QFont f("Noto Sans");
        f.setPixelSize(std::max(1, int(S(size_u))));
        f.setBold(bold);
        p.setFont(f);
        p.setPen(color);
        if (wrap) {
            p.drawText(box, align | Qt::TextWordWrap, text);
        } else {
            const QString elided = QFontMetricsF(f).elidedText(text, path_elide ? Qt::ElideMiddle : Qt::ElideRight, box.width());
            p.drawText(box, align | Qt::TextSingleLine, elided);
        }
    }

    void DrawProgressBar(QPainter& p, const QRectF& r, int pct) const {
        const qreal rad = r.height() / 2.0;
        p.setPen(Qt::NoPen);
        p.setBrush(kField);
        p.drawRoundedRect(r, rad, rad);
        if (pct <= 0) return;
        QRectF fill = r;
        fill.setWidth(std::max(r.height(), r.width() * std::min(pct, 100) / 100.0));
        QLinearGradient grad(r.left(), 0, r.right(), 0);
        grad.setColorAt(0.0, kBlue);
        grad.setColorAt(1.0, kAccent);
        p.setBrush(grad);
        p.drawRoundedRect(fill, rad, rad);
    }

    static bool BarItem(int id) {
        return id == kHotMpPlay || id == kHotShaders || id == kHotPrepare || id == kHotSettings || id == kHotMods ||
               id == kHotTools || id == kHotQuit || id == kHotBack || id == kHotTabs ||
               (id >= kHotRow0 && id < kHotLeft0);
    }

    static float Approach(float cur, float target, float dt, float speed) {
        return target + (cur - target) * std::exp(-speed * dt);
    }

    bool Enabled(int id) const {
        if (busy_) return id == kHotQuit || id == kHotClose || id == kHotMinimize;
        if (id == kHotPlay) return GameFolderOk();
        if (id == kHotMpPlay || id == kHotShaders) return GameFolderOk() && Prepared();
        if (id == kHotPrepare) return GameFolderOk();
        return true;
    }

    QString TabName(int tab) const {
        switch (tab) {
        case kTabFiles: return T("ARQUIVOS", "FILES");
        case kTabDisplay: return T("TELA", "DISPLAY");
        case kTabGraphics: return T("GRÁFICOS", "GRAPHICS");
        case kTabGame: return T("JOGO", "GAME");
        case kTabTrophies: return T("CONQUISTAS", "ACHIEVEMENTS");
        default: return T("AVANÇADO", "ADVANCED");
        }
    }

    // ---- Settings rows (exact match with launcher.cpp) ----
    std::vector<QString> SaveFolders() const {
        std::vector<QString> folders{"savedata0"};
        std::error_code ec;
        for (fs::directory_iterator it(root_dir_ / "assets", fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            std::error_code sec;
            if (name.rfind("savedata", 0) == 0 && name != "savedata0" && name.find("teste") == std::string::npos &&
                name.find("bench") == std::string::npos && name.find("backup") == std::string::npos &&
                fs::is_directory(it->path() / "Slot00", sec)) {
                folders.push_back(QString::fromStdString(name));
            }
        }
        return folders;
    }

    QString SaveFolderLabel(const QString& folder) const {
        if (folder.size() <= 8 || !folder.startsWith("savedata") || folder == "savedata0")
            return T("Os seus", "Your saves");
        QString label = folder.mid(8);
        while (!label.isEmpty() && (label.startsWith('_') || label.startsWith('-'))) label.remove(0, 1);
        return label == "100" ? QString("Save 100%") : label;
    }

    QString OnOff(bool on) const { return on ? T("Ligado", "On") : T("Desligado", "Off"); }

    DubState ReadDubMarker(const fs::path& marker) const {
        std::error_code ec;
        if (!fs::exists(marker, ec)) return ec ? DubState::kPending : DubState::kOff;
        std::ifstream in(marker, std::ios::binary);
        char status[16]{};
        in.getline(status, sizeof(status));
        if (std::strcmp(status, "active") == 0) return DubState::kOn;
        if (std::strcmp(status, "inactive") == 0) return DubState::kOff;
        return DubState::kPending;
    }

    DubState ReadDubState() const {
        if (!game_dir_.isEmpty()) {
            const auto st = ReadDubMarker(fs::path(game_dir_.toStdString()) / "backup" / "dublagem_ptbr" / "dublagem_ptbr.state");
            if (st != DubState::kOff) return st;
        }
        return ReadDubMarker(root_dir_ / "assets" / "dublagem_ptbr.state");
    }

    int GetUnlockedTrophiesCount() const {
        const fs::path paths[] = {
            root_dir_ / "assets" / saves_value_.toStdString() / "trophies.dat",
            root_dir_ / "assets" / "savedata0" / "trophies.dat",
            root_dir_ / "assets" / "trophy" / "trophies.dat",
        };
        for (const auto& dat_path : paths) {
            std::ifstream dat(dat_path, std::ios::binary);
            if (!dat) continue;
            char magic[4]{};
            dat.read(magic, 4);
            if (std::memcmp(magic, "LDT1", 4) != 0) continue;
            uint32_t count = 0;
            uint32_t flags[4]{};
            dat.read(reinterpret_cast<char*>(&count), 4);
            dat.read(reinterpret_cast<char*>(flags), 16);
            int unlocked = 0;
            for (int i = 0; i < 78; ++i) {
                if (flags[i / 32] & (1u << (i % 32))) ++unlocked;
            }
            if (unlocked > 0) return unlocked;
        }
        const fs::path xml_path = root_dir_ / "assets" / "trophy" / "NPWR07423_00.xml";
        std::ifstream xml(xml_path);
        std::string line;
        int unlocked = 0;
        while (unlocked < 78 && std::getline(xml, line)) {
            if (line.find("<trophy id=\"") != std::string::npos && line.find("unlockstate=\"true\"") != std::string::npos) {
                ++unlocked;
            }
        }
        return unlocked;
    }

    std::vector<QString> ReadPlayerNames() const {
        std::vector<QString> names(4);
        std::ifstream in(root_dir_ / "jogadores.txt", std::ios::binary);
        std::string line;
        for (int i = 0; i < 4 && std::getline(in, line); ++i) {
            if (i == 0 && line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            std::erase(line, '"');
            names[i] = QString::fromUtf8(line.c_str()).left(16);
        }
        return names;
    }

    void WritePlayerNames(const std::vector<QString>& names) const {
        std::ofstream out(root_dir_ / "jogadores.txt", std::ios::binary | std::ios::trunc);
        for (const QString& n : names) out << n.toUtf8().constData() << "\n";
    }

    QString MpName() const {
        QString name = mp_name_.isEmpty() ? ReadPlayerNames()[0] : mp_name_;
        QString out;
        for (QChar ch : name) {
            if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                ch == ' ' || ch == '-' || ch == '_') {
                out.append(ch);
            }
        }
        if (out.size() > 16) out.truncate(16);
        return out.isEmpty() ? QString("Jogador") : out;
    }

    void RefreshSettingsData() {
        if (self_test_) return;
        cached_saves_ = SaveFolders();
        cached_dlcs_ = CountDlcs(dlc_dir_);
        cached_trophies_ = GetUnlockedTrophiesCount();
        QStringList non_empty;
        for (const QString& n : ReadPlayerNames()) {
            if (!n.isEmpty()) non_empty.push_back(n);
        }
        cached_names_ = non_empty.join(", ");
    }

    std::vector<Row> BuildRows() {
        std::vector<Row> rows;
        auto toggle = [this](bool& opt) {
            return [this, &opt](int) { opt = !opt; SaveSettings(); };
        };

        // ---- Tab 0: FILES ----
        rows.push_back({kTabFiles, RowKind::kFolder, T("Pasta do jogo", "Game folder"),
                        T("O dump do PS4 (CUSA01176 ou CUSA00935). Enter: escolher.", "Your PS4 dump (CUSA01176 or CUSA00935). Enter: choose."),
                        game_dir_.isEmpty() ? T("Escolher...", "Choose...") : game_dir_,
                        [this](int) { BrowseGame(); }});
        rows.push_back({kTabFiles, RowKind::kFolder, T("Pasta da atualização", "Update folder"),
                        T("Só se a 1.24 estiver separada (CUSA01176-patch).", "Only if the 1.24 update is separate (CUSA01176-patch)."),
                        patch_dir_.isEmpty() ? T("Nenhuma / junto do jogo", "None / included in the game") : patch_dir_,
                        [this](int) { BrowsePatch(); }});
        rows.push_back({kTabFiles, RowKind::kFolder, T("Pasta das DLCs", "DLC folder"),
                        cached_dlcs_ ? QString::number(cached_dlcs_) + T(" DLCs encontradas. Enter: escolher.", " DLCs found. Enter: choose.")
                                     : T("Uma subpasta por DLC (formato addcont do shadPS4).", "One subfolder per DLC (shadPS4 addcont layout)."),
                        dlc_dir_.isEmpty() ? T("Nenhuma", "None") : dlc_dir_,
                        [this](int) { BrowseDlc(); }});
        rows.push_back({kTabFiles, RowKind::kFolder, T("Pasta de dados (root)", "Data root folder"),
                        T("Onde ficam assets/, shaders AOT e launcher.ini.", "Where assets/, AOT shaders and launcher.ini live."),
                        QString::fromStdString(root_dir_.string()),
                        [this](int) { BrowseRoot(); }});
        if (cached_saves_.size() > 1) {
            rows.push_back({kTabFiles, RowKind::kChoice, "Saves",
                            T("Outra pasta em assets/ (ex. um save 100%). A dos seus saves não muda.",
                              "Another folder in assets/ (e.g. a 100% save). Your own saves stay as they are."),
                            SaveFolderLabel(saves_value_),
                            [this](int step) { saves_value_ = StepVec(cached_saves_, saves_value_, step); SaveSettings(); }});
        }

        // ---- Tab 1: DISPLAY ----
        rows.push_back({kTabDisplay, RowKind::kChoice, T("Resolução", "Resolution"),
                        T("O jogo é desenhado nessa resolução (ultrawide, 16:10 e 4:3 também).",
                          "The game is drawn at this resolution (ultrawide, 16:10 and 4:3 too)."),
                        res_value_ == "nativa" ? (T("Nativa (", "Native (") + NativeResolution() + ")") : res_value_,
                        [this](int step) { res_value_ = StepVec(kResolutions, res_value_, step); SaveSettings(); }});
        rows.push_back({kTabDisplay, RowKind::kChoice, T("Proporção", "Aspect ratio"),
                        T("Tela que não é 16:9: imagem inteira (mais campo de visão) ou com faixas.",
                          "Screen that isn't 16:9: full picture (wider view) or with bars."),
                        aspect_value_ == "16x9" ? T("16:9 com faixas", "16:9 with bars") : T("Encher a tela", "Fill the screen"),
                        [this](int step) { aspect_value_ = StepVec(kAspectModes, aspect_value_, step); SaveSettings(); }});
        rows.push_back({kTabDisplay, RowKind::kChoice, T("Tela cheia", "Fullscreen"),
                        T("Sem bordas. F11 alterna dentro do jogo.", "Borderless. F11 switches in game."),
                        OnOff(opt_fullscreen_), toggle(opt_fullscreen_)});
        rows.push_back({kTabDisplay, RowKind::kChoice, T("Taxa de quadros", "Frame rate"),
                        T("30 = o do PS4. Desbloqueado: até os Hz do monitor. Sem VSync: mais FPS, imagem pode rasgar.",
                          "30 = the PS4's. Unlocked: up to the monitor's Hz. No VSync: more FPS, may tear."),
                        fps_value_ == "livre" ? T("Desbloqueado", "Unlocked")
                        : fps_value_ == "livre_sem_vsync" ? T("Desbloqueado sem VSync", "Unlocked, no VSync")
                        : fps_value_ + " FPS",
                        [this](int step) { fps_value_ = StepVec(kFpsModes, fps_value_, step); SaveSettings(); }});
        rows.push_back({kTabDisplay, RowKind::kChoice, T("Frequência de blank (vblank)", "Blank frequency (vblank)"),
                        T("900 Hz: máxima fluidez e menor latência de quadros (padrão recomendado).",
                          "900 Hz: maximum smoothness and lowest frame latency (recommended default)."),
                        blank_freq_value_ == "900" ? T("900 Hz (Recomendado)", "900 Hz (Recommended)") : (blank_freq_value_ + " Hz"),
                        [this](int step) { blank_freq_value_ = StepVec(kBlankFreqs, blank_freq_value_, step); SaveSettings(); }});
        const auto& cur_gpl = FindChoice(kGplChoices, gpl_value_);
        rows.push_back({kTabDisplay, RowKind::kChoice, T("Bibliotecas de pipeline (GPL)", "Pipeline libraries (GPL)"),
                        T("Automático: ligado na NVIDIA / Intel, desligado na AMD.", "Automatic: on for NVIDIA / Intel, off for AMD."),
                        T(cur_gpl.pt, cur_gpl.en),
                        [this](int step) { gpl_value_ = StepChoice(kGplChoices, gpl_value_, step); SaveSettings(); }});

        // ---- Tab 2: GRAPHICS ----
        rows.push_back({kTabGraphics, RowKind::kChoice, T("Escala de renderização", "Render scale"),
                        T("Acima de 100%: mais nitidez (supersampling). Abaixo: mais FPS.", "Above 100%: sharper (supersampling). Below: more FPS."),
                        scale_value_ + "%",
                        [this](int step) { scale_value_ = StepVec(kRenderScales, scale_value_, step); SaveSettings(); }});
        rows.push_back({kTabGraphics, RowKind::kChoice, "Upscaler",
                        T("Com escala abaixo de 100% ou resolução alvo maior. NVIDIA DLSS 4 ou AMD FSR 1.",
                          "With scale below 100% or higher target resolution. NVIDIA DLSS 4 or AMD FSR 1."),
                        upscaler_value_ == "off" ? T("Desligado (bilinear)", "Off (bilinear)")
                        : upscaler_value_ == "dlss" ? QString("NVIDIA DLSS 4")
                        : QString("AMD FSR 1.0"),
                        [this](int step) { upscaler_value_ = StepVec(kUpscalers, upscaler_value_, step); SaveSettings(); }});
        rows.push_back({kTabGraphics, RowKind::kChoice, T("Resolução alvo (upscale)", "Target upscale resolution"),
                        T("Resolução final que o upscaler entrega na tela (também alterável em F1).",
                          "Final resolution targeted by upscaler (also adjustable in F1)."),
                        target_res_value_ == "auto" ? T("Automática (Janela)", "Auto (Window)") : target_res_value_,
                        [this](int step) { target_res_value_ = StepVec(kTargetResolutions, target_res_value_, step); SaveSettings(); }});
        rows.push_back({kTabGraphics, RowKind::kChoice, T("Profundidade de campo", "Depth of field"),
                        T("Desligada: o cenário distante fica tão nítido quanto o que está perto.",
                          "Off: distant scenery stays as sharp as what is up close."),
                        OnOff(opt_dof_), toggle(opt_dof_)});
        rows.push_back({kTabGraphics, RowKind::kChoice, "Anti-aliasing",
                        T("TAA: leve. NVIDIA DLAA: anti-aliasing temporal nativo em placas RTX.",
                          "TAA: light. NVIDIA DLAA: native temporal anti-aliasing on RTX GPUs."),
                        aa_value_ == "taa" ? QString("TAA x16")
                        : aa_value_ == "dlaa" ? QString("NVIDIA DLAA")
                        : aa_value_ == "spatial" ? T("AA espacial", "Spatial AA")
                        : T("Desligado", "Off"),
                        [this](int step) { aa_value_ = StepVec(kAntiAliasing, aa_value_, step); SaveSettings(); }});
        rows.push_back({kTabGraphics, RowKind::kChoice, T("Filtro de texturas", "Texture filtering"),
                        T("Anisotrópico: texturas nítidas de longe e de lado (chão, paredes, cenário distante).",
                          "Anisotropic: sharp textures at a distance and at angles (floors, walls, far scenery)."),
                        anisotropy_value_ == "0" ? T("Padrão do jogo", "Game default")
                                                 : (T("Anisotrópico ", "Anisotropic ") + anisotropy_value_ + "x"),
                        [this](int step) { anisotropy_value_ = StepVec(kAnisotropyLevels, anisotropy_value_, step); SaveSettings(); }});
        rows.push_back({kTabGraphics, RowKind::kChoice, "HDR",
                        T("HDR nativo (Wayland/Vulkan). Luzes além do SDR; interface no branco.",
                          "Native HDR (Wayland/Vulkan). Lights shine past SDR; UI stays at paper white."),
                        OnOff(opt_hdr_), toggle(opt_hdr_)});
        if (opt_hdr_) {
            rows.push_back({kTabGraphics, RowKind::kChoice, T("HDR: brilho máximo", "HDR peak brightness"),
                            T("O pico da sua tela, em nits (ex. 1000).", "Your display's peak, in nits (e.g. 1000)."),
                            QString::number(hdr_peak_) + " nits",
                            [this](int step) {
                                const int sz = (step > 0 ? hdr_peak_ >= 2000 : hdr_peak_ > 2000) ? 250 : 50;
                                hdr_peak_ = std::clamp((hdr_peak_ + step * sz) / 50 * 50, 400, 10000);
                                SaveSettings();
                            }});
            rows.push_back({kTabGraphics, RowKind::kChoice, T("HDR: branco do papel", "HDR paper white"),
                            T("Brilho da interface e do branco SDR, em nits (200 é o comum).",
                              "Brightness of the UI and SDR white, in nits (200 is typical)."),
                            QString::number(hdr_paper_white_) + " nits",
                            [this](int step) {
                                hdr_paper_white_ = std::clamp((hdr_paper_white_ + step * 10) / 10 * 10, 80, 500);
                                SaveSettings();
                            }});
        }

        // ---- Tab 3: GAME ----
        const auto& cur_lang = FindChoice(kLanguages, lang_value_);
        rows.push_back({kTabGame, RowKind::kChoice, T("Idioma", "Language"),
                        T("Do jogo e do port. Fora pt / en o port fala inglês.", "For the game and the port."),
                        T(cur_lang.pt, cur_lang.en),
                        [this](int step) { lang_value_ = StepChoice(kLanguages, lang_value_, step); SaveSettings(); }});
        const DubState dub = ReadDubState();
        const QString dub_val = (busy_ && task_ == Task::kDub) ? T("Alterando...", "Working...")
                              : (dub == DubState::kPending ? T("Restaurar", "Restore") : OnOff(dub == DubState::kOn));
        rows.push_back({kTabGame, RowKind::kChoice, T("Dublagem PT-BR", "Brazilian Portuguese dub"),
                        T("Instala a dublagem v4 em segundo plano. Desligar restaura as vozes originais.",
                          "Installs the v4 dub in the background. Switching it off restores original voices."),
                        dub_val, [this](int) { ToggleDub(); }});
        const auto& cur_icons = FindChoice(kIconChoices, icons_value_);
        rows.push_back({kTabGame, RowKind::kChoice, T("Ícones dos botões", "Button icons"),
                        T("Automático: pelo controle ligado ou pelo teclado, o que você usou por último.",
                          "Automatic: from the controller or the keyboard, whichever you used last."),
                        T(cur_icons.pt, cur_icons.en),
                        [this](int step) { icons_value_ = StepChoice(kIconChoices, icons_value_, step); SaveSettings(); }});
        rows.push_back({kTabGame, RowKind::kChoice, T("Pular cutscenes", "Skip cutscenes"),
                        T("Qualquer cutscene pode ser pulada, mesmo sem 100%.", "Any cutscene can be skipped, even without 100%."),
                        OnOff(opt_skip_), toggle(opt_skip_)});
        rows.push_back({kTabGame, RowKind::kChoice, T("Abrir o Toy Pad com o jogo", "Start Virtual Toy Pad with game"),
                        T("Inicia o cliente Linux LegoToypad junto com o jogo.", "Launches the native Linux LegoToypad client with the game."),
                        OnOff(opt_toypad_), toggle(opt_toypad_)});
        rows.push_back({kTabGame, RowKind::kChoice, T("Multiplayer online (alfa)", "Online multiplayer (alpha)"),
                        T("Amigos da mesma sala aparecem no seu jogo. Desligado: nada muda.",
                          "Friends in the same room show up in your game. Off: nothing changes."),
                        OnOff(opt_mp_),
                        [this](int) { opt_mp_ = !opt_mp_; SaveSettings(); WakeMpServer(); }});
        rows.push_back({kTabGame, RowKind::kAction, T("Sala do multiplayer", "Multiplayer room"),
                        T("Código da sala, seu nome e o servidor. Enter: editar.", "Room code, your name and the server. Enter: edit."),
                        mp_room_.isEmpty() ? T("Nenhuma", "None") : mp_room_,
                        [this](int) { OpenMpDialog(); }});
        rows.push_back({kTabGame, RowKind::kAction, T("Apelidos dos jogadores", "Player nicknames"),
                        T("O nome no lugar de Player1, Player2... Enter: editar.", "The name shown instead of Player1, Player2... Enter: edit."),
                        cached_names_.isEmpty() ? T("Padrão", "Default") : cached_names_,
                        [this](int) { OpenNamesDialog(); }});

        // ---- Tab 4: ACHIEVEMENTS ----
        const int pct = (cached_trophies_ * 100) / 78;
        rows.push_back({kTabTrophies, RowKind::kAction, T("Progresso geral", "Overall progress"),
                        T("Total de conquistas desbloqueadas no save atual. Enter: ver lista.",
                          "Total achievements unlocked in current save. Enter: view list."),
                        QString("%1 / 78 (%2%)").arg(cached_trophies_).arg(pct),
                        [this](int) { OpenTrophiesDialog(); }});
        rows.push_back({kTabTrophies, RowKind::kChoice, T("Estilo do pop-up", "Pop-up style"),
                        T("O aviso de conquista no visual de cada console (o menu F1 mostra uma prévia).",
                          "The achievement alert in the look of each console (the in-game F1 menu shows a preview)."),
                        popup_style_value_ == "ps4" ? "PlayStation 4"
                        : popup_style_value_ == "ps3" ? "PlayStation 3"
                        : popup_style_value_ == "xbox" ? "Xbox One"
                        : popup_style_value_ == "xbox360" ? "Xbox 360"
                        : popup_style_value_ == "wiiu" ? "Wii U"
                        : popup_style_value_ == "steam" ? "Steam"
                        : popup_style_value_ == "switch" ? "Nintendo Switch"
                        : "PlayStation 5",
                        [this](int step) { popup_style_value_ = StepVec(kPopupStyles, popup_style_value_, step); SaveSettings(); }});
        rows.push_back({kTabTrophies, RowKind::kChoice, T("Som de conquista", "Trophy sound"),
                        T("Automático: o som do console do pop-up (toca prévia ao trocar).",
                          "Automatic: popup console sound (plays preview on change)."),
                        trophy_sound_value_ == "playstation" ? QString("PlayStation")
                        : trophy_sound_value_ == "xbox" ? QString("Xbox")
                        : trophy_sound_value_ == "steam" ? QString("Steam")
                        : (trophy_sound_value_ == "desligado" || trophy_sound_value_ == "off") ? T("Desligado", "Off")
                        : T("Automático", "Automatic"),
                        [this](int step) {
                            if (trophy_sound_value_ == "off") trophy_sound_value_ = "desligado";
                            trophy_sound_value_ = StepVec(kTrophySounds, trophy_sound_value_, step);
                            SaveSettings();
                            if (!self_test_) {
                                QString snd = trophy_sound_value_;
                                if (snd == "auto") {
                                    snd = popup_style_value_.startsWith("xbox") ? "xbox"
                                        : (popup_style_value_ == "steam" ? "steam" : "playstation");
                                }
                                trophy_sound::PlayA(snd.toStdString(), root_dir_);
                            }
                        }});
        rows.push_back({kTabTrophies, RowKind::kAction, T("Lista de conquistas", "Achievement list"),
                        T("Visualiza todas as 78 conquistas, graus e requisitos. Enter: abrir.",
                          "View all 78 achievements, tiers and requirements. Enter: open."),
                        T("Ver lista (78)...", "View list (78)..."),
                        [this](int) { OpenTrophiesDialog(); }});
        rows.push_back({kTabTrophies, RowKind::kAction, T("Reiniciar conquistas", "Reset achievements"),
                        T("Limpa todas as conquistas para recomeçar do zero. Enter: reiniciar.",
                          "Reset all achievements back to locked. Enter: reset."),
                        T("Reiniciar...", "Reset..."),
                        [this](int) { ResetTrophiesAction(); }});

        // ---- Tab 5: ADVANCED ----
        rows.push_back({kTabAdvanced, RowKind::kChoice, T("Discord Rich Presence", "Discord Rich Presence"),
                        T("Mostra no Discord o mundo atual, figuras do Toy Pad, sala online e conquistas.",
                          "Shows current world, Toy Pad figures, online room and trophy progress in Discord."),
                        OnOff(opt_discord_rpc_), toggle(opt_discord_rpc_)});
        rows.push_back({kTabAdvanced, RowKind::kChoice, T("Contador de desempenho (F10)", "Performance overlay (F10)"),
                        T("FPS, tempo de quadro, CPU / GPU e memória no jogo.", "FPS, frame time, CPU / GPU and memory in game."),
                        OnOff(opt_overlay_), toggle(opt_overlay_)});
        if (CpuHasAvx512()) {
            rows.push_back({kTabAdvanced, RowKind::kChoice, T("Otimizações AVX-512", "AVX-512 optimizations"),
                            T("Usa as instruções AVX-512 da sua CPU ao carregar áreas e abrir o jogo.",
                              "Uses your CPU's AVX-512 instructions when loading areas and starting the game."),
                            OnOff(opt_avx512_), toggle(opt_avx512_)});
        }
        rows.push_back({kTabAdvanced, RowKind::kChoice, T("Mostrar o console", "Show console"),
                        T("Desligado: o log vai para build-linux/logs/sessao_*.log.", "Off: the log goes to build-linux/logs/sessao_*.log."),
                        OnOff(opt_console_), toggle(opt_console_)});

        return rows;
    }

    std::vector<int> FocusOrder() {
        std::vector<int> order;
        if (screen_ == Screen::kMain) {
            order.push_back(kHotPlay);
            order.push_back(kHotMpPlay);
            order.push_back(kHotShaders);
            if (NeedsPrepare()) order.push_back(kHotPrepare);
            order.insert(order.end(), {kHotSettings, kHotMods, kHotTools, kHotQuit});
        } else {
            order.push_back(kHotTabs);
            const auto rows = BuildRows();
            for (size_t i = 0; i < rows.size(); ++i) {
                if (rows[i].tab == tab_) order.push_back(kHotRow0 + int(i));
            }
            order.push_back(kHotBack);
        }
        return order;
    }

    void FixFocus() {
        const auto order = FocusOrder();
        if (std::find(order.begin(), order.end(), focus_) == order.end()) focus_ = order.front();
    }

    // ---- Master Custom Painter (exact 1:1 layout & animations of Windows launcher.cpp::Paint) ----
    void PaintUi(QPainter& p, int w, int h, float dt) {
        time_ += dt;
        animating_ = false;
        auto ease = [&](float& v, float target, float speed) {
            v = Approach(v, target, dt, speed);
            if (std::fabs(v - target) > 0.002f * scale_) animating_ = true;
            else v = target;
        };

        if (backdrop_.isNull() || backdrop_.width() != w || backdrop_.height() != h) {
            BuildBackdrop(w, h);
        }
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.drawImage(0, 0, backdrop_);

        FixFocus();
        const std::vector<Spot> prev = spots_;
        spots_.clear();

        // Top 30px title bar
        DrawPlainText(p, "LEGO DIMENSIONS PC", U(14, 7, 400, 18), 11.5f, kMuted);
        for (int id : {kHotMinimize, kHotClose}) {
            const QRectF box = U(id == kHotClose ? kW - 46 : kW - 92, 0, 46, kBar);
            if (hover_ == id) {
                p.fillRect(box, id == kHotClose ? QColor(196, 43, 28, 255) : QColor(255, 255, 255, 40));
            }
            p.setPen(QPen(kText, S(1.2f)));
            const qreal cx = box.center().x(), cy = box.center().y(), r = S(5);
            if (id == kHotClose) {
                p.drawLine(QPointF(cx - r, cy - r), QPointF(cx + r, cy + r));
                p.drawLine(QPointF(cx - r, cy + r), QPointF(cx + r, cy - r));
            } else {
                p.drawLine(QPointF(cx - r, cy), QPointF(cx + r, cy));
            }
            spots_.push_back({box, id});
        }

        // Settings dark panel drawn BEFORE selection bar so row highlights render crisply inside it
        const bool in_settings = (screen_ == Screen::kSettings);
        if (in_settings) {
            const QRectF panel = U(60, kBar + 160, 846, 316);
            p.fillRect(panel, QColor(8, 10, 18, 225));
            QColor pborder = kAccent; pborder.setAlpha(200);
            p.setPen(QPen(pborder, S(1)));
            p.setBrush(Qt::NoBrush);
            p.drawRect(panel);
        }

        // Sliding selection highlight bar (behind items)
        {
            const int target = (hover_ != kHotNone && BarItem(hover_)) ? hover_ : focus_;
            const Spot* spot = nullptr;
            for (const auto& s : prev) {
                if (s.id == target && BarItem(target)) spot = &s;
            }
            if (spot) {
                if (!bar_placed_ || bar_alpha_ < 0.01f) {
                    bar_x_ = float(spot->rect.x());
                    bar_y_ = float(spot->rect.y());
                    bar_w_ = float(spot->rect.width());
                    bar_h_ = float(spot->rect.height());
                    bar_placed_ = true;
                }
                ease(bar_x_, float(spot->rect.x()), 18.0f);
                ease(bar_y_, float(spot->rect.y()), 18.0f);
                ease(bar_w_, float(spot->rect.width()), 18.0f);
                ease(bar_h_, float(spot->rect.height()), 18.0f);
            }
            const float before = bar_alpha_;
            bar_alpha_ = Approach(bar_alpha_, spot ? 1.0f : 0.0f, dt, 14.0f);
            if (std::fabs(bar_alpha_ - before) > 0.002f) animating_ = true;
            if (bar_alpha_ > 0.01f) {
                p.fillRect(QRectF(bar_x_, bar_y_, bar_w_, bar_h_), QColor(255, 255, 255, int(40 * bar_alpha_)));
                QColor accent = kAccent;
                accent.setAlpha(int(255 * bar_alpha_));
                p.fillRect(QRectF(bar_x_, bar_y_, S(4), bar_h_), accent);
            }
        }

        const float left = 78.0f;
        float y = kBar + (in_settings ? 22.0f : 44.0f);
        DrawLegoText(p, "LEGO", S(left), S(y), in_settings ? 22.0f : 34.0f, kTintWhite);
        y += in_settings ? 18.0f : 28.0f;
        DrawLegoText(p, "DIMENSIONS", S(left - 3), S(y), in_settings ? 40.0f : 66.0f, kTintYellow);
        y += in_settings ? 44.0f : 70.0f;
        DrawPlainText(p, T("PORT PARA PC  ·  ", "PC PORT  ·  ") + version_ + T(" (ALFA)", " (ALPHA)"),
                      U(left + 2, y, 420, 20), 12.5f, kMuted);

        auto menu_item = [&](const QString& text, int id, float at) {
            const bool lit = (focus_ == id || hover_ == id) && Enabled(id);
            DrawLegoText(p, text, S(left + 18 + (lit ? 4 : 0)), S(at + 3), 30.0f,
                         !Enabled(id) ? kTintDim : lit ? kTintYellow : kTintWhite);
            spots_.push_back({U(left, at, 300, 40), id});
        };

        if (!in_settings) {
            // PLAY yellow bar with pulsing golden glow & dark triangle
            const float play_y = kBar + 170.0f;
            const bool lit = (focus_ == kHotPlay || hover_ == kHotPlay) && Enabled(kHotPlay);
            const QRectF play = U(left, play_y, 270, 54);
            if (lit) {
                const float pulse = 0.55f + 0.45f * std::sin(time_ * 3.2f);
                for (int i = 3; i >= 1; --i) {
                    const qreal e = S(4.0f * i);
                    p.fillRect(play.adjusted(-e, -e, e, e), QColor(255, 205, 60, int(24 * pulse * (4 - i))));
                }
                if (isActiveWindow()) animating_ = true;
            }
            p.fillRect(play, Enabled(kHotPlay) ? (lit ? QColor(255, 216, 70) : kAccent) : QColor(90, 80, 40));
            const qreal ty = play.center().y();
            QPolygonF tri;
            tri << QPointF(play.x() + S(24), ty - S(10))
                << QPointF(play.x() + S(24), ty + S(10))
                << QPointF(play.x() + S(42), ty);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(20, 16, 4));
            p.drawPolygon(tri);
            DrawLegoText(p, T("JOGAR", "PLAY"), float(play.x() + S(60)), float(ty - S(17)), 34.0f, kTintWhite);
            spots_.push_back({play, kHotPlay});

            constexpr float kItemGap = 44.0f;
            float at = play_y + 74.0f;
            menu_item("MULTIPLAYER", kHotMpPlay, at);
            at += kItemGap;
            menu_item(T("PRÉ-COMPILAR SHADERS", "PRECOMPILE SHADERS"), kHotShaders, at);
            at += kItemGap;
            if (NeedsPrepare()) {
                menu_item(T("PREPARAR", "PREPARE"), kHotPrepare, at);
                at += kItemGap;
            }
            menu_item(T("CONFIGURAÇÕES", "SETTINGS"), kHotSettings, at);
            menu_item("MODS", kHotMods, at + kItemGap);
            menu_item(T("FERRAMENTAS", "TOOLS"), kHotTools, at + 2 * kItemGap);
            menu_item(T("SAIR", "QUIT"), kHotQuit, at + 3 * kItemGap);

            // Right STATUS panel
            const QRectF panel = U(560, kBar + 60, 372, 410);
            p.fillRect(panel, QColor(8, 10, 18, 215));
            QColor pborder = kAccent; pborder.setAlpha(200);
            p.setPen(QPen(pborder, S(1)));
            p.setBrush(Qt::NoBrush);
            p.drawRect(panel);
            DrawLegoText(p, T("SITUAÇÃO", "STATUS"), float(panel.x() + S(16)), float(panel.y() + S(10)), 22.0f, kTintYellow);

            float sy = kBar + 60 + 44;
            const std::pair<QString, QColor> items[4] = {
                {status_.game, status_.game_c}, {status_.patch, status_.patch_c},
                {status_.dlcs, status_.dlcs_c}, {status_.shaders, status_.shaders_c},
            };
            for (const auto& [txt, col] : items) {
                p.setPen(Qt::NoPen);
                p.setBrush(col);
                p.drawEllipse(U(576, sy + 6, 9, 9));
                DrawPlainText(p, txt, U(594, sy, 326, 22), 13.5f, kText);
                sy += 26;
            }
            DrawPlainText(p, step_, U(576, sy + 8, 340, 58), 13.0f, kMuted, false, Qt::AlignLeft | Qt::AlignTop, true);
            sy += 70;
            if (busy_) {
                DrawProgressBar(p, U(576, sy, 294, 7), pct_);
                DrawPlainText(p, QString::number(pct_) + "%", U(876, sy - 7, 44, 20), 12.0f, kMuted, false, Qt::AlignRight | Qt::AlignTop);
                sy += 22;
            }
            p.setPen(QPen(QColor(255, 255, 255, 60), S(1)));
            p.drawLine(QPointF(S(576), S(sy)), QPointF(S(916), S(sy)));
            sy += 8;
            const int room = int((kBar + 60 + 410 - 10 - sy) / 17);
            const size_t first = log_lines_.size() > size_t(std::max(room, 0)) ? log_lines_.size() - room : 0;
            for (size_t i = first; i < log_lines_.size(); ++i, sy += 17) {
                DrawPlainText(p, log_lines_[i], U(576, sy, 340, 17), 11.0f, kMuted);
            }
        } else {
            // Settings tabs strip
            float tx = left;
            const float ty = kBar + 128.0f;
            float strip_end = left;
            for (int t = 0; t < kTabCount; ++t) {
                strip_end += LegoTextWidth(TabName(t), 22.0f) / scale_ + 34.0f;
            }
            spots_.push_back({U(left - 10, ty - 6, strip_end - left - 34 + 10, 34), kHotTabs});
            for (int t = 0; t < kTabCount; ++t) {
                const float tw = LegoTextWidth(TabName(t), 22.0f) / scale_;
                const bool hot = (hover_ == kHotTab0 + t);
                DrawLegoText(p, TabName(t), S(tx), S(ty), 22.0f, t == tab_ ? kTintYellow : hot ? kTintWhite : kTintDim);
                if (t == tab_) {
                    if (underline_w_ == 0.0f) { underline_x_ = tx; underline_w_ = tw; }
                    ease(underline_x_, tx, 16.0f);
                    ease(underline_w_, tw, 16.0f);
                }
                spots_.push_back({U(tx - 6, ty - 4, tw + 12, 30), kHotTab0 + t});
                tx += tw + 34.0f;
            }
            p.fillRect(U(underline_x_, ty + 27, underline_w_, 2.5f), kAccent);
            DrawPlainText(p, pad_used_ ? "LB / RB" : "← / →", U(tx, ty + 4, 120, 20), 12.0f, kMuted);

            const auto rows = BuildRows();
            std::vector<size_t> tab_rows;
            for (size_t i = 0; i < rows.size(); ++i) {
                if (rows[i].tab == tab_) tab_rows.push_back(i);
            }
            const float row_spacing = tab_rows.size() > 5 ? (280.0f / float(tab_rows.size())) : 58.0f;
            const bool compact = row_spacing < 40.0f;
            float ry = kBar + 176.0f;
            for (size_t idx : tab_rows) {
                const Row& row = rows[idx];
                const int id = kHotRow0 + int(idx);
                const bool lit = (focus_ == id || hover_ == id || hover_ == kHotLeft0 + int(idx) || hover_ == kHotRight0 + int(idx));
                DrawLegoText(p, row.label, S(left + 8 + (lit ? 4 : 0)), S(ry + 2), compact ? 21.0f : 24.0f, kTintWhite);
                DrawPlainText(p, row.hint, U(left + 10, ry + (compact ? 20 : 28), 470, compact ? 16 : 19), 11.5f, kMuted);
                spots_.push_back({U(left - 10, ry - 4, 812, std::min(54.0f, row_spacing)), id});
                if (row.kind == RowKind::kChoice) {
                    const float vw = LegoTextWidth(row.value, 22.0f) / scale_;
                    DrawLegoText(p, row.value, S(727.0f - vw / 2.0f), S(ry + 9), 22.0f, kTintYellow);
                    for (int side = 0; side < 2; ++side) {
                        const QRectF arrow = U(side ? 830 : 594, ry + 4, 30, std::min(34.0f, row_spacing - 8));
                        const bool hot = (hover_ == (side ? kHotRight0 : kHotLeft0) + int(idx));
                        p.setPen(Qt::NoPen);
                        p.setBrush(hot || lit ? kAccent : kMuted);
                        const qreal cx = arrow.center().x(), cy = arrow.center().y(), r = S(6);
                        QPolygonF tri;
                        tri << QPointF(cx + (side ? -r / 2 : r / 2), cy - r)
                            << QPointF(cx + (side ? -r / 2 : r / 2), cy + r)
                            << QPointF(cx + (side ? r : -r), cy);
                        p.drawPolygon(tri);
                        spots_.push_back({arrow, (side ? kHotRight0 : kHotLeft0) + int(idx)});
                    }
                } else {
                    DrawPlainText(p, row.value, U(560, ry + 13, 300, 22), 13.0f, kAccent, true,
                                  Qt::AlignRight | Qt::AlignTop, false, row.kind == RowKind::kFolder);
                }
                ry += row_spacing;
            }
            menu_item(T("VOLTAR", "BACK"), kHotBack, kH - 92);
        }

        // Bottom-right key/controller hints
        const QString hints = pad_used_
            ? T("A  Escolher      B  Voltar      Start  Jogar", "A  Select      B  Back      Start  Play")
            : T("Enter  Escolher      Esc  Voltar      ← →  Valor", "Enter  Select      Esc  Back      ← →  Value");
        DrawPlainText(p, hints, U(kW - 520, kH - 28, 500, 20), 12.0f, kMuted, false, Qt::AlignRight | Qt::AlignTop);
    }

    int HitTest(double x, double y) const {
        for (auto it = spots_.rbegin(); it != spots_.rend(); ++it) {
            if (it->rect.contains(x, y)) return it->id;
        }
        return kHotNone;
    }

    QPoint BelowSpot(int id) const {
        QPoint local(int(S(78)), int(S(300)));
        for (const auto& s : spots_) {
            if (s.id == id) local = QPoint(int(s.rect.x() + S(18)), int(s.rect.bottom()));
        }
        return mapToGlobal(local);
    }

    // ---- Navigation & Activation ----
    void SwitchTab(int step) {
        tab_ = (tab_ + kTabCount + step) % kTabCount;
        update();
    }

    void LeaveSettings() {
        SaveSettings();
        screen_ = Screen::kMain;
        focus_ = kHotSettings;
        UpdateStatus();
        RestartForLanguageIfNeeded();
    }

    void Navigate(int step) {
        const auto order = FocusOrder();
        auto it = std::find(order.begin(), order.end(), focus_);
        int i = (it == order.end()) ? 0 : int(it - order.begin());
        i = (i + int(order.size()) + step) % int(order.size());
        focus_ = order[i];
        hover_ = kHotNone;
        update();
    }

    void Cycle(int step) {
        if (screen_ != Screen::kSettings) return;
        if (focus_ == kHotTabs) {
            SwitchTab(step);
        } else if (focus_ >= kHotRow0 && focus_ < kHotLeft0) {
            const int idx = focus_ - kHotRow0;
            const auto rows = BuildRows();
            if (idx < int(rows.size()) && rows[idx].kind == RowKind::kChoice) {
                rows[idx].change(step);
                if (rows[idx].tab == kTabFiles) RefreshSettingsData();
            }
        }
        update();
    }

    void Back() {
        if (screen_ == Screen::kSettings) LeaveSettings();
        update();
    }

    void Activate(int id) {
        if (!Enabled(id)) {
            if (id == kHotPlay && !busy_) {
                RefreshSettingsData();
                screen_ = Screen::kSettings;
                tab_ = kTabFiles;
                focus_ = kHotRow0;
                update();
            }
            return;
        }
        if (id >= kHotTab0 && id < int(kHotTab0) + int(kTabCount)) {
            tab_ = id - kHotTab0;
            focus_ = kHotTabs;
            update();
            return;
        }
        if (id >= kHotRow0 && id < kHotRight0 + 100) {
            const int idx = (id - kHotRow0) % 100;
            const auto rows = BuildRows();
            if (idx < int(rows.size())) {
                rows[idx].change(id >= kHotRight0 ? 1 : id >= kHotLeft0 ? -1 : 0);
                if (rows[idx].tab == kTabFiles || rows[idx].kind == RowKind::kAction) RefreshSettingsData();
                focus_ = kHotRow0 + idx;
            }
            update();
            return;
        }
        switch (id) {
        case kHotClose:
        case kHotQuit: close(); break;
        case kHotMinimize: showMinimized(); break;
        case kHotPlay: RunGame(); break;
        case kHotMpPlay: OpenMpPlayDialog(); break;
        case kHotShaders: AskShaders(); break;
        case kHotPrepare: AskPrepare(); break;
        case kHotSettings:
            RefreshSettingsData();
            screen_ = Screen::kSettings;
            focus_ = kHotTabs;
            update();
            break;
        case kHotMods: OpenModsMenu(BelowSpot(kHotMods)); break;
        case kHotTools: OpenToolsMenu(BelowSpot(kHotTools)); break;
        case kHotBack: LeaveSettings(); break;
        case kHotTabs: SwitchTab(1); break;
        default: break;
        }
    }

    // ---- 60 Hz Tick: animations + SDL3 Gamepad polling ----
    void OnTick() {
        if (animating_ && !isMinimized()) update();
        const PadSnapshot snap = pad_.Poll();
        const uint32_t pressed = snap.buttons & ~pad_prev_buttons_;
        pad_prev_buttons_ = snap.buttons;

        int dir = -1;
        if (snap.buttons & (1u << 0)) dir = 0;
        else if (snap.buttons & (1u << 1)) dir = 1;
        else if (snap.buttons & (1u << 2)) dir = 2;
        else if (snap.buttons & (1u << 3)) dir = 3;

        const qint64 now = clock_.elapsed();
        bool step = false;
        if (dir != pad_dir_) {
            pad_dir_ = dir;
            step = (dir != -1);
            pad_repeat_at_ = now + 400;
        } else if (dir != -1 && now >= pad_repeat_at_) {
            step = true;
            pad_repeat_at_ = now + 130;
        }
        if (!isActiveWindow() || (!step && !pressed)) return;
        if (!pad_used_) { pad_used_ = true; update(); }
        if (step) {
            if (dir == 0 || dir == 1) Navigate(dir == 0 ? -1 : 1);
            else Cycle(dir == 2 ? -1 : 1);
        }
        if (pressed & (1u << 4)) Activate(focus_);
        if (pressed & (1u << 5)) Back();
        if ((pressed & (1u << 6)) && screen_ == Screen::kMain) Activate(kHotPlay);
        if (screen_ == Screen::kSettings && (pressed & ((1u << 7) | (1u << 8)))) {
            SwitchTab((pressed & (1u << 7)) ? -1 : 1);
        }
    }

    // ---- Settings load/save/status ----
    void AppendLog(const QString& text) {
        log_lines_.push_back(LogText(text));
        while (log_lines_.size() > 200) log_lines_.pop_front();
        update();
    }

    void UpdateStatus() {
        const bool game_ok = GameFolderOk();
        status_.game = game_dir_.isEmpty() ? T("Escolha a pasta do jogo", "Choose the game folder")
                     : game_ok ? T("Jogo encontrado", "Game found")
                               : T("Pasta sem eboot.bin", "Folder without eboot.bin");
        status_.game_c = game_dir_.isEmpty() ? kAmber : game_ok ? kGreen : kRed;

        std::error_code ec;
        const fs::path patch(patch_dir_.toStdString());
        const bool patch_ok = !patch.empty() && (fs::is_regular_file(patch / "eboot.bin", ec) || fs::is_directory(patch / "data", ec));
        const bool merged = game_ok && HasPatchDats(game_dir_.toStdString());
        status_.patch = patch_ok ? T("Atualização separada", "Separate update")
                      : !patch.empty() ? T("Atualização: pasta inválida", "Update: invalid folder")
                      : merged ? T("Atualização no jogo", "Update included in the game")
                      : game_ok ? T("Sem atualização (1.24 necessária)", "No update (1.24 required)")
                                : T("Atualização", "Update");
        status_.patch_c = (patch_ok || merged) ? kGreen : !patch.empty() ? kRed : game_ok ? kAmber : kMuted;

        const int dlcs = CountDlcs(dlc_dir_);
        status_.dlcs = dlcs ? (QString::number(dlcs) + (dlcs == 1 ? " DLC" : " DLCs")) : T("Sem DLCs", "No DLCs");
        status_.dlcs_c = dlcs ? kBlue : kMuted;

        status_.shaders = !Prepared() ? T("Preparar pendente", "Prepare pending")
                        : AotReady() ? T("Shaders AOT prontos", "Prepared")
                                     : T("Sem shaders AOT", "Preparation needed");
        status_.shaders_c = !Prepared() ? kAmber : AotReady() ? kGreen : kAmber;

        const QString hints[3] = {
            T("Escolha a pasta do jogo em Configurações > Arquivos.", "Choose the game folder in Settings > Files."),
            T("Preparar: gera os arquivos e traduz os shaders a partir do seu jogo (só na primeira vez).",
              "Prepare: it builds the files and translates the shaders from your game (first time only)."),
            T("Tudo pronto. Bom jogo!", "All set. Have fun!"),
        };
        if (!busy_ && (step_.isEmpty() || step_ == hints[0] || step_ == hints[1] || step_ == hints[2])) {
            step_ = hints[!game_ok ? 0 : !Prepared() ? 1 : 2];
        }
        update();
    }

    void LoadGraphicsSettings() {
        IniFile ini(IniPath());
        const bool old_fps60 = ini.Get("fps60", "1") == "1";
        fps_value_ = ini.Get("fps", old_fps60 ? "60" : "30");
        if (std::find(kFpsModes.begin(), kFpsModes.end(), fps_value_) == kFpsModes.end()) fps_value_ = "60";
        upscaler_value_ = ini.Get("upscaler", "fsr1");
        if (std::find(kUpscalers.begin(), kUpscalers.end(), upscaler_value_) == kUpscalers.end()) upscaler_value_ = "fsr1";
        target_res_value_ = ini.Get("resolucao_alvo", "auto");
        if (std::find(kTargetResolutions.begin(), kTargetResolutions.end(), target_res_value_) == kTargetResolutions.end()) target_res_value_ = "auto";
        opt_avx512_ = ini.Get("avx512", "1") != "0";
        anisotropy_value_ = ini.Get("filtro_anisotropico", "16");
        if (std::find(kAnisotropyLevels.begin(), kAnisotropyLevels.end(), anisotropy_value_) == kAnisotropyLevels.end()) anisotropy_value_ = "16";
        aa_value_ = ini.Get("antialiasing", "off");
        if (aa_value_ == "dlssaa") aa_value_ = "dlaa";
        if (std::find(kAntiAliasing.begin(), kAntiAliasing.end(), aa_value_) == kAntiAliasing.end()) aa_value_ = "off";
        opt_dof_ = ini.Get("profundidade_campo", "1") != "0";
        scale_value_ = ini.Get("escala", "100");
        if (std::find(kRenderScales.begin(), kRenderScales.end(), scale_value_) == kRenderScales.end()) scale_value_ = "100";
        opt_fullscreen_ = ini.Get("telacheia", "0") == "1";
        opt_overlay_ = ini.Get("contador", "0") == "1";
        opt_discord_rpc_ = ini.Get("discord_rpc", "1") != "0";
        opt_hdr_ = ini.Get("hdr", "0") == "1";
        hdr_peak_ = std::clamp(ini.Get("hdr_brilho_maximo", "1000").toInt(), 400, 10000);
        hdr_paper_white_ = std::clamp(ini.Get("hdr_branco_papel", "200").toInt(), 80, 500);
        res_value_ = ini.Get("resolucao", "1920x1080");
        if (std::find(kResolutions.begin(), kResolutions.end(), res_value_) == kResolutions.end()) res_value_ = "1920x1080";
    }

    void ReloadInGameSettings() {
        LoadGraphicsSettings();
        IniFile ini(IniPath());
        icons_value_ = FindChoice(kIconChoices, ini.Get("icones", icons_value_)).code;
        trophy_sound_value_ = ini.Get("trophy_sound", trophy_sound_value_);
        popup_style_value_ = ini.Get("popup_style", popup_style_value_);
        blank_freq_value_ = ini.Get("blank_frequency", blank_freq_value_);
        opt_mp_ = ini.Get("multiplayer", opt_mp_ ? "1" : "0") == "1";
        mp_server_ = ini.Get("mp_servidor", mp_server_);
        if (mp_server_.isEmpty()) mp_server_ = kDefaultMpServer;
        mp_room_ = ini.Get("mp_sala", mp_room_);
        mp_name_ = ini.Get("mp_nome", mp_name_);
        mp_pass_ = ini.Get("mp_senha", mp_pass_);
    }

    void LoadSettings() {
        LoadGraphicsSettings();
        IniFile ini(IniPath());
        game_dir_ = ResolveFolderFromIni(ini.Get("jogo"), {"game_files/CUSA01176", "game_files/CUSA00935"});
        patch_dir_ = ResolveFolderFromIni(ini.Get("atualizacao"), {"game_files/CUSA01176-patch", "game_files/CUSA00935-patch"});
        if (patch_dir_.isEmpty() && !game_dir_.isEmpty()) {
            patch_dir_ = QString::fromStdString(game_region::FindPatch(game_dir_.toStdString()).string());
        }
        dlc_dir_ = ResolveFolderFromIni(ini.Get("dlcs"), {"game_files/addcont/CUSA01176", "game_files/addcont/CUSA00935"});
        if ((dlc_dir_.isEmpty() || CountDlcs(dlc_dir_) == 0) && !game_dir_.isEmpty()) {
            const fs::path auto_dlc = FindDlc(game_dir_.toStdString());
            if (!auto_dlc.empty()) dlc_dir_ = QString::fromStdString(auto_dlc.string());
        }
        aspect_value_ = ini.Get("proporcao", "encher");
        if (std::find(kAspectModes.begin(), kAspectModes.end(), aspect_value_) == kAspectModes.end()) aspect_value_ = "encher";
        opt_console_ = ini.Get("console", "0") == "1";
        opt_skip_ = ini.Get("pularcenas", "0") == "1";
        opt_toypad_ = ini.Get("toypad_auto", "1") == "1";
        opt_mp_ = ini.Get("multiplayer", "0") == "1";
        mp_server_ = ini.Get("mp_servidor", kDefaultMpServer);
        if (mp_server_.isEmpty()) mp_server_ = kDefaultMpServer;
        mp_room_ = ini.Get("mp_sala", "");
        mp_name_ = ini.Get("mp_nome", "");
        mp_pass_ = ini.Get("mp_senha", "");
        saves_value_ = ini.Get("saves", "savedata0");
        const auto sfolders = SaveFolders();
        if (std::find(sfolders.begin(), sfolders.end(), saves_value_) == sfolders.end()) saves_value_ = "savedata0";
        trophy_sound_value_ = ini.Get("trophy_sound", "auto");
        popup_style_value_ = ini.Get("popup_style", "ps5");
        blank_freq_value_ = ini.Get("blank_frequency", "900");
        icons_value_ = FindChoice(kIconChoices, ini.Get("icones", "auto")).code;
        gpl_value_ = FindChoice(kGplChoices, ini.Get("gpl", "auto")).code;
        lang_value_ = FindChoice(kLanguages, ini.Get("idioma", "en")).code;

        LoadArt(game_dir_.toStdString());
        if (log_lines_.empty()) {
            AppendLog(T("Bem-vindo! Escolha as pastas em Configurações, Prepare na primeira vez e depois JOGAR.",
                        "Welcome! Choose the folders in Settings, Prepare the first time and then PLAY."));
        }
        UpdateStatus();
    }

    void SaveSettings() {
        if (self_test_) return;
        IniFile ini(IniPath());
        ini.Set("jogo", game_dir_);
        ini.Set("atualizacao", patch_dir_);
        ini.Set("dlcs", dlc_dir_);
        ini.Set("fps60", fps_value_ == "30" ? "0" : fps_value_ == "60" ? "1" : "2");
        ini.Set("fps", fps_value_);
        ini.Set("escala", scale_value_);
        ini.Set("upscaler", upscaler_value_);
        ini.Set("antialiasing", aa_value_);
        ini.Set("hdr", opt_hdr_ ? "1" : "0");
        ini.Set("hdr_brilho_maximo", QString::number(hdr_peak_));
        ini.Set("hdr_branco_papel", QString::number(hdr_paper_white_));
        ini.Set("filtro_anisotropico", anisotropy_value_);
        ini.Set("profundidade_campo", opt_dof_ ? "1" : "0");
        ini.Set("avx512", opt_avx512_ ? "1" : "0");
        ini.Set("resolucao_alvo", target_res_value_);
        ini.Set("proporcao", aspect_value_);
        ini.Set("console", opt_console_ ? "1" : "0");
        ini.Set("telacheia", opt_fullscreen_ ? "1" : "0");
        ini.Set("resolucao", res_value_);
        ini.Set("icones", icons_value_);
        ini.Set("gpl", gpl_value_);
        ini.Set("idioma", lang_value_);
        ini.Set("pularcenas", opt_skip_ ? "1" : "0");
        ini.Set("contador", opt_overlay_ ? "1" : "0");
        ini.Set("discord_rpc", opt_discord_rpc_ ? "1" : "0");
        ini.Set("toypad_auto", opt_toypad_ ? "1" : "0");
        ini.Set("multiplayer", opt_mp_ ? "1" : "0");
        ini.Set("mp_servidor", mp_server_);
        ini.Set("mp_sala", mp_room_);
        ini.Set("mp_nome", mp_name_);
        ini.Set("mp_senha", mp_pass_);
        ini.Set("saves", saves_value_);
        ini.Set("trophy_sound", trophy_sound_value_);
        ini.Set("popup_style", popup_style_value_);
        ini.Set("blank_frequency", blank_freq_value_);
        ini.Save();
    }

    void RestartForLanguageIfNeeded() {
        const bool want_pt = (lang_value_ == "pt") || (lang_value_ == "auto" && DetectSystemPt());
        if (want_pt == g_pt_lang || busy_ || self_test_) return;
        g_pt_lang = want_pt;
        UpdateStatus();
        update();
    }

    // ---- Folder pickers ----
    void BrowseGame() {
        const QString d = CleanPathStr(QFileDialog::getExistingDirectory(
            this, T("Pasta do jogo (dump CUSA01176 / CUSA00935)", "Game folder (CUSA01176 / CUSA00935 dump)"), game_dir_));
        if (d.isEmpty()) return;
        game_dir_ = d;
        LoadArt(game_dir_.toStdString());
        if (patch_dir_.isEmpty()) patch_dir_ = QString::fromStdString(game_region::FindPatch(game_dir_.toStdString()).string());
        if (dlc_dir_.isEmpty() || CountDlcs(dlc_dir_) == 0) dlc_dir_ = QString::fromStdString(FindDlc(game_dir_.toStdString()).string());
        SaveSettings();
        UpdateStatus();
    }

    void BrowsePatch() {
        const QString d = CleanPathStr(QFileDialog::getExistingDirectory(
            this, T("Pasta da atualização (CUSA01176-patch)", "Update folder (CUSA01176-patch / CUSA00935-patch)"),
            patch_dir_.isEmpty() ? game_dir_ : patch_dir_));
        if (d.isEmpty()) return;
        patch_dir_ = d;
        SaveSettings();
        UpdateStatus();
    }

    void BrowseDlc() {
        const QString d = CleanPathStr(QFileDialog::getExistingDirectory(
            this, T("Pasta das DLCs (uma subpasta por DLC)", "DLC folder (one subfolder per DLC)"), dlc_dir_));
        if (d.isEmpty()) return;
        dlc_dir_ = d;
        SaveSettings();
        UpdateStatus();
    }

    void BrowseRoot() {
        const QString d = CleanPathStr(QFileDialog::getExistingDirectory(
            this, T("Pasta de dados (assets e launcher.ini)", "Data root (assets and launcher.ini)"),
            QString::fromStdString(root_dir_.string())));
        if (d.isEmpty()) return;
        root_dir_ = d.toStdString();
        QSettings("LegoDimensionsPC", "LinuxLauncher").setValue("root_dir", d);
        LoadSettings();
        RefreshSettingsData();
    }

    // ---- Background command runner (exact Windows RunCommand / OnLine protocol) ----
    bool RunBackground(const QString& program, const QStringList& args, Task task, const char* fail_pt, const char* fail_en) {
        if (busy_) return false;
        auto* proc = new QProcess(this);
        proc->setWorkingDirectory(QString::fromStdString(repo_dir_.string()));
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("LD_LANG", Pt() ? "pt" : "en");
        env.insert("PYTHONIOENCODING", "utf-8");
        env.insert("LD_DATA_ROOT", QString::fromStdString(root_dir_.string()));
        {
            const QString repo_override = IniFile(IniPath()).Get("repo");
            if (!repo_override.isEmpty()) env.insert("LD_REPO", repo_override);
        }
        proc->setProcessEnvironment(env);
        proc->setProcessChannelMode(QProcess::MergedChannels);
        proc->setChildProcessModifier([] { ::setpgid(0, 0); });

        active_proc_ = proc;
        busy_ = true;
        task_ = task;
        pct_ = 1;
        pending_out_.clear();

        std::shared_ptr<std::ofstream> prep_log;
        if (task == Task::kPrepare) {
            std::error_code ec;
            const fs::path ldir = LogsDir();
            fs::create_directories(ldir, ec);
            prep_log = std::make_shared<std::ofstream>(ldir / "preparar.log", std::ios::binary | std::ios::trunc);
        }

        connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc, prep_log] {
            const QByteArray raw = proc->readAllStandardOutput();
            if (prep_log && prep_log->is_open()) {
                prep_log->write(raw.constData(), raw.size());
                prep_log->flush();
            }
            pending_out_.append(raw);
            int nl;
            while ((nl = pending_out_.indexOf('\n')) >= 0) {
                QByteArray line = pending_out_.left(nl);
                pending_out_.remove(0, nl + 1);
                while (line.endsWith('\r')) line.chop(1);
                OnLine(QString::fromUtf8(line));
            }
        });
        connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                [this, proc, prep_log](int code, QProcess::ExitStatus) {
                    if (active_proc_ == proc) active_proc_ = nullptr;
                    if (!pending_out_.isEmpty()) {
                        while (pending_out_.endsWith('\r')) pending_out_.chop(1);
                        if (!pending_out_.isEmpty()) OnLine(QString::fromUtf8(pending_out_));
                        pending_out_.clear();
                    }
                    if (prep_log && prep_log->is_open()) {
                        *prep_log << "\nExit code: " << code << "\n";
                        prep_log->close();
                    }
                    proc->deleteLater();
                    OnTaskDone(code);
                });
        connect(proc, &QProcess::errorOccurred, this, [this, proc, fail_pt, fail_en](QProcess::ProcessError err) {
            if (err == QProcess::FailedToStart) {
                if (active_proc_ == proc) active_proc_ = nullptr;
                AppendLog(T(fail_pt, fail_en));
                busy_ = false;
                proc->deleteLater();
                UpdateStatus();
            }
        });
        proc->start(program, args);
        return true;
    }

    void OnLine(const QString& line) {
        if (task_ == Task::kPkg) {
            if (line.startsWith("JOGO ")) {
                game_dir_ = line.mid(5);
                LoadArt(game_dir_.toStdString());
                if (patch_dir_.isEmpty()) patch_dir_ = QString::fromStdString(game_region::FindPatch(game_dir_.toStdString()).string());
                return;
            }
            if (line.startsWith("ATUALIZACAO ")) { patch_dir_ = line.mid(12); return; }
            if (line.startsWith("DLCS ")) { dlc_dir_ = line.mid(5); return; }
        }
        if (line.startsWith("VERSAO_NOVA ")) {
            new_version_ = line.mid(12).section(' ', 0, 0);
            return;
        }
        if (line.startsWith("NOTA ")) { notes_ += "• " + line.mid(5) + "\n"; return; }
        if (line.startsWith("SEM_ATUALIZACAO")) return;
        if (line.startsWith("PROGRESSO ")) {
            const QString rest = line.mid(10);
            pct_ = std::max(1, rest.section(' ', 0, 0).toInt());
            step_ = rest.section(' ', 1);
            if (!step_.isEmpty()) step_[0] = step_[0].toUpper();
            update();
            return;
        }
        if (line.startsWith("ERRO ")) {
            const QString msg = line.mid(5);
            AppendLog(T("ERRO: ", "ERROR: ") + msg);
            if (task_ == Task::kCheck && !manual_check_) return;
            step_ = T("Erro: ", "Error: ") + msg;
            update();
            QTimer::singleShot(0, this, [this, msg] {
                QMessageBox::critical(this, "LEGO Dimensions PC", msg);
            });
            return;
        }
        if (line.contains("lote ") || line.contains("batch ")) return;
        AppendLog(line);
    }

    void OnTaskDone(int code) {
        busy_ = false;
        if (task_ == Task::kDub) {
            pct_ = 0; step_.clear(); UpdateStatus(); return;
        }
        if (task_ == Task::kCheck) {
            pct_ = 0; step_.clear(); UpdateStatus();
            if (code == 2 && manual_check_) {
                QMessageBox::information(this, "LEGO Dimensions PC",
                                         T("Você já tem a versão mais nova (", "You already have the latest version (") + version_ + ").");
            } else if (code == 0 && !new_version_.isEmpty()) {
                const QString msg = T("Uma nova versão está disponível!\n\nVersão atual: ", "A new version is available!\n\nCurrent version: ") +
                                    version_ + T("\nNova versão: ", "\nNew version: ") + new_version_ + "\n\n" + notes_ +
                                    T("\nDeseja atualizar agora?", "\nDo you want to update now?");
                if (QMessageBox::question(this, "LEGO Dimensions PC", msg) == QMessageBox::Yes) {
                    const fs::path script = FindSetupScript("atualizar.py");
                    if (!script.empty()) RunBackground("python3", {"-u", QString::fromStdString(script.string()), "--apply", "--root", QString::fromStdString(root_dir_.string())}, Task::kUpdate,
                                                       "ERRO: falha ao iniciar atualizar.py", "ERROR: could not start atualizar.py");
                }
            }
            return;
        }
        if (task_ == Task::kUpdate) {
            UpdateStatus();
            if (code == 0) QMessageBox::information(this, "LEGO Dimensions PC", T("Atualizado!", "Updated!"));
            return;
        }
        if (task_ == Task::kPkg) {
            SaveSettings();
            pct_ = code == 0 ? 100 : 0;
            step_.clear();
            UpdateStatus();
            if (code == 0) {
                AppendLog(T("PKGs extraídos.", "PKGs extracted."));
                QMessageBox::information(this, "LEGO Dimensions PC",
                                         T("Extração concluída! As pastas já estão nas Configurações do launcher.",
                                           "Extraction finished! The folders are already in the launcher Settings."));
            } else {
                AppendLog(T("A extração dos PKGs terminou com erro.", "The PKG extraction failed."));
            }
            return;
        }
        if (code == 0) {
            pct_ = 100;
            step_ = T("Pronto! Escolha JOGAR.", "Done! Choose PLAY.");
            AppendLog(T("Preparação concluída.", "Preparation finished."));
        } else {
            const QString log_path = QString::fromStdString((LogsDir() / "preparar.log").string());
            AppendLog(T("A preparação terminou com erro. Veja ", "Preparation failed. See ") + log_path + ".");
        }
        UpdateStatus();
    }

    // ---- Prepare / Precompile Shaders ----
    void RunPrepare(bool pipelines_only) {
        SaveSettings();
        const fs::path script = FindSetupScript("preparar.py");
        if (script.empty()) {
            QMessageBox::warning(this, "LEGO Dimensions PC", "tools/setup/preparar.py not found.");
            return;
        }
        QStringList args = {"-u", QString::fromStdString(script.string()), "--root", QString::fromStdString(root_dir_.string()), "--app0", game_dir_};
        if (pipelines_only) args << "--so-pipelines";
        if (!dlc_dir_.isEmpty()) args << "--addcont" << dlc_dir_;
        if (!patch_dir_.isEmpty()) args << "--patch" << patch_dir_;
        if (RunBackground("python3", args, Task::kPrepare, "ERRO: não consegui abrir Python.", "ERROR: could not start Python.")) {
            step_ = pipelines_only
                ? T("Criando os pipelines no cache do driver de vídeo...", "Building the pipelines into the GPU driver cache...")
                : T("Preparando... (a tradução dos shaders leva alguns minutos na primeira vez)",
                    "Preparing... (translating shaders takes a while on first run)");
            UpdateStatus();
        }
    }

    void AskPrepare() {
        if (!Prepared() || QMessageBox::question(this, "LEGO Dimensions PC",
                T("Já está preparado. Preparar de novo (refaz os shaders AOT)?",
                  "Already prepared. Prepare again (rebuilds the AOT shaders)?")) == QMessageBox::Yes) {
            RunPrepare(false);
        }
    }

    void AskShaders() {
        if (toypad_proc::IsExeRunning(L"lego_dimensions")) {
            QMessageBox::information(this, "LEGO Dimensions PC", T("Feche o jogo antes.", "Close the game first."));
            return;
        }
        if (QMessageBox::question(this, "LEGO Dimensions PC",
                T("Criar agora todos os pipelines conhecidos no cache do driver de vídeo?\n\nIsso reduz engasgos de shader nas primeiras visitas.",
                  "Build every known pipeline into the GPU driver cache now?\n\nThat removes shader hitches on the first visit to each place.")) == QMessageBox::Yes) {
            RunPrepare(true);
        }
    }

    void CheckUpdate(bool manual) {
        if (busy_) return;
        manual_check_ = manual;
        if (dev_tree_) {
            if (manual) {
                QMessageBox::information(this, "LEGO Dimensions PC",
                    T("Este launcher está na pasta de desenvolvimento: ele usa o build-linux/lego_dimensions compilado aqui.",
                      "This launcher is in the development folder: it uses build-linux/lego_dimensions built here."));
            }
            return;
        }
        const fs::path script = FindSetupScript("atualizar.py");
        if (script.empty()) return;
        new_version_.clear();
        notes_.clear();
        if (RunBackground("python3", {"-u", QString::fromStdString(script.string()), "--check", "--root", QString::fromStdString(root_dir_.string())}, Task::kCheck,
                          "ERRO: falha ao checar atualizações.", "ERROR: update check failed.")) {
            if (manual) { step_ = T("Procurando atualizações...", "Looking for updates..."); UpdateStatus(); }
        }
    }

    void ToggleDub() {
        if (busy_) return;
        if (toypad_proc::IsExeRunning(L"lego_dimensions")) {
            QMessageBox::information(this, "LEGO Dimensions PC",
                T("Feche o jogo antes de alterar a dublagem.", "Close the game before changing the dub."));
            return;
        }
        const fs::path script = FindSetupScript("dublagem.py");
        if (script.empty()) return;
        const bool enable = ReadDubState() == DubState::kOff;
        QStringList args = {"-u", QString::fromStdString(script.string()), enable ? "--enable" : "--disable"};
        if (enable) {
            const QString inst = QFileDialog::getOpenFileName(
                this, T("Selecione o instalador original da dublagem v4", "Select the original v4 Brazilian Portuguese dub installer"),
                QString::fromStdString(root_dir_.string()), "Installer (*.exe)");
            if (inst.isEmpty()) return;
            args << "--installer" << inst;
        }
        if (!game_dir_.isEmpty()) args << "--app0" << game_dir_;
        if (!patch_dir_.isEmpty()) args << "--patch" << patch_dir_;
        if (!dlc_dir_.isEmpty()) args << "--addcont" << dlc_dir_;
        if (RunBackground("python3", args, Task::kDub, "ERRO: dublagem.py falhou.", "ERROR: dublagem.py failed.")) {
            step_ = T("Alterando a dublagem...", "Changing the Brazilian Portuguese dub...");
            UpdateStatus();
        }
    }

    // ---- PKG Extractor ----
    void ExtractPkgs() {
        if (busy_) return;
        const fs::path exe = FindBinary("pkg_extractor");
        if (exe.empty()) {
            QMessageBox::critical(this, "LEGO Dimensions PC",
                T("Não achei build-linux/pkg_extractor.", "build-linux/pkg_extractor was not found."));
            return;
        }
        const QStringList pkgs = QFileDialog::getOpenFileNames(
            this, T("PKGs para extrair (jogo, atualização, DLCs)", "PKGs to extract (game, update, DLCs)"),
            QString::fromStdString(root_dir_.string()), "PS4 Packages (*.pkg)");
        if (pkgs.isEmpty()) return;
        const QString start = !game_dir_.isEmpty() ? QFileInfo(game_dir_).absolutePath() : QFileInfo(pkgs.front()).absolutePath();
        const QString dest = QFileDialog::getExistingDirectory(
            this, T("Pasta onde extrair", "Folder to extract into"), start);
        if (dest.isEmpty()) return;

        QStringList args = {"--destino", dest};
        if (!dlc_dir_.isEmpty() && QFileInfo(dlc_dir_).fileName().startsWith("CUSA", Qt::CaseInsensitive)) {
            args << "--dlcs" << dlc_dir_;
        }
        args.append(pkgs);
        args << "--lingua" << (Pt() ? "pt" : "en");
        if (RunBackground(QString::fromStdString(exe.string()), args, Task::kPkg,
                          "ERRO: não consegui abrir pkg_extractor.", "ERROR: could not start pkg_extractor.")) {
            step_ = T("Extraindo os PKGs...", "Extracting the PKGs...");
            UpdateStatus();
        }
    }

    // ---- Mods Menu & Mod Details (exact parity with launcher.cpp::ModsMenu) ----
    std::vector<QString> ListMods() const {
        std::vector<QString> mods;
        std::error_code ec;
        for (fs::directory_iterator it(ModsDir(), ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_directory(ec)) mods.push_back(QString::fromStdString(it->path().filename().string()));
        }
        std::sort(mods.begin(), mods.end(), [](const QString& a, const QString& b) { return a.compare(b, Qt::CaseInsensitive) < 0; });
        return mods;
    }

    std::vector<QString> ReadDisabledMods() const {
        std::vector<QString> off;
        std::ifstream in(ModsDir() / "desligados.txt", std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            if (line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty()) off.push_back(QString::fromUtf8(line.c_str()));
        }
        return off;
    }

    void WriteDisabledMods(const std::vector<QString>& off) const {
        std::error_code ec;
        fs::create_directories(ModsDir(), ec);
        std::ofstream out(ModsDir() / "desligados.txt", std::ios::trunc);
        for (const QString& n : off) out << n.toUtf8().constData() << "\n";
    }

    static QString ModField(const fs::path& folder, const QString& key, const QString& fallback = {}) {
        IniFile ini(folder / "mod.ini");
        return ini.Get(key, fallback, "mod");
    }

    void ShowModDetails(const fs::path& folder, bool enabled) {
        uint64_t bytes = 0;
        size_t count = 0, archives = 0, defs = 0, anims = 0, tex = 0;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            if (++count > 50000) break;
            bytes += it->file_size(ec);
            std::string ext = it->path().extension().string();
            for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
            archives += (ext == ".dat");
            defs += (ext == ".cd");
            anims += (ext == ".an4");
            tex += (ext == ".tex" || ext == ".dds");
        }
        QString text = ModField(folder, "name", QString::fromStdString(folder.filename().string()));
        if (QString v = ModField(folder, "version"); !v.isEmpty()) text += "  v" + v;
        text += QString("\n\nStatus: %1").arg(enabled ? "Enabled for next launch" : "Disabled");
        if (QString d = ModField(folder, "description"); !d.isEmpty()) text += "\n\n" + d;
        if (QString ch = ModField(folder, "character_id"); !ch.isEmpty()) text += "\nToypad character ID: " + ch;
        text += QString("\n\nFiles: %1  |  Size: %2 MiB\nDAT packs: %3  |  Definitions: %4\nAnimations: %5  |  Textures: %6\n\nFolder:\n%7")
                    .arg(count).arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1)
                    .arg(archives).arg(defs).arg(anims).arg(tex)
                    .arg(QString::fromStdString(folder.string()));
        QMessageBox::information(this, "Installed mod details", text);
    }

    int RunSetupScriptSync(const char* script_name, const QStringList& extra_args, const char* log_name) {
        const fs::path script = FindSetupScript(script_name);
        if (script.empty()) return 1;
        QStringList args = {QString::fromStdString(script.string())};
        args.append(extra_args);
        args << "--lingua" << (Pt() ? "pt" : "en");
        QProcess proc;
        proc.setWorkingDirectory(QString::fromStdString(repo_dir_.string()));
        proc.setProcessChannelMode(QProcess::MergedChannels);
        proc.start("python3", args);
        const bool finished = proc.waitForFinished(300000);
        if (!finished) {
            proc.kill();
            proc.waitForFinished(2000);
        }
        const QByteArray out = proc.readAllStandardOutput();
        std::error_code ec;
        const fs::path ldir = LogsDir();
        fs::create_directories(ldir, ec);
        std::ofstream lf(ldir / log_name, std::ios::binary | std::ios::trunc);
        lf.write(out.constData(), out.size());
        for (const QByteArray& raw : out.split('\n')) {
            const QString line = QString::fromUtf8(raw).trimmed();
            if (line.startsWith("AVISO ") || line.startsWith("ERRO ") || line.startsWith("MOD ") || line.startsWith("INSTALADO ")) {
                AppendLog(line);
            }
        }
        if (!finished || proc.exitStatus() != QProcess::NormalExit) return -1;
        return proc.exitCode();
    }

    template <typename Fn>
    QAction* AddMenuAction(QMenu* menu, const QString& text, Fn&& fn) {
        QAction* act = menu->addAction(text);
        connect(act, &QAction::triggered, this, std::forward<Fn>(fn));
        return act;
    }

    void OpenModsMenu(const QPoint& global_pos) {
        const auto mods = ListMods();
        auto off = ReadDisabledMods();
        auto is_off = [&](const QString& n) {
            return std::any_of(off.begin(), off.end(), [&](const QString& o) { return o.compare(n, Qt::CaseInsensitive) == 0; });
        };

        QMenu menu(this);
        menu.setStyleSheet(
            "QMenu { background-color: #171a26; color: #eceef6; border: 1px solid #ffc814; padding: 4px; }"
            "QMenu::item { padding: 6px 24px 6px 14px; }"
            "QMenu::item:selected { background-color: #2c3550; color: #ffc814; }"
            "QMenu::item:disabled { color: #7e87a0; }"
            "QMenu::separator { height: 1px; background: #30374d; margin: 4px 8px; }");
        menu.addAction(QString("Installed mods: %1").arg(mods.size()))->setEnabled(false);
        if (mods.empty()) {
            menu.addAction(T("Nenhum mod instalado", "No mods installed"))->setEnabled(false);
        }
        for (const QString& m : mods) {
            const fs::path folder = ModsDir() / m.toStdString();
            QString label = ModField(folder, "name", m);
            if (QString v = ModField(folder, "version"); !v.isEmpty()) label += "  v" + v;
            const bool disabled = is_off(m);
            label += disabled ? "  [Disabled]" : "  [Enabled]";
            QMenu* sub = menu.addMenu(label);
            AddMenuAction(sub, disabled ? "Enable for next launch" : "Disable for next launch", [this, m, disabled]() mutable {
                auto list = ReadDisabledMods();
                if (disabled) {
                    std::erase_if(list, [&](const QString& o) { return o.compare(m, Qt::CaseInsensitive) == 0; });
                    AppendLog(T("Mod ligado: ", "Mod on: ") + m);
                } else {
                    list.push_back(m);
                    AppendLog(T("Mod desligado: ", "Mod off: ") + m);
                }
                WriteDisabledMods(list);
            });
            AddMenuAction(sub, "Details and file counts...", [this, folder, disabled] { ShowModDetails(folder, !disabled); });
            AddMenuAction(sub, "Open this mod folder", [folder] {
                QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(folder.string())));
            });
        }
        menu.addSeparator();
        IniFile ini(IniPath());
        const bool anomaly = ini.Get("anomaly", "1") == "1";
        QAction* act_anom = menu.addAction(T("Anomaly mod loader (por connorh315)", "Anomaly mod loader (by connorh315)"));
        act_anom->setCheckable(true);
        act_anom->setChecked(anomaly);
        connect(act_anom, &QAction::triggered, this, [this, anomaly] {
            IniFile wi(IniPath());
            wi.Set("anomaly", anomaly ? "0" : "1");
            wi.Save();
            AppendLog(anomaly ? T("Anomaly desligado: carregador do port", "Anomaly off: using port loader")
                              : T("Anomaly ligado (connorh315)", "Anomaly on (connorh315)"));
        });
        menu.addSeparator();
        AddMenuAction(&menu, T("Instalar mod (.zip, .rar, .7z)...", "Install a character or mod..."), [this] {
            const QString archive = QFileDialog::getOpenFileName(
                this, T("Mod para instalar", "Mod to install"), QString::fromStdString(root_dir_.string()),
                "Mod Archives (*.zip *.rar *.7z)");
            if (!archive.isEmpty()) {
                RunSetupScriptSync("mods.py", {"--instalar", archive, "--mods", QString::fromStdString(ModsDir().string())}, "mods_instalar.log");
            }
        });
        AddMenuAction(&menu, T("Abrir a pasta de mods", "Open the mods folder"), [this] {
            std::error_code ec;
            fs::create_directories(ModsDir(), ec);
            QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(ModsDir().string())));
        });
        AddMenuAction(&menu, "View mod loading log", [this] {
            const fs::path log = LogsDir() / "mods.log";
            std::error_code ec;
            if (fs::is_regular_file(log, ec)) {
                QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(log.string())));
            } else {
                QMessageBox::information(this, "Mods", "No mod loading log yet.");
            }
        });
        menu.exec(global_pos);
    }

    // ---- Tools Menu (exact parity with launcher.cpp::ToolsMenu) ----
    void OpenToolsMenu(const QPoint& global_pos) {
        QMenu menu(this);
        menu.setStyleSheet(
            "QMenu { background-color: #171a26; color: #eceef6; border: 1px solid #ffc814; padding: 4px; }"
            "QMenu::item { padding: 6px 24px 6px 14px; }"
            "QMenu::item:selected { background-color: #2c3550; color: #ffc814; }"
            "QMenu::item:disabled { color: #7e87a0; }");
        AddMenuAction(&menu, T("Abrir o LegoToypad", "Open Toypad"), [this] { LaunchLegoToypad(true); });
        AddMenuAction(&menu, T("Criar atalho na Área de Trabalho", "Create desktop shortcut"), [this] { CreateDesktopShortcut(); });
        QAction* act_prep = AddMenuAction(&menu, T("Preparar o jogo", "Prepare game"), [this] { AskPrepare(); });
        act_prep->setEnabled(GameFolderOk());
        QAction* act_pipe = AddMenuAction(&menu, T("Recriar os pipelines (depois de atualizar o driver)", "Rebuild pipelines (after a GPU driver update)"),
                                          [this] { AskShaders(); });
        act_pipe->setEnabled(GameFolderOk() && Prepared());
        AddMenuAction(&menu, T("Extrair PKG...", "Extract PKG..."), [this] { ExtractPkgs(); });
        AddMenuAction(&menu, T("Transferir um save...", "Transfer a save..."), [this] { OpenTransferDialog(); });
        AddMenuAction(&menu, T("Procurar atualizações", "Check for updates"), [this] { CheckUpdate(true); });
        menu.exec(global_pos);
    }

    // ---- XDG .desktop shortcut creator (Linux parity with CreateDesktopShortcut) ----
    static QString EscapeDesktopExecArg(const QString& s) {
        QString out;
        out.reserve(s.size() + 8);
        for (QChar c : s) {
            if (c == '\\' || c == '"' || c == '$' || c == '`') {
                out.append('\\');
                out.append(c);
            } else if (c == '%') {
                out.append("%%");
            } else {
                out.append(c);
            }
        }
        return out;
    }

    static QString EscapeDesktopString(const QString& s) {
        QString out;
        out.reserve(s.size() + 4);
        for (QChar c : s) {
            if (c == '\\') out.append("\\\\");
            else if (c == '\n') out.append("\\n");
            else if (c == '\r') out.append("\\r");
            else out.append(c);
        }
        return out;
    }

    void CreateDesktopShortcut() {
        const QString exe = QCoreApplication::applicationFilePath();
        const fs::path icon = repo_dir_ / "tools" / "dist" / "app_256.png";
        const QString content = QString(
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=LEGO Dimensions PC\n"
            "Comment=LEGO Dimensions Native Linux Port\n"
            "Exec=\"%1\" --root \"%2\"\n"
            "Path=%3\n"
            "Icon=%4\n"
            "Terminal=false\n"
            "Categories=Game;\n")
            .arg(EscapeDesktopExecArg(exe),
                 EscapeDesktopExecArg(QString::fromStdString(root_dir_.string())),
                 EscapeDesktopString(QString::fromStdString(repo_dir_.string())),
                 EscapeDesktopString(QString::fromStdString(icon.string())));

        int written = 0;
        const QString desktop = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
        const QString apps = QStandardPaths::writableLocation(QStandardPaths::ApplicationsLocation);
        for (const QString& target_dir : {desktop, apps}) {
            if (target_dir.isEmpty()) continue;
            QDir().mkpath(target_dir);
            const QString path = target_dir + "/LEGO Dimensions PC.desktop";
            QFile f(path);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(content.toUtf8());
                f.close();
                ::chmod(path.toStdString().c_str(), 0755);
                ++written;
            }
        }
        if (written > 0) {
            QMessageBox::information(this, "LEGO Dimensions PC",
                T("Atalho criado na Área de Trabalho e no menu de aplicativos!",
                  "Desktop and application menu shortcut created successfully!"));
        } else {
            QMessageBox::warning(this, "LEGO Dimensions PC", T("Não foi possível criar o atalho.", "Could not create shortcut."));
        }
    }

    // ---- Virtual Toy Pad integration ----
    bool LaunchLegoToypad(bool show_now) {
        // If already running, ping UNIX socket to raise window when user clicked Open Toypad
        if (toypad_proc::IsRunning()) {
            if (show_now) {
                const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
                if (fd >= 0) {
                    sockaddr_un addr{};
                    addr.sun_family = AF_UNIX;
                    std::strncpy(addr.sun_path, "/tmp/lego_toypad_ui.sock", sizeof(addr.sun_path) - 1);
                    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
                        ::send(fd, "SHOW\n", 5, MSG_NOSIGNAL);
                    }
                    ::close(fd);
                }
            }
            return false;
        }
        const fs::path bin = FindToypadBinary();
        if (bin.empty()) {
            if (show_now) QMessageBox::warning(this, "Toy Pad", "LegoToypad not found (checked tools/LegoToypad and build-linux/LegoToypad).");
            return false;
        }
        QStringList args = {"--root", QString::fromStdString(root_dir_.string()), "--port", "9191"};
        args << (show_now ? "--show" : "--hidden");
        if (QProcess::startDetached(QString::fromStdString(bin.string()), args, QString::fromStdString(bin.parent_path().string()))) {
            AppendLog(T("LegoToypad Linux iniciado.", "Native Linux LegoToypad started."));
            return true;
        }
        return false;
    }

    void WakeMpServer() {
        if (!opt_mp_ || mp_server_.isEmpty()) return;
        const qint64 now = clock_.elapsed();
        if (last_wake_ms_ > 0 && now - last_wake_ms_ < 5 * 60 * 1000) return;
        last_wake_ms_ = now;
        QString url = mp_server_;
        if (url.startsWith("wss://")) url = "https://" + url.mid(6);
        else if (url.startsWith("ws://")) url = "http://" + url.mid(5);
        else if (!url.contains("://")) url = "https://" + url;
        QNetworkRequest req{QUrl(url)};
        req.setHeader(QNetworkRequest::UserAgentHeader, "LegoDimensionsLauncher/1.0");
        QNetworkReply* reply = net_->get(req);
        connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    }

    // ---- All 5 Dark Sub-Dialogs ----
    void OpenMpPlayDialog() {
        QDialog dlg(this);
        dlg.setWindowTitle(T("Jogar multiplayer", "Play multiplayer"));
        dlg.setFixedSize(470, 350);
        dlg.setStyleSheet(kDarkDialogQss);
        auto* lay = new QVBoxLayout(&dlg);
        lay->setContentsMargins(28, 22, 28, 22);
        lay->setSpacing(10);

        auto* title = new QLabel("MULTIPLAYER");
        title->setObjectName("Title");
        lay->addWidget(title);

        auto* hint = new QLabel(T("Um cria a sala e passa o código; o outro entra com o mesmo código.",
                                  "One creates the room and shares the code; the other joins with the same code."));
        hint->setObjectName("Hint");
        hint->setWordWrap(true);
        lay->addWidget(hint);

        auto* lbl_n = new QLabel(T("APELIDO", "NICKNAME"));
        lbl_n->setObjectName("FieldLabel");
        auto* ed_name = new QLineEdit(mp_name_.isEmpty() ? MpName() : mp_name_);
        ed_name->setMaxLength(16);
        lay->addWidget(lbl_n);
        lay->addWidget(ed_name);

        auto* lbl_r = new QLabel(T("CÓDIGO DA SALA", "ROOM CODE"));
        lbl_r->setObjectName("FieldLabel");
        auto* ed_room = new QLineEdit(mp_room_);
        ed_room->setMaxLength(12);
        ed_room->setPlaceholderText(T("deixe vazio para criar uma sala nova", "leave empty to create a new room"));
        lay->addWidget(lbl_r);
        lay->addWidget(ed_room);
        lay->addStretch();

        bool launch_game = false;
        auto start_mp = [&](bool create) {
            QString code = CleanRoom(ed_room->text());
            if (create || code.isEmpty()) code = NewRoomCode();
            mp_room_ = code;
            mp_name_ = ed_name->text().trimmed();
            opt_mp_ = true;
            if (mp_server_.isEmpty()) mp_server_ = kDefaultMpServer;
            SaveSettings();
            WakeMpServer();
            AppendLog(T("Multiplayer online: sala ", "Online multiplayer: room ") + code);
            launch_game = true;
            dlg.accept();
        };

        auto* btns = new QHBoxLayout();
        auto* btn_join = new QPushButton(T("Entrar na sala", "Join room"));
        btn_join->setObjectName("Primary");
        connect(btn_join, &QPushButton::clicked, &dlg, [&] { start_mp(false); });
        auto* btn_create = new QPushButton(T("Criar sala", "Create room"));
        btn_create->setObjectName("Primary");
        connect(btn_create, &QPushButton::clicked, &dlg, [&] { start_mp(true); });
        btns->addWidget(btn_join);
        btns->addWidget(btn_create);
        lay->addLayout(btns);

        auto* btn_cancel = new QPushButton(T("Cancelar", "Cancel"));
        connect(btn_cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
        lay->addWidget(btn_cancel, 0, Qt::AlignHCenter);

        ed_room->setFocus();
        if (dlg.exec() == QDialog::Accepted && launch_game) {
            RunGame();
        }
    }

    void OpenMpDialog() {
        QDialog dlg(this);
        dlg.setWindowTitle(T("Sala do multiplayer", "Multiplayer room"));
        dlg.setFixedSize(470, 470);
        dlg.setStyleSheet(kDarkDialogQss);
        auto* lay = new QVBoxLayout(&dlg);
        lay->setContentsMargins(28, 20, 28, 20);
        lay->setSpacing(8);

        auto* title = new QLabel(T("Sala do multiplayer", "Multiplayer room"));
        title->setObjectName("Title");
        lay->addWidget(title);

        auto* hint = new QLabel(T("Quem usar o mesmo código e o mesmo servidor joga junto (até 16).",
                                  "Everyone with the same code and server plays together (up to 16)."));
        hint->setObjectName("Hint");
        hint->setWordWrap(true);
        lay->addWidget(hint);

        auto add_lbl = [&](const QString& t) {
            auto* l = new QLabel(t);
            l->setObjectName("FieldLabel");
            lay->addWidget(l);
        };

        add_lbl(T("SERVIDOR", "SERVER"));
        auto* ed_srv = new QLineEdit(mp_server_);
        ed_srv->setMaxLength(200);
        lay->addWidget(ed_srv);

        add_lbl(T("CÓDIGO DA SALA", "ROOM CODE"));
        auto* rrow = new QHBoxLayout();
        auto* ed_room = new QLineEdit(mp_room_);
        ed_room->setMaxLength(12);
        auto* btn_new = new QPushButton(T("Nova sala", "New room"));
        connect(btn_new, &QPushButton::clicked, &dlg, [ed_room] { ed_room->setText(NewRoomCode()); });
        rrow->addWidget(ed_room, 1);
        rrow->addWidget(btn_new);
        lay->addLayout(rrow);

        add_lbl(T("SEU NOME", "YOUR NAME"));
        auto* ed_name = new QLineEdit(mp_name_);
        ed_name->setMaxLength(16);
        lay->addWidget(ed_name);

        add_lbl(T("SENHA DA SALA (OPCIONAL)", "ROOM PASSWORD (OPTIONAL)"));
        auto* ed_pass = new QLineEdit(mp_pass_);
        ed_pass->setMaxLength(32);
        ed_pass->setEchoMode(QLineEdit::Password);
        lay->addWidget(ed_pass);

        lay->addStretch();
        auto* btns = new QHBoxLayout();
        btns->addStretch();
        auto* btn_cancel = new QPushButton(T("Cancelar", "Cancel"));
        connect(btn_cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
        auto* btn_save = new QPushButton(T("Salvar", "Save"));
        btn_save->setObjectName("Primary");
        connect(btn_save, &QPushButton::clicked, &dlg, [&] {
            QString srv = ed_srv->text().remove('"').remove(' ').trimmed();
            mp_server_ = srv.isEmpty() ? QString(kDefaultMpServer) : srv;
            mp_room_ = CleanRoom(ed_room->text());
            mp_name_ = ed_name->text().remove('"').trimmed();
            mp_pass_ = ed_pass->text().remove('"').remove('|');
            SaveSettings();
            WakeMpServer();
            AppendLog(T("Multiplayer: sala ", "Multiplayer: room ") + (mp_room_.isEmpty() ? "-" : mp_room_) +
                      T(", nome ", ", name ") + MpName());
            dlg.accept();
        });
        btns->addWidget(btn_cancel);
        btns->addWidget(btn_save);
        lay->addLayout(btns);
        dlg.exec();
        update();
    }

    void OpenNamesDialog() {
        QDialog dlg(this);
        dlg.setWindowTitle(T("Apelidos dos jogadores", "Player nicknames"));
        dlg.setFixedSize(440, 410);
        dlg.setStyleSheet(kDarkDialogQss);
        auto* lay = new QVBoxLayout(&dlg);
        lay->setContentsMargins(28, 20, 28, 20);
        lay->setSpacing(8);

        auto* title = new QLabel(T("Apelidos dos jogadores", "Player nicknames"));
        title->setObjectName("Title");
        lay->addWidget(title);

        auto* hint = new QLabel(T("O nome que o jogo mostra no lugar de Player1..4 (até 16 letras; vazio = padrão).",
                                  "The name shown instead of Player1..4 (up to 16 letters; empty = default)."));
        hint->setObjectName("Hint");
        hint->setWordWrap(true);
        lay->addWidget(hint);

        const auto cur = ReadPlayerNames();
        std::array<QLineEdit*, 4> edits{};
        for (int i = 0; i < 4; ++i) {
            auto* l = new QLabel(T("JOGADOR ", "PLAYER ") + QString::number(i + 1));
            l->setObjectName("FieldLabel");
            edits[i] = new QLineEdit(cur[i]);
            edits[i]->setMaxLength(16);
            edits[i]->setPlaceholderText(QString("Player%1").arg(i + 1));
            lay->addWidget(l);
            lay->addWidget(edits[i]);
        }
        lay->addStretch();
        auto* btns = new QHBoxLayout();
        btns->addStretch();
        auto* btn_cancel = new QPushButton(T("Cancelar", "Cancel"));
        connect(btn_cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
        auto* btn_save = new QPushButton(T("Salvar", "Save"));
        btn_save->setObjectName("Primary");
        connect(btn_save, &QPushButton::clicked, &dlg, [&] {
            std::vector<QString> next(4);
            QStringList summary;
            for (int i = 0; i < 4; ++i) {
                next[i] = edits[i]->text().remove('"').trimmed();
                summary.push_back(next[i].isEmpty() ? QString("Player%1").arg(i + 1) : next[i]);
            }
            WritePlayerNames(next);
            AppendLog(T("Apelidos: ", "Nicknames: ") + summary.join(", "));
            dlg.accept();
        });
        btns->addWidget(btn_cancel);
        btns->addWidget(btn_save);
        lay->addLayout(btns);
        dlg.exec();
        RefreshSettingsData();
        update();
    }

    void EnsureTrophyIcons() {
        trophy_trp::EnsureIcons(root_dir_ / "assets" / "trophy" / "NPWR07423_00" / "Icons",
                                {fs::path(patch_dir_.toStdString()), fs::path(game_dir_.toStdString())});
    }

    void OpenTrophiesDialog() {
        EnsureTrophyIcons();
        QDialog dlg(this);
        dlg.setWindowTitle(T("Conquistas do LEGO Dimensions (78)", "LEGO Dimensions Achievements (78)"));
        dlg.resize(880, 600);
        dlg.setStyleSheet(kDarkDialogQss);
        auto* lay = new QVBoxLayout(&dlg);
        lay->setContentsMargins(20, 18, 20, 18);

        uint32_t flags[4]{};
        const fs::path dat_paths[] = {
            root_dir_ / "assets" / saves_value_.toStdString() / "trophies.dat",
            root_dir_ / "assets" / "savedata0" / "trophies.dat",
            root_dir_ / "assets" / "trophy" / "trophies.dat",
        };
        for (const auto& dp : dat_paths) {
            std::ifstream dat(dp, std::ios::binary);
            if (!dat) continue;
            char magic[4]{};
            dat.read(magic, 4);
            if (std::memcmp(magic, "LDT1", 4) == 0) {
                uint32_t c = 0, ff[4]{};
                dat.read(reinterpret_cast<char*>(&c), 4);
                dat.read(reinterpret_cast<char*>(ff), 16);
                for (int i = 0; i < 4; ++i) flags[i] |= ff[i];
            }
        }
        if ((flags[0] | flags[1] | flags[2] | flags[3]) == 0) {
            std::ifstream xml(root_dir_ / "assets" / "trophy" / "NPWR07423_00.xml");
            std::string line;
            while (std::getline(xml, line)) {
                const auto pos = line.find("<trophy id=\"");
                if (pos != std::string::npos && line.find("unlockstate=\"true\"") != std::string::npos) {
                    const int id = std::atoi(line.c_str() + pos + 12);
                    if (id >= 0 && id < 128) flags[id / 32] |= (1u << (id % 32));
                }
            }
        }

        size_t count = 0;
        const TrophyDef* defs = GetTrophyDefs(&count);
        auto* table = new QTableWidget(int(count), 5, &dlg);
        table->setHorizontalHeaderLabels({"#", T("Grau", "Tier"), T("Nome", "Name"), T("Descrição", "Description"), "Status"});
        table->verticalHeader()->setVisible(false);
        table->verticalHeader()->setDefaultSectionSize(44);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setAlternatingRowColors(true);
        table->setIconSize(QSize(36, 36));
        table->setColumnWidth(0, 74);
        table->setColumnWidth(1, 100);
        table->setColumnWidth(2, 230);
        table->setColumnWidth(3, 300);
        table->setColumnWidth(4, 120);
        table->horizontalHeader()->setStretchLastSection(true);

        std::error_code ec;
        for (size_t i = 0; i < count; ++i) {
            const TrophyDef& d = defs[i];
            auto* num = new QTableWidgetItem(QString::number(i + 1));
            for (const fs::path& ip : {root_dir_ / "assets" / "trophy" / "NPWR07423_00" / "Icons" / d.icon,
                                       root_dir_ / "assets" / "trophy" / d.icon}) {
                if (fs::is_regular_file(ip, ec)) {
                    num->setIcon(QIcon(QString::fromStdString(ip.string())));
                    break;
                }
            }
            table->setItem(int(i), 0, num);

            QString tier_str;
            QColor tier_col(205, 127, 50);
            switch (d.type) {
            case 'P': tier_str = Pt() ? "★ Platina" : "★ Platinum"; tier_col = QColor(0, 220, 255); break;
            case 'G': tier_str = Pt() ? "◆ Ouro" : "◆ Gold"; tier_col = QColor(255, 215, 0); break;
            case 'S': tier_str = Pt() ? "▲ Prata" : "▲ Silver"; tier_col = QColor(200, 210, 225); break;
            default:  tier_str = "● Bronze"; break;
            }
            auto* tier = new QTableWidgetItem(tier_str);
            tier->setForeground(tier_col);
            table->setItem(int(i), 1, tier);

            table->setItem(int(i), 2, new QTableWidgetItem(QString::fromUtf8(Pt() ? d.name_pt : d.name_en)));
            table->setItem(int(i), 3, new QTableWidgetItem(QString::fromUtf8(Pt() ? d.desc_pt : d.desc_en)));

            const bool unlocked = (flags[d.id / 32] & (1u << (d.id % 32))) != 0;
            auto* st = new QTableWidgetItem(unlocked ? (Pt() ? "✔ DESBLOQUEADO" : "✔ UNLOCKED") : (Pt() ? "Bloqueado" : "Locked"));
            st->setForeground(unlocked ? QColor(70, 220, 90) : QColor(140, 140, 140));
            table->setItem(int(i), 4, st);
        }
        lay->addWidget(table, 1);

        auto* btn_close = new QPushButton(T("Fechar", "Close"));
        connect(btn_close, &QPushButton::clicked, &dlg, &QDialog::accept);
        lay->addWidget(btn_close, 0, Qt::AlignHCenter);
        dlg.exec();
    }

    void ResetTrophiesAction() {
        const auto ans = QMessageBox::warning(
            this, "LEGO Dimensions PC",
            T("Tem certeza que deseja reiniciar todas as conquistas do LEGO Dimensions PC?\n\nIsso apagará o progresso dos troféus.",
              "Are you sure you want to reset all achievements for LEGO Dimensions PC?\n\nThis will clear the trophy progress file."),
            QMessageBox::Yes | QMessageBox::No);
        if (ans != QMessageBox::Yes) return;
        std::error_code ec;
        fs::remove(root_dir_ / "assets" / saves_value_.toStdString() / "trophies.dat", ec);
        fs::remove(root_dir_ / "assets" / "savedata0" / "trophies.dat", ec);
        fs::remove(root_dir_ / "assets" / "trophy" / "trophies.dat", ec);
        fs::remove(root_dir_ / "assets" / "trophy" / "NPWR07423_00.xml", ec);
        fs::create_directories(root_dir_ / "assets" / "trophy", ec);
        std::ofstream(root_dir_ / "assets" / "trophy" / ".retro_done", std::ios::trunc) << "reset\n";
        RefreshSettingsData();
        QMessageBox::information(this, "LEGO Dimensions PC", T("Conquistas reiniciadas!", "Achievements successfully reset!"));
        update();
    }

    void OpenTransferDialog() {
        const fs::path script = FindSetupScript("ld_transfer.py");
        if (script.empty()) {
            QMessageBox::warning(this, "LD PC Transfer", "tools/setup/ld_transfer.py not found.");
            return;
        }
        QDialog dlg(this);
        dlg.setWindowTitle("LD PC Transfer — Save Converter");
        dlg.resize(620, 340);
        dlg.setStyleSheet(kDarkDialogQss);
        auto* lay = new QVBoxLayout(&dlg);
        lay->setContentsMargins(24, 20, 24, 20);
        lay->setSpacing(10);

        auto* title = new QLabel("LD PC TRANSFER");
        title->setObjectName("Title");
        lay->addWidget(title);

        auto* form = new QFormLayout();
        auto* src_row = new QHBoxLayout();
        auto* ed_src = new QLineEdit();
        auto* b_src = new QPushButton("Browse...");
        src_row->addWidget(ed_src, 1); src_row->addWidget(b_src);
        form->addRow(T("Save de origem:", "Source save folder:"), src_row);

        auto* cmb_fmt = new QComboBox();
        cmb_fmt->addItem(T("Este port / PS4 / shadPS4 (ps4)", "This port / PS4 / shadPS4 (ps4)"), "ps4");
        cmb_fmt->addItem("Xbox 360 / Xenia (x360)", "x360");
        cmb_fmt->addItem("Wii U / Cemu (wiiu)", "wiiu");
        cmb_fmt->addItem("PS3 / RPCS3 (ps3)", "ps3");
        form->addRow(T("Formato destino:", "Target format:"), cmb_fmt);

        auto* dst_row = new QHBoxLayout();
        auto* ed_dst = new QLineEdit(QString::fromStdString((root_dir_ / "assets" / saves_value_.toStdString() / "Slot00").string()));
        auto* b_dst = new QPushButton("Browse...");
        dst_row->addWidget(ed_dst, 1); dst_row->addWidget(b_dst);
        form->addRow(T("Pasta destino:", "Destination folder:"), dst_row);
        lay->addLayout(form);

        auto* status_lbl = new QLabel(T("Escolha a pasta de origem para detectar o formato.", "Pick a source save folder to detect format."));
        status_lbl->setObjectName("Hint");
        status_lbl->setWordWrap(true);
        lay->addWidget(status_lbl);

        connect(b_src, &QPushButton::clicked, &dlg, [&] {
            const QString d = QFileDialog::getExistingDirectory(&dlg, "Source Save Folder");
            if (d.isEmpty()) return;
            ed_src->setText(d);
            QProcess p;
            p.start("python3", {QString::fromStdString(script.string()), "--detectar", d});
            if (!p.waitForFinished(15000)) {
                p.kill();
                p.waitForFinished(2000);
                status_lbl->setText(T("Tempo esgotado ao detectar o formato.", "Timed out detecting save format."));
                return;
            }
            status_lbl->setText(QString::fromUtf8(p.readAllStandardOutput()).trimmed());
        });
        connect(b_dst, &QPushButton::clicked, &dlg, [&] {
            const QString d = QFileDialog::getExistingDirectory(&dlg, "Destination Save Folder", ed_dst->text());
            if (!d.isEmpty()) ed_dst->setText(d);
        });

        lay->addStretch();
        auto* btns = new QHBoxLayout();
        btns->addStretch();
        auto* btn_cancel = new QPushButton(T("Fechar", "Close"));
        connect(btn_cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
        auto* btn_go = new QPushButton(T("Converter", "Convert"));
        btn_go->setObjectName("Primary");
        connect(btn_go, &QPushButton::clicked, &dlg, [&] {
            if (ed_src->text().trimmed().isEmpty() || ed_dst->text().trimmed().isEmpty()) return;
            const fs::path backup = root_dir_ / "saves_backup";
            QProcess p;
            p.setProcessChannelMode(QProcess::MergedChannels);
            p.start("python3", {QString::fromStdString(script.string()),
                                "--origem", ed_src->text().trimmed(),
                                "--destino", ed_dst->text().trimmed(),
                                "--formato", cmb_fmt->currentData().toString(),
                                "--backup", QString::fromStdString(backup.string()),
                                "--lingua", Pt() ? "pt" : "en"});
            const bool finished = p.waitForFinished(60000);
            if (!finished) {
                p.kill();
                p.waitForFinished(2000);
            }
            const QString out = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
            status_lbl->setText(finished ? out : T("Tempo esgotado durante a conversão.", "Timed out during save conversion."));
            AppendLog("Transfer: " + (finished ? out.section('\n', -1) : QString("timeout")));
            if (finished && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) {
                QMessageBox::information(&dlg, "LD PC Transfer", T("Conversão concluída!", "Save conversion complete!"));
            } else {
                QMessageBox::warning(&dlg, "LD PC Transfer",
                                     T("A conversão falhou. Veja o status na janela.", "Save conversion failed. Check the status message."));
            }
        });
        btns->addWidget(btn_cancel);
        btns->addWidget(btn_go);
        lay->addLayout(btns);
        dlg.exec();
    }

    // ---- Launch Game (exact CLI parity with launcher.cpp::RunGame) ----
    void PrepareButtonsAndModsAndCameras() {
        std::error_code ec;
        if (!fs::is_regular_file(root_dir_ / "assets" / "buttons" / "ps4_dxt5.hash", ec) ||
            !fs::is_regular_file(root_dir_ / "assets" / "buttons" / "keyboard.rgba", ec)) {
            if (const fs::path script = FindSetupScript("botoes.py"); !script.empty()) {
                step_ = T("Montando os ícones dos botões...", "Building the button icons...");
                repaint();
                QStringList args = {QString::fromStdString(script.string()), "--app0", game_dir_,
                                    "--out", QString::fromStdString((root_dir_ / "assets" / "buttons").string())};
                if (!patch_dir_.isEmpty()) args << "--patch" << patch_dir_;
                QProcess p;
                p.setWorkingDirectory(QString::fromStdString(root_dir_.string()));
                p.start("python3", args);
                p.waitForFinished(120000);
            }
        }
        // Mods
        if (const fs::path mods_script = FindSetupScript("mods.py"); !mods_script.empty()) {
            step_ = T("Preparando os mods...", "Preparing the mods...");
            repaint();
            QStringList args = {"--root", QString::fromStdString(root_dir_.string()), "--app0", game_dir_};
            if (!patch_dir_.isEmpty()) args << "--patch" << patch_dir_;
            if (!dlc_dir_.isEmpty()) args << "--addcont" << dlc_dir_;
            IniFile ini(IniPath());
            args << "--carregador" << (ini.Get("anomaly", "1") == "1" ? "anomaly" : "port");
            RunSetupScriptSync("mods.py", args, "mods.log");
        }
        // Cameras (cameras.tsv for ultrawide/TAA/DLSS)
        const fs::path cam_script = repo_dir_ / "tools" / "nu2_shader_extractor" / "nu2_shader_extractor.py";
        if (Prepared() && !game_dir_.isEmpty() && !fs::is_regular_file(root_dir_ / "assets" / "shaders_aot" / "cameras.tsv", ec) &&
            fs::is_regular_file(cam_script, ec)) {
            step_ = T("Preparando a câmera (ultrawide / TAA / DLSS), só desta vez...",
                      "Preparing the camera (ultrawide / TAA / DLSS), only this once...");
            repaint();
            QStringList args = {QString::fromStdString(cam_script.string()), "cameras", "--app0", game_dir_, "--addcont", dlc_dir_};
            if (!patch_dir_.isEmpty()) args << "--patch" << patch_dir_;
            QProcess p;
            p.setWorkingDirectory(QString::fromStdString(root_dir_.string()));
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("LD_DATA_ROOT", QString::fromStdString(root_dir_.string()));
            p.setProcessEnvironment(env);
            p.start("python3", args);
            p.waitForFinished(600000);
        }
        step_.clear();
        UpdateStatus();
    }

    void RunGame() {
        if (ReadDubState() == DubState::kPending) {
            QMessageBox::information(this, "LEGO Dimensions PC",
                T("Restaure a dublagem em Configurações → Jogo antes de jogar.", "Restore the dub in Settings → Game before playing."));
            return;
        }
        SaveSettings();
        if (!Prepared()) {
            QMessageBox::information(this, "LEGO Dimensions PC",
                T("Primeiro escolha Preparar: o port precisa gerar os arquivos a partir do seu jogo.",
                  "First choose Prepare: the port needs to build its files from your game."));
            return;
        }
        if (!AotReady() && QMessageBox::question(this, "LEGO Dimensions PC",
                T("Os shaders AOT ainda não foram preparados. Jogar assim mesmo?",
                  "The AOT shaders have not been prepared yet. Play anyway?")) != QMessageBox::Yes) {
            return;
        }
        const fs::path game_bin = FindBinary("lego_dimensions");
        if (game_bin.empty()) {
            QMessageBox::critical(this, "LEGO Dimensions PC", "build-linux/lego_dimensions not found.");
            return;
        }

        PrepareButtonsAndModsAndCameras();

        if (opt_toypad_) {
            toypad_opened_for_game_ = LaunchLegoToypad(false);
        }

        QStringList args;
        args << "--root" << QString::fromStdString(root_dir_.string());
        args << "--app0" << game_dir_;
        if (dlc_dir_.isEmpty()) args << "--no-dlc";
        else args << "--addcont" << dlc_dir_;
        if (!patch_dir_.isEmpty()) args << "--patch" << patch_dir_;

        if (fps_value_ == "livre" || fps_value_ == "livre_sem_vsync") {
            args << "--fps-unlocked";
            if (fps_value_ == "livre_sem_vsync") args << "--no-vsync";
        } else if (fps_value_ == "60") {
            args << "--fps60";
        }
        if (scale_value_ != "100") args << "--render-scale" << scale_value_;
        args << "--upscaler" << upscaler_value_;
        if (target_res_value_ != "auto") args << "--target-resolution" << target_res_value_;
        args << "--aa" << aa_value_;
        if (opt_hdr_) {
            args << "--hdr" << "--hdr-peak" << QString::number(hdr_peak_) << "--hdr-paper-white" << QString::number(hdr_paper_white_);
        } else {
            args << "--no-hdr";
        }
        if (aspect_value_ == "16x9") args << "--keep-16x9";
        if (opt_fullscreen_) args << "--fullscreen";
        args << "--resolution" << (res_value_ == "nativa" ? NativeResolution() : res_value_);
        args << "--button-icons" << icons_value_;
        if (gpl_value_ == "ligado") args << "--gpl";
        else if (gpl_value_ == "desligado") args << "--no-gpl";
        if (lang_value_ != "auto") args << "--lang" << lang_value_;
        if (!trophy_sound_value_.isEmpty()) args << "--trophy-sound" << trophy_sound_value_;
        if (!popup_style_value_.isEmpty()) args << "--popup-style" << popup_style_value_;
        if (!blank_freq_value_.isEmpty()) args << "--blank-frequency" << blank_freq_value_;
        if (opt_skip_) args << "--skip-cutscenes";
        if (opt_overlay_) args << "--stats-overlay";
        if (!opt_discord_rpc_) args << "--no-discord-rpc";

        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("LD_PREWARM_GATE", "area");
        // Apply env=... and mp_player=1 from launcher.ini
        {
            IniFile ini(IniPath());
            QString all = ini.Get("env", "");
            if (ini.Get("mp_player", "0") == "1") all = "LD_MP_PLAYERMODE=1;" + all;
            for (const QString& pair : all.split(';', Qt::SkipEmptyParts)) {
                const int eq = pair.indexOf('=');
                if (eq > 0) {
                    const QString key = pair.left(eq).trimmed();
                    const QString val = pair.mid(eq + 1);
                    if (val.isEmpty()) env.remove(key);
                    else env.insert(key, val);
                }
            }
        }
        if (opt_mp_) {
            if (mp_server_.isEmpty() || mp_room_.isEmpty()) {
                AppendLog(T("Multiplayer: falta código da sala ou servidor.", "Multiplayer: room code or server missing."));
            } else {
                args << "--mp-server" << mp_server_ << "--mp-room" << mp_room_ << "--mp-name" << MpName();
                if (!mp_pass_.isEmpty()) env.insert("LD_MP_PASS", mp_pass_);
                WakeMpServer();
                AppendLog(T("Multiplayer online: sala ", "Online multiplayer: room ") + mp_room_);
            }
        }
        const auto pnames = ReadPlayerNames();
        for (size_t i = 0; i < pnames.size(); ++i) {
            if (!pnames[i].isEmpty()) args << "--player-name" << QString::number(i + 1) << pnames[i];
        }
        if (saves_value_ != "savedata0") args << "--saves-dir" << saves_value_;
        args << "--hitch-log";

        AppendLog(Pt() ? ("Iniciando em " + res_value_ + (opt_fullscreen_ ? " (Tela Cheia)..." : " (Janela)..."))
                       : ("Starting at " + res_value_ + (opt_fullscreen_ ? " (Fullscreen)..." : " (Windowed)...")));

        auto* proc = new QProcess(this);
        proc->setProgram(QString::fromStdString(game_bin.string()));
        proc->setArguments(args);
        proc->setWorkingDirectory(QString::fromStdString(repo_dir_.string()));
        proc->setProcessEnvironment(env);

        if (!opt_console_) {
            std::error_code ec;
            const fs::path ldir = LogsDir();
            fs::create_directories(ldir, ec);
            const QString lname = QString("sessao_%1.log").arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss"));
            const QString lpath = QString::fromStdString(ldir.string()) + "/" + lname;
            proc->setProcessChannelMode(QProcess::MergedChannels);
            proc->setStandardOutputFile(lpath);
        }

        qint64 pid = 0;
        if (proc->startDetached(&pid)) {
            game_pid_ = pid;
            game_launch_ms_ = clock_.elapsed();
            saw_game_running_ = true;
            step_ = T("Jogo aberto. Bom jogo!", "Game started. Have fun!");
            update();
            showMinimized();
        } else {
            AppendLog(T("ERRO: não consegui abrir build-linux/lego_dimensions", "ERROR: could not start build-linux/lego_dimensions"));
            if (toypad_opened_for_game_) {
                toypad_proc::CloseAll();
                toypad_opened_for_game_ = false;
            }
        }
        proc->deleteLater();
    }

    void WatchGameProcess() {
        bool running = false;
        if (game_pid_ > 0) {
            running = (::kill(static_cast<pid_t>(game_pid_), 0) == 0 || errno == EPERM);
        }
        if (!running) {
            running = toypad_proc::IsExeRunning(L"lego_dimensions");
        }
        if (running) {
            saw_game_running_ = true;
            return;
        }
        if (saw_game_running_ && !running) {
            if (game_pid_ <= 0 && game_launch_ms_ > 0 && clock_.elapsed() - game_launch_ms_ < 1500) {
                return;
            }
            saw_game_running_ = false;
            game_pid_ = 0;
            game_launch_ms_ = 0;
            ReloadInGameSettings(); // in-game F1/F4 menus write to the same launcher.ini
            if (toypad_opened_for_game_) {
                toypad_opened_for_game_ = false;
                if (toypad_proc::CloseAll() > 0) {
                    AppendLog(T("LegoToypad fechado com o jogo.", "LegoToypad closed with the game."));
                }
            }
            showNormal();
            raise();
            activateWindow();
            UpdateStatus();
        }
    }

    // ---- Members ----
    bool self_test_ = false;
    bool dev_tree_ = false;
    bool busy_ = false;
    bool manual_check_ = false;
    bool font_running_ = false;
    bool saw_game_running_ = false;
    bool toypad_opened_for_game_ = false;
    qint64 game_pid_ = 0;
    qint64 game_launch_ms_ = 0;
    QProcess* active_proc_ = nullptr;
    Task task_ = Task::kPrepare;
    int pct_ = 0;
    QString version_, new_version_, notes_, step_;
    StatusInfo status_;
    std::deque<QString> log_lines_;
    QByteArray pending_out_;

    fs::path exe_dir_, repo_dir_, root_dir_;
    QString game_dir_, patch_dir_, dlc_dir_;
    QString res_value_ = "1920x1080", lang_value_ = "en", fps_value_ = "60", scale_value_ = "100";
    QString upscaler_value_ = "fsr1", anisotropy_value_ = "16", aa_value_ = "off", aspect_value_ = "encher";
    QString target_res_value_ = "auto", icons_value_ = "auto", gpl_value_ = "auto";
    QString saves_value_ = "savedata0", trophy_sound_value_ = "auto", popup_style_value_ = "ps5", blank_freq_value_ = "900";
    QString mp_server_ = kDefaultMpServer, mp_room_, mp_name_, mp_pass_;
    bool opt_hdr_ = false, opt_dof_ = true, opt_avx512_ = true, opt_console_ = false, opt_fullscreen_ = false;
    bool opt_skip_ = false, opt_overlay_ = false, opt_toypad_ = true, opt_mp_ = false, opt_discord_rpc_ = true;
    int hdr_peak_ = 1000, hdr_paper_white_ = 200;

    std::vector<QString> cached_saves_{"savedata0"};
    QString cached_names_;
    int cached_dlcs_ = 0, cached_trophies_ = 0;

    // UI state & animations
    float scale_ = 1.0f;
    Screen screen_ = Screen::kMain;
    int tab_ = kTabFiles;
    std::vector<Spot> spots_;
    int hover_ = kHotNone;
    int focus_ = kHotPlay;
    bool pad_used_ = false;
    bool animating_ = false;
    bool bar_placed_ = false;
    float bar_x_ = 0, bar_y_ = 0, bar_w_ = 0, bar_h_ = 0, bar_alpha_ = 0;
    float underline_x_ = 0, underline_w_ = 0;
    float time_ = 0;
    qint64 last_paint_ms_ = 0;
    qint64 last_wake_ms_ = 0;
    bool dragging_ = false;
    QPointF drag_offset_;

    QImage art_, backdrop_;
    std::unique_ptr<LegoFont> lego_font_;

    QElapsedTimer clock_;
    QTimer* anim_timer_ = nullptr;
    QTimer* watch_timer_ = nullptr;
    QNetworkAccessManager* net_ = nullptr;
    SdlPad pad_;
    uint32_t pad_prev_buttons_ = 0;
    int pad_dir_ = -1;
    qint64 pad_repeat_at_ = 0;
};

} // namespace

#include "main.moc"

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("LegoDimensionsLauncher");

    fs::path root, test_report, screenshot_dir;
    bool self_test = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--root") && i + 1 < argc) {
            root = argv[++i];
        } else if (!std::strcmp(argv[i], "--self-test") && i + 1 < argc) {
            self_test = true;
            test_report = argv[++i];
        } else if (!std::strcmp(argv[i], "--screenshot") && i + 1 < argc) {
            screenshot_dir = argv[++i];
        }
    }

    LauncherWindow win(root, self_test);
    if (self_test) {
        return win.RunSelfTest(test_report);
    }
    if (!screenshot_dir.empty()) {
        return win.SaveScreenshots(screenshot_dir);
    }
    win.show();
    return app.exec();
}
