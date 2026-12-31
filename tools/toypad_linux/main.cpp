// Native Linux Qt6 Virtual Toy Pad client for LEGO Dimensions PC
// Uses the ITSeniy/LegoToypad catalog ("All Bin Files", abilities.csv, vehicles.csv)
// and speaks the exact 127.0.0.1:9191 TCP listener protocol of lego_dimensions.
#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QRadialGradient>
#include <QSettings>
#include <QShowEvent>
#include <QSocketNotifier>
#include <QSplitter>
#include <QStatusBar>
#include <QTabBar>
#include <QTimer>
#include <QVBoxLayout>
#include <QtNetwork/QLocalServer>
#include <QtNetwork/QLocalSocket>
#include <QtNetwork/QTcpSocket>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <sys/file.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int kSlots = 7;
// Slot index -> pad zone (1 = Center, 2 = Left, 3 = Right)
constexpr int kSlotPad[kSlots] = {1, 2, 2, 2, 3, 3, 3};
constexpr const char* kIpcServerName = "/tmp/lego_toypad_ui.sock";
constexpr const char* kIpcLockPath = "/tmp/lego_toypad_ui.lock";
constexpr const char* kInputActivePath = "/tmp/lego_toypad_input_active";

int g_sig_pipe[2] = {-1, -1};

void PosixSignalHandler(int) {
    if (g_sig_pipe[1] >= 0) {
        const char b = 1;
        const ssize_t ignored = ::write(g_sig_pipe[1], &b, 1);
        (void)ignored;
    }
}

struct CatalogItem {
    QString name;
    QString franchise;
    bool is_vehicle = false;
    QString bin_path;
    QString icon_path;
    QStringList abilities;
    uint32_t tag_id = 0; // extracted from .bin if readable, or 0
    bool favorite = false;
};

struct SlotState {
    int pad = 1;
    uint32_t id = 0;
    QString name;
    QString icon_path;
    QString bin_path;
    bool occupied = false;
};

struct LedZone {
    uint8_t r = 0, g = 0, b = 0;
};

// Simple CSV line splitter supporting quoted fields
QStringList SplitCsvLine(const QString& line) {
    QStringList cols;
    QString cur;
    bool in_quotes = false;
    for (int i = 0; i < line.size(); ++i) {
        const QChar c = line[i];
        if (c == '"') {
            in_quotes = !in_quotes;
        } else if (c == ',' && !in_quotes) {
            cols.push_back(cur.trimmed());
            cur.clear();
        } else {
            cur.append(c);
        }
    }
    cols.push_back(cur.trimmed());
    return cols;
}

uint32_t ExtractVehicleIdFromBin(const QByteArray& raw) {
    if (raw.size() < 180) return 0;
    const auto* d = reinterpret_cast<const uint8_t*>(raw.constData());
    // Page 0x26 byte 1 == 1 indicates vehicle tag, page 0x24 holds little-endian uint32 ID
    if (d[0x26 * 4 + 1] == 1) {
        return uint32_t(d[0x24 * 4]) | (uint32_t(d[0x24 * 4 + 1]) << 8) |
               (uint32_t(d[0x24 * 4 + 2]) << 16) | (uint32_t(d[0x24 * 4 + 3]) << 24);
    }
    return 0;
}

fs::path FindDataDir(const QString& explicit_root) {
    const fs::path exe_dir = fs::path(QCoreApplication::applicationDirPath().toStdString());
    std::vector<fs::path> candidates;
    if (!explicit_root.isEmpty()) {
        const fs::path r = fs::path(explicit_root.toStdString());
        candidates.push_back(r / "tools" / "toypad_data");
        candidates.push_back(r / "toypad_data");
        candidates.push_back(r);
    }
    candidates.push_back(exe_dir / "toypad_data");
    candidates.push_back(exe_dir.parent_path() / "tools" / "toypad_data");
    candidates.push_back(exe_dir.parent_path() / "tools" / "LegoToypad");
    candidates.push_back("/tmp/LegoToypad");

    std::error_code ec;
    for (const auto& c : candidates) {
        if (fs::is_directory(c / "All Bin Files", ec)) {
            return c;
        }
    }
    return {};
}

// Persistent TCP client speaking the exact LegoToypad protocol on 127.0.0.1:<port>
class ToypadClient {
public:
    explicit ToypadClient(int port) : port_(port) {
        connect_backoff_.start();
    }

    ~ToypadClient() {
        sock_.abort();
    }

    void SetPort(int port) {
        if (port_ != port) {
            port_ = port;
            sock_.abort();
            has_attempted_connect_ = false;
        }
    }
    int Port() const { return port_; }

    bool SendLoad(int pad, int index, const QByteArray& tag, const QString& path) {
        if (tag.size() < 180) return false;
        const QByteArray p = path.toUtf8();
        QByteArray msg;
        msg.reserve(5 + 180 + 2 + p.size());
        msg.append(char(1));
        msg.append(char(pad));
        msg.append(char(index));
        msg.append(char(0));
        msg.append(char(0));
        msg.append(tag.constData(), 180);
        const uint16_t len = static_cast<uint16_t>(std::min<qsizetype>(p.size(), 65535));
        msg.append(char(len & 0xFF));
        msg.append(char((len >> 8) & 0xFF));
        msg.append(p.constData(), len);
        return SendAndRecv(msg, 0, nullptr, /*user_action=*/true);
    }

    bool SendRemove(int pad, int index) {
        QByteArray msg(5, '\0');
        msg[0] = char(2);
        msg[1] = char(pad);
        msg[2] = char(index);
        return SendAndRecv(msg, 0, nullptr, /*user_action=*/true);
    }

    bool SendMove(int dst_pad, int dst_idx, int src_pad, int src_idx) {
        QByteArray msg(5, '\0');
        msg[0] = char(3);
        msg[1] = char(dst_pad);
        msg[2] = char(dst_idx);
        msg[3] = char(src_pad);
        msg[4] = char(src_idx);
        return SendAndRecv(msg, 0, nullptr, /*user_action=*/true);
    }

    bool PollLed(std::array<LedZone, 3>* out) {
        QByteArray msg(5, '\0');
        msg[0] = char(4);
        QByteArray resp;
        if (!SendAndRecv(msg, 40, &resp, /*user_action=*/false) || resp.size() < 40 || resp[0] != 'L') return false;
        const auto* d = reinterpret_cast<const uint8_t*>(resp.constData());
        for (int z = 0; z < 3; ++z) {
            const uint8_t* zb = d + 4 + z * 12;
            (*out)[z] = {zb[2], zb[3], zb[4]};
        }
        return true;
    }

