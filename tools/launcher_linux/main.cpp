// Native Linux Qt6 Launcher for LEGO Dimensions PC
// Reads/writes launcher.ini compatibly with the Windows launcher and lego_dimensions,
// runs pkg_extractor / preparar.py / mods.py with live output, launches LegoToypad & lego_dimensions.
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProcessEnvironment>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

// Minimal INI reader/writer preserving exact UTF-8 [launcher] format used by lego_dimensions & Windows launcher
class LauncherIni {
public:
    explicit LauncherIni(const fs::path& path) : path_(path) { Load(); }

    void Load() {
        values_.clear();
        std::ifstream in(path_);
        if (!in) return;
        std::string line;
        bool in_launcher = false;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == ';' || line[0] == '#') continue;
            if (line.front() == '[' && line.back() == ']') {
                in_launcher = (line == "[launcher]");
                continue;
            }
            if (!in_launcher) continue;
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            values_[k] = v;
        }
    }

    QString Get(const QString& key, const QString& fallback = {}) const {
        auto it = values_.find(key.toStdString());
        if (it == values_.end() || it->second.empty()) return fallback;
        return QString::fromUtf8(it->second.c_str());
    }

    void Set(const QString& key, const QString& value) {
        values_[key.toStdString()] = value.toStdString();
    }

    bool Save() const {
        std::error_code ec;
        if (!path_.parent_path().empty()) fs::create_directories(path_.parent_path(), ec);
        // Preserve non-[launcher] sections if any existed
        std::vector<std::string> other_lines;
        {
            std::ifstream in(path_);
            std::string line;
            bool in_launcher = false;
            while (std::getline(in, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (!line.empty() && line.front() == '[' && line.back() == ']') {
                    in_launcher = (line == "[launcher]");
                    if (!in_launcher) other_lines.push_back(line);
                    continue;
                }
                if (!in_launcher) other_lines.push_back(line);
            }
        }
        std::ofstream out(path_, std::ios::trunc);
        if (!out) return false;
        out << "[launcher]\n";
        for (const auto& [k, v] : values_) {
            out << k << "=" << v << "\n";
        }
        if (!other_lines.empty()) {
            out << "\n";
            for (const auto& l : other_lines) out << l << "\n";
        }
        return out.good();
    }

private:
    fs::path path_;
    std::map<std::string, std::string> values_;
};

// Banner widget rendering game's pic1.png with left-to-right gradient overlay
class BannerWidget : public QWidget {
public:
    explicit BannerWidget(QWidget* parent = nullptr) : QWidget(parent) {
        setFixedHeight(140);
    }