    bool PollSnapshot(std::array<std::pair<int, uint32_t>, kSlots>* out) {
        QByteArray msg(5, '\0');
        msg[0] = char(5);
        QByteArray resp;
        if (!SendAndRecv(msg, 2 + kSlots * 5, &resp, /*user_action=*/false) || resp.size() < 2 + kSlots * 5 || resp[0] != 'T') return false;
        const auto* d = reinterpret_cast<const uint8_t*>(resp.constData());
        for (int i = 0; i < kSlots; ++i) {
            const uint8_t* s = d + 2 + i * 5;
            const int pad = s[0];
            const uint32_t id = uint32_t(s[1]) | (uint32_t(s[2]) << 8) | (uint32_t(s[3]) << 16) | (uint32_t(s[4]) << 24);
            (*out)[i] = {pad, id};
        }
        return true;
    }

private:
    bool EnsureConnected(bool user_action) {
        if (sock_.state() == QAbstractSocket::ConnectedState) return true;
        if (!user_action && has_attempted_connect_ && connect_backoff_.elapsed() < 1000) {
            return false;
        }
        has_attempted_connect_ = true;
        connect_backoff_.restart();
        sock_.abort();
        sock_.connectToHost(QStringLiteral("127.0.0.1"), static_cast<quint16>(port_));
        if (!sock_.waitForConnected(user_action ? 150 : 60)) {
            sock_.abort();
            return false;
        }
        sock_.setSocketOption(QAbstractSocket::LowDelayOption, 1);
        return true;
    }

    bool SendAndRecv(const QByteArray& payload, int expect_bytes, QByteArray* out, bool user_action) {
        for (int attempt = 0; attempt < 2; ++attempt) {
            const bool was_connected = (sock_.state() == QAbstractSocket::ConnectedState);
            if (!EnsureConnected(user_action || attempt > 0)) return false;

            if (sock_.write(payload) != payload.size() || !sock_.waitForBytesWritten(150)) {
                sock_.abort();
                if (was_connected) continue;
                return false;
            }
            if (expect_bytes <= 0) {
                sock_.flush();
                return true;
            }
            QByteArray buf;
            buf.reserve(expect_bytes);
            while (buf.size() < expect_bytes) {
                if (sock_.bytesAvailable() == 0 && !sock_.waitForReadyRead(150)) break;
                const QByteArray chunk = sock_.read(expect_bytes - buf.size());
                if (chunk.isEmpty()) break;
                buf.append(chunk);
            }
            if (buf.size() >= expect_bytes) {
                if (out) *out = std::move(buf);
                return true;
            }
            sock_.abort();
            if (!was_connected) return false;
        }
        return false;
    }

    int port_ = 9191;
    QTcpSocket sock_;
    QElapsedTimer connect_backoff_;
    bool has_attempted_connect_ = false;
};

// Interactive 7-slot LEGO Dimensions Toy Pad widget with live LED zone glow & drag-and-drop
class ToypadWidget : public QWidget {
    Q_OBJECT
public:
    explicit ToypadWidget(QWidget* parent = nullptr) : QWidget(parent) {
        setMinimumHeight(210);
        setMaximumHeight(240);
        setAcceptDrops(true);
        setMouseTracking(true);
        for (int i = 0; i < kSlots; ++i) {
            slots_[i].pad = kSlotPad[i];
        }
    }

    void SetSlots(const std::array<SlotState, kSlots>& s) {
        slots_ = s;
        update();
    }

    void SetLeds(const std::array<LedZone, 3>& leds, bool connected) {
        leds_ = leds;
        connected_ = connected;
        update();
    }

    void SetSelectedSlot(int idx) {
        selected_ = std::clamp(idx, 0, kSlots - 1);
        update();
    }

    int SelectedSlot() const { return selected_; }

signals:
    void SlotSelected(int idx);
    void SlotRemoveRequested(int idx);
    void SlotMoveRequested(int src_idx, int dst_idx);
    void CatalogDropRequested(int catalog_row, int dst_idx);

protected:
    QPointF SlotCenter(int idx) const {
        const qreal w = width();
        const qreal h = height();
        const qreal cx = w * 0.5;
        const qreal cy = h * 0.52;
        const qreal lx = w * 0.22;
        const qreal rx = w * 0.78;
        const qreal spread_x = std::min(w * 0.10, 82.0);
        const qreal spread_y = h * 0.25;
        switch (idx) {
        case 0: return {cx, cy - 6.0};                      // Pad 1: Center
        case 1: return {lx, cy - spread_y};                 // Pad 2: Left top
        case 2: return {lx - spread_x * 0.65, cy + spread_y * 0.72}; // Pad 2: Left bottom-left
        case 3: return {lx + spread_x * 0.65, cy + spread_y * 0.72}; // Pad 2: Left bottom-right
        case 4: return {rx, cy - spread_y};                 // Pad 3: Right top
        case 5: return {rx - spread_x * 0.65, cy + spread_y * 0.72}; // Pad 3: Right bottom-left
        case 6: return {rx + spread_x * 0.65, cy + spread_y * 0.72}; // Pad 3: Right bottom-right
        default: return {cx, cy};
        }
    }

    qreal SlotRadius() const {
        return std::clamp(std::min(width() / 18.0, height() / 5.4), 28.0, 42.0);
    }

    int HitSlot(const QPointF& pos) const {
        const qreal r = SlotRadius() + 6.0;
        for (int i = 0; i < kSlots; ++i) {
            const QPointF d = pos - SlotCenter(i);
            if (d.x() * d.x() + d.y() * d.y() <= r * r) return i;
        }
        return -1;
    }

    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);

        // Pad base chassis
        const QRectF base_rect = rect().adjusted(8, 8, -8, -8);
        p.setBrush(QColor(22, 26, 36));
        p.setPen(QPen(QColor(56, 68, 92), 2));
        p.drawRoundedRect(base_rect, 22, 22);

        // Draw 3 glowing LED pad zones: 0=Center (Pad 1), 1=Left (Pad 2), 2=Right (Pad 3)
        const qreal w = width();
        const qreal h = height();
        struct ZoneGeom { QRectF rect; const char* label; };
        const ZoneGeom zones[3] = {
            {QRectF(w * 0.39, h * 0.14, w * 0.22, h * 0.74), "CENTER (1)"},
            {QRectF(w * 0.04, h * 0.10, w * 0.33, h * 0.82), "LEFT (2)"},
            {QRectF(w * 0.63, h * 0.10, w * 0.33, h * 0.82), "RIGHT (3)"},
        };

        for (int z = 0; z < 3; ++z) {
            const LedZone& lz = leds_[z];
            const bool lit = connected_ && (lz.r > 8 || lz.g > 8 || lz.b > 8);
            const QColor glow = lit ? QColor(lz.r, lz.g, lz.b) : QColor(42, 54, 78);

            QRadialGradient grad(zones[z].rect.center(), zones[z].rect.width() * 0.58);
            QColor c0 = glow;
            c0.setAlpha(lit ? 95 : 35);
            QColor c1 = glow;
            c1.setAlpha(0);
            grad.setColorAt(0.0, c0);
            grad.setColorAt(1.0, c1);
            p.setBrush(grad);
            p.setPen(QPen(lit ? glow.lighter(120) : QColor(58, 70, 94), lit ? 2.2 : 1.2));
            p.drawRoundedRect(zones[z].rect, 18, 18);

            p.setPen(QColor(145, 160, 185));
            QFont f = font();
            f.setPointSize(8);
            f.setBold(true);
            p.setFont(f);
            p.drawText(zones[z].rect.adjusted(0, 4, 0, 0), Qt::AlignTop | Qt::AlignHCenter, zones[z].label);
        }

        // Draw 7 circular slots
        const qreal r = SlotRadius();
        for (int i = 0; i < kSlots; ++i) {
            const QPointF c = SlotCenter(i);
            const bool sel = (i == selected_);
            const bool hover = (i == hovered_);
            const SlotState& st = slots_[i];

            p.setBrush(st.occupied ? QColor(34, 46, 68) : QColor(26, 31, 44));
            QColor ring = sel ? QColor(0, 174, 255) : (hover ? QColor(120, 195, 255) : QColor(72, 84, 110));
            p.setPen(QPen(ring, sel ? 3.2 : 1.8));
            p.drawEllipse(c, r, r);

            if (st.occupied) {
                QPixmap pix;
                if (!st.icon_path.isEmpty()) {
                    auto it = pix_cache_.find(st.icon_path);
                    if (it == pix_cache_.end()) {
                        pix.load(st.icon_path);
                        pix_cache_.insert(st.icon_path, pix);
                    } else {
                        pix = it.value();
                    }
                }
                if (!pix.isNull()) {
                    QPainterPath clip;
                    clip.addEllipse(c, r - 3, r - 3);
                    p.save();
                    p.setClipPath(clip);
                    const QRectF dst(c.x() - (r - 3), c.y() - (r - 3), (r - 3) * 2, (r - 3) * 2);
                    p.drawPixmap(dst.toRect(), pix.scaled(dst.size().toSize(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation));
                    p.restore();
                } else {
                    p.setPen(QColor(230, 240, 255));
                    QFont f = font();
                    f.setPointSize(8);
                    f.setBold(true);
                    p.setFont(f);
                    p.drawText(QRectF(c.x() - r, c.y() - r, r * 2, r * 2), Qt::AlignCenter,
                               st.name.isEmpty() ? QString("#%1").arg(st.id) : st.name.left(10));
                }
                // Small name pill underneath
                const QString label = st.name.isEmpty() ? QString("ID %1").arg(st.id) : st.name;
                QFont lf = font();
                lf.setPointSize(7);
                lf.setBold(true);
                p.setFont(lf);
                const QRectF pill(c.x() - r - 12, c.y() + r - 10, (r + 12) * 2, 16);
                p.setBrush(QColor(12, 16, 24, 215));
                p.setPen(Qt::NoPen);
                p.drawRoundedRect(pill, 6, 6);
                p.setPen(QColor(240, 246, 255));
                p.drawText(pill.adjusted(3, 0, -3, 0), Qt::AlignCenter,
                           p.fontMetrics().elidedText(label, Qt::ElideRight, int(pill.width()) - 6));
            } else {
                p.setPen(QColor(95, 108, 134));
                QFont f = font();
                f.setPointSize(11);
                f.setBold(true);
                p.setFont(f);
                p.drawText(QRectF(c.x() - r, c.y() - r, r * 2, r * 2), Qt::AlignCenter, QString::number(i + 1));
            }
        }
    }

    void mousePressEvent(QMouseEvent* ev) override {
        const int hit = HitSlot(ev->position());
        if (hit < 0) return;
        selected_ = hit;
        emit SlotSelected(hit);
        update();
        if (ev->button() == Qt::RightButton && slots_[hit].occupied) {
            emit SlotRemoveRequested(hit);
        } else if (ev->button() == Qt::LeftButton && slots_[hit].occupied) {
            drag_start_ = ev->position().toPoint();
            drag_slot_ = hit;
        }
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        const int h = HitSlot(ev->position());
        if (h != hovered_) {
            hovered_ = h;
            update();
        }
        if ((ev->buttons() & Qt::LeftButton) && drag_slot_ >= 0 &&
            (ev->position().toPoint() - drag_start_).manhattanLength() >= QApplication::startDragDistance()) {
            auto* drag = new QDrag(this);
            auto* mime = new QMimeData();
            mime->setData("application/x-lego-slot", QByteArray::number(drag_slot_));
            drag->setMimeData(mime);
            drag_slot_ = -1;
            drag->exec(Qt::MoveAction);
        }
    }

    void mouseReleaseEvent(QMouseEvent*) override {
        drag_slot_ = -1;
    }

    void dragEnterEvent(QDragEnterEvent* ev) override {
        if (ev->mimeData()->hasFormat("application/x-lego-slot") ||
            ev->mimeData()->hasFormat("application/x-lego-catalog")) {
            ev->acceptProposedAction();
        }
    }

    void dropEvent(QDropEvent* ev) override {
        const int dst = HitSlot(ev->position());
        if (dst < 0) return;
        if (ev->mimeData()->hasFormat("application/x-lego-slot")) {
            const int src = ev->mimeData()->data("application/x-lego-slot").toInt();
            if (src >= 0 && src < kSlots && src != dst) {
                emit SlotMoveRequested(src, dst);
            }
            ev->acceptProposedAction();
        } else if (ev->mimeData()->hasFormat("application/x-lego-catalog")) {
            const int row = ev->mimeData()->data("application/x-lego-catalog").toInt();
            emit CatalogDropRequested(row, dst);
            ev->acceptProposedAction();
        }
    }