    void SetArt(const QString& path) {
        art_ = path.isEmpty() ? QPixmap() : QPixmap(path);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.fillRect(rect(), QColor(18, 22, 34));

        if (!art_.isNull()) {
            const QPixmap scaled = art_.scaled(size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
            const int x = (width() - scaled.width()) / 2;
            const int y = (height() - scaled.height()) / 2;
            p.drawPixmap(x, y, scaled);
        }

        QLinearGradient grad(0, 0, width(), 0);
        grad.setColorAt(0.0, QColor(14, 18, 28, 240));
        grad.setColorAt(0.55, QColor(14, 18, 28, 170));
        grad.setColorAt(1.0, QColor(14, 18, 28, 90));
        p.fillRect(rect(), grad);

        p.setPen(QColor(255, 212, 0));
        QFont f = font();
        f.setPointSize(22);
        f.setBold(true);
        p.setFont(f);
        p.drawText(rect().adjusted(24, 20, -24, 0), Qt::AlignLeft | Qt::AlignTop, "LEGO DIMENSIONS PC");

        p.setPen(QColor(200, 214, 238));
        QFont sub = font();
        sub.setPointSize(10);
        p.setFont(sub);
        p.drawText(rect().adjusted(26, 62, -24, 0), Qt::AlignLeft | Qt::AlignTop,
                   "Native Linux x86-64 Port  ·  Vulkan  ·  SDL3  ·  DLSS 4 / FSR");

        p.setPen(QPen(QColor(56, 70, 96), 1));
        p.drawLine(0, height() - 1, width(), height() - 1);
    }

private:
    QPixmap art_;
};

QString NativeScreenRes() {
    if (QScreen* s = QGuiApplication::primaryScreen()) {
        const QSize sz = s->size() * s->devicePixelRatio();
        return QString("%1x%2").arg(sz.width()).arg(sz.height());
    }
    return "1920x1080";
}

QString RandomRoomCode() {
    static const char kChars[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    std::random_device rd;
    QString out;
    for (int i = 0; i < 8; ++i) out.append(QChar(kChars[rd() % 32]));
    return out;
}

class LauncherWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit LauncherWindow(const fs::path& initial_root) {
        setWindowTitle("LEGO Dimensions PC — Linux Launcher");
        resize(980, 740);
        ApplyDarkTheme();

        exe_dir_ = fs::path(QCoreApplication::applicationDirPath().toStdString());
        repo_dir_ = DetectRepoDir();
        root_dir_ = DetectRootDir(initial_root);

        BuildUi();
        LoadFromIni();
        RefreshStatus();
    }

private:
    void ApplyDarkTheme() {
        setStyleSheet(
            "QMainWindow, QWidget { background-color: #121620; color: #e8edf6; font-family: 'Noto Sans', 'DejaVu Sans', sans-serif; font-size: 10pt; }"
            "QGroupBox { border: 1px solid #2b354b; border-radius: 8px; margin-top: 12px; padding: 12px 10px 10px 10px; font-weight: 700; color: #9ec5ff; }"
            "QGroupBox::title { subcontrol-origin: margin; left: 12px; padding: 0 6px; }"
            "QLineEdit, QComboBox, QSpinBox { background-color: #1c2231; border: 1px solid #35425e; border-radius: 6px; padding: 5px 8px; color: #f2f6ff; }"
            "QLineEdit:focus, QComboBox:focus, QSpinBox:focus { border-color: #ffd400; }"
            "QPushButton { background-color: #232b3e; border: 1px solid #3b4968; border-radius: 6px; padding: 7px 14px; color: #eef2fa; font-weight: 600; }"
            "QPushButton:hover { background-color: #2e3952; border-color: #5ca8ff; }"
            "QPushButton:disabled { background-color: #1a202d; color: #66738c; border-color: #273044; }"
            "QPushButton#PlayBtn { background-color: #ffd400; color: #121620; border: none; font-size: 13pt; font-weight: 800; padding: 11px 28px; border-radius: 8px; }"
            "QPushButton#PlayBtn:hover { background-color: #ffe042; }"
            "QPushButton#PlayBtn:disabled { background-color: #66581a; color: #222; }"
            "QPushButton#ActionBtn { background-color: #0066cc; border-color: #2288ee; color: #ffffff; }"
            "QPushButton#ActionBtn:hover { background-color: #0e7ae6; }"
            "QTabWidget::pane { border: 1px solid #2a3449; border-radius: 6px; background: #161b28; }"
            "QTabBar::tab { background: #1c2231; border: 1px solid #2a3449; padding: 8px 18px; margin-right: 4px; border-top-left-radius: 6px; border-top-right-radius: 6px; font-weight: 600; }"
            "QTabBar::tab:selected { background: #0066cc; color: #ffffff; border-color: #2288ee; }"
            "QPlainTextEdit { background-color: #0d1018; border: 1px solid #263044; border-radius: 6px; font-family: 'JetBrains Mono', 'DejaVu Sans Mono', monospace; font-size: 9pt; color: #c8d4e8; }"
            "QProgressBar { background-color: #1c2231; border: 1px solid #33405c; border-radius: 6px; text-align: center; height: 20px; }"
            "QProgressBar::chunk { background-color: #ffd400; border-radius: 5px; }"
            "QCheckBox { spacing: 8px; }"
        );
    }

    fs::path DetectRepoDir() const {
        std::error_code ec;
        if (fs::is_directory(exe_dir_.parent_path() / "tools" / "setup", ec)) {
            return exe_dir_.parent_path();
        }
        if (fs::is_directory(exe_dir_ / "tools" / "setup", ec)) {
            return exe_dir_;
        }
        return exe_dir_.parent_path();
    }

    fs::path DetectRootDir(const fs::path& explicit_root) const {
        std::error_code ec;
        if (!explicit_root.empty() && fs::is_directory(explicit_root, ec)) {
            return explicit_root;
        }
        QSettings prefs("LegoDimensionsPC", "LinuxLauncher");
        const QString saved = prefs.value("root_dir").toString();
        if (!saved.isEmpty() && fs::is_directory(saved.toStdString(), ec)) {
            return saved.toStdString();
        }
        if (fs::is_regular_file(exe_dir_ / "launcher.ini", ec)) return exe_dir_;
        if (fs::is_regular_file(repo_dir_ / "launcher.ini", ec)) return repo_dir_;
        const fs::path default_docs = fs::path(QDir::homePath().toStdString()) / "Documents" / "LEGO Dimensions PC";
        if (fs::is_directory(default_docs, ec)) return default_docs;
        return repo_dir_;
    }

    fs::path FindBinary(const char* name) const {
        std::error_code ec;
        for (const fs::path& cand : {exe_dir_ / name, repo_dir_ / "build-linux" / name, root_dir_ / "build-linux" / name, root_dir_ / "tools" / name}) {
            if (fs::is_regular_file(cand, ec)) return cand;
        }
        return {};
    }

    fs::path FindSetupScript(const char* name) const {
        std::error_code ec;
        for (const fs::path& cand : {repo_dir_ / "tools" / "setup" / name, root_dir_ / "tools" / "setup" / name}) {
            if (fs::is_regular_file(cand, ec)) return cand;
        }
        return {};
    }

    void BuildUi() {
        auto* central = new QWidget(this);
        auto* root_lay = new QVBoxLayout(central);
        root_lay->setContentsMargins(0, 0, 0, 10);
        root_lay->setSpacing(10);

        banner_ = new BannerWidget(this);
        root_lay->addWidget(banner_);

        auto* content = new QVBoxLayout();
        content->setContentsMargins(14, 0, 14, 0);
        content->setSpacing(10);

        // Status & Quick Launch strip
        auto* action_bar = new QHBoxLayout();
        status_label_ = new QLabel("Checking installation...");
        status_label_->setWordWrap(true);
        action_bar->addWidget(status_label_, 1);

        btn_toypad_ = new QPushButton("Virtual Toy Pad");
        connect(btn_toypad_, &QPushButton::clicked, this, &LauncherWindow::LaunchToypad);
        action_bar->addWidget(btn_toypad_);

        btn_prepare_ = new QPushButton("Prepare Shaders");
        btn_prepare_->setObjectName("ActionBtn");
        connect(btn_prepare_, &QPushButton::clicked, this, &LauncherWindow::RunPrepare);
        action_bar->addWidget(btn_prepare_);

        btn_play_ = new QPushButton("▶  PLAY");
        btn_play_->setObjectName("PlayBtn");
        connect(btn_play_, &QPushButton::clicked, this, &LauncherWindow::LaunchGame);
        action_bar->addWidget(btn_play_);
        content->addLayout(action_bar);

        // Tabs
        auto* tabs = new QTabWidget(this);
        tabs->addTab(BuildPathsTab(), "Paths & Setup");
        tabs->addTab(BuildGraphicsTab(), "Graphics");
        tabs->addTab(BuildGameTab(), "Game & Trophies");
        tabs->addTab(BuildMultiplayerTab(), "Multiplayer");
        content->addWidget(tabs, 1);

        // Progress + Live Log console
        progress_ = new QProgressBar(this);
        progress_->setRange(0, 100);
        progress_->setValue(0);
        progress_->setVisible(false);
        content->addWidget(progress_);

        log_view_ = new QPlainTextEdit(this);
        log_view_->setReadOnly(true);
        log_view_->setMaximumBlockCount(400);
        log_view_->setFixedHeight(140);
        content->addWidget(log_view_);

        root_lay->addLayout(content, 1);
        setCentralWidget(central);
    }

    QWidget* BuildPathsTab() {
        auto* w = new QWidget();
        auto* lay = new QVBoxLayout(w);
        auto* form = new QFormLayout();
        form->setSpacing(8);

        auto add_dir_row = [&](const QString& label, QLineEdit*& edit, bool is_root) {
            auto* row = new QHBoxLayout();
            edit = new QLineEdit();
            auto* browse = new QPushButton("Browse...");
            connect(browse, &QPushButton::clicked, this, [this, edit, is_root] {
                const QString picked = QFileDialog::getExistingDirectory(this, "Select Folder", edit->text());
                if (!picked.isEmpty()) {
                    edit->setText(picked);
                    if (is_root) {
                        root_dir_ = picked.toStdString();
                        QSettings("LegoDimensionsPC", "LinuxLauncher").setValue("root_dir", picked);
                        LoadFromIni();
                    } else {
                        SaveToIni();
                    }
                    RefreshStatus();
                }
            });
            row->addWidget(edit, 1);
            row->addWidget(browse);
            form->addRow(label, row);
        };

        add_dir_row("Data Root (assets & launcher.ini):", edit_root_, true);
        add_dir_row("PS4 Game Folder (CUSA01176 / CUSA00935):", edit_game_, false);
        add_dir_row("Update / Patch Folder (optional):", edit_patch_, false);
        add_dir_row("DLC Folder (addcont, optional):", edit_dlc_, false);
        lay->addLayout(form);

        auto* tools_box = new QGroupBox("Setup & Package Tools");
        auto* tools_lay = new QHBoxLayout(tools_box);

        auto* btn_pkg = new QPushButton("Extract PS4 .PKG Files...");
        connect(btn_pkg, &QPushButton::clicked, this, &LauncherWindow::ExtractPkgs);
        tools_lay->addWidget(btn_pkg);

        auto* btn_mods = new QPushButton("Install Mod Archive...");
        connect(btn_mods, &QPushButton::clicked, this, &LauncherWindow::InstallMod);
        tools_lay->addWidget(btn_mods);

        auto* btn_rebuild_mods = new QPushButton("Rebuild Mods Cache");
        connect(btn_rebuild_mods, &QPushButton::clicked, this, &LauncherWindow::RebuildMods);
        tools_lay->addWidget(btn_rebuild_mods);

        auto* btn_save_ini = new QPushButton("Save Settings");
        connect(btn_save_ini, &QPushButton::clicked, this, [this] {
            SaveToIni();
            RefreshStatus();
            Log("Saved launcher.ini -> " + QString::fromStdString((root_dir_ / "launcher.ini").string()));
        });
        tools_lay->addWidget(btn_save_ini);
        lay->addWidget(tools_box);
        lay->addStretch();
        return w;
    }

    QWidget* BuildGraphicsTab() {
        auto* scroll = new QScrollArea();
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto* w = new QWidget();
        auto* form = new QFormLayout(w);
        form->setSpacing(8);

        cmb_res_ = new QComboBox();
        cmb_res_->addItems({"nativa", "1280x720", "1600x900", "1920x1080", "2560x1080", "2560x1440", "3440x1440", "3840x2160"});
        form->addRow("Window / Display Resolution:", cmb_res_);

        chk_fullscreen_ = new QCheckBox("Start in Fullscreen (F11 toggles in-game)");
        form->addRow("", chk_fullscreen_);

        cmb_fps_ = new QComboBox();
        cmb_fps_->addItem("30 FPS (PS4 Default)", "30");
        cmb_fps_->addItem("60 FPS", "60");
        cmb_fps_->addItem("Unlocked (VSync / Mailbox)", "livre");
        cmb_fps_->addItem("Unlocked (No VSync)", "livre_sem_vsync");
        form->addRow("Frame Rate Limit:", cmb_fps_);

        cmb_upscaler_ = new QComboBox();
        cmb_upscaler_->addItem("Off", "off");
        cmb_upscaler_->addItem("AMD FSR 1 (Spatial)", "fsr1");
        cmb_upscaler_->addItem("NVIDIA DLSS 4 (RTX)", "dlss");
        form->addRow("Upscaler:", cmb_upscaler_);

        cmb_aa_ = new QComboBox();
        cmb_aa_->addItem("Off", "off");
        cmb_aa_->addItem("TAA", "taa");
        cmb_aa_->addItem("NVIDIA DLAA (Native DLSS)", "dlssaa");
        cmb_aa_->addItem("Spatial AA", "spatial");
        form->addRow("Anti-Aliasing:", cmb_aa_);

        cmb_scale_ = new QComboBox();
        cmb_scale_->addItems({"50", "67", "75", "85", "100", "125", "150", "200"});
        form->addRow("Render Scale (%):", cmb_scale_);

        cmb_target_res_ = new QComboBox();
        cmb_target_res_->addItems({"auto", "1280x720", "1920x1080", "2560x1440", "3440x1440", "3840x2160"});
        form->addRow("Target Internal Resolution:", cmb_target_res_);

        cmb_aspect_ = new QComboBox();
        cmb_aspect_->addItem("Fill Screen (Ultrawide Camera)", "encher");
        cmb_aspect_->addItem("Keep 16:9 (Pillarbox)", "16x9");
        form->addRow("Aspect Ratio:", cmb_aspect_);

        cmb_aniso_ = new QComboBox();
        cmb_aniso_->addItems({"0", "2", "4", "8", "16"});
        form->addRow("Anisotropic Filtering:", cmb_aniso_);

        cmb_gpl_ = new QComboBox();
        cmb_gpl_->addItem("Auto", "auto");
        cmb_gpl_->addItem("On", "ligado");
        cmb_gpl_->addItem("Off", "desligado");
        form->addRow("Vulkan Graphics Pipeline Library (GPL):", cmb_gpl_);

        chk_dof_ = new QCheckBox("Depth of Field");
        chk_overlay_ = new QCheckBox("Show FPS / Stats Overlay (F10)");
        chk_hdr_ = new QCheckBox("Enable Native HDR");
        form->addRow("", chk_dof_);
        form->addRow("", chk_overlay_);
        form->addRow("", chk_hdr_);

        scroll->setWidget(w);
        return scroll;
    }

    QWidget* BuildGameTab() {
        auto* w = new QWidget();
        auto* form = new QFormLayout(w);
        form->setSpacing(8);

        cmb_lang_ = new QComboBox();
        cmb_lang_->addItem("Automatic", "auto");
        cmb_lang_->addItem("English", "en");
        cmb_lang_->addItem("Português (Brasil)", "pt");
        cmb_lang_->addItem("Español (Castellano)", "es");
        cmb_lang_->addItem("Español (Latinoamérica)", "es-mx");
        cmb_lang_->addItem("Français", "fr");
        cmb_lang_->addItem("Deutsch", "de");
        cmb_lang_->addItem("Italiano", "it");
        cmb_lang_->addItem("Nederlands", "nl");
        cmb_lang_->addItem("Dansk", "da");
        form->addRow("Language:", cmb_lang_);

        cmb_icons_ = new QComboBox();
        cmb_icons_->addItem("Automatic", "auto");
        cmb_icons_->addItem("PlayStation 4", "ps4");
        cmb_icons_->addItem("PlayStation 3", "ps3");
        cmb_icons_->addItem("Xbox One", "xboxone");
        cmb_icons_->addItem("Xbox 360", "360");
        cmb_icons_->addItem("Wii U", "wiiu");
        cmb_icons_->addItem("Keyboard", "keyboard");
        form->addRow("Button Icons:", cmb_icons_);

        cmb_popup_ = new QComboBox();
        cmb_popup_->addItem("PS5", "ps5");
        cmb_popup_->addItem("PS4", "ps4");
        cmb_popup_->addItem("PS3", "ps3");
        cmb_popup_->addItem("Xbox One", "xbox");
        cmb_popup_->addItem("Xbox 360", "xbox360");
        cmb_popup_->addItem("Wii U", "wiiu");
        cmb_popup_->addItem("Steam", "steam");
        cmb_popup_->addItem("Switch", "switch");
        form->addRow("Trophy Popup Style:", cmb_popup_);

        cmb_trophy_sound_ = new QComboBox();
        cmb_trophy_sound_->addItem("Auto (Match Popup)", "auto");
        cmb_trophy_sound_->addItem("PlayStation", "playstation");
        cmb_trophy_sound_->addItem("Xbox", "xbox");
        cmb_trophy_sound_->addItem("Steam", "steam");
        cmb_trophy_sound_->addItem("Off", "off");
        form->addRow("Trophy Sound:", cmb_trophy_sound_);

        cmb_vblank_ = new QComboBox();
        cmb_vblank_->addItems({"900", "600", "300", "120", "60"});
        form->addRow("Blank Frequency (Hz):", cmb_vblank_);

        edit_saves_ = new QLineEdit();
        form->addRow("Saves Folder (inside assets/):", edit_saves_);

        chk_skip_cutscenes_ = new QCheckBox("Allow Skipping All Cutscenes");
        chk_toypad_auto_ = new QCheckBox("Auto-Start Virtual Toy Pad With Game");
        chk_anomaly_ = new QCheckBox("Use Anomaly Mod Loader (Recommended)");
        form->addRow("", chk_skip_cutscenes_);
        form->addRow("", chk_toypad_auto_);
        form->addRow("", chk_anomaly_);

        return w;
    }

    QWidget* BuildMultiplayerTab() {
        auto* w = new QWidget();
        auto* form = new QFormLayout(w);
        form->setSpacing(8);

        chk_mp_ = new QCheckBox("Connect to Online Multiplayer Room on Launch (F3 / F4 in-game)");
        form->addRow("", chk_mp_);

        edit_mp_server_ = new QLineEdit();
        form->addRow("WebSocket Server:", edit_mp_server_);

        auto* room_row = new QHBoxLayout();
        edit_mp_room_ = new QLineEdit();
        edit_mp_room_->setMaxLength(12);
        auto* btn_gen = new QPushButton("Generate Room");
        connect(btn_gen, &QPushButton::clicked, this, [this] { edit_mp_room_->setText(RandomRoomCode()); });
        room_row->addWidget(edit_mp_room_, 1);
        room_row->addWidget(btn_gen);
        form->addRow("Room Code:", room_row);

        edit_mp_name_ = new QLineEdit();
        edit_mp_name_->setMaxLength(16);
        form->addRow("Nickname:", edit_mp_name_);

        edit_mp_pass_ = new QLineEdit();
        edit_mp_pass_->setEchoMode(QLineEdit::Password);
        edit_mp_pass_->setMaxLength(32);
        form->addRow("Room Password (optional):", edit_mp_pass_);

        return w;
    }

    static void SelectComboData(QComboBox* box, const QString& val) {
        int idx = box->findData(val);
        if (idx < 0) idx = box->findText(val);
        if (idx >= 0) box->setCurrentIndex(idx);
    }

    static QString ComboValue(QComboBox* box) {
        const QVariant d = box->currentData();
        return d.isValid() ? d.toString() : box->currentText();
    }

    // Translate Windows drive paths from a copied Windows launcher.ini into local Linux paths inside root_dir_
    QString ResolveFolderFromIni(const QString& raw, const char* fallback_rel) const {
        std::error_code ec;
        if (!raw.isEmpty() && fs::is_directory(raw.toStdString(), ec)) {
            return raw;
        }
        const fs::path fb = root_dir_ / fallback_rel;
        if (fs::is_directory(fb, ec)) {
            return QString::fromStdString(fb.string());
        }
        return {};
    }

    void LoadFromIni() {
        edit_root_->setText(QString::fromStdString(root_dir_.string()));
        LauncherIni ini(root_dir_ / "launcher.ini");

        QString game = ResolveFolderFromIni(ini.Get("jogo"), "game_files/CUSA01176");
        if (game.isEmpty()) game = ResolveFolderFromIni({}, "game_files/CUSA00935");
        QString patch = ResolveFolderFromIni(ini.Get("atualizacao"), "game_files/CUSA01176-patch");
        if (patch.isEmpty()) patch = ResolveFolderFromIni({}, "game_files/CUSA00935-patch");
        QString dlc = ResolveFolderFromIni(ini.Get("dlcs"), "game_files/addcont/CUSA01176");
        if (dlc.isEmpty()) dlc = ResolveFolderFromIni({}, "game_files/addcont/CUSA00935");

        edit_game_->setText(game);
        edit_patch_->setText(patch);
        edit_dlc_->setText(dlc);

        SelectComboData(cmb_res_, ini.Get("resolucao", "nativa"));
        chk_fullscreen_->setChecked(ini.Get("telacheia", "0") == "1");
        SelectComboData(cmb_fps_, ini.Get("fps", ini.Get("fps60", "1") == "1" ? "60" : "30"));
        SelectComboData(cmb_upscaler_, ini.Get("upscaler", "fsr1"));
        SelectComboData(cmb_aa_, ini.Get("antialiasing", "off"));
        SelectComboData(cmb_scale_, ini.Get("escala", "100"));
        SelectComboData(cmb_target_res_, ini.Get("resolucao_alvo", "auto"));
        SelectComboData(cmb_aspect_, ini.Get("proporcao", "encher"));
        SelectComboData(cmb_aniso_, ini.Get("filtro_anisotropico", "16"));
        SelectComboData(cmb_gpl_, ini.Get("gpl", "auto"));
        chk_dof_->setChecked(ini.Get("profundidade_campo", "1") != "0");
        chk_overlay_->setChecked(ini.Get("contador", "0") == "1");
        chk_hdr_->setChecked(ini.Get("hdr", "0") == "1");

        SelectComboData(cmb_lang_, ini.Get("idioma", "en"));
        SelectComboData(cmb_icons_, ini.Get("icones", "auto"));
        SelectComboData(cmb_popup_, ini.Get("popup_style", "ps5"));
        SelectComboData(cmb_trophy_sound_, ini.Get("trophy_sound", "auto"));
        SelectComboData(cmb_vblank_, ini.Get("blank_frequency", "900"));
        edit_saves_->setText(ini.Get("saves", "savedata0"));
        chk_skip_cutscenes_->setChecked(ini.Get("pularcenas", "0") == "1");
        chk_toypad_auto_->setChecked(ini.Get("toypad_auto", "1") == "1");
        chk_anomaly_->setChecked(ini.Get("anomaly", "1") == "1");

        chk_mp_->setChecked(ini.Get("multiplayer", "0") == "1");
        edit_mp_server_->setText(ini.Get("mp_servidor", "wss://lego-dimensions-mp-server.onrender.com"));
        edit_mp_room_->setText(ini.Get("mp_sala", ""));
        edit_mp_name_->setText(ini.Get("mp_nome", "Player1"));
        edit_mp_pass_->setText(ini.Get("mp_senha", ""));
    }

    void SaveToIni() {
        root_dir_ = fs::path(edit_root_->text().trimmed().toStdString());
        LauncherIni ini(root_dir_ / "launcher.ini");
        ini.Set("jogo", edit_game_->text().trimmed());
        ini.Set("atualizacao", edit_patch_->text().trimmed());
        ini.Set("dlcs", edit_dlc_->text().trimmed());
        ini.Set("resolucao", ComboValue(cmb_res_));
        ini.Set("telacheia", chk_fullscreen_->isChecked() ? "1" : "0");
        const QString fps = ComboValue(cmb_fps_);
        ini.Set("fps", fps);
        ini.Set("fps60", fps == "30" ? "0" : (fps == "60" ? "1" : "2"));
        ini.Set("upscaler", ComboValue(cmb_upscaler_));
        ini.Set("antialiasing", ComboValue(cmb_aa_));
        ini.Set("escala", ComboValue(cmb_scale_));
        ini.Set("resolucao_alvo", ComboValue(cmb_target_res_));
        ini.Set("proporcao", ComboValue(cmb_aspect_));
        ini.Set("filtro_anisotropico", ComboValue(cmb_aniso_));
        ini.Set("gpl", ComboValue(cmb_gpl_));
        ini.Set("profundidade_campo", chk_dof_->isChecked() ? "1" : "0");
        ini.Set("contador", chk_overlay_->isChecked() ? "1" : "0");
        ini.Set("hdr", chk_hdr_->isChecked() ? "1" : "0");

        ini.Set("idioma", ComboValue(cmb_lang_));
        ini.Set("icones", ComboValue(cmb_icons_));
        ini.Set("popup_style", ComboValue(cmb_popup_));
        ini.Set("trophy_sound", ComboValue(cmb_trophy_sound_));
        ini.Set("blank_frequency", ComboValue(cmb_vblank_));
        ini.Set("saves", edit_saves_->text().trimmed().isEmpty() ? "savedata0" : edit_saves_->text().trimmed());
        ini.Set("pularcenas", chk_skip_cutscenes_->isChecked() ? "1" : "0");
        ini.Set("toypad_auto", chk_toypad_auto_->isChecked() ? "1" : "0");
        ini.Set("anomaly", chk_anomaly_->isChecked() ? "1" : "0");

        ini.Set("multiplayer", chk_mp_->isChecked() ? "1" : "0");
        ini.Set("mp_servidor", edit_mp_server_->text().trimmed());
        ini.Set("mp_sala", edit_mp_room_->text().trimmed());
        ini.Set("mp_nome", edit_mp_name_->text().trimmed());
        ini.Set("mp_senha", edit_mp_pass_->text().trimmed());
        ini.Save();
    }

    void RefreshStatus() {
        std::error_code ec;
        const fs::path game(edit_game_->text().trimmed().toStdString());
        const fs::path patch(edit_patch_->text().trimmed().toStdString());
        const fs::path dlc(edit_dlc_->text().trimmed().toStdString());
        const bool has_game = !game.empty() && fs::is_directory(game, ec);
        const bool has_patch = !patch.empty() && fs::is_directory(patch, ec);
        const bool has_dlc = !dlc.empty() && fs::is_directory(dlc, ec);
        const bool has_eboot = fs::is_regular_file(root_dir_ / "assets" / "decrypted_elfs" / "eboot.bin.elf", ec);
        const bool has_aot = fs::is_regular_file(root_dir_ / "assets" / "shaders_aot" / "aot_pairs.pak", ec);
        const bool has_bin = !FindBinary("lego_dimensions").empty();

        // Update banner art from game's sce_sys/pic1.png
        QString art_path;
        if (has_game) {
            for (const char* name : {"pic1.png", "pic0.png", "icon0.png"}) {
                const fs::path p = game / "sce_sys" / name;
                if (fs::is_regular_file(p, ec)) {
                    art_path = QString::fromStdString(p.string());
                    break;
                }
            }
        }
        banner_->SetArt(art_path);

        auto badge = [](const QString& label, bool ok) {
            return QString("<span style='color:%1; font-weight:700;'>%2 %3</span>")
                .arg(ok ? "#52e078" : "#f5a642", ok ? "●" : "○", label);
        };
        status_label_->setText(
            badge("Game", has_game) + "   " +
            badge("Patch", has_patch) + "   " +
            badge("DLC", has_dlc) + "   " +
            badge("EBOOT", has_eboot) + "   " +
            badge("AOT Shaders", has_aot) + "   " +
            badge("Binary", has_bin));
        btn_play_->setEnabled(has_game && has_eboot && has_bin && !busy_);
        btn_prepare_->setEnabled(has_game && !busy_);
        btn_toypad_->setEnabled(!FindBinary("LegoToypad").empty());
    }

    void Log(const QString& text) {
        log_view_->appendPlainText(text);
    }

    void RunBackgroundTask(const QString& program, const QStringList& args, const QString& label,
                           const QProcessEnvironment& extra_env = QProcessEnvironment::systemEnvironment()) {
        if (busy_) return;
        busy_ = true;
        progress_->setVisible(true);
        progress_->setRange(0, 0);
        RefreshStatus();
        Log("=== " + label + " ===");
        Log(program + " " + args.join(' '));

        auto* proc = new QProcess(this);
        proc->setWorkingDirectory(QString::fromStdString(repo_dir_.string()));
        proc->setProcessEnvironment(extra_env);
        proc->setProcessChannelMode(QProcess::MergedChannels);

        connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc] {
            const QString chunk = QString::fromUtf8(proc->readAllStandardOutput());
            for (const QString& line : chunk.split('\n', Qt::SkipEmptyParts)) {
                Log(line.trimmed());
                static const QRegularExpression re("(\\d{1,3})%");
                const auto m = re.match(line);
                if (m.hasMatch()) {
                    const int pct = std::clamp(m.captured(1).toInt(), 0, 100);
                    progress_->setRange(0, 100);
                    progress_->setValue(pct);
                }
            }
        });
        connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                [this, proc, label](int code, QProcess::ExitStatus) {
                    busy_ = false;
                    progress_->setVisible(false);
                    Log(QString("=== %1 finished (exit %2) ===").arg(label).arg(code));
                    proc->deleteLater();
                    RefreshStatus();
                });
        proc->start(program, args);
    }

    void LaunchToypad() {
        std::error_code ec;
        fs::path bin;
        for (const fs::path& cand : {root_dir_ / "tools" / "LegoToypad", repo_dir_ / "tools" / "LegoToypad"}) {
            if (fs::is_regular_file(cand, ec)) { bin = cand; break; }
        }
        if (bin.empty()) bin = FindBinary("LegoToypad");
        if (bin.empty()) {
            QMessageBox::warning(this, "Toy Pad", "Native Linux LegoToypad binary not found.");
            return;
        }
        QProcess::startDetached(QString::fromStdString(bin.string()),
                                {"--root", QString::fromStdString(root_dir_.string()), "--show"},
                                QString::fromStdString(bin.parent_path().string()));
        Log("Launched Virtual Toy Pad: " + QString::fromStdString(bin.string()));
    }

    void RunPrepare() {
        SaveToIni();
        const fs::path script = FindSetupScript("preparar.py");
        if (script.empty()) {
            QMessageBox::warning(this, "Prepare", "tools/setup/preparar.py not found.");
            return;
        }
        QStringList args = {QString::fromStdString(script.string()),
                            "--jogo", edit_game_->text().trimmed(),
                            "--raiz", QString::fromStdString(root_dir_.string())};
        if (!edit_patch_->text().trimmed().isEmpty()) {
            args << "--atualizacao" << edit_patch_->text().trimmed();
        }
        if (!edit_dlc_->text().trimmed().isEmpty()) {
            args << "--dlcs" << edit_dlc_->text().trimmed();
        }
        RunBackgroundTask("python3", args, "Prepare Shaders & EBOOT");
    }

    void ExtractPkgs() {
        const fs::path extractor = FindBinary("pkg_extractor");
        if (extractor.empty()) {
            QMessageBox::warning(this, "Extract PKG", "build-linux/pkg_extractor not found.");
            return;
        }
        const QStringList files = QFileDialog::getOpenFileNames(
            this, "Select PS4 .PKG Files (Game / Patch / DLC)", QString::fromStdString(root_dir_.string()),
            "PS4 Packages (*.pkg)");
        if (files.isEmpty()) return;
        const fs::path out_dir = root_dir_ / "game_files";
        std::error_code ec;
        fs::create_directories(out_dir, ec);
        QStringList args = {"--out", QString::fromStdString(out_dir.string())};
        args.append(files);
        RunBackgroundTask(QString::fromStdString(extractor.string()), args, "Extract PKG");
    }

    void InstallMod() {
        const fs::path script = FindSetupScript("mods.py");
        if (script.empty()) {
            QMessageBox::warning(this, "Mods", "tools/setup/mods.py not found.");
            return;
        }
        const QString archive = QFileDialog::getOpenFileName(
            this, "Select Mod Archive", QString::fromStdString(root_dir_.string()),
            "Archives (*.zip *.rar *.7z)");
        if (archive.isEmpty()) return;
        const fs::path mods_dir = root_dir_ / "mods";
        RunBackgroundTask("python3",
                          {QString::fromStdString(script.string()), "--instalar", archive,
                           "--mods", QString::fromStdString(mods_dir.string())},
                          "Install Mod");
    }

    void RebuildMods() {
        SaveToIni();
        const fs::path script = FindSetupScript("mods.py");
        if (script.empty()) return;
        QStringList args = {QString::fromStdString(script.string()),
                            "--jogo", edit_game_->text().trimmed(),
                            "--mods", QString::fromStdString((root_dir_ / "mods").string()),
                            "--saida", QString::fromStdString((root_dir_ / "assets" / "mods_cache").string()),
                            "--carregador", chk_anomaly_->isChecked() ? "anomaly" : "port"};
        if (!edit_patch_->text().trimmed().isEmpty()) args << "--atualizacao" << edit_patch_->text().trimmed();
        RunBackgroundTask("python3", args, "Rebuild Mods Cache");
    }

    void LaunchGame() {
        SaveToIni();
        const fs::path game_bin = FindBinary("lego_dimensions");
        if (game_bin.empty()) {
            QMessageBox::critical(this, "Error", "build-linux/lego_dimensions not found.");
            return;
        }

        QStringList args;
        args << "--root" << QString::fromStdString(root_dir_.string());
        args << "--app0" << edit_game_->text().trimmed();
        if (!edit_patch_->text().trimmed().isEmpty()) {
            args << "--patch" << edit_patch_->text().trimmed();
        }
        if (edit_dlc_->text().trimmed().isEmpty()) {
            args << "--no-dlc";
        } else {
            args << "--addcont" << edit_dlc_->text().trimmed();
        }

        const QString fps = ComboValue(cmb_fps_);
        if (fps == "livre" || fps == "livre_sem_vsync") {
            args << "--fps-unlocked";
            if (fps == "livre_sem_vsync") args << "--no-vsync";
        } else if (fps == "60") {
            args << "--fps60";
        }

        const QString scale = ComboValue(cmb_scale_);
        if (scale != "100") args << "--render-scale" << scale;
        args << "--upscaler" << ComboValue(cmb_upscaler_);
        const QString tres = ComboValue(cmb_target_res_);
        if (tres != "auto") args << "--target-resolution" << tres;
        args << "--aa" << ComboValue(cmb_aa_);
        args << (chk_hdr_->isChecked() ? "--hdr" : "--no-hdr");
        if (ComboValue(cmb_aspect_) == "16x9") args << "--keep-16x9";
        if (chk_fullscreen_->isChecked()) args << "--fullscreen";
        const QString res = ComboValue(cmb_res_);
        args << "--resolution" << (res == "nativa" ? NativeScreenRes() : res);
        args << "--button-icons" << ComboValue(cmb_icons_);
        const QString gpl = ComboValue(cmb_gpl_);
        if (gpl == "ligado") args << "--gpl";
        else if (gpl == "desligado") args << "--no-gpl";
        const QString lang = ComboValue(cmb_lang_);
        if (lang != "auto") args << "--lang" << lang;
        args << "--trophy-sound" << ComboValue(cmb_trophy_sound_);
        args << "--popup-style" << ComboValue(cmb_popup_);
        args << "--blank-frequency" << ComboValue(cmb_vblank_);
        if (chk_skip_cutscenes_->isChecked()) args << "--skip-cutscenes";
        if (chk_overlay_->isChecked()) args << "--stats-overlay";

        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("LD_PREWARM_GATE", "area");
        if (chk_mp_->isChecked() && !edit_mp_server_->text().trimmed().isEmpty() && !edit_mp_room_->text().trimmed().isEmpty()) {
            args << "--mp-server" << edit_mp_server_->text().trimmed()
                 << "--mp-room" << edit_mp_room_->text().trimmed()
                 << "--mp-name" << (edit_mp_name_->text().trimmed().isEmpty() ? "Player1" : edit_mp_name_->text().trimmed());
            if (!edit_mp_pass_->text().isEmpty()) env.insert("LD_MP_PASS", edit_mp_pass_->text());
        }
        const QString saves = edit_saves_->text().trimmed();
        if (!saves.isEmpty() && saves != "savedata0") args << "--saves-dir" << saves;
        args << "--hitch-log";

        if (chk_toypad_auto_->isChecked()) {
            const fs::path tp = FindBinary("LegoToypad");
            if (!tp.empty()) {
                QProcess::startDetached(QString::fromStdString(tp.string()),
                                        {"--root", QString::fromStdString(root_dir_.string())},
                                        QString::fromStdString(tp.parent_path().string()));
            }
        }

        RunBackgroundTask(QString::fromStdString(game_bin.string()), args, "LEGO Dimensions PC", env);
    }

    fs::path exe_dir_;
    fs::path repo_dir_;
    fs::path root_dir_;
    bool busy_ = false;

    BannerWidget* banner_ = nullptr;
    QLabel* status_label_ = nullptr;
    QPushButton* btn_play_ = nullptr;
    QPushButton* btn_prepare_ = nullptr;
    QPushButton* btn_toypad_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QPlainTextEdit* log_view_ = nullptr;

    QLineEdit* edit_root_ = nullptr;
    QLineEdit* edit_game_ = nullptr;
    QLineEdit* edit_patch_ = nullptr;
    QLineEdit* edit_dlc_ = nullptr;

    QComboBox* cmb_res_ = nullptr;
    QCheckBox* chk_fullscreen_ = nullptr;
    QComboBox* cmb_fps_ = nullptr;
    QComboBox* cmb_upscaler_ = nullptr;
    QComboBox* cmb_aa_ = nullptr;
    QComboBox* cmb_scale_ = nullptr;
    QComboBox* cmb_target_res_ = nullptr;
    QComboBox* cmb_aspect_ = nullptr;
    QComboBox* cmb_aniso_ = nullptr;
    QComboBox* cmb_gpl_ = nullptr;
    QCheckBox* chk_dof_ = nullptr;
    QCheckBox* chk_overlay_ = nullptr;
    QCheckBox* chk_hdr_ = nullptr;

    QComboBox* cmb_lang_ = nullptr;
    QComboBox* cmb_icons_ = nullptr;
    QComboBox* cmb_popup_ = nullptr;
    QComboBox* cmb_trophy_sound_ = nullptr;
    QComboBox* cmb_vblank_ = nullptr;
    QLineEdit* edit_saves_ = nullptr;
    QCheckBox* chk_skip_cutscenes_ = nullptr;
    QCheckBox* chk_toypad_auto_ = nullptr;
    QCheckBox* chk_anomaly_ = nullptr;

    QCheckBox* chk_mp_ = nullptr;
    QLineEdit* edit_mp_server_ = nullptr;
    QLineEdit* edit_mp_room_ = nullptr;
    QLineEdit* edit_mp_name_ = nullptr;
    QLineEdit* edit_mp_pass_ = nullptr;
};

} // namespace

#include "main.moc"

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("LegoDimensionsLauncher");
    fs::path root;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--root") && i + 1 < argc) {
            root = argv[++i];
        }
    }
    LauncherWindow win(root);
    win.show();
    return app.exec();
}