private:
    std::array<SlotState, kSlots> slots_{};
    std::array<LedZone, 3> leds_{};
    bool connected_ = false;
    int selected_ = 0;
    int hovered_ = -1;
    int drag_slot_ = -1;
    QPoint drag_start_;
    QMap<QString, QPixmap> pix_cache_;
};

class ToypadWindow : public QMainWindow {
    Q_OBJECT
public:
    ToypadWindow(const fs::path& data_dir, int port, pid_t parent_pid)
        : data_dir_(data_dir), client_(port), parent_pid_(parent_pid) {
        setWindowTitle("LEGO Dimensions — Virtual Toy Pad");
        resize(940, 740);
        ApplyDarkStyle();
        LoadFavorites();
        LoadCatalog();
        BuildUi();
        StartIpcServer();

        poll_timer_ = new QTimer(this);
        connect(poll_timer_, &QTimer::timeout, this, &ToypadWindow::PollGame);
        poll_timer_->start(150);
        PollGame();
    }

    ~ToypadWindow() override {
        SetInputActive(false);
        if (ipc_server_) ipc_server_->close();
        QLocalServer::removeServer(kIpcServerName);
    }

    void PresentWindow(bool focus_search) {
        showNormal();
        raise();
        activateWindow();
        SetInputActive(true);
        if (focus_search && search_edit_) {
            search_edit_->setFocus();
            search_edit_->selectAll();
        }
    }

protected:
    void showEvent(QShowEvent* ev) override {
        QMainWindow::showEvent(ev);
        if (isActiveWindow()) SetInputActive(true);
    }

    void hideEvent(QHideEvent* ev) override {
        SetInputActive(false);
        QMainWindow::hideEvent(ev);
    }

    void closeEvent(QCloseEvent* ev) override {
        SetInputActive(false);
        QMainWindow::closeEvent(ev);
    }

    void changeEvent(QEvent* ev) override {
        if (ev->type() == QEvent::ActivationChange) {
            SetInputActive(isVisible() && isActiveWindow());
        }
        QMainWindow::changeEvent(ev);
    }

private:
    void SetInputActive(bool active) {
        if (active == input_active_) return;
        input_active_ = active;
        if (active) {
            std::ofstream out(kInputActivePath, std::ios::trunc);
            if (out) out << static_cast<long>(::getpid()) << "\n";
        } else {
            ::unlink(kInputActivePath);
        }
    }
    void ApplyDarkStyle() {
        setStyleSheet(
            "QMainWindow, QWidget { background-color: #141822; color: #e8edf6; font-family: 'Noto Sans', 'DejaVu Sans', sans-serif; }"
            "QLineEdit, QComboBox { background-color: #1e2434; border: 1px solid #35415a; border-radius: 6px; padding: 5px 8px; color: #f0f4fc; }"
            "QLineEdit:focus, QComboBox:focus { border: 1px solid #00a8ff; }"
            "QPushButton { background-color: #242c40; border: 1px solid #3c4a66; border-radius: 6px; padding: 6px 12px; color: #eef2fa; font-weight: 600; }"
            "QPushButton:hover { background-color: #2e3954; border-color: #00a8ff; }"
            "QPushButton#PrimaryBtn { background-color: #0070cc; border-color: #2292ee; }"
            "QPushButton#PrimaryBtn:hover { background-color: #0e82e0; }"
            "QPushButton#DangerBtn { background-color: #6b242c; border-color: #9e3844; }"
            "QPushButton#DangerBtn:hover { background-color: #8c2e38; }"
            "QListWidget { background-color: #191e2b; border: 1px solid #2e384e; border-radius: 8px; padding: 6px; }"
            "QListWidget::item { border-radius: 8px; padding: 6px; margin: 2px; }"
            "QListWidget::item:selected { background-color: #0066bb; color: #ffffff; }"
            "QListWidget::item:hover:!selected { background-color: #252e42; }"
            "QTabBar::tab { background: #1e2434; border: 1px solid #323e56; padding: 6px 14px; border-top-left-radius: 6px; border-top-right-radius: 6px; margin-right: 3px; }"
            "QTabBar::tab:selected { background: #0070cc; color: #fff; border-color: #2292ee; }"
            "QStatusBar { background-color: #10131c; color: #9aa8c4; border-top: 1px solid #283044; }"
        );
    }

    fs::path FavoritesPath() const {
        return data_dir_.empty() ? fs::path("/tmp/lego_toypad_favorites.txt") : (data_dir_ / "toypad_favorites.txt");
    }

    fs::path SavedTagsDir() const {
        return data_dir_.empty() ? fs::path("/tmp/lego_toypad_saved_tags") : (data_dir_ / "saved_tags");
    }

    void LoadFavorites() {
        std::ifstream in(FavoritesPath());
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty()) favorites_.insert(QString::fromStdString(line));
        }
    }

    void SaveFavorites() {
        std::ofstream out(FavoritesPath(), std::ios::trunc);
        for (const QString& fav : favorites_) {
            out << fav.toStdString() << "\n";
        }
    }

    void LoadCatalog() {
        if (data_dir_.empty()) return;

        // Parse abilities.csv
        QMap<QString, QStringList> ability_map;
        QFile ab_file(QString::fromStdString((data_dir_ / "abilities.csv").string()));
        if (ab_file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            ab_file.readLine(); // header
            while (!ab_file.atEnd()) {
                const QString line = QString::fromUtf8(ab_file.readLine()).trimmed();
                if (line.isEmpty()) continue;
                const QStringList cols = SplitCsvLine(line);
                if (cols.size() >= 3) {
                    const QString entity = cols[0].toLower();
                    QStringList abs;
                    for (const QString& a : cols[2].split(',', Qt::SkipEmptyParts)) {
                        const QString clean = a.trimmed();
                        if (!clean.isEmpty()) {
                            abs.push_back(clean);
                            all_abilities_.insert(clean);
                        }
                    }
                    ability_map[entity] = abs;
                }
            }
        }

        const fs::path bins_root = data_dir_ / "All Bin Files";
        std::error_code ec;
        if (!fs::is_directory(bins_root, ec)) return;

        std::vector<fs::path> franchises;
        for (const auto& entry : fs::directory_iterator(bins_root, ec)) {
            if (entry.is_directory(ec)) franchises.push_back(entry.path());
        }
        std::sort(franchises.begin(), franchises.end());

        auto scan_folder = [&](const fs::path& dir, const QString& franchise, bool is_vehicle) {
            if (!fs::is_directory(dir, ec)) return;
            std::vector<fs::path> files;
            for (const auto& f : fs::directory_iterator(dir, ec)) {
                if (f.is_regular_file(ec) && f.path().extension() == ".bin") {
                    files.push_back(f.path());
                }
            }
            std::sort(files.begin(), files.end());
            for (const auto& bin : files) {
                CatalogItem item;
                item.name = QString::fromStdString(bin.stem().string());
                item.franchise = franchise;
                item.is_vehicle = is_vehicle;
                item.bin_path = QString::fromStdString(bin.string());
                fs::path png = bin;
                png.replace_extension(".png");
                if (fs::is_regular_file(png, ec)) {
                    item.icon_path = QString::fromStdString(png.string());
                }
                // Match ability name (for vehicles, strip "Owner - N. " prefix)
                QString lookup = item.name;
                if (is_vehicle) {
                    const int dot = lookup.indexOf(". ");
                    if (dot >= 0) lookup = lookup.mid(dot + 2);
                }
                item.abilities = ability_map.value(lookup.toLower());
                item.favorite = favorites_.count(item.bin_path) > 0;
                // Read vehicle ID if present
                QFile bf(item.bin_path);
                if (bf.open(QIODevice::ReadOnly)) {
                    item.tag_id = ExtractVehicleIdFromBin(bf.read(180));
                }
                catalog_.push_back(std::move(item));
            }
        };

        for (const auto& fr : franchises) {
            const QString fname = QString::fromStdString(fr.filename().string());
            all_franchises_.push_back(fname);
            scan_folder(fr / "Characters", fname, false);
            scan_folder(fr / "Vehicules", fname, true);
            scan_folder(fr / "Vehicles", fname, true);
        }
    }

    void BuildUi() {
        auto* central = new QWidget(this);
        auto* root = new QVBoxLayout(central);
        root->setContentsMargins(10, 10, 10, 8);
        root->setSpacing(8);

        // Top bar: connection indicator + quick actions
        auto* top_bar = new QHBoxLayout();
        conn_label_ = new QLabel("Connecting to game (127.0.0.1:" + QString::number(client_.Port()) + ")...");
        conn_label_->setStyleSheet("font-weight: 700; color: #f5b942;");
        top_bar->addWidget(conn_label_, 1);

        auto* btn_remove = new QPushButton("Remove Slot (Del)");
        connect(btn_remove, &QPushButton::clicked, this, [this] { RemoveSlot(pad_widget_->SelectedSlot()); });
        top_bar->addWidget(btn_remove);

        auto* btn_clear = new QPushButton("Clear All");
        btn_clear->setObjectName("DangerBtn");
        connect(btn_clear, &QPushButton::clicked, this, [this] {
            for (int i = 0; i < kSlots; ++i) {
                if (slots_[i].occupied) RemoveSlot(i);
            }
        });
        top_bar->addWidget(btn_clear);
        root->addLayout(top_bar);

        // Interactive Toy Pad widget
        pad_widget_ = new ToypadWidget(this);
        connect(pad_widget_, &ToypadWidget::SlotSelected, this, [this](int idx) {
            statusBar()->showMessage(QString("Selected Slot %1 (Pad %2)").arg(idx + 1).arg(kSlotPad[idx]), 2000);
        });
        connect(pad_widget_, &ToypadWidget::SlotRemoveRequested, this, &ToypadWindow::RemoveSlot);
        connect(pad_widget_, &ToypadWidget::SlotMoveRequested, this, &ToypadWindow::MoveSlot);
        connect(pad_widget_, &ToypadWidget::CatalogDropRequested, this, [this](int cat_idx, int dst) {
            if (cat_idx >= 0 && cat_idx < static_cast<int>(catalog_.size())) {
                LoadCatalogItem(cat_idx, dst);
            }
        });
        root->addWidget(pad_widget_);

        // Filter bar
        auto* filter_row = new QHBoxLayout();
        tabs_ = new QTabBar(this);
        tabs_->addTab("All");
        tabs_->addTab("Characters");
        tabs_->addTab("Vehicles");
        tabs_->addTab("★ Favorites");
        connect(tabs_, &QTabBar::currentChanged, this, [this](int) { RefreshGrid(); });
        filter_row->addWidget(tabs_);

        search_edit_ = new QLineEdit(this);
        search_edit_->setPlaceholderText("Search character, vehicle, world, ability...");
        search_edit_->setClearButtonEnabled(true);
        connect(search_edit_, &QLineEdit::textChanged, this, [this](const QString&) { RefreshGrid(); });
        filter_row->addWidget(search_edit_, 2);

        franchise_box_ = new QComboBox(this);
        franchise_box_->addItem("All Worlds");
        for (const QString& f : all_franchises_) franchise_box_->addItem(f);
        connect(franchise_box_, &QComboBox::currentIndexChanged, this, [this](int) { RefreshGrid(); });
        filter_row->addWidget(franchise_box_, 1);

        ability_box_ = new QComboBox(this);
        ability_box_->addItem("All Abilities");
        for (const QString& a : all_abilities_) ability_box_->addItem(a);
        connect(ability_box_, &QComboBox::currentIndexChanged, this, [this](int) { RefreshGrid(); });
        filter_row->addWidget(ability_box_, 1);
        root->addLayout(filter_row);

        // Catalog icon grid
        grid_ = new QListWidget(this);
        grid_->setViewMode(QListView::IconMode);
        grid_->setIconSize(QSize(68, 68));
        grid_->setGridSize(QSize(116, 112));
        grid_->setResizeMode(QListView::Adjust);
        grid_->setMovement(QListView::Static);
        grid_->setWordWrap(true);
        grid_->setUniformItemSizes(true);
        connect(grid_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
            if (!item) return;
            const int cat_idx = item->data(Qt::UserRole).toInt();
            LoadCatalogItem(cat_idx, PickTargetSlot());
        });
        grid_->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(grid_, &QListWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
            QListWidgetItem* item = grid_->itemAt(pos);
            if (!item) return;
            const int cat_idx = item->data(Qt::UserRole).toInt();
            if (cat_idx < 0 || cat_idx >= static_cast<int>(catalog_.size())) return;
            QMenu menu(this);
            QAction* act_sel = menu.addAction("Place in Selected Slot");
            connect(act_sel, &QAction::triggered, this, [this, cat_idx] { LoadCatalogItem(cat_idx, pad_widget_->SelectedSlot()); });
            QAction* act_free = menu.addAction("Place in Next Free Slot");
            connect(act_free, &QAction::triggered, this, [this, cat_idx] { LoadCatalogItem(cat_idx, PickTargetSlot()); });
            const bool fav = catalog_[cat_idx].favorite;
            QAction* act_fav = menu.addAction(fav ? "Remove from Favorites" : "Add to Favorites");
            connect(act_fav, &QAction::triggered, this, [this, cat_idx] { ToggleFavorite(cat_idx); });
            menu.exec(grid_->viewport()->mapToGlobal(pos));
        });
        root->addWidget(grid_, 1);

        // Bottom action bar
        auto* bottom = new QHBoxLayout();
        info_label_ = new QLabel(data_dir_.empty()
                                     ? "Catalog data not found (expected toypad_data/All Bin Files)"
                                     : QString("Loaded %1 items from %2").arg(catalog_.size()).arg(QString::fromStdString(data_dir_.string())));
        info_label_->setStyleSheet("color: #98a8c4;");
        bottom->addWidget(info_label_, 1);

        auto* btn_fav = new QPushButton("★ Favorite");
        connect(btn_fav, &QPushButton::clicked, this, [this] {
            if (auto* cur = grid_->currentItem()) ToggleFavorite(cur->data(Qt::UserRole).toInt());
        });
        bottom->addWidget(btn_fav);

        auto* btn_place = new QPushButton("Place on Toy Pad");
        btn_place->setObjectName("PrimaryBtn");
        connect(btn_place, &QPushButton::clicked, this, [this] {
            if (auto* cur = grid_->currentItem()) LoadCatalogItem(cur->data(Qt::UserRole).toInt(), PickTargetSlot());
        });
        bottom->addWidget(btn_place);
        root->addLayout(bottom);

        setCentralWidget(central);
        RefreshGrid();
    }

    int PickTargetSlot() const {
        const int sel = pad_widget_->SelectedSlot();
        if (!slots_[sel].occupied) return sel;
        for (int i = 0; i < kSlots; ++i) {
            if (!slots_[i].occupied) return i;
        }
        return sel;
    }

    void ToggleFavorite(int cat_idx) {
        if (cat_idx < 0 || cat_idx >= static_cast<int>(catalog_.size())) return;
        CatalogItem& it = catalog_[cat_idx];
        it.favorite = !it.favorite;
        if (it.favorite) favorites_.insert(it.bin_path);
        else favorites_.erase(it.bin_path);
        SaveFavorites();
        RefreshGrid();
    }

    void RefreshGrid() {
        grid_->clear();
        const int tab = tabs_->currentIndex();
        const QString query = search_edit_->text().trimmed().toLower();
        const QString world = franchise_box_->currentIndex() > 0 ? franchise_box_->currentText() : QString();
        const QString ab = ability_box_->currentIndex() > 0 ? ability_box_->currentText() : QString();

        int shown = 0;
        for (int i = 0; i < static_cast<int>(catalog_.size()); ++i) {
            const CatalogItem& it = catalog_[i];
            if (tab == 1 && it.is_vehicle) continue;
            if (tab == 2 && !it.is_vehicle) continue;
            if (tab == 3 && !it.favorite) continue;
            if (!world.isEmpty() && it.franchise != world) continue;
            if (!ab.isEmpty() && !it.abilities.contains(ab)) continue;
            if (!query.isEmpty()) {
                bool match = it.name.toLower().contains(query) || it.franchise.toLower().contains(query);
                if (!match) {
                    for (const QString& a : it.abilities) {
                        if (a.toLower().contains(query)) { match = true; break; }
                    }
                }
                if (!match) continue;
            }
            QString label = it.name;
            if (it.is_vehicle) {
                const int dot = label.indexOf(". ");
                if (dot >= 0) label = label.mid(dot + 2);
            }
            if (it.favorite) label = "★ " + label;
            auto* row = new QListWidgetItem(label);
            row->setData(Qt::UserRole, i);
            row->setToolTip(it.name + "\nWorld: " + it.franchise +
                            (it.abilities.isEmpty() ? QString() : ("\nAbilities: " + it.abilities.join(", "))));
            if (!it.icon_path.isEmpty()) {
                auto p = icon_cache_.find(it.icon_path);
                if (p == icon_cache_.end()) {
                    QIcon ic(it.icon_path);
                    icon_cache_.insert(it.icon_path, ic);
                    row->setIcon(ic);
                } else {
                    row->setIcon(p.value());
                }
            }
            grid_->addItem(row);
            ++shown;
        }
        statusBar()->showMessage(QString("Showing %1 / %2 figures").arg(shown).arg(catalog_.size()), 3000);
    }

    void LoadCatalogItem(int cat_idx, int slot_idx) {
        if (cat_idx < 0 || cat_idx >= static_cast<int>(catalog_.size()) || slot_idx < 0 || slot_idx >= kSlots) return;
        const CatalogItem& it = catalog_[cat_idx];
        QFile f(it.bin_path);
        if (!f.open(QIODevice::ReadOnly)) {
            statusBar()->showMessage("Failed to read " + it.bin_path, 4000);
            return;
        }
        QByteArray tag = f.read(180);
        if (tag.size() < 180) {
            statusBar()->showMessage("Invalid tag file (<180 bytes): " + it.name, 4000);
            return;
        }

        // For vehicles, copy into writable saved_tags/ so in-game upgrades persist without modifying master assets
        QString send_path = it.bin_path;
        if (it.is_vehicle) {
            std::error_code ec;
            const fs::path save_dir = SavedTagsDir();
            fs::create_directories(save_dir, ec);
            const fs::path dst = save_dir / fs::path(it.bin_path.toStdString()).filename();
            if (!fs::exists(dst, ec)) {
                fs::copy_file(it.bin_path.toStdString(), dst, ec);
            }
            if (fs::exists(dst, ec)) {
                QFile wf(QString::fromStdString(dst.string()));
                if (wf.open(QIODevice::ReadOnly)) {
                    QByteArray wtag = wf.read(180);
                    if (wtag.size() >= 180) tag = wtag;
                }
                send_path = QString::fromStdString(dst.string());
            }
        }

        const int pad = kSlotPad[slot_idx];
        if (!client_.SendLoad(pad, slot_idx, tag, send_path)) {
            statusBar()->showMessage("Game not listening on 127.0.0.1:" + QString::number(client_.Port()), 4000);
            return;
        }
        SlotState& st = slots_[slot_idx];
        st.occupied = true;
        st.pad = pad;
        st.id = it.tag_id;
        st.name = it.name;
        if (it.is_vehicle) {
            const int dot = st.name.indexOf(". ");
            if (dot >= 0) st.name = st.name.mid(dot + 2);
        }
        st.icon_path = it.icon_path;
        st.bin_path = send_path;
        pad_widget_->SetSlots(slots_);
        pad_widget_->SetSelectedSlot(slot_idx);
        statusBar()->showMessage(QString("Placed %1 on Slot %2 (Pad %3)").arg(st.name).arg(slot_idx + 1).arg(pad), 3000);
    }

    void RemoveSlot(int slot_idx) {
        if (slot_idx < 0 || slot_idx >= kSlots) return;
        const int pad = kSlotPad[slot_idx];
        client_.SendRemove(pad, slot_idx);
        slots_[slot_idx] = SlotState{pad, 0, {}, {}, {}, false};
        pad_widget_->SetSlots(slots_);
        statusBar()->showMessage(QString("Removed Slot %1").arg(slot_idx + 1), 2000);
    }

    void MoveSlot(int src_idx, int dst_idx) {
        if (src_idx < 0 || src_idx >= kSlots || dst_idx < 0 || dst_idx >= kSlots || src_idx == dst_idx) return;
        if (!slots_[src_idx].occupied) return;
        const int src_pad = kSlotPad[src_idx];
        const int dst_pad = kSlotPad[dst_idx];
        if (!client_.SendMove(dst_pad, dst_idx, src_pad, src_idx)) {
            statusBar()->showMessage("Move failed: game disconnected", 3000);
            return;
        }
        SlotState moved = slots_[src_idx];
        moved.pad = dst_pad;
        slots_[dst_idx] = moved;
        slots_[src_idx] = SlotState{src_pad, 0, {}, {}, {}, false};
        pad_widget_->SetSlots(slots_);
        pad_widget_->SetSelectedSlot(dst_idx);
        statusBar()->showMessage(QString("Moved %1 to Slot %2").arg(moved.name).arg(dst_idx + 1), 2500);
    }

    void PollGame() {
        if (parent_pid_ > 1 && ::kill(parent_pid_, 0) != 0 && errno == ESRCH) {
            QCoreApplication::quit();
            return;
        }

        std::array<LedZone, 3> leds{};
        const bool ok = client_.PollLed(&leds);
        if (ok != connected_) {
            connected_ = ok;
            if (ok) {
                conn_label_->setText(QString("● Connected to game (127.0.0.1:%1)").arg(client_.Port()));
                conn_label_->setStyleSheet("font-weight: 700; color: #52e078;");
            } else {
                conn_label_->setText(QString("○ Waiting for game (127.0.0.1:%1)...").arg(client_.Port()));
                conn_label_->setStyleSheet("font-weight: 700; color: #f5b942;");
            }
        }
        pad_widget_->SetLeds(leds, ok);

        if (ok && (++snap_div_ % 6 == 1)) {
            std::array<std::pair<int, uint32_t>, kSlots> snap{};
            if (client_.PollSnapshot(&snap)) {
                bool changed = false;
                for (int i = 0; i < kSlots; ++i) {
                    const int snap_pad = snap[i].first ? snap[i].first : kSlotPad[i];
                    const uint32_t id = snap[i].second;
                    if (id == 0 && slots_[i].occupied) {
                        slots_[i] = SlotState{kSlotPad[i], 0, {}, {}, {}, false};
                        changed = true;
                    } else if (id != 0) {
                        const bool new_slot = !slots_[i].occupied;
                        const bool id_replaced = slots_[i].occupied && slots_[i].id != 0 && slots_[i].id != id;
                        const bool pad_changed = slots_[i].occupied && slots_[i].pad != snap_pad;
                        if (slots_[i].occupied && slots_[i].id == 0) {
                            slots_[i].id = id;
                        }
                        if (new_slot || id_replaced || pad_changed) {
                            slots_[i].occupied = true;
                            slots_[i].pad = snap_pad;
                            slots_[i].id = id;
                            if (new_slot || id_replaced) {
                                slots_[i].name.clear();
                                slots_[i].icon_path.clear();
                                slots_[i].bin_path.clear();
                                for (const auto& c : catalog_) {
                                    if (c.tag_id == id) {
                                        slots_[i].name = c.name;
                                        slots_[i].icon_path = c.icon_path;
                                        break;
                                    }
                                }
                            }
                            changed = true;
                        }
                    }
                }
                if (changed) pad_widget_->SetSlots(slots_);
            }
        }
    }

    void StartIpcServer() {
        QLocalServer::removeServer(kIpcServerName);
        ipc_server_ = new QLocalServer(this);
        if (ipc_server_->listen(kIpcServerName)) {
            connect(ipc_server_, &QLocalServer::newConnection, this, [this] {
                while (auto* sock = ipc_server_->nextPendingConnection()) {
                    auto buf = std::make_shared<QByteArray>();
                    auto* timeout = new QTimer(sock);
                    timeout->setSingleShot(true);
                    timeout->start(500);
                    connect(timeout, &QTimer::timeout, sock, &QLocalSocket::disconnectFromServer);

                    auto handle_cmd = [this, sock](const QByteArray& raw_cmd) {
                        const QByteArray cmd = raw_cmd.trimmed();
                        if (cmd.isEmpty()) return;
                        if (cmd == "QUIT") {
                            QCoreApplication::quit();
                        } else if (cmd == "QUICK") {
                            PresentWindow(/*focus_search=*/true);
                        } else {
                            PresentWindow(/*focus_search=*/false);
                        }
                        sock->disconnectFromServer();
                    };

                    connect(sock, &QLocalSocket::readyRead, this, [sock, buf, handle_cmd] {
                        buf->append(sock->readAll());
                        const int nl = buf->indexOf('\n');
                        if (nl >= 0) {
                            handle_cmd(buf->left(nl));
                            buf->clear();
                        } else if (buf->size() > 256) {
                            sock->disconnectFromServer();
                        }
                    });
                    connect(sock, &QLocalSocket::disconnected, this, [sock, buf, handle_cmd] {
                        if (!buf->isEmpty()) handle_cmd(*buf);
                        sock->deleteLater();
                    });
                }
            });
        }
    }

    void keyPressEvent(QKeyEvent* ev) override {
        if (ev->key() >= Qt::Key_1 && ev->key() <= Qt::Key_7 && !search_edit_->hasFocus()) {
            pad_widget_->SetSelectedSlot(ev->key() - Qt::Key_1);
            return;
        }
        if (ev->key() == Qt::Key_Delete && !search_edit_->hasFocus()) {
            RemoveSlot(pad_widget_->SelectedSlot());
            return;
        }
        if ((ev->modifiers() & Qt::ControlModifier) && ev->key() == Qt::Key_F) {
            search_edit_->setFocus();
            search_edit_->selectAll();
            return;
        }
        QMainWindow::keyPressEvent(ev);
    }

    fs::path data_dir_;
    ToypadClient client_;
    pid_t parent_pid_ = 0;
    bool input_active_ = false;
    std::vector<CatalogItem> catalog_;
    QStringList all_franchises_;
    std::set<QString> all_abilities_;
    std::set<QString> favorites_;
    std::array<SlotState, kSlots> slots_{};
    QMap<QString, QIcon> icon_cache_;
    bool connected_ = false;
    int snap_div_ = 0;

    QLabel* conn_label_ = nullptr;
    QLabel* info_label_ = nullptr;
    ToypadWidget* pad_widget_ = nullptr;
    QTabBar* tabs_ = nullptr;
    QLineEdit* search_edit_ = nullptr;
    QComboBox* franchise_box_ = nullptr;
    QComboBox* ability_box_ = nullptr;
    QListWidget* grid_ = nullptr;
    QTimer* poll_timer_ = nullptr;
    QLocalServer* ipc_server_ = nullptr;
};

} // namespace

#include "main.moc"

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("LegoToypad");

    bool start_hidden = false;
    bool quick_mode = false;
    int port = 9191;
    pid_t parent_pid = 0;
    QString explicit_root;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--port") && i + 1 < argc) {
            port = std::atoi(argv[++i]);
        } else if (!std::strcmp(argv[i], "--root") && i + 1 < argc) {
            explicit_root = QString::fromUtf8(argv[++i]);
        } else if (!std::strcmp(argv[i], "--parent-pid") && i + 1 < argc) {
            parent_pid = static_cast<pid_t>(std::atol(argv[++i]));
        } else if (!std::strcmp(argv[i], "--hidden") || !std::strcmp(argv[i], "--background")) {
            start_hidden = true;
        } else if (!std::strcmp(argv[i], "--quick")) {
            quick_mode = true;
            start_hidden = false;
        } else if (!std::strcmp(argv[i], "--show")) {
            start_hidden = false;
        }
    }

    // Serialize single-instance startup via advisory flock so concurrent launches never unlink each other's socket.
    auto try_ping_existing = [&]() -> bool {
        QLocalSocket probe;
        probe.connectToServer(kIpcServerName);
        if (!probe.waitForConnected(150)) return false;
        if (!start_hidden) {
            probe.write(quick_mode ? "QUICK\n" : "SHOW\n");
            probe.waitForBytesWritten(150);
        }
        return true;
    };

    const int lock_fd = ::open(kIpcLockPath, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock_fd >= 0) {
        bool locked = (::flock(lock_fd, LOCK_EX | LOCK_NB) == 0);
        for (int attempt = 0; !locked && attempt < 15; ++attempt) {
            if (try_ping_existing()) {
                ::close(lock_fd);
                return 0;
            }
            ::usleep(50000);
            locked = (::flock(lock_fd, LOCK_EX | LOCK_NB) == 0);
        }
        if (!locked) {
            try_ping_existing();
            ::close(lock_fd);
            return 0;
        }
    }

    if (try_ping_existing()) {
        if (lock_fd >= 0) ::close(lock_fd);
        return 0;
    }

    // Cleanly handle SIGTERM/SIGINT so ToypadWindow's destructor removes the UNIX socket & input-active file.
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, g_sig_pipe) == 0) {
        ::fcntl(g_sig_pipe[0], F_SETFL, O_NONBLOCK);
        ::fcntl(g_sig_pipe[1], F_SETFL, O_NONBLOCK);
        ::fcntl(g_sig_pipe[0], F_SETFD, FD_CLOEXEC);
        ::fcntl(g_sig_pipe[1], F_SETFD, FD_CLOEXEC);
        auto* sig_notifier = new QSocketNotifier(g_sig_pipe[0], QSocketNotifier::Read, &app);
        QObject::connect(sig_notifier, &QSocketNotifier::activated, &app, [sig_notifier](int) {
            sig_notifier->setEnabled(false);
            char tmp[16];
            while (::read(g_sig_pipe[0], tmp, sizeof(tmp)) > 0) {}
            QCoreApplication::quit();
        });
        struct sigaction sa{};
        sa.sa_handler = PosixSignalHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART;
        ::sigaction(SIGTERM, &sa, nullptr);
        ::sigaction(SIGINT, &sa, nullptr);
    }

    // Read LegoToypad.ini if present (for default port / opacity)
    const fs::path exe_dir = fs::path(QCoreApplication::applicationDirPath().toStdString());
    for (const fs::path& ini : {exe_dir / "LegoToypad.ini", exe_dir.parent_path() / "tools" / "LegoToypad.ini"}) {
        std::error_code ec;
        if (fs::is_regular_file(ini, ec)) {
            QSettings s(QString::fromStdString(ini.string()), QSettings::IniFormat);
            const int ini_port = s.value("Listener/Port", 0).toInt();
            if (ini_port > 0 && port == 9191) port = ini_port;
            break;
        }
    }

    const fs::path data_dir = FindDataDir(explicit_root);
    ToypadWindow win(data_dir, port, parent_pid);
    if (!start_hidden) {
        win.PresentWindow(/*focus_search=*/quick_mode);
    }
    const int rc = app.exec();
    if (g_sig_pipe[0] >= 0) ::close(g_sig_pipe[0]);
    if (g_sig_pipe[1] >= 0) ::close(g_sig_pipe[1]);
    if (lock_fd >= 0) ::close(lock_fd);
    return rc;
}
