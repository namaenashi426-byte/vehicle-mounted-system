/*
 * Qt 车机界面入口：创建控件、连接用户操作、周期刷新车辆数据，并管理媒体播放。
 *
 * 结构：
 *   QHBoxLayout
 *     ├── 左侧常驻导航栏（HOME / MEDIA / TRIP / SETTINGS）
 *     └── 右侧主区域
 *           ├── 顶部状态栏（时间、GPS、音量）
 *           └── QStackedWidget
 *                 ├── Dashboard：速度表 + 车辆卡片 + GPS/媒体小卡
 *                 ├── Media：Audio/Video 两个视图
 *                 ├── Trip：行程历史/轨迹预览/回放/GPX 导出
 *                 └── Settings：亮度/单位/音量
 *
 * 阅读顺序：main 初始化/布局 -> 音频状态与播放 -> 视频固定全屏输出 -> aboutToQuit。
 * UI 在主线程，串口读取在 GPS 线程，音频/视频统一交给 QMediaPlayer。
 */

#include <QApplication>
#include <QWidget>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QStackedWidget>
#include <QFrame>
#include <QLabel>
#include <QString>
#include <QTimer>
#include <QPushButton>
#include <QProgressBar>
#include <QStringList>
#include <QDebug>
#include <QDate>
#include <QTime>
#include <QPainter>
#include <QPaintEvent>
#include <QPixmap>
#include <QPolygonF>
#include <QStyle>
#include <QIcon>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#include <QListWidget>
#include <QSlider>
#include <QVector>
#include <QLockFile>
#include <QMediaContent>
#include <QMediaPlayer>
#include <QUrl>
#include <QAbstractVideoSurface>
#include <QVideoFrame>
#include <QImage>
#include <QMutex>
#include <QFont>
#include <QMouseEvent>
#include <QElapsedTimer>
#include <QSocketNotifier>
#include <fcntl.h>
#include <linux/input.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstring>
#include <functional>

#include "services/net_client.h"

/* UI 音量 0..100 是感知位置，不是线性振幅。
 * 写声卡前用平方根曲线抬高中间位置；给用户看的仍是百分比。 */
static int volume_raw_percent(int ui_percent)
{
    const double normalized = qBound(0, ui_percent, 100) / 100.0;
    return qBound(0, qRound(std::sqrt(normalized) * 100.0), 100);
}

struct NetUiState {
    std::atomic<int> connected{0};
    std::atomic<long long> connectedAtMs{0};
    std::atomic<long long> lastSeenMs{0};
};

static long long steady_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

extern "C" {
    #include <app/app.h>
    #include <services/audio_mixer.h>
    #include <services/trip_recorder.h>
}

#define DEBUG    LOG_LEVEL_DEBUG

#define WINDOW_HEIGHT    600
#define WINDOW_WIDTH     1024
#define TIMING_UI        100
#define AUDIO_DIR        "/opt/vehicle/media"
#define AUDIO_TEST_FILE  "/opt/vehicle/media/test.wav"
#define VIDEO_TEST_FILE "/opt/vehicle/media/video_480_12fps.mp4"
#define VIDEO_DIR        "/opt/vehicle/media"
#define TRIP_DIR         "/opt/vehicle/data/trips"
#define TRIP_EXPORT_DIR  "/opt/vehicle/data/exports"
#define BACKLIGHT_BRIGHTNESS "/sys/class/backlight/backlight/brightness"
#define BACKLIGHT_MAX        "/sys/class/backlight/backlight/max_brightness"

/* 信号处理器只设标志；UI 定时器在主线程中执行正常退出。 */
static volatile std::sig_atomic_t exit_requested = 0;
static void request_exit_signal(int)
{
    exit_requested = 1;
}

/* ======================== 音频状态 ======================== */

/*
 * UI 侧音频状态机：
 *   Idle      —— 没有播放，按钮显示 Play
 *   Starting  —— 已加载媒体，等待 Playing
 *   Playing   —— QMediaPlayer 正在播放
 *   Paused    —— 已暂停，保留位置
 *   Stopping  —— 已请求 stop
 *   Error     —— 加载/播放失败，按钮恢复 Play
 */
typedef enum {
    AudioIdle,
    AudioStarting,
    AudioPlaying,
    AudioPaused,
    AudioError,
} AudioState;

/* UI 播放循环策略；不再依赖旧的 aplay 结束策略模块。 */
typedef enum {
    AUDIO_REPEAT_ALL,
    AUDIO_REPEAT_ONE,
    AUDIO_REPEAT_OFF,
} AudioRepeatMode;

static AudioState global_audio_state = AudioIdle;

/* 播放列表条目：标题和文件路径。 */
struct AudioTrack
{
    QString title;
    QString path;
};

/*
 * 扫描音频目录下的 wav 文件作为播放列表。
 * 目前不解析 WAV 元数据，标题直接用文件名；没有文件时回退到默认测试文件。
 */
static QVector<AudioTrack> scan_audio_tracks()
{
    QVector<AudioTrack> tracks;
    QDir dir(AUDIO_DIR);
    const QFileInfoList files = dir.entryInfoList(
        QStringList() << "*.wav", QDir::Files, QDir::Name);

    for (int i = 0; i < files.size(); ++i) {
        AudioTrack track;
        track.title = files.at(i).fileName();
        track.path = files.at(i).absoluteFilePath();
        tracks.append(track);
    }

    if (tracks.isEmpty()) {
        AudioTrack fallback;
        fallback.title = QFileInfo(AUDIO_TEST_FILE).fileName();
        fallback.path = AUDIO_TEST_FILE;
        tracks.append(fallback);
    }

    return tracks;
}

/* ======================== 媒体图标 ======================== */

/*
 * QStyle 自带媒体图标在深色主题上通常是黑色，直接放在深色按钮上看不清。
 * 这里用 QPainter 画白色几何图形，保证 linuxfb 下对比度稳定。
 */
enum MediaIconType
{
    MediaPlay,
    MediaPause,
    MediaPrev,
    MediaNext,
    MediaClose,
    MediaReplay,
    MediaRepeat,
    MediaRepeatOne,
    MediaRepeatOff,
    MediaVolumeMinus,
    MediaVolumePlus,
    MediaExport,
};

static QIcon make_media_icon(MediaIconType type)
{
    QPixmap pixmap(32, 32);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor("#eef6fc"));

    if (type == MediaPlay) {
        QPolygonF triangle;
        triangle << QPointF(10, 7) << QPointF(25, 16) << QPointF(10, 25);
        painter.drawPolygon(triangle);
    } else if (type == MediaPause) {
        painter.drawRoundedRect(QRectF(9, 8, 4, 16), 1, 1);
        painter.drawRoundedRect(QRectF(19, 8, 4, 16), 1, 1);
    } else if (type == MediaPrev) {
        painter.drawRoundedRect(QRectF(7, 8, 3, 16), 1, 1);
        QPolygonF triangle;
        triangle << QPointF(24, 8) << QPointF(11, 16) << QPointF(24, 24);
        painter.drawPolygon(triangle);
    } else if (type == MediaNext) {
        QPolygonF triangle;
        triangle << QPointF(8, 8) << QPointF(21, 16) << QPointF(8, 24);
        painter.drawPolygon(triangle);
        painter.drawRoundedRect(QRectF(22, 8, 3, 16), 1, 1);
    } else if (type == MediaClose) {
        painter.setPen(QPen(QColor("#eef6fc"), 3));
        painter.setBrush(Qt::NoBrush);
        painter.drawLine(QPointF(8, 8), QPointF(24, 24));
        painter.drawLine(QPointF(24, 8), QPointF(8, 24));
    } else if (type == MediaReplay) {
        painter.setPen(QPen(QColor("#eef6fc"), 3));
        painter.setBrush(Qt::NoBrush);
        painter.drawArc(QRectF(7, 7, 18, 18), 40 * 16, 280 * 16);
        QPolygonF arrow;
        arrow << QPointF(24, 7) << QPointF(26, 14) << QPointF(19, 12);
        painter.setBrush(QColor("#eef6fc"));
        painter.drawPolygon(arrow);
    } else if (type == MediaRepeat || type == MediaRepeatOne || type == MediaRepeatOff) {
        painter.setPen(QPen(QColor("#eef6fc"), 2.5));
        painter.setBrush(Qt::NoBrush);
        painter.drawArc(QRectF(6, 8, 20, 14), 30 * 16, 250 * 16);
        painter.drawLine(QPointF(23, 6), QPointF(27, 10));
        painter.drawLine(QPointF(27, 10), QPointF(23, 14));
        painter.drawLine(QPointF(6, 18), QPointF(10, 22));
        painter.drawLine(QPointF(10, 22), QPointF(14, 18));
        if (type == MediaRepeatOne) {
            painter.setPen(QColor("#eef6fc"));
            QFont font = painter.font();
            font.setPixelSize(14);
            font.setBold(true);
            painter.setFont(font);
            painter.drawText(QRectF(11, 9, 12, 14), Qt::AlignCenter, "1");
        } else if (type == MediaRepeatOff) {
            painter.setPen(QPen(QColor("#eef6fc"), 3));
            painter.drawLine(QPointF(7, 25), QPointF(25, 7));
        }
    } else if (type == MediaExport) {
        painter.setPen(QPen(QColor("#eef6fc"), 2.5));
        painter.setBrush(Qt::NoBrush);
        painter.drawLine(QPointF(16, 5), QPointF(16, 21));
        painter.drawLine(QPointF(10, 15), QPointF(16, 21));
        painter.drawLine(QPointF(22, 15), QPointF(16, 21));
        painter.drawLine(QPointF(7, 26), QPointF(25, 26));
    } else if (type == MediaVolumeMinus || type == MediaVolumePlus) {
        painter.setPen(QPen(QColor("#eef6fc"), 3));
        painter.setBrush(Qt::NoBrush);
        painter.drawLine(QPointF(8, 16), QPointF(24, 16));
        if (type == MediaVolumePlus)
            painter.drawLine(QPointF(16, 8), QPointF(16, 24));
    } else {
        painter.setPen(QPen(QColor("#eef6fc"), 3));
        painter.setBrush(Qt::NoBrush);
        painter.drawLine(QPointF(8, 8), QPointF(24, 24));
        painter.drawLine(QPointF(24, 8), QPointF(8, 24));
    }

    painter.end();
    return QIcon(pixmap);
}

/*
 * 自定义视频 surface：
 * - 不经过 QVideoWidget/QPainterVideoSurface 的 ready 单帧握手；
 * - present 永远接受/丢弃本帧，不让 GStreamer 把繁忙拒帧升级成 flow error；
 * - 拷贝成 QImage 后交给画布，主线程慢时只保留最新帧。
 */
class DropVideoSurface : public QAbstractVideoSurface
{
public:
    explicit DropVideoSurface(QObject* parent = nullptr)
        : QAbstractVideoSurface(parent) {}

    std::function<void(const QImage&)> onFrame;

    QList<QVideoFrame::PixelFormat> supportedPixelFormats(
        QAbstractVideoBuffer::HandleType handleType) const override
    {
        if (handleType != QAbstractVideoBuffer::NoHandle)
            return QList<QVideoFrame::PixelFormat>();
        return QList<QVideoFrame::PixelFormat>()
            << QVideoFrame::Format_RGB32
            << QVideoFrame::Format_ARGB32
            << QVideoFrame::Format_RGB24
            << QVideoFrame::Format_BGR24
            << QVideoFrame::Format_RGB565;
    }

    bool present(const QVideoFrame& frame) override
    {
        if (!frame.isValid())
            return true;                 // flush/空帧：直接丢弃，不报错

        QVideoFrame copy(frame);
        if (!copy.map(QAbstractVideoBuffer::ReadOnly))
            return true;

        QImage image(
            copy.bits(),
            copy.width(),
            copy.height(),
            copy.bytesPerLine(),
            QVideoFrame::imageFormatFromPixelFormat(copy.pixelFormat()));
        if (!image.isNull() && onFrame)
            onFrame(image.copy());

        copy.unmap();
        return true;                     // 永不因繁忙拒帧
    }
};

/*
 * 当前 Qt tslib 插件提供单点鼠标事件，本类独立读取 evdev，补充原始触点数。
 * 一轮操作只要出现过多指，就持续拦截其后续鼠标事件；2→1→0 都不解除，
 * 等下一次 0→1 的新单指按下才恢复，防止把首次抬指误当成单指滑动结束。
 * notifier 回调、sync() 和画布判断均在 UI 线程执行，共享这一份序列状态。
 */
class TouchContactMonitor : public QObject
{
public:
    explicit TouchContactMonitor(QObject* parent = nullptr) : QObject(parent) {}

    bool start(const char* device)
    {
        /* 使用自己的设备描述符和事件队列，不取走 Qt 输入路径中的事件。 */
        m_fd = ::open(device, O_RDONLY | O_NONBLOCK);
        if (m_fd < 0)
            return false;
        m_notifier = new QSocketNotifier(m_fd, QSocketNotifier::Read, this);
        QObject::connect(m_notifier, &QSocketNotifier::activated, [this]() {
            drain();
        });
        return true;
    }

    /* 查询是否应忽略本轮手势；返回 true 时，屏幕上也可能只剩一指或已无触点。 */
    bool shouldIgnoreGesture() const
    {
        return m_multiEpisode;
    }

    /* Qt 鼠标输入与本监视器分别处理各自的队列；画布判断前补读已到达的原始事件，
     * 避免仅因 notifier 尚未回调，就使用旧的触点状态。 */
    void sync()
    {
        if (m_fd >= 0)
            drain();
    }

private:
    void drain()
    {
        struct input_event events[32];
        ssize_t bytes;
        while ((bytes = ::read(m_fd, events, sizeof(events))) > 0) {
            const int count = static_cast<int>(bytes / sizeof(events[0]));
            for (int i = 0; i < count; ++i) {
                const struct input_event& ev = events[i];
                if (ev.type == EV_ABS && ev.code == ABS_MT_SLOT) {
                    /* slot 标明后续事件属于哪个触点，未上报的槽位保留原状态。 */
                    m_slot = qBound(0, ev.value, 15);
                } else if (ev.type == EV_ABS &&
                           ev.code == ABS_MT_TRACKING_ID) {
                    /* 非负 ID 表示触点存在，-1 表示释放；只在状态改变时增减计数。 */
                    const bool active = ev.value >= 0;
                    if (m_active[m_slot] != active) {
                        m_active[m_slot] = active;
                        m_contacts += active ? 1 : -1;
                        if (m_contacts < 0) m_contacts = 0;
                    }
                } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH &&
                           ev.value == 0) {
                    /* 驱动报告全部抬起时清空触点，但保留本轮多指标记。 */
                    memset(m_active, 0, sizeof(m_active));
                    m_contacts = 0;
                } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                    /* 一帧结束后更新序列状态，避免按帧内尚未完整的触点数作判断。 */
                    if (m_contacts == 1 && m_previousContacts == 0) {
                        /* 新单指操作开始，上一轮尾随的释放事件此前仍受拦截。 */
                        m_multiEpisode = false;
                    }
                    if (m_contacts > 1)
                        m_multiEpisode = true;
                    m_previousContacts = m_contacts;
                } else if (ev.type == EV_SYN && ev.code == SYN_DROPPED) {
                    /* 输入丢帧后丢弃本地触点计数，已有的多指标记继续保留。 */
                    memset(m_active, 0, sizeof(m_active));
                    m_contacts = 0;
                    m_previousContacts = 0;
                }
            }
        }
    }

    int m_fd = -1;
    QSocketNotifier* m_notifier = nullptr;
    int m_slot = 0;                 // 当前正在更新的触点槽位
    int m_contacts = 0;             // 按各槽位活动状态累计的触点数
    bool m_active[16] = {};         // 跨事件帧保存每个槽位是否仍有触点
    bool m_multiEpisode = false;    // 本轮曾出现多指；仅下一次 0→1 新按下时清除
    int m_previousContacts = 0;     // 上一完整帧的触点数，用于识别新的按下
};

class VideoCanvas : public QWidget
{
public:
    explicit VideoCanvas(QWidget* parent = nullptr) : QWidget(parent) {}

    void pushFrame(const QImage& image)
    {
        {
            QMutexLocker locker(&m_mutex);
            m_frame = image;
        }
        QTimer::singleShot(0, this, [this]() { update(); });
    }

    void clearFrame()
    {
        {
            QMutexLocker locker(&m_mutex);
            m_frame = QImage();
        }
        update();
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.fillRect(rect(), Qt::black);

        QImage frame;
        {
            QMutexLocker locker(&m_mutex);
            frame = m_frame;
        }
        if (frame.isNull())
            return;

        QSize target = frame.size();
        target.scale(size(), Qt::KeepAspectRatio);
        const QRect targetRect(
            (width() - target.width()) / 2,
            (height() - target.height()) / 2,
            target.width(), target.height());
        painter.drawImage(targetRect, frame);
    }

private:
    QMutex m_mutex;
    QImage m_frame;
};

/*
 * 全屏视频手势：
 * - 单击延迟一个双击窗口后显示控制条；控制条已显示时单击立即收起；
 * - 双击自行按两次 release 的时间/落点判断，不依赖 Qt 合成事件；
 * - 左右滑动优先，80px 阈值，拖动中显示 SEEK 预览，松手才 seek；
 * - 上下滑动 40px，左半屏亮度、右半屏音量，mouseMove 连续生效；
 * - 原始触点监视器发现多指后，优先拦截该轮剩余事件，下一轮单指才恢复。
 */
class ClickableVideoCanvas : public VideoCanvas
{
public:
    explicit ClickableVideoCanvas(QWidget* parent = nullptr) : VideoCanvas(parent)
    {
    }
    std::function<void()> onClick;
    std::function<void()> onDoubleClick;
    std::function<void(int dx)> onSwipe;
    std::function<void(int dx)> onHorizontalPreview;
    std::function<void(int x, int dy)> onVerticalMove;
    std::function<void(int x)> onVerticalEnd;
    std::function<void()> onSeekCancel;
    std::function<bool()> controlsVisible;
    std::function<void()> onHideControls;
    std::function<bool()> shouldIgnoreGesture; // 查询整轮拦截标记，不只判断此刻是否多指
    std::function<void()> syncTouch;           // 判断前更新原始触点状态

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        if (syncTouch) syncTouch();
        if (shouldIgnoreGesture && shouldIgnoreGesture()) {
            event->accept();
            return;
        }
        m_pressed = true;
        m_verticalMoved = false;
        m_horizontalMoved = false;
        m_verticalReportedDy = 0;
        m_pressPos = event->pos();
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (syncTouch) syncTouch();
        if (shouldIgnoreGesture && shouldIgnoreGesture()) {
            event->accept();
            return;
        }
        if (m_pressed) {
            const QPoint delta = event->pos() - m_pressPos;

            /* 横向位移达到 80px 才显示跳转预览；此处不改变播放进度。 */
            if (qAbs(delta.x()) >= 80) {
                m_horizontalMoved = true;
                m_verticalMoved = false;
                if (onHorizontalPreview)
                    onHorizontalPreview(delta.x());
                return;
            }
            /* 尚未认定横滑时，纵向达到 40px 才开始连续调整亮度或音量。 */
            if (!m_horizontalMoved && qAbs(delta.y()) >= 40) {
                const int increment = delta.y() - m_verticalReportedDy;
                if (increment != 0) {
                    m_verticalReportedDy = delta.y();
                    m_verticalMoved = true;
                    if (onVerticalMove)
                        onVerticalMove(event->pos().x(), increment);
                }
            }
        }
        QWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        /* 即使这次释放被拦截，也要结束此前保存的按下状态。 */
        const bool wasPressed = m_pressed;
        m_pressed = false;
        if (syncTouch) syncTouch();
        if (!wasPressed ||
            (shouldIgnoreGesture && shouldIgnoreGesture())) {
            if (onSeekCancel) onSeekCancel();
            event->accept();
            return;
        }
        const int dx = event->pos().x() - m_pressPos.x();
        const int dy = event->pos().y() - m_pressPos.y();

        if (m_horizontalMoved) {
            /* 移动阶段已经越过横向门槛，松手提交当前位移对应的跳转。 */
            if (onSwipe) onSwipe(dx);
            return;
        }
        if (m_verticalMoved) {
            if (onVerticalEnd) onVerticalEnd(event->pos().x());
            return;
        }
        /* 释放事件会独立按起终点判断位移；多指须在上方先拦截。 */
        if (qAbs(dx) >= 80) {
            m_hasLastTap = false;
            if (onSwipe) onSwipe(dx);
            return;
        }
        if (qAbs(dy) >= 40) {
            m_hasLastTap = false;
            if (onVerticalMove) onVerticalMove(event->pos().x(), dy);
            if (onVerticalEnd) onVerticalEnd(event->pos().x());
            return;
        }

        /* 用两次松手的时间和距离识别双击；延迟单击，为第二次点击留出判断窗口。 */
        const int doubleClickMs = qBound(
            300, QApplication::doubleClickInterval() + 80, 650);
        const bool secondTap = m_hasLastTap &&
            m_lastTapTimer.elapsed() <= doubleClickMs &&
            (event->pos() - m_lastTapPos).manhattanLength() <= 40;
        if (secondTap) {
            m_hasLastTap = false;
            ++m_tapGeneration;
            if (onDoubleClick) onDoubleClick();
            return;
        }

        m_hasLastTap = true;
        m_lastTapPos = event->pos();
        m_lastTapTimer.start();

        /* 控制条已显示时，单击立即收起，不再等双击窗口。 */
        if (controlsVisible && controlsVisible()) {
            ++m_tapGeneration;
            if (onHideControls) onHideControls();
            return;
        }

        const int generation = ++m_tapGeneration;
        QTimer::singleShot(doubleClickMs + 20, this, [this, generation]() {
            if (generation == m_tapGeneration && onClick)
                onClick();
        });
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        /* 双击动作已由第二次 release 自己判定；这里只取消待执行单击，
         * 避免再触发一次播放/暂停。 */
        ++m_tapGeneration;
        event->accept();
    }

private:
    QPoint m_pressPos;
    QPoint m_lastTapPos;
    bool m_pressed = false;
    bool m_verticalMoved = false;
    bool m_horizontalMoved = false; // 本轮移动曾达到横向 80px 门槛，松手沿用该手势
    int m_verticalReportedDy = 0;
    bool m_hasLastTap = false;
    int m_tapGeneration = 0;
    QElapsedTimer m_lastTapTimer;
};

/* QSlider 默认点击沟槽只做 pageStep；这里点击任意位置直接跳到对应值。 */
class SeekSlider : public QSlider
{
public:
    explicit SeekSlider(Qt::Orientation orientation, QWidget* parent = nullptr)
        : QSlider(orientation, parent) {}

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton || width() <= 0) {
            QSlider::mousePressEvent(event);
            return;
        }
        setSliderDown(true);
        setValue(QStyle::sliderValueFromPosition(
            minimum(), maximum(), event->pos().x(), width()));
        emit sliderMoved(value());
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (!isSliderDown() || width() <= 0) {
            QSlider::mouseMoveEvent(event);
            return;
        }
        setValue(QStyle::sliderValueFromPosition(
            minimum(), maximum(), event->pos().x(), width()));
        emit sliderMoved(value());
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (!isSliderDown()) {
            QSlider::mouseReleaseEvent(event);
            return;
        }
        setSliderDown(false);
        event->accept();
    }
};

/* 无底图的轨迹预览：只把经纬度按边界缩放成折线，不冒充地图。 */
class TrackView : public QWidget
{
public:
    explicit TrackView(QWidget* parent = nullptr) : QWidget(parent)
    {
        setMinimumHeight(180);
    }

    void setPoints(const QVector<QPointF>& points)
    {
        m_points = points;
        m_progress = 1.0;
        update();
    }

    void setProgress(double progress)
    {
        m_progress = qBound(0.0, progress, 1.0);
        update();
    }

    double progress() const { return m_progress; }
    bool hasTrack() const { return m_points.size() >= 2; }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(), QColor("#0c1620"));
        painter.setPen(QPen(QColor("#1d2f3f"), 1));
        for (int x = 20; x < width(); x += 40)
            painter.drawLine(x, 0, x, height());
        for (int y = 20; y < height(); y += 40)
            painter.drawLine(0, y, width(), y);

        if (m_points.size() < 2) {
            painter.setPen(QColor("#5e7488"));
            painter.drawText(rect(), Qt::AlignCenter,
                             m_points.isEmpty() ? "NO GPS POINTS" : "NEED 2+ POINTS");
            return;
        }

        double minLat = m_points[0].y();
        double maxLat = minLat;
        double minLon = m_points[0].x();
        double maxLon = minLon;
        for (const QPointF& p : m_points) {
            minLat = qMin(minLat, p.y());
            maxLat = qMax(maxLat, p.y());
            minLon = qMin(minLon, p.x());
            maxLon = qMax(maxLon, p.x());
        }
        const double spanLat = qMax(maxLat - minLat, 1e-6);
        const double spanLon = qMax(maxLon - minLon, 1e-6);
        const double margin = 22.0;
        const double scaleX = (width() - margin * 2.0) / spanLon;
        const double scaleY = (height() - margin * 2.0) / spanLat;
        const double scale = qMin(scaleX, scaleY);
        const double offsetX = (width() - spanLon * scale) / 2.0;
        const double offsetY = (height() - spanLat * scale) / 2.0;

        QPolygonF poly;
        for (const QPointF& p : m_points) {
            poly << QPointF(
                offsetX + (p.x() - minLon) * scale,
                height() - (offsetY + (p.y() - minLat) * scale));
        }

        painter.setPen(QPen(QColor("#284b63"), 2));
        painter.drawPolyline(poly);

        const double segment = m_progress * (poly.size() - 1);
        const int whole = qBound(0, static_cast<int>(segment), poly.size() - 1);
        const double frac = segment - whole;
        QPolygonF traveled = poly.mid(0, whole + 1);
        QPointF current = poly.at(whole);
        if (whole + 1 < poly.size()) {
            current = poly.at(whole) +
                (poly.at(whole + 1) - poly.at(whole)) * frac;
            traveled << current;
        }

        painter.setPen(QPen(QColor("#3ea6ff"), 3, Qt::SolidLine,
                            Qt::RoundCap, Qt::RoundJoin));
        painter.drawPolyline(traveled);

        painter.setPen(QPen(QColor("#5ce1a4"), 2));
        painter.setBrush(QColor("#5ce1a4"));
        painter.drawEllipse(poly.first(), 5, 5);
        painter.setPen(QPen(QColor("#ff7a7a"), 2));
        painter.setBrush(QColor("#ff7a7a"));
        painter.drawEllipse(current, 5, 5);
    }

private:
    QVector<QPointF> m_points;
    double m_progress = 1.0;
};


/* ======================== 速度弧 ======================== */

/*
 * 只负责画弧和刻度，不负责显示数字。
 * 数字由外层 QLabel 叠在左侧，这样字体和布局更容易控制。
 */
class SpeedGauge : public QWidget
{
public:
    explicit SpeedGauge(QWidget* parent = nullptr)
        : QWidget(parent), m_value(0.0)
    {
        setMinimumSize(190, 190);
        setMaximumSize(230, 230);
        setAttribute(Qt::WA_TranslucentBackground);
        setStyleSheet("background: transparent;");
    }

    void setValue(double value)
    {
        if (value < 0.0) value = 0.0;
        if (value > 120.0) value = 120.0;
        m_value = value;
        update();    // 请求 Qt 重绘，不立即阻塞
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);

        const int margin = 18;
        const QRectF rect(margin, margin,
                          width() - margin * 2,
                          height() - margin * 2);

        /* 背景弧：210° 到 -30°，共 240° */
        QPen bgPen(QColor("#1b2b3a"), 9, Qt::SolidLine, Qt::RoundCap);
        painter.setPen(bgPen);
        painter.drawArc(rect, 210 * 16, -240 * 16);

        /* 当前值弧：按 0..120 映射到 240° */
        QPen valuePen(QColor("#3ea6ff"), 9, Qt::SolidLine, Qt::RoundCap);
        painter.setPen(valuePen);
        const int span = static_cast<int>(-240.0 * 16.0 * (m_value / 120.0));
        painter.drawArc(rect, 210 * 16, span);

        /* 刻度：每 40° 一根短线 */
        painter.setPen(QPen(QColor("#294055"), 2));
        const double pi = 3.14159265358979323846;
        const double cx = width() / 2.0;
        const double cy = height() / 2.0;
        const double outer = width() / 2.0 - 28.0;
        const double inner = outer - 8.0;

        for (int i = 0; i <= 6; ++i) {
            const double angle = (210.0 - i * 40.0) * pi / 180.0;
            const double x1 = cx + std::cos(angle) * inner;
            const double y1 = cy - std::sin(angle) * inner;
            const double x2 = cx + std::cos(angle) * outer;
            const double y2 = cy - std::sin(angle) * outer;
            painter.drawLine(QPointF(x1, y1), QPointF(x2, y2));
        }

        /*
         * 数值刻度：0 / 30 / 60 / 90 / 120。
         * 刻度放在弧内侧，避免贴到卡片边缘；
         * 文字用 QRectF 居中，位置随角度旋转，不依赖固定像素坐标。
         */
        QFont labelFont = painter.font();
        labelFont.setPixelSize(10);
        painter.setFont(labelFont);
        painter.setPen(QColor("#8ea6bb"));

        const double labelRadius = width() / 2.0 - 42.0;
        for (int value = 0; value <= 120; value += 30) {
            const double angle = (210.0 - (value / 120.0) * 240.0) * pi / 180.0;
            const double x = cx + std::cos(angle) * labelRadius;
            const double y = cy - std::sin(angle) * labelRadius;
            painter.drawText(QRectF(x - 18, y - 8, 36, 16),
                             Qt::AlignCenter,
                             QString::number(value));
        }
    }

private:
    double m_value;
};

/* ======================== 小工具 ======================== */

/* 将 content 纳入卡片布局，由卡片管理其生命周期；当前未使用此封装。 */
static QFrame* make_card(QWidget* content)
{
    QFrame* card = new QFrame;
    card->setObjectName("card");

    QVBoxLayout* layout = new QVBoxLayout(card);
    layout->setContentsMargins(18, 15, 18, 15);
    layout->setSpacing(8);
    layout->addWidget(content);

    return card;
}

/* 状态栏标签，使用 QSS 的 #chip 样式。 */
static QLabel* make_chip(const QString& text)
{
    QLabel* chip = new QLabel(text);
    chip->setObjectName("chip");
    chip->setAlignment(Qt::AlignCenter);
    return chip;
}

/* ======================== main ======================== */

int main(int argc, char *argv[])
{
    log_set_level(DEBUG);

    /* Qt 5 的 GStreamer 播放器直接读取此变量选择 audio sink。
     * 不强制时 autoaudiosink 会选 pulsesink；板端没有 PulseAudio 服务，
     * 会产生 underflow/“点点”杂音。直接固定 alsasink，和原来的 aplay 一样走 ALSA。 */
    if (qEnvironmentVariableIsEmpty("QT_GSTREAMER_PLAYBIN_AUDIOSINK")) {
        qputenv("QT_GSTREAMER_PLAYBIN_AUDIOSINK", "alsasink");
    }

    /* QApplication 必须先于 QWidget 创建；信号处理器只记录退出请求。 */
    QApplication qt_app(argc, argv);
    if (std::signal(SIGINT, request_exit_signal) == SIG_ERR ||
        std::signal(SIGTERM, request_exit_signal) == SIG_ERR) {
        log_err("failed to install exit signal handlers", "App");
        return 1;
    }

    /* 锁覆盖整个事件循环，防止多个实例争用触摸和声卡；正常返回时析构释放。 */
    QDir().mkpath("/opt/vehicle/run");
    QLockFile instanceLock("/opt/vehicle/run/vehicle_ui.lock");
    if (!instanceLock.tryLock(200)) {
        switch (instanceLock.error()) {
        case QLockFile::LockFailedError:
            qWarning("vehicle_ui is already running");
            break;
        case QLockFile::PermissionError:
            qWarning("cannot create lock file: permission denied");
            break;
        default:
            qWarning("cannot create lock file: unknown I/O error");
            break;
        }
        return 2;
    }

    AppConfig app;    if (app_init(&app)) {
        log_err("app init failed !", NULL);
        return 1;
    }

    TripRecorder trip;
    if (trip_recorder_open(&trip, TRIP_DIR) != 0)
        log_warn("trip recorder could not open /opt/vehicle/data/trips", "GPS");

    TouchContactMonitor touchMonitor;
    if (!touchMonitor.start("/dev/input/event1"))
        log_warn("touch multi-contact monitor could not open event1", "Touch");

    NetUiState netUi;

    /*
     * 启动音量：先统一配置，再应用整组控件。
     *   旧值不同：取较小值，如 35/80 -> 35/35，避免突然调高音量。
     *   应用失败：界面显示错误，按 +/- 重试 Playback 和两个输出。
     * settings 保存的是目标百分比，只有整组设置成功才显示为已应用。
     */
    const int outputVolume = settings_link_output_volumes(&app.settings);
    int volumeApplyResult = outputVolume < 0 ? AUDIO_MIXER_ERROR :
        audio_mixer_apply_volumes(app.settings.volume_playback,
                                  volume_raw_percent(outputVolume));
    bool volumesApplied = volumeApplyResult == AUDIO_MIXER_OK;
    bool volumeSaveFailed = false;
    if (!volumesApplied) log_warn("initial volume group was not applied", "Audio");
    
    
    /*
     * 播放列表是 UI 侧状态；currentTrack 指向 playlist 当前条目。
     * 播放源由 QMediaPlayer 统一加载，不再维护子进程过渡状态。
     */
    QVector<AudioTrack> playlist = scan_audio_tracks();
    int currentTrack = 0;
    for (int i = 0; i < playlist.size(); ++i) {
        if (playlist.at(i).path == AUDIO_TEST_FILE) {
            currentTrack = i;
            break;
        }
    }
    AudioRepeatMode repeatMode = AUDIO_REPEAT_ALL;
    bool shuttingDown = false;         // 退出清理必须先禁止 finished 自动续播

    QWidget window;
    window.resize(WINDOW_WIDTH, WINDOW_HEIGHT);
    window.setFixedSize(WINDOW_WIDTH, WINDOW_HEIGHT);

    /* ======================== 外层：左栏 + 主区 ======================== */
    /* 加入布局后控件由 Qt 父子关系管理；objectName 用于 QSS 样式匹配。 */

    QHBoxLayout* rootLayout = new QHBoxLayout(&window);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    /*
     * 左侧常驻栏：
     *   94px 宽，顶部 logo，下面四个导航项，底部头像/菜单占位。
     * 页面切换只改右区 QStackedWidget，不动左栏。
     */
    QWidget* rail = new QWidget;
    rail->setObjectName("rail");
    rail->setFixedWidth(94);

    QVBoxLayout* railLayout = new QVBoxLayout(rail);
    railLayout->setContentsMargins(0, 18, 0, 14);
    railLayout->setSpacing(0);

    QLabel* logo = new QLabel("V");
    logo->setObjectName("logo");
    logo->setAlignment(Qt::AlignCenter);
    logo->setFixedSize(42, 42);
    railLayout->addWidget(logo, 0, Qt::AlignHCenter);

    QPushButton* dashboardNav = new QPushButton("⌂  HOME");
    QPushButton* mediaNav     = new QPushButton("♫  MEDIA");
    QPushButton* tripNav      = new QPushButton("◈  TRIP");
    QPushButton* settingsNav  = new QPushButton("⚙  SETTINGS");

    dashboardNav->setObjectName("railNav");
    mediaNav->setObjectName("railNav");
    tripNav->setObjectName("railNav");
    settingsNav->setObjectName("railNav");

    dashboardNav->setCheckable(true);
    mediaNav->setCheckable(true);
    tripNav->setCheckable(true);
    settingsNav->setCheckable(true);
    dashboardNav->setChecked(true);

    dashboardNav->setFocusPolicy(Qt::NoFocus);
    mediaNav->setFocusPolicy(Qt::NoFocus);
    tripNav->setFocusPolicy(Qt::NoFocus);
    settingsNav->setFocusPolicy(Qt::NoFocus);

    QVBoxLayout* navLayout = new QVBoxLayout;
    navLayout->setContentsMargins(0, 38, 0, 0);
    navLayout->setSpacing(8);
    navLayout->addWidget(dashboardNav);
    navLayout->addWidget(mediaNav);
    navLayout->addWidget(tripNav);
    navLayout->addWidget(settingsNav);

    railLayout->addLayout(navLayout);
    railLayout->addStretch();

    QLabel* railAvatar = new QLabel("V");
    railAvatar->setObjectName("railAvatar");
    railAvatar->setAlignment(Qt::AlignCenter);
    railAvatar->setFixedSize(34, 34);
    railLayout->addWidget(railAvatar, 0, Qt::AlignHCenter);

    rootLayout->addWidget(rail);

    /* 右侧主区域：状态栏 + 页面栈 */
    QWidget* mainArea = new QWidget;
    QVBoxLayout* mainLayout = new QVBoxLayout(mainArea);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);
    rootLayout->addWidget(mainArea, 1);

    /* ======================== 状态栏 ======================== */

    QWidget* statusBar = new QWidget;
    statusBar->setObjectName("statusBar");
    statusBar->setFixedHeight(58);

    QHBoxLayout* statusLayout = new QHBoxLayout(statusBar);
    statusLayout->setContentsMargins(26, 0, 22, 0);
    statusLayout->setSpacing(10);

    QLabel* clockLabel = new QLabel("--:--");
    clockLabel->setObjectName("clock");
    QLabel* dateLabel = new QLabel("---");
    dateLabel->setObjectName("date");

    statusLayout->addWidget(clockLabel);
    statusLayout->addWidget(dateLabel);
    statusLayout->addStretch();

    QLabel* readyChip  = make_chip("● READY");
    QLabel* gpsChip    = make_chip("GPS · NO FIX");
    QLabel* tempChip   = make_chip("TEMP --");
    QLabel* netChip    = make_chip("NET · OFFLINE");
    tempChip->setToolTip("Ambient temperature sensor is not connected");

    const QByteArray netHost = qgetenv("VEHICLE_NET_HOST");
    const QByteArray netPortText = qgetenv("VEHICLE_NET_PORT");
    const QString serverHost = netHost.isEmpty() ? "127.0.0.1" : QString::fromUtf8(netHost);
    bool portOk = false;
    int serverPort = netPortText.isEmpty()
        ? 19000 : netPortText.toInt(&portOk);
    if (!portOk || serverPort <= 0 || serverPort > 65535)
        serverPort = 19000;
    netChip->setToolTip(QString("TCP %1:%2").arg(serverHost).arg(serverPort));
    NetClient* netClient = net_client_create(
        serverHost.toUtf8().constData(),
        static_cast<uint16_t>(serverPort));
    if (netClient) {
        net_client_set_state_handler(
            netClient,
            [](int connected, void* user) {
                NetUiState* state = static_cast<NetUiState*>(user);
                state->connected.store(connected ? 1 : 0);
                if (connected) {
                    state->connectedAtMs.store(steady_ms());
                    state->lastSeenMs.store(0);
                } else {
                    state->lastSeenMs.store(0);
                }
            },
            &netUi);
        net_client_set_message_handler(
            netClient,
            [](const uint8_t*, size_t, void* user) {
                static_cast<NetUiState*>(user)->lastSeenMs.store(steady_ms());
            },
            &netUi);
        if (net_client_start(netClient) != 0) {
            log_warn("network client could not start", "Net");
            net_client_destroy(netClient);
            netClient = nullptr;
        }
    } else {
        log_warn("network client could not be created", "Net");
    }

    QPushButton* volumeChip = new QPushButton("VOL --");
    volumeChip->setObjectName("chip");
    volumeChip->setFlat(true);
    volumeChip->setFocusPolicy(Qt::NoFocus);

    statusLayout->addWidget(readyChip);
    statusLayout->addWidget(gpsChip);
    statusLayout->addWidget(tempChip);
    statusLayout->addWidget(netChip);
    statusLayout->addWidget(volumeChip);

    mainLayout->addWidget(statusBar);

    /*
     * 全局音量面板：挂在状态栏 VOL 按钮下，不再占用音频页空间。
     * 用独立 QFrame 而不是新窗口，避免 linuxfb 下多窗口焦点问题。
     */
    QFrame* volumePanel = new QFrame(&window);
    volumePanel->setObjectName("volumePanel");
    volumePanel->setFixedWidth(280);
    volumePanel->hide();
    QVBoxLayout* volumePanelLayout = new QVBoxLayout(volumePanel);
    volumePanelLayout->setContentsMargins(16, 14, 16, 14);
    volumePanelLayout->setSpacing(8);
    QLabel* volumePanelTitle = new QLabel("VOLUME");
    volumePanelTitle->setObjectName("eyebrow");
    QSlider* volumeSlider = new QSlider(Qt::Horizontal);
    volumeSlider->setObjectName("volumeSlider");
    volumeSlider->setRange(0, 100);
    volumeSlider->setFocusPolicy(Qt::NoFocus);
    QHBoxLayout* volumePanelRow = new QHBoxLayout;
    QPushButton* volumeMinus = new QPushButton;
    QPushButton* volumePlus = new QPushButton;
    volumeMinus->setIcon(make_media_icon(MediaVolumeMinus));
    volumePlus->setIcon(make_media_icon(MediaVolumePlus));
    volumeMinus->setIconSize(QSize(18, 18));
    volumePlus->setIconSize(QSize(18, 18));
    volumeMinus->setObjectName("miniStep");
    volumePlus->setObjectName("miniStep");
    volumeMinus->setFixedSize(36, 36);
    volumePlus->setFixedSize(36, 36);
    volumeMinus->setFocusPolicy(Qt::NoFocus);
    volumePlus->setFocusPolicy(Qt::NoFocus);
    QLabel* volumePanelValue = new QLabel("--");
    volumePanelValue->setObjectName("infoText");
    volumePanelRow->addWidget(volumeMinus);
    volumePanelRow->addWidget(volumePlus);
    volumePanelRow->addStretch();
    volumePanelRow->addWidget(volumePanelValue);
    volumePanelLayout->addWidget(volumePanelTitle);
    volumePanelLayout->addWidget(volumeSlider);
    volumePanelLayout->addLayout(volumePanelRow);

    QStackedWidget* pages = new QStackedWidget;
    mainLayout->addWidget(pages, 1);

    /* ======================== Dashboard ======================== */

    QWidget* dashboardPage = new QWidget;
    QHBoxLayout* dashRoot = new QHBoxLayout(dashboardPage);
    dashRoot->setContentsMargins(18, 18, 18, 18);
    dashRoot->setSpacing(14);

    QVBoxLayout* leftColumn = new QVBoxLayout;
    leftColumn->setSpacing(14);

    /* Hero 卡：左边速度数字，右边弧表 */
    QFrame* heroCard = new QFrame;
    heroCard->setObjectName("card");
    QHBoxLayout* heroLayout = new QHBoxLayout(heroCard);
    heroLayout->setContentsMargins(24, 18, 18, 18);
    heroLayout->setSpacing(8);

    QVBoxLayout* heroText = new QVBoxLayout;
    heroText->setSpacing(4);

    QLabel* heroEyebrow = new QLabel("DRIVE");
    heroEyebrow->setObjectName("eyebrow");
    QLabel* heroMode = new QLabel("● SIMULATED DATA");
    heroMode->setObjectName("modeText");

    QHBoxLayout* speedLine = new QHBoxLayout;
    speedLine->setSpacing(8);
    QLabel* speedValue = new QLabel("--");
    speedValue->setObjectName("speedValue");
    QLabel* speedUnit = new QLabel("km/h");
    speedUnit->setObjectName("speedUnit");
    speedLine->addWidget(speedValue, 0, Qt::AlignBottom);
    speedLine->addWidget(speedUnit, 0, Qt::AlignBottom);
    speedLine->addStretch();

    QHBoxLayout* heroMeta = new QHBoxLayout;
    heroMeta->setSpacing(18);
    QLabel* rpmMeta = new QLabel("RPM --");
    QLabel* coolantMeta = new QLabel("COOLANT --");
    QLabel* fuelMeta = new QLabel("FUEL --");
    rpmMeta->setObjectName("heroMeta");
    coolantMeta->setObjectName("heroMeta");
    fuelMeta->setObjectName("heroMeta");
    heroMeta->addWidget(rpmMeta);
    heroMeta->addWidget(coolantMeta);
    heroMeta->addWidget(fuelMeta);
    heroMeta->addStretch();

    heroText->addWidget(heroEyebrow);
    heroText->addWidget(heroMode);
    heroText->addLayout(speedLine);
    heroText->addStretch();
    heroText->addLayout(heroMeta);

    SpeedGauge* gauge = new SpeedGauge;
    heroLayout->addLayout(heroText, 1);
    heroLayout->addWidget(gauge, 0, Qt::AlignVCenter);

    leftColumn->addWidget(heroCard, 1);

    /* 三张小卡：RPM / 冷却液 / 油量；数据源是 fuel_percent，不冒充电池电量。 */
    /* RPM 单独做成 28px 数值卡，避免只藏在 10px 的 hero 辅助文字里 */
    QHBoxLayout* statRow = new QHBoxLayout;
    statRow->setSpacing(12);

    QLabel* rpmValue = new QLabel("--");
    QLabel* rpmLabel = new QLabel("RPM");
    QLabel* coolantValue = new QLabel("--°C");
    QLabel* coolantLabel = new QLabel("COOLANT");
    QLabel* fuelValue = new QLabel("--%");
    QLabel* fuelLabel = new QLabel("FUEL");
    rpmValue->setObjectName("statValue");
    rpmLabel->setObjectName("statLabel");
    coolantValue->setObjectName("statValue");
    coolantLabel->setObjectName("statLabel");
    fuelValue->setObjectName("statValue");
    fuelValue->setProperty("tone", "green");
    fuelLabel->setObjectName("statLabel");

    auto make_stat = [&](QLabel* value, QLabel* label) {
        QFrame* card = new QFrame;
        card->setObjectName("card");
        QVBoxLayout* l = new QVBoxLayout(card);
        l->setContentsMargins(16, 12, 16, 12);
        l->setSpacing(2);
        l->addWidget(label);
        l->addWidget(value);
        return card;
    };

    statRow->addWidget(make_stat(rpmValue, rpmLabel), 1);
    statRow->addWidget(make_stat(coolantValue, coolantLabel), 1);
    statRow->addWidget(make_stat(fuelValue, fuelLabel), 1);

    leftColumn->addLayout(statRow, 0);

    /* 右列：媒体小卡 + 健康卡 */
    QVBoxLayout* rightColumn = new QVBoxLayout;
    rightColumn->setSpacing(14);

    QFrame* mediaCard = new QFrame;
    mediaCard->setObjectName("card");
    QVBoxLayout* mediaCardLayout = new QVBoxLayout(mediaCard);
    mediaCardLayout->setContentsMargins(16, 14, 16, 14);
    mediaCardLayout->setSpacing(7);

    QLabel* mediaHeader = new QLabel("NOW PLAYING");
    mediaHeader->setObjectName("cardTitle");
    QLabel* albumArt = new QLabel;
    albumArt->setObjectName("albumArt");
    albumArt->setFixedHeight(104);
    QLabel* trackTitle = new QLabel(playlist.at(currentTrack).title);
    trackTitle->setObjectName("trackTitle");
    QLabel* trackArtist = new QLabel("Local audio");
    trackArtist->setObjectName("trackArtist");

    QHBoxLayout* miniControls = new QHBoxLayout;
    miniControls->setSpacing(6);
    QPushButton* dashPrevButton = new QPushButton;
    QPushButton* dashPlayButton = new QPushButton;
    QPushButton* dashNextButton = new QPushButton;
    dashPrevButton->setObjectName("miniStep");
    dashPlayButton->setObjectName("miniPlay");
    dashNextButton->setObjectName("miniStep");
    dashPrevButton->setFixedSize(30, 30);
    dashPlayButton->setFixedSize(40, 40);
    dashNextButton->setFixedSize(30, 30);
    dashPrevButton->setFocusPolicy(Qt::NoFocus);
    dashPlayButton->setFocusPolicy(Qt::NoFocus);
    dashNextButton->setFocusPolicy(Qt::NoFocus);
    dashPrevButton->setIcon(make_media_icon(MediaPrev));
    dashPlayButton->setIcon(make_media_icon(MediaPlay));
    dashNextButton->setIcon(make_media_icon(MediaNext));
    dashPrevButton->setIconSize(QSize(16, 16));
    dashPlayButton->setIconSize(QSize(22, 22));
    dashNextButton->setIconSize(QSize(16, 16));
    dashPrevButton->setToolTip("Previous track");
    dashPlayButton->setToolTip("Play");
    dashNextButton->setToolTip("Next track");

    /*
     * Dashboard 也放一组音量 +/-，避免用户必须先切到 Media 页。
     * 这几个按钮和 Media 页按钮共用同一套处理器，所以三处显示始终同步。
     */
    QPushButton* dashVolMinus = new QPushButton("−");
    QPushButton* dashVolPlus  = new QPushButton("+");
    dashVolMinus->setObjectName("miniStep");
    dashVolPlus->setObjectName("miniStep");
    dashVolMinus->setFixedSize(26, 26);
    dashVolPlus->setFixedSize(26, 26);
    dashVolMinus->setFocusPolicy(Qt::NoFocus);
    dashVolPlus->setFocusPolicy(Qt::NoFocus);
    QLabel* dashVolumeLabel = new QLabel("VOL --");
    dashVolumeLabel->setObjectName("miniVolume");
    miniControls->addWidget(dashPrevButton);
    miniControls->addWidget(dashPlayButton);
    miniControls->addWidget(dashNextButton);
    miniControls->addWidget(dashVolMinus);
    miniControls->addWidget(dashVolPlus);
    miniControls->addStretch();
    miniControls->addWidget(dashVolumeLabel);

    /*
     * 音量条只表示当前软件音量，不代表播放进度。
     * QProgressBar 的 chunk 由 QSS 上色；setTextVisible(false) 避免显示百分比。
     */
    QProgressBar* miniVolumeBar = new QProgressBar;
    miniVolumeBar->setObjectName("miniVolumeBar");
    miniVolumeBar->setRange(0, 100);
    miniVolumeBar->setValue(app.settings.volume_headphone);
    miniVolumeBar->setTextVisible(false);
    miniVolumeBar->setFixedHeight(5);

    mediaCardLayout->addWidget(mediaHeader);
    mediaCardLayout->addWidget(albumArt);
    mediaCardLayout->addWidget(trackTitle);
    mediaCardLayout->addWidget(trackArtist);
    mediaCardLayout->addWidget(miniVolumeBar);
    mediaCardLayout->addLayout(miniControls);

    /*
     * 健康卡固定高度，warningLabel 也固定高度。
     *
     * 告警数量变化时，QLabel 的 sizeHint 会变化；如果卡片跟着伸缩，
     * 整个右列会上下弹跳。这里用固定高度换取稳定布局，长文本在框内换行。
     */
    QFrame* healthCard = new QFrame;
    healthCard->setObjectName("card");
    healthCard->setFixedHeight(132);
    QVBoxLayout* healthLayout = new QVBoxLayout(healthCard);
    healthLayout->setContentsMargins(16, 14, 16, 12);
    healthLayout->setSpacing(6);

    QLabel* healthTitle = new QLabel("VEHICLE HEALTH");
    healthTitle->setObjectName("cardTitle");
    QLabel* healthStatus = new QLabel("● ALL SYSTEMS NOMINAL");
    healthStatus->setObjectName("healthOk");
    QLabel* warningLabel = new QLabel("Warnings: --");
    warningLabel->setObjectName("warningText");
    warningLabel->setWordWrap(true);
    warningLabel->setFixedHeight(50);
    warningLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);

    healthLayout->addWidget(healthTitle);
    healthLayout->addWidget(healthStatus);
    healthLayout->addWidget(warningLabel);

    /*
     * GPS/Trip 卡只展示 app_step 已经取到的定位和本次运行累计距离；
     * 不是地图，也没有把无日期 GGA 伪造成完整时间戳。
     */
    QFrame* gpsCard = new QFrame;
    gpsCard->setObjectName("card");
    gpsCard->setFixedHeight(112);
    QVBoxLayout* gpsCardLayout = new QVBoxLayout(gpsCard);
    gpsCardLayout->setContentsMargins(16, 12, 16, 12);
    gpsCardLayout->setSpacing(3);
    QHBoxLayout* gpsCardHeader = new QHBoxLayout;
    QLabel* gpsCardTitle = new QLabel("GPS / TRIP");
    gpsCardTitle->setObjectName("cardTitle");
    QPushButton* gpsNewButton = new QPushButton;
    gpsNewButton->setObjectName("miniStep");
    gpsNewButton->setIcon(make_media_icon(MediaReplay));
    gpsNewButton->setIconSize(QSize(15, 15));
    gpsNewButton->setFixedSize(28, 28);
    gpsNewButton->setFocusPolicy(Qt::NoFocus);
    gpsNewButton->setToolTip("End current trip and start a new CSV");
    gpsCardHeader->addWidget(gpsCardTitle);
    gpsCardHeader->addStretch();
    gpsCardHeader->addWidget(gpsNewButton);
    QLabel* gpsFixLabel = new QLabel("NO FIX");
    gpsFixLabel->setObjectName("modeText");
    QLabel* gpsCoordLabel = new QLabel("--");
    gpsCoordLabel->setObjectName("infoText");
    QLabel* gpsTripLabel = new QLabel;
    gpsTripLabel->setObjectName("infoText");
    gpsTripLabel->setText(QString("%1 km · %2 points")
        .arg(trip_recorder_distance_km(&trip), 0, 'f', 2)
        .arg(trip_recorder_points(&trip)));
    gpsTripLabel->setToolTip(QString::fromLocal8Bit(trip_recorder_path(&trip)));
    gpsCardLayout->addLayout(gpsCardHeader);
    gpsCardLayout->addWidget(gpsFixLabel);
    gpsCardLayout->addWidget(gpsCoordLabel);
    gpsCardLayout->addWidget(gpsTripLabel);

    QObject::connect(gpsNewButton, &QPushButton::clicked, [&]() {
        static bool confirmNewTrip = false;
        static QTimer* confirmTimer = nullptr;
        if (!confirmTimer) {
            confirmTimer = new QTimer(gpsNewButton);
            confirmTimer->setSingleShot(true);
            confirmTimer->setInterval(2500);
            QObject::connect(confirmTimer, &QTimer::timeout, [&]() {
                confirmNewTrip = false;
                gpsNewButton->setIcon(make_media_icon(MediaReplay));
                gpsNewButton->setToolTip("End current trip and start a new CSV");
            });
        }
        if (!confirmNewTrip) {
            confirmNewTrip = true;
            gpsNewButton->setIcon(make_media_icon(MediaClose));
            gpsNewButton->setToolTip("Tap again to start a new trip");
            confirmTimer->start();
            return;
        }
        confirmNewTrip = false;
        confirmTimer->stop();
        gpsNewButton->setIcon(make_media_icon(MediaReplay));
        gpsNewButton->setToolTip("End current trip and start a new CSV");

        trip_recorder_close(&trip);
        if (trip_recorder_start_new(&trip, TRIP_DIR) != 0) {
            gpsTripLabel->setText("0.00 km · 0 points · REC ERR");
            gpsTripLabel->setToolTip("Could not create a new trip CSV");
            return;
        }
        gpsTripLabel->setText("0.00 km · 0 points");
        gpsTripLabel->setToolTip(QString::fromLocal8Bit(trip_recorder_path(&trip)));
    });

    rightColumn->addWidget(mediaCard, 1);
    rightColumn->addWidget(gpsCard, 0);
    rightColumn->addWidget(healthCard, 0);

    dashRoot->addLayout(leftColumn, 2);
    dashRoot->addLayout(rightColumn, 1);

    /* ======================== Media 页 ======================== */

    QWidget* mediaPage = new QWidget;
    QVBoxLayout* mediaRoot = new QVBoxLayout(mediaPage);
    mediaRoot->setContentsMargins(0, 0, 0, 0);
    mediaRoot->setSpacing(0);

    QWidget* audioView = new QWidget;
    QVBoxLayout* mediaLayout = new QVBoxLayout(audioView);
    mediaLayout->setContentsMargins(26, 20, 26, 20);
    mediaLayout->setSpacing(12);

    QHBoxLayout* mediaHeaderRow = new QHBoxLayout;
    QLabel* mediaPageTitle = new QLabel("LOCAL MEDIA");
    mediaPageTitle->setObjectName("pageTitle");
    QLabel* trackCounter = new QLabel;
    trackCounter->setObjectName("infoText");
    mediaHeaderRow->addWidget(mediaPageTitle);
    mediaHeaderRow->addStretch();
    mediaHeaderRow->addWidget(trackCounter);
    mediaLayout->addLayout(mediaHeaderRow);

    QLabel* bigAlbum = new QLabel;
    bigAlbum->setObjectName("albumArt");
    bigAlbum->setFixedSize(132, 132);

    QLabel* bigTrack = new QLabel(playlist.at(currentTrack).title);
    bigTrack->setObjectName("bigTrackTitle");
    QLabel* bigArtist = new QLabel(
        QString("Stopped · ") + playlist.at(currentTrack).title);
    bigArtist->setToolTip(playlist.at(currentTrack).path);
    bigArtist->setObjectName("trackArtist");

    SeekSlider* audioProgress = new SeekSlider(Qt::Horizontal);
    audioProgress->setObjectName("audioProgress");
    audioProgress->setRange(0, 0);
    audioProgress->setMinimumHeight(30);
    audioProgress->setFocusPolicy(Qt::NoFocus);
    audioProgress->setEnabled(false);
    QLabel* audioTime = new QLabel("00:00 / 00:00");
    audioTime->setObjectName("infoText");
    QHBoxLayout* progressRow = new QHBoxLayout;
    progressRow->setSpacing(10);
    progressRow->addWidget(audioProgress, 1);
    progressRow->addWidget(audioTime);

    QHBoxLayout* nowPlayingRow = new QHBoxLayout;
    nowPlayingRow->setSpacing(16);
    QVBoxLayout* nowPlayingInfo = new QVBoxLayout;
    nowPlayingInfo->setSpacing(6);
    nowPlayingInfo->addWidget(bigTrack);
    nowPlayingInfo->addWidget(bigArtist);
    nowPlayingInfo->addStretch();
    nowPlayingInfo->addLayout(progressRow);
    nowPlayingRow->addWidget(bigAlbum, 0, Qt::AlignTop);
    nowPlayingRow->addLayout(nowPlayingInfo, 1);
    mediaLayout->addLayout(nowPlayingRow);

    /*
     * 播放列表直接展示 AUDIO_DIR 目录下的 WAV 文件。
     * 单击一项就切歌；列表行号就是 playlist 索引，不额外维护第二份映射。
     */
    QListWidget* trackList = new QListWidget;
    trackList->setObjectName("trackList");
    trackList->setMinimumHeight(120);
    for (int i = 0; i < playlist.size(); ++i) {
        QListWidgetItem* item = new QListWidgetItem(playlist.at(i).title);
        item->setData(Qt::UserRole, playlist.at(i).path);
        trackList->addItem(item);
    }
    trackList->setCurrentRow(currentTrack);
    mediaLayout->addWidget(trackList, 1);

    QPushButton* au_prevButton     = new QPushButton;
    QPushButton* au_playButton     = new QPushButton;
    QPushButton* au_replayButton     = new QPushButton;
    QPushButton* au_nextButton     = new QPushButton;
    QPushButton* au_repeatButton   = new QPushButton;

    au_prevButton->setIcon(make_media_icon(MediaPrev));
    au_playButton->setIcon(make_media_icon(MediaPlay));
    au_replayButton->setIcon(make_media_icon(MediaReplay));
    au_nextButton->setIcon(make_media_icon(MediaNext));
    au_repeatButton->setIcon(make_media_icon(MediaRepeat));
    au_prevButton->setIconSize(QSize(20, 20));
    au_playButton->setIconSize(QSize(26, 26));
    au_replayButton->setIconSize(QSize(20, 20));
    au_nextButton->setIconSize(QSize(20, 20));
    au_repeatButton->setIconSize(QSize(20, 20));
    au_prevButton->setFixedSize(52, 44);
    au_playButton->setFixedSize(64, 44);
    au_replayButton->setFixedSize(52, 44);
    au_nextButton->setFixedSize(52, 44);
    au_repeatButton->setFixedSize(52, 44);
    au_prevButton->setToolTip("Previous track");
    au_playButton->setToolTip("Play");
    au_replayButton->setToolTip("Replay");
    au_nextButton->setToolTip("Next track");
    au_repeatButton->setToolTip("Repeat: All");

    au_prevButton->setObjectName("transportButton");
    au_playButton->setObjectName("primaryButton");
    au_replayButton->setObjectName("transportButton");
    au_nextButton->setObjectName("transportButton");
    au_repeatButton->setObjectName("transportButton");
    au_prevButton->setFocusPolicy(Qt::NoFocus);
    au_playButton->setFocusPolicy(Qt::NoFocus);
    au_replayButton->setFocusPolicy(Qt::NoFocus);
    au_nextButton->setFocusPolicy(Qt::NoFocus);
    au_repeatButton->setFocusPolicy(Qt::NoFocus);

    QHBoxLayout* transportRow = new QHBoxLayout;
    transportRow->setSpacing(10);
    transportRow->addWidget(au_prevButton);
    transportRow->addWidget(au_playButton, 2);
    transportRow->addWidget(au_nextButton);
    transportRow->addWidget(au_replayButton);
    transportRow->addWidget(au_repeatButton);
    mediaLayout->addLayout(transportRow);

    /* ======================== Media 内的 Video 视图 ======================== */

    QWidget* videoView = new QWidget;
    QVBoxLayout* videoLayout = new QVBoxLayout(videoView);
    videoLayout->setContentsMargins(26, 20, 26, 20);
    videoLayout->setSpacing(10);

    QHBoxLayout* videoHeader = new QHBoxLayout;
    QLabel* videoTitle = new QLabel("VIDEO");
    videoTitle->setObjectName("pageTitle");
    QLabel* videoFileLabel = new QLabel(QFileInfo(VIDEO_TEST_FILE).fileName());
    videoFileLabel->setObjectName("infoText");
    videoHeader->addWidget(videoTitle);
    videoHeader->addStretch();
    videoHeader->addWidget(videoFileLabel);
    videoLayout->addLayout(videoHeader);

    /*
     * Video 视图只做视频库/封面/入口，实际画面在固定全屏 VideoCanvas。
     * 不把正在播放的视频控件在页面和全屏之间迁移。
     */
    QHBoxLayout* videoBody = new QHBoxLayout;
    videoBody->setSpacing(14);

    QListWidget* videoList = new QListWidget;
    videoList->setObjectName("videoList");
    videoList->setFixedWidth(300);
    QFileInfoList videoFiles = QDir(VIDEO_DIR).entryInfoList(
        QStringList() << "*.mp4", QDir::Files, QDir::Name);
    if (videoFiles.isEmpty()) {
        QListWidgetItem* item = new QListWidgetItem(QFileInfo(VIDEO_TEST_FILE).fileName());
        item->setData(Qt::UserRole, VIDEO_TEST_FILE);
        videoList->addItem(item);
    } else {
        for (int i = 0; i < videoFiles.size(); ++i) {
            QListWidgetItem* item = new QListWidgetItem(videoFiles.at(i).fileName());
            item->setData(Qt::UserRole, videoFiles.at(i).absoluteFilePath());
            videoList->addItem(item);
        }
    }
    videoList->setCurrentRow(0);
    QString currentVideoPath = videoList->item(0)->data(Qt::UserRole).toString();

    QLabel* videoPoster = new QLabel;
    videoPoster->setObjectName("videoPoster");
    videoPoster->setAlignment(Qt::AlignCenter);
    videoPoster->setMinimumHeight(260);
    videoPoster->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    videoPoster->setText(QFileInfo(currentVideoPath).fileName());

    videoBody->addWidget(videoList);
    videoBody->addWidget(videoPoster, 1);
    videoLayout->addLayout(videoBody, 1);

    QWidget* fullscreenWindow = new QWidget(nullptr, Qt::Window | Qt::FramelessWindowHint);
    fullscreenWindow->setObjectName("fullscreenWindow");
    fullscreenWindow->setStyleSheet("background: black;");
    QVBoxLayout* fullscreenLayout = new QVBoxLayout(fullscreenWindow);
    fullscreenLayout->setContentsMargins(0, 0, 0, 0);
    fullscreenLayout->setSpacing(0);

    ClickableVideoCanvas* fullscreenVideo = new ClickableVideoCanvas(fullscreenWindow);
    fullscreenVideo->shouldIgnoreGesture = [&touchMonitor]() {
        return touchMonitor.shouldIgnoreGesture();
    };
    fullscreenVideo->syncTouch = [&touchMonitor]() {
        touchMonitor.sync();
    };
    fullscreenVideo->setObjectName("fullscreenVideo");
    fullscreenVideo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    fullscreenLayout->addWidget(fullscreenVideo, 1);

    DropVideoSurface* videoSurface = new DropVideoSurface(&window);
    videoSurface->onFrame = [fullscreenVideo](const QImage& image) {
        fullscreenVideo->pushFrame(image);
    };

    QWidget* fsOverlay = new QWidget(fullscreenWindow);
    fsOverlay->setObjectName("fsOverlay");
    fsOverlay->hide();
    QVBoxLayout* fsOverlayLayout = new QVBoxLayout(fsOverlay);
    fsOverlayLayout->setContentsMargins(14, 8, 14, 10);
    fsOverlayLayout->setSpacing(4);
    QLabel* fsFileName = new QLabel(QFileInfo(currentVideoPath).fileName());
    fsFileName->setObjectName("fsFileName");
    fsFileName->setStyleSheet("color: #eef6fc; font-size: 14px; font-weight: 600;");
    QHBoxLayout* fsHeaderRow = new QHBoxLayout;
    fsHeaderRow->addWidget(fsFileName);
    fsHeaderRow->addStretch();
    QHBoxLayout* fullscreenControls = new QHBoxLayout;
    fullscreenControls->setContentsMargins(0, 0, 0, 0);
    fullscreenControls->setSpacing(10);
    QPushButton* fsPrevButton = new QPushButton;
    QPushButton* fsPlayButton = new QPushButton;
    QPushButton* fsNextButton = new QPushButton;
    QPushButton* fsExitButton = new QPushButton;
    fsPrevButton->setIcon(make_media_icon(MediaPrev));
    fsPlayButton->setIcon(make_media_icon(MediaPlay));
    fsNextButton->setIcon(make_media_icon(MediaNext));
    fsExitButton->setIcon(make_media_icon(MediaClose));
    fsPrevButton->setIconSize(QSize(20, 20));
    fsPlayButton->setIconSize(QSize(26, 26));
    fsNextButton->setIconSize(QSize(20, 20));
    fsExitButton->setIconSize(QSize(22, 22));
    fsPrevButton->setObjectName("transportButton");
    fsPlayButton->setObjectName("primaryButton");
    fsNextButton->setObjectName("transportButton");
    fsExitButton->setObjectName("transportButton");
    fsPrevButton->setFixedSize(48, 48);
    fsPlayButton->setFixedSize(62, 48);
    fsNextButton->setFixedSize(48, 48);
    fsExitButton->setFixedSize(52, 48);
    fsPrevButton->setToolTip("Previous video");
    fsPlayButton->setToolTip("Play/Pause");
    fsNextButton->setToolTip("Next video");
    fsExitButton->setToolTip("Exit fullscreen");
    SeekSlider* fsProgress = new SeekSlider(Qt::Horizontal);
    fsProgress->setObjectName("fsProgress");
    fsProgress->setRange(0, 0);
    fsProgress->setMinimumHeight(40);
    fsProgress->setFocusPolicy(Qt::NoFocus);
    fsProgress->setEnabled(false);
    QLabel* fsTime = new QLabel("00:00 / 00:00");
    fsTime->setObjectName("infoText");
    fsTime->setMinimumWidth(110);
    fsTime->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    fsTime->setStyleSheet("color: #eef6fc; font-size: 13px;");
    fullscreenControls->addWidget(fsPrevButton);
    fullscreenControls->addWidget(fsPlayButton);
    fullscreenControls->addWidget(fsNextButton);
    fullscreenControls->addWidget(fsProgress, 1);
    fullscreenControls->addWidget(fsTime);
    fullscreenControls->addWidget(fsExitButton);
    fsOverlayLayout->addLayout(fsHeaderRow);
    fsOverlayLayout->addLayout(fullscreenControls);

    QLabel* fsAdjustIndicator = new QLabel(fullscreenWindow);
    fsAdjustIndicator->setStyleSheet(
        "color: #eef6fc; background: rgba(10, 20, 30, 220);"
        "border: 1px solid #3a566e; border-radius: 12px;"
        "font-size: 18px; font-weight: 600;");
    fsAdjustIndicator->setAlignment(Qt::AlignCenter);
    fsAdjustIndicator->setFixedSize(260, 56);
    fsAdjustIndicator->hide();
    QTimer* fsAdjustTimer = new QTimer(fullscreenWindow);
    fsAdjustTimer->setSingleShot(true);
    QObject::connect(fsAdjustTimer, &QTimer::timeout, fsAdjustIndicator, &QWidget::hide);
    fullscreenWindow->hide();

    QPushButton* videoPrevButton = new QPushButton;
    QPushButton* videoPlayButton = new QPushButton;
    QPushButton* videoNextButton = new QPushButton;
    videoPrevButton->setIcon(make_media_icon(MediaPrev));
    videoPlayButton->setIcon(make_media_icon(MediaPlay));
    videoNextButton->setIcon(make_media_icon(MediaNext));
    videoPrevButton->setIconSize(QSize(20, 20));
    videoPlayButton->setIconSize(QSize(26, 26));
    videoNextButton->setIconSize(QSize(20, 20));
    videoPrevButton->setObjectName("transportButton");
    videoPlayButton->setObjectName("primaryButton");
    videoNextButton->setObjectName("transportButton");
    videoPrevButton->setFixedSize(52, 44);
    videoPlayButton->setFixedSize(64, 44);
    videoNextButton->setFixedSize(52, 44);
    videoPrevButton->setFocusPolicy(Qt::NoFocus);
    videoPlayButton->setFocusPolicy(Qt::NoFocus);
    videoNextButton->setFocusPolicy(Qt::NoFocus);
    videoPrevButton->setToolTip("Previous video");
    videoPlayButton->setToolTip("Play/Pause");
    videoNextButton->setToolTip("Next video");

    QHBoxLayout* videoControls = new QHBoxLayout;
    videoControls->setSpacing(10);
    videoControls->addWidget(videoPrevButton);
    videoControls->addWidget(videoPlayButton);
    videoControls->addWidget(videoNextButton);
    videoControls->addStretch();
    videoLayout->addLayout(videoControls);

    QHBoxLayout* mediaModeBar = new QHBoxLayout;
    mediaModeBar->setContentsMargins(26, 16, 26, 0);
    mediaModeBar->setSpacing(8);
    QPushButton* audioModeButton = new QPushButton("Audio");
    QPushButton* videoModeButton = new QPushButton("Video");
    audioModeButton->setObjectName("modeTab");
    videoModeButton->setObjectName("modeTab");
    audioModeButton->setCheckable(true);
    videoModeButton->setCheckable(true);
    audioModeButton->setChecked(true);
    audioModeButton->setFocusPolicy(Qt::NoFocus);
    videoModeButton->setFocusPolicy(Qt::NoFocus);
    mediaModeBar->addWidget(audioModeButton);
    mediaModeBar->addWidget(videoModeButton);
    mediaModeBar->addStretch();
    mediaRoot->addLayout(mediaModeBar);

    QStackedWidget* mediaModes = new QStackedWidget;
    mediaModes->addWidget(audioView);
    mediaModes->addWidget(videoView);
    mediaRoot->addWidget(mediaModes, 1);

    /* ======================== Settings 页 ======================== */

    QWidget* settingsPage = new QWidget;
    QVBoxLayout* settingsLayout = new QVBoxLayout(settingsPage);
    settingsLayout->setContentsMargins(26, 20, 26, 20);
    settingsLayout->setSpacing(14);

    QHBoxLayout* settingsHeader = new QHBoxLayout;
    QLabel* settingsTitle = new QLabel("SETTINGS");
    settingsTitle->setObjectName("pageTitle");
    QLabel* settingsSubtitle = new QLabel("PREFERENCES");
    settingsSubtitle->setObjectName("eyebrow");
    settingsHeader->addWidget(settingsTitle);
    settingsHeader->addStretch();
    settingsHeader->addWidget(settingsSubtitle);
    settingsLayout->addLayout(settingsHeader);

    QHBoxLayout* settingsCards = new QHBoxLayout;
    settingsCards->setSpacing(14);

    QFrame* displayCard = new QFrame;
    displayCard->setObjectName("card");
    QVBoxLayout* displayLayout = new QVBoxLayout(displayCard);
    displayLayout->setContentsMargins(20, 18, 20, 18);
    displayLayout->setSpacing(10);
    QLabel* displayEyebrow = new QLabel("DISPLAY");
    displayEyebrow->setObjectName("eyebrow");
    QLabel* brightnessTitle = new QLabel("Brightness");
    brightnessTitle->setObjectName("sectionTitle");
    QHBoxLayout* brightnessRow = new QHBoxLayout;
    QSlider* brightnessSlider = new QSlider(Qt::Horizontal);
    brightnessSlider->setObjectName("settingsSlider");
    const int kBrightnessMin = 0;
    brightnessSlider->setRange(kBrightnessMin, 100);
    brightnessSlider->setValue(qBound(kBrightnessMin,
                                      app.settings.brightness, 100));
    brightnessSlider->setFocusPolicy(Qt::NoFocus);
    QLabel* brightnessValue = new QLabel(
        QString::number(brightnessSlider->value()) + "%");
    brightnessValue->setObjectName("infoText");
    brightnessRow->addWidget(brightnessSlider, 1);
    brightnessRow->addWidget(brightnessValue);

    int backlightMax = 0;
    {
        QFile maxFile(BACKLIGHT_MAX);
        if (maxFile.open(QIODevice::ReadOnly | QIODevice::Text))
            backlightMax = QString::fromLatin1(maxFile.readAll()).trimmed().toInt();
    }
    brightnessSlider->setEnabled(backlightMax > 0);

    QLabel* unitsTitle = new QLabel("Speed units");
    unitsTitle->setObjectName("sectionTitle");
    QHBoxLayout* unitsRow = new QHBoxLayout;
    QPushButton* kmhButton = new QPushButton("KM/H");
    QPushButton* mphButton = new QPushButton("MPH");
    kmhButton->setObjectName("modeTab");
    mphButton->setObjectName("modeTab");
    kmhButton->setCheckable(true);
    mphButton->setCheckable(true);
    kmhButton->setFocusPolicy(Qt::NoFocus);
    mphButton->setFocusPolicy(Qt::NoFocus);
    const bool imperial = app.settings.units_speed == 0;
    kmhButton->setChecked(!imperial);
    mphButton->setChecked(imperial);
    speedUnit->setText(imperial ? "mph" : "km/h");
    unitsRow->addWidget(kmhButton);
    unitsRow->addWidget(mphButton);
    unitsRow->addStretch();
    QLabel* unitsHint = new QLabel(
        "Speed only; recorded trip distances remain in km.");
    unitsHint->setObjectName("infoText");
    unitsHint->setWordWrap(true);
    displayLayout->addWidget(displayEyebrow);
    displayLayout->addWidget(brightnessTitle);
    displayLayout->addLayout(brightnessRow);
    QLabel* brightnessHint = new QLabel(
        "0% is the dimmest level; the backlight stays on.");
    brightnessHint->setObjectName("infoText");
    displayLayout->addWidget(brightnessHint);
    displayLayout->addSpacing(6);
    displayLayout->addWidget(unitsTitle);
    displayLayout->addLayout(unitsRow);
    displayLayout->addWidget(unitsHint);
    displayLayout->addStretch();

    QFrame* audioCard = new QFrame;
    audioCard->setObjectName("card");
    QVBoxLayout* audioCardLayout = new QVBoxLayout(audioCard);
    audioCardLayout->setContentsMargins(20, 18, 20, 18);
    audioCardLayout->setSpacing(10);
    QLabel* audioEyebrow = new QLabel("AUDIO");
    audioEyebrow->setObjectName("eyebrow");
    QLabel* volumeTitle = new QLabel("Volume");
    volumeTitle->setObjectName("sectionTitle");
    QHBoxLayout* settingsVolumeRow = new QHBoxLayout;
    QSlider* settingsVolume = new QSlider(Qt::Horizontal);
    settingsVolume->setObjectName("settingsSlider");
    settingsVolume->setRange(0, 100);
    settingsVolume->setValue(app.settings.volume_headphone);
    settingsVolume->setFocusPolicy(Qt::NoFocus);
    QLabel* settingsVolumeValue = new QLabel(
        QString::number(app.settings.volume_headphone) + "%");
    settingsVolumeValue->setObjectName("infoText");
    settingsVolumeRow->addWidget(settingsVolume, 1);
    settingsVolumeRow->addWidget(settingsVolumeValue);
    QLabel* volumeHint = new QLabel("Shared with the status-bar volume panel.");
    volumeHint->setObjectName("infoText");
    volumeHint->setWordWrap(true);
    audioCardLayout->addWidget(audioEyebrow);
    audioCardLayout->addWidget(volumeTitle);
    audioCardLayout->addLayout(settingsVolumeRow);
    audioCardLayout->addWidget(volumeHint);
    audioCardLayout->addStretch();

    settingsCards->addWidget(displayCard, 1);
    settingsCards->addWidget(audioCard, 1);
    settingsLayout->addLayout(settingsCards);

    QLabel* settingsStatus = new QLabel(
        backlightMax > 0 ? "Changes are saved to /opt/vehicle/config/settings.conf"
                         : "Backlight interface not found; brightness is read-only.");
    settingsStatus->setObjectName("infoText");
    settingsLayout->addWidget(settingsStatus);
    settingsLayout->addStretch();

    auto write_brightness = [&](int percent) {
        if (backlightMax <= 0) {
            settingsStatus->setText("Backlight interface not found; brightness not applied.");
            return false;
        }
        percent = qBound(kBrightnessMin, percent, 100);
        /* 最低也要 1 个硬件刻度，绝不用 0 关闭背光。 */
        const int raw = qMax(1, qRound(percent * backlightMax / 100.0));
        QFile file(BACKLIGHT_BRIGHTNESS);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
            settingsStatus->setText("Cannot open backlight.");
            return false;
        }
        if (file.write(QByteArray::number(raw) + "\n") <= 0) {
            settingsStatus->setText("Backlight write failed.");
            return false;
        }
        return true;
    };

    auto apply_brightness = [&](int percent) {
        percent = qBound(kBrightnessMin, percent, 100);
        if (!write_brightness(percent)) {
            brightnessSlider->setValue(qBound(
                kBrightnessMin, app.settings.brightness, 100));
            return;
        }
        app.settings.brightness = percent;
        if (settings_save(&app.settings, SETTINGS) != 0) {
            settingsStatus->setText("Brightness applied, but settings save failed.");
        } else {
            settingsStatus->setText("Brightness applied and saved.");
        }
    };

    QObject::connect(brightnessSlider, &QSlider::valueChanged, [&](int value) {
        value = qBound(kBrightnessMin, value, 100);
        brightnessValue->setText(QString::number(value) + "%");
        if (write_brightness(value))
            settingsStatus->setText(
                QString("Brightness preview: %1% (release to save)").arg(value));
    });
    QObject::connect(brightnessSlider, &QSlider::sliderReleased, [&]() {
        apply_brightness(brightnessSlider->value());
    });

    /* 启动时把配置值应用到背光；只写硬件，不重复保存配置。 */
    if (backlightMax > 0)
        write_brightness(app.settings.brightness);

    auto set_units = [&](int units) {
        app.settings.units_speed = units;
        kmhButton->setChecked(units == 1);
        mphButton->setChecked(units == 0);
        speedUnit->setText(units == 1 ? "km/h" : "mph");
        if (settings_save(&app.settings, SETTINGS) != 0)
            settingsStatus->setText("Units applied, but settings save failed.");
        else
            settingsStatus->setText("Speed units saved.");
    };
    QObject::connect(kmhButton, &QPushButton::clicked, [&]() { set_units(1); });
    QObject::connect(mphButton, &QPushButton::clicked, [&]() { set_units(0); });

    /* ======================== Trip History 页 ======================== */

    QWidget* tripPage = new QWidget;
    QVBoxLayout* tripLayout = new QVBoxLayout(tripPage);
    tripLayout->setContentsMargins(26, 20, 26, 20);
    tripLayout->setSpacing(14);

    QHBoxLayout* tripHeader = new QHBoxLayout;
    QLabel* tripTitle = new QLabel("TRIP HISTORY");
    tripTitle->setObjectName("pageTitle");
    QPushButton* tripExportButton = new QPushButton;
    tripExportButton->setObjectName("miniStep");
    tripExportButton->setIcon(make_media_icon(MediaExport));
    tripExportButton->setIconSize(QSize(18, 18));
    tripExportButton->setFixedSize(36, 36);
    tripExportButton->setFocusPolicy(Qt::NoFocus);
    tripExportButton->setToolTip("Export selected trip to GPX");
    tripExportButton->setEnabled(false);
    QPushButton* tripReplayButton = new QPushButton;
    tripReplayButton->setObjectName("miniStep");
    tripReplayButton->setIcon(make_media_icon(MediaPlay));
    tripReplayButton->setIconSize(QSize(18, 18));
    tripReplayButton->setFixedSize(36, 36);
    tripReplayButton->setFocusPolicy(Qt::NoFocus);
    tripReplayButton->setToolTip("Replay track");
    QPushButton* tripRefresh = new QPushButton;
    tripRefresh->setObjectName("miniStep");
    tripRefresh->setIcon(make_media_icon(MediaReplay));
    tripRefresh->setIconSize(QSize(18, 18));
    tripRefresh->setFixedSize(36, 36);
    tripRefresh->setFocusPolicy(Qt::NoFocus);
    tripRefresh->setToolTip("Refresh trip list");
    tripHeader->addWidget(tripTitle);
    tripHeader->addStretch();
    tripHeader->addWidget(tripExportButton);
    tripHeader->addWidget(tripReplayButton);
    tripHeader->addWidget(tripRefresh);
    tripLayout->addLayout(tripHeader);

    QHBoxLayout* tripBody = new QHBoxLayout;
    tripBody->setSpacing(14);
    QListWidget* tripList = new QListWidget;
    tripList->setObjectName("tripList");
    tripList->setFixedWidth(320);
    tripBody->addWidget(tripList);

    QFrame* tripSummaryCard = new QFrame;
    tripSummaryCard->setObjectName("card");
    QVBoxLayout* tripSummaryLayout = new QVBoxLayout(tripSummaryCard);
    tripSummaryLayout->setContentsMargins(22, 20, 22, 20);
    tripSummaryLayout->setSpacing(8);
    QLabel* tripFileLabel = new QLabel("Select a trip");
    tripFileLabel->setObjectName("trackTitle");
    tripFileLabel->setWordWrap(true);
    QLabel* tripPointsValue = new QLabel("--");
    tripPointsValue->setObjectName("statValue");
    QLabel* tripDistanceValue = new QLabel("--");
    tripDistanceValue->setObjectName("statValue");
    QLabel* tripStartValue = new QLabel("START --");
    tripStartValue->setObjectName("infoText");
    QLabel* tripEndValue = new QLabel("END --");
    tripEndValue->setObjectName("infoText");
    QLabel* tripPathValue = new QLabel;
    tripPathValue->setObjectName("infoText");
    tripPathValue->setWordWrap(true);
    QLabel* tripTrackCaption = new QLabel("TRACK PREVIEW · no basemap");
    tripTrackCaption->setObjectName("eyebrow");
    TrackView* tripTrack = new TrackView;
    QTimer* tripReplayTimer = new QTimer(tripPage);
    tripReplayTimer->setInterval(50);
    auto reset_trip_replay = [&]() {
        tripReplayTimer->stop();
        tripReplayButton->setIcon(make_media_icon(MediaPlay));
        tripReplayButton->setToolTip("Replay track");
        tripTrack->setProgress(1.0);
    };
    tripSummaryLayout->addWidget(tripFileLabel);
    tripSummaryLayout->addWidget(tripPointsValue);
    tripSummaryLayout->addWidget(tripDistanceValue);
    tripSummaryLayout->addWidget(tripStartValue);
    tripSummaryLayout->addWidget(tripEndValue);
    tripSummaryLayout->addWidget(tripPathValue);
    tripSummaryLayout->addWidget(tripTrackCaption);
    tripSummaryLayout->addWidget(tripTrack, 1);
    tripSummaryLayout->addStretch();
    tripBody->addWidget(tripSummaryCard, 1);
    tripLayout->addLayout(tripBody, 1);
    QLabel* tripExportStatus = new QLabel;
    tripExportStatus->setObjectName("infoText");
    tripLayout->addWidget(tripExportStatus);

    auto update_trip_summary = [&]() {
        QListWidgetItem* item = tripList->currentItem();
        if (!item) {
            tripFileLabel->setText("No trip CSV");
            tripPointsValue->setText("--");
            tripDistanceValue->setText("--");
            tripStartValue->setText("START --");
            tripEndValue->setText("END --");
            tripPathValue->setText(QString("Directory: ") + TRIP_DIR);
            tripTrack->setPoints(QVector<QPointF>());
            reset_trip_replay();
            tripReplayButton->setEnabled(false);
            tripExportButton->setEnabled(false);
            tripExportStatus->clear();
            return;
        }

        const QString path = item->data(Qt::UserRole).toString();
        TripSummary summary;
        tripFileLabel->setText(item->text());
        tripPathValue->setText(path);
        if (trip_recorder_read_summary(path.toLocal8Bit().constData(), &summary) != 0) {
            tripPointsValue->setText("READ ERR");
            tripDistanceValue->setText("--");
            tripStartValue->setText("START --");
            tripEndValue->setText("END --");
            tripTrack->setPoints(QVector<QPointF>());
            reset_trip_replay();
            tripReplayButton->setEnabled(false);
            tripExportButton->setEnabled(false);
            tripExportStatus->clear();
            return;
        }
        tripPointsValue->setText(
            QString("%1 points · %2 segments")
                .arg(summary.points).arg(summary.segments));
        tripDistanceValue->setText(
            QString("%1 km").arg(summary.distance_km, 0, 'f', 2));
        tripStartValue->setText(
            summary.points > 0 && summary.first_gps[0] != '\0'
                ? QString("START %1").arg(summary.first_gps)
                : "START TIME UNKNOWN");
        tripEndValue->setText(
            summary.points > 0 && summary.last_gps[0] != '\0'
                ? QString("END %1").arg(summary.last_gps)
                : "END TIME UNKNOWN");

        QVector<TripPoint> points(qMax(1, summary.points));
        const int count = trip_recorder_load_points(
            path.toLocal8Bit().constData(), points.data(), points.size());
        QVector<QPointF> polyline;
        if (count > 0) {
            polyline.reserve(count);
            for (int i = 0; i < count; ++i)
                polyline.append(QPointF(points[i].lon, points[i].lat));
        }
        tripTrack->setPoints(polyline);
        reset_trip_replay();
        tripReplayButton->setEnabled(tripTrack->hasTrack());
        tripExportButton->setEnabled(tripTrack->hasTrack());
        tripExportStatus->clear();
    };

    auto refresh_trip_list = [&]() {
        const QString selected = tripList->currentItem()
            ? tripList->currentItem()->text() : QString();
        tripList->clear();
        const QFileInfoList files = QDir(TRIP_DIR).entryInfoList(
            QStringList() << "trip_*.csv", QDir::Files,
            QDir::Name | QDir::Reversed);
        for (const QFileInfo& info : files) {
            QListWidgetItem* item = new QListWidgetItem(info.fileName());
            item->setData(Qt::UserRole, info.absoluteFilePath());
            tripList->addItem(item);
        }
        int row = 0;
        for (int i = 0; i < tripList->count(); ++i) {
            if (tripList->item(i)->text() == selected) {
                row = i;
                break;
            }
        }
        if (tripList->count() > 0)
            tripList->setCurrentRow(row);
        update_trip_summary();
    };
    QObject::connect(tripList, &QListWidget::itemSelectionChanged, update_trip_summary);
    QObject::connect(tripRefresh, &QPushButton::clicked, refresh_trip_list);
    QObject::connect(tripExportButton, &QPushButton::clicked, [&]() {
        QListWidgetItem* item = tripList->currentItem();
        if (!item) return;
        const QString source = item->data(Qt::UserRole).toString();
        QDir().mkpath(TRIP_EXPORT_DIR);
        const QString target = QString("%1/%2.gpx")
            .arg(TRIP_EXPORT_DIR)
            .arg(QFileInfo(source).completeBaseName());
        const int count = trip_recorder_export_gpx(
            source.toLocal8Bit().constData(),
            target.toLocal8Bit().constData());
        if (count < 0)
            tripExportStatus->setText("EXPORT FAILED");
        else
            tripExportStatus->setText(
                QString("Exported %1 points → %2").arg(count).arg(target));
    });
    QObject::connect(tripReplayButton, &QPushButton::clicked, [&]() {
        if (!tripTrack->hasTrack()) return;
        if (tripReplayTimer->isActive()) {
            tripReplayTimer->stop();
            tripReplayButton->setIcon(make_media_icon(MediaPlay));
            tripReplayButton->setToolTip("Resume replay");
            return;
        }
        if (tripTrack->progress() >= 1.0)
            tripTrack->setProgress(0.0);
        tripReplayTimer->start();
        tripReplayButton->setIcon(make_media_icon(MediaPause));
        tripReplayButton->setToolTip("Pause replay");
    });
    QObject::connect(tripReplayTimer, &QTimer::timeout, [&]() {
        const double next = tripTrack->progress() + 0.01;
        if (next >= 1.0) {
            tripTrack->setProgress(1.0);
            tripReplayTimer->stop();
            tripReplayButton->setIcon(make_media_icon(MediaPlay));
            tripReplayButton->setToolTip("Replay track");
        } else {
            tripTrack->setProgress(next);
        }
    });
    refresh_trip_list();

    pages->addWidget(dashboardPage);
    pages->addWidget(mediaPage);
    pages->addWidget(settingsPage);
    pages->addWidget(tripPage);
    /* 页面栈只吃主区域剩余高度；不要让 Trip/Settings 的 sizeHint
     * 反向把 Media 页撑高，导致底部控制条被窗口裁掉。 */
    pages->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    pages->setMinimumSize(0, 0);

    /* [&] 引用 main 内的同一组控件，变量须覆盖事件循环的整个运行期。 */
    auto setPage = [&](int index) {
        pages->setCurrentIndex(index);
        dashboardNav->setChecked(index == 0);
        mediaNav->setChecked(index == 1);
        settingsNav->setChecked(index == 2);
        tripNav->setChecked(index == 3);
    };

    QObject::connect(dashboardNav, &QPushButton::clicked, [&]() { setPage(0); });
    QObject::connect(mediaNav,     &QPushButton::clicked, [&]() { setPage(1); });
    QObject::connect(settingsNav,  &QPushButton::clicked, [&]() { setPage(2); });
    QObject::connect(tripNav,      &QPushButton::clicked, [&]() { setPage(3); });

    /* ======================== 音频与数据 ======================== */

    /*
     * 音频和视频共用同一个 QMediaPlayer，视频固定输出到 DropVideoSurface。
     * 同一时间只有一个媒体源，切换前 stop 当前源，避免声卡争用。
     */
    QMediaPlayer* mediaPlayer = new QMediaPlayer(&window);
    mediaPlayer->setVideoOutput(videoSurface);
    mediaPlayer->setVolume(50);
    bool mediaIsVideo = false;
    bool videoSeeking = false;
    qint64 videoSeekTarget = -1;
    bool videoSeekWasPlaying = false;
    QTimer videoSeekPoll;
    QElapsedTimer videoSeekElapsed;
    QTimer fsControlsTimer;
    fsControlsTimer.setSingleShot(true);

    auto format_time = [](qint64 ms) {
        const qint64 seconds = qMax<qint64>(0, ms / 1000);
        return QString("%1:%2")
            .arg(seconds / 60, 2, 10, QLatin1Char('0'))
            .arg(seconds % 60, 2, 10, QLatin1Char('0'));
    };
    auto update_audio_progress = [&]() {
        if (mediaIsVideo) return;
        const qint64 duration = mediaPlayer->duration();
        const qint64 position = mediaPlayer->position();
        if (duration > 0) audioProgress->setRange(0, static_cast<int>(duration));
        if (!audioProgress->isSliderDown())
            audioProgress->setValue(static_cast<int>(position));
        audioTime->setText(format_time(position) + " / " + format_time(duration));
    };

    QObject::connect(mediaPlayer, &QMediaPlayer::durationChanged,
                     [&](qint64) { update_audio_progress(); });
    QObject::connect(mediaPlayer, &QMediaPlayer::positionChanged,
                     [&](qint64) { update_audio_progress(); });
    QObject::connect(audioProgress, &QSlider::sliderReleased, [&]() {
        if (!mediaIsVideo)
            mediaPlayer->setPosition(audioProgress->value());
    });

    auto update_video_progress = [&]() {
        if (!mediaIsVideo) return;
        const qint64 duration = mediaPlayer->duration();
        const qint64 position = mediaPlayer->position();
        if (duration > 0)
            fsProgress->setRange(0, static_cast<int>(duration));
        if (!videoSeeking && !fsProgress->isSliderDown())
            fsProgress->setValue(static_cast<int>(position));

        /* 拖动时进度条不在 positionChanged 更新，但时间标签必须实时跟手。 */
        const qint64 shown = (videoSeeking || fsProgress->isSliderDown())
            ? fsProgress->value() : position;
        fsTime->setText(format_time(shown) + " / " + format_time(duration));
    };
    auto finish_video_seek = [&](bool force) {
        if (videoSeekTarget < 0) return;
        if (!force && mediaIsVideo) {
            const qint64 pos = mediaPlayer->position();
            if (qAbs(pos - videoSeekTarget) > 1000 &&
                videoSeekElapsed.elapsed() < 1500)
                return;
        }
        const bool wasPlaying = videoSeekWasPlaying;
        videoSeeking = false;
        videoSeekTarget = -1;
        videoSeekPoll.stop();
        if (mediaIsVideo && wasPlaying)
            mediaPlayer->play();
        update_video_progress();
        fsControlsTimer.start(3000);
    };

    auto start_video_seek = [&](qint64 target) {
        if (!mediaIsVideo) return;
        const qint64 duration = mediaPlayer->duration();
        if (duration > 0)
            target = qBound<qint64>(0, target, duration);
        videoSeekTarget = target;
        videoSeekWasPlaying = mediaPlayer->state() == QMediaPlayer::PlayingState;
        videoSeeking = true;
        mediaPlayer->pause();
        mediaPlayer->setPosition(target);
        fsProgress->setValue(static_cast<int>(target));
        update_video_progress();
        videoSeekElapsed.start();
        videoSeekPoll.start(50);
    };
    QObject::connect(&videoSeekPoll, &QTimer::timeout, [&]() {
        finish_video_seek(false);
    });

    QObject::connect(mediaPlayer, &QMediaPlayer::durationChanged,
                     [&](qint64) { update_video_progress(); });
    QObject::connect(mediaPlayer, &QMediaPlayer::positionChanged,
                     [&](qint64) { update_video_progress(); });
    QObject::connect(fsProgress, &QSlider::sliderPressed, [&]() {
        /* 用户正在操作进度条时，禁止 3 秒自动隐藏。 */
        fsControlsTimer.stop();
        videoSeeking = true;
        update_video_progress();
    });
    QObject::connect(fsProgress, &QSlider::sliderMoved, [&](int) {
        fsControlsTimer.stop();
        update_video_progress();
    });
    QObject::connect(fsProgress, &QSlider::sliderReleased, [&]() {
        if (!mediaIsVideo) return;
        start_video_seek(fsProgress->value());
    });

    QTimer timer_ui;
    int netTick = 0;
    unsigned netSeq = 0;

    /*
     * 播放按钮使用 make_media_icon 绘制的图标：
     *   - Idle/Paused/Error：Play 图标；
     *   - Starting/Playing：Pause 图标。
     * 独立 Stop 按钮负责归零停止。
     */
    auto set_play_icon = [&](bool playing) {
        const QIcon icon = make_media_icon(playing ? MediaPause : MediaPlay);
        dashPlayButton->setIcon(icon);
        au_playButton->setIcon(icon);
        dashPlayButton->setToolTip(playing ? "Pause" : "Play");
        au_playButton->setToolTip(playing ? "Pause" : "Play");
    };

    auto set_audio_status = [&](const QString& status) {
        trackArtist->setText(status);
        bigArtist->setText(status + " · " + playlist.at(currentTrack).title);
        bigArtist->setToolTip(playlist.at(currentTrack).path);
    };

    /* 当前曲目信息同步：Dashboard 小卡、Media 页、列表选中行和计数器 */
    auto update_track_ui = [&]() {
        const AudioTrack& track = playlist.at(currentTrack);
        trackTitle->setText(track.title);
        bigTrack->setText(track.title);
        bigArtist->setToolTip(track.path);
        trackCounter->setText(
            QString("%1 / %2").arg(currentTrack + 1).arg(playlist.size()));
        trackList->setCurrentRow(currentTrack);
    };

    /* 先设置状态，再异步加载；QMediaPlayer 的 stateChanged 负责确认结果。 */
    auto start_current_track = [&]() {
        if (shuttingDown) return;
        if (playlist.isEmpty()) return;
        mediaIsVideo = false;
        fullscreenWindow->hide();
        global_audio_state = AudioStarting;
        set_play_icon(true);
        update_track_ui();
        set_audio_status("Starting");
        mediaPlayer->stop();
        mediaPlayer->setMedia(QMediaContent(QUrl::fromLocalFile(playlist.at(currentTrack).path)));
        mediaPlayer->play();
    };

    /*
     * 切歌：同一个 QMediaPlayer 先停止再加载新曲目；
     * 同一时间只有一个媒体源，不会出现两个播放器抢声卡。
     */
    auto skip_to_track = [&](int index) {
        if (playlist.isEmpty()) return;
        if (global_audio_state == AudioStarting) return;
        if (index < 0) index = playlist.size() - 1;
        if (index >= playlist.size()) index = 0;

        const bool wasPlaying = mediaPlayer->state() != QMediaPlayer::StoppedState;
        currentTrack = index;
        if (wasPlaying) {
            start_current_track();
        } else {
            global_audio_state = AudioIdle;
            set_play_icon(false);
            update_track_ui();
            set_audio_status("Stopped");
        }
    };

    auto step_track = [&](int step) {
        int next = currentTrack + step;
        if (next < 0) next = playlist.size() - 1;
        if (next >= playlist.size()) next = 0;
        skip_to_track(next);
    };

    update_track_ui();
    set_play_icon(false);
    set_audio_status("Stopped");

    QObject::connect(&timer_ui, &QTimer::timeout, [&]() {
        if (exit_requested) {
            qt_app.quit();            // Qt 主线程执行正常退出，而不是在信号处理器中清理
            return;
        }
        /* 顶栏显示系统本地时间。 */
        clockLabel->setText(QTime::currentTime().toString("HH:mm"));
        dateLabel->setText(QDate::currentDate().toString("ddd · MMM d").toUpper());
        const long long netNow = steady_ms();
        const bool netConnectedNow = netUi.connected.load() != 0;
        const long long netLastSeen = netUi.lastSeenMs.load();
        const bool netHasSeen = netConnectedNow && netLastSeen > 0;
        const bool netFresh = netHasSeen && (netNow - netLastSeen < 15000);
        netChip->setText(!netConnectedNow ? "NET · OFFLINE" :
                         (!netHasSeen ? "NET · CONNECTING" :
                          (netFresh ? "NET · ONLINE" : "NET · STALE")));
        netChip->setProperty("tone", netFresh ? "ok" : "warn");
        netChip->style()->unpolish(netChip);
        netChip->style()->polish(netChip);

        /* TCP 连接成功不等于应用层可用；无首条消息或心跳过期都重建。 */
        if (netClient && netConnectedNow) {
            const bool noFirstMessage =
                !netHasSeen && netNow - netUi.connectedAtMs.load() >= 5000;
            const bool stale = netHasSeen && netNow - netLastSeen >= 15000;
            if (noFirstMessage || stale) {
                log_warn(stale ? "network heartbeat stale; reconnecting"
                               : "network connected but no reply; reconnecting",
                         "Net");
                netUi.connected.store(0);
                netUi.lastSeenMs.store(0);
                net_client_reconnect(netClient);
            }
        }
        if (app_step(&app) != 0) {
            warningLabel->setText("FAULT");
            readyChip->setText("● FAULT");
            healthStatus->setText("● DATA UNAVAILABLE");
            speedValue->setText("--");
            rpmValue->setText("--");
            coolantValue->setText("--°C");
            fuelValue->setText("--%");
            rpmMeta->setText("RPM --");
            coolantMeta->setText("COOLANT --");
            fuelMeta->setText("FUEL --");
            gpsChip->setText("GPS · UNKNOWN");
            gpsFixLabel->setText("UNKNOWN");
            gpsCoordLabel->setText("--");
            gauge->setValue(0);
            return;
        }

        const double speed = app.vehicle_data.speed_kmh;
        const double shownSpeed = (app.settings.units_speed == 0)
            ? speed * 0.621371 : speed;

        speedValue->setText(QString::number(shownSpeed, 'f', 0));
        gauge->setValue(shownSpeed);

        rpmValue->setText(QString::number(app.vehicle_data.rpm));
        rpmMeta->setText(
            QString("RPM ") + QString::number(app.vehicle_data.rpm));
        coolantMeta->setText(
            QString("COOLANT ") +
            QString::number(app.vehicle_data.coolant_c, 'f', 1) + "°C");
        fuelMeta->setText(
            QString("FUEL ") +
            QString::number(app.vehicle_data.fuel_percent) + "%");

        fuelValue->setText(
            QString::number(app.vehicle_data.fuel_percent) + "%");
        coolantValue->setText(
            QString::number(app.vehicle_data.coolant_c, 'f', 1) + "°C");

        if (app.gps_updated)
            trip_recorder_add(&trip, &app.fix);

        if (app.fix.valid) {
            gpsChip->setText("GPS · FIX");
            QString fixText = QString("FIX · %1 SAT").arg(app.fix.satellites);
            if (app.fix.has_date) {
                const bool imperialSpeed = app.settings.units_speed == 0;
                const double shownGpsSpeed = imperialSpeed
                    ? app.fix.speed_kmh * 0.621371 : app.fix.speed_kmh;
                fixText += QString(" · %1 %2")
                    .arg(shownGpsSpeed, 0, 'f', 1)
                    .arg(imperialSpeed ? "mph" : "km/h");
            }
            gpsFixLabel->setText(fixText);
            gpsCoordLabel->setText(
                QString("%1, %2")
                    .arg(app.fix.lat, 0, 'f', 5)
                    .arg(app.fix.lon, 0, 'f', 5));
        } else {
            gpsChip->setText("GPS · NO FIX");
            gpsFixLabel->setText("NO FIX");
            gpsCoordLabel->setText("--");
        }
        gpsTripLabel->setText(
            QString("%1 km · %2 points%3")
                .arg(trip_recorder_distance_km(&trip), 0, 'f', 2)
                .arg(trip_recorder_points(&trip))
                .arg(trip_recorder_is_recording(&trip) ? "" : " · REC ERR"));

        const QString warnings =
            QString(app_warnings_parse(static_cast<WarningFlag>(app_get_warnings())));
        warningLabel->setText("Warnings: " + warnings);

        if (warnings == "NONE") {
            healthStatus->setText("● ALL SYSTEMS NOMINAL");
            healthStatus->setProperty("tone", "ok");
        } else {
            healthStatus->setText("● CHECK WARNINGS");
            healthStatus->setProperty("tone", "warn");
        }
        /*
         * QSS 属性选择器 [tone="warn"] 不会自动响应 setProperty，
         * 需要 unpolish/polish 让样式重新计算。
         */
        healthStatus->style()->unpolish(healthStatus);
        healthStatus->style()->polish(healthStatus);

        /* 网络遥测：每 1 秒一帧；每 5 秒额外发心跳。 */
        ++netTick;
        if (netClient && netUi.connected.load()) {
            if (netTick % 10 == 0) {
                const QString frame = QString(
                    "{\"type\":\"telemetry\",\"seq\":%1,\"uptime_ms\":%2,"
                    "\"speed\":%3,\"rpm\":%4,"
                    "\"coolant\":%5,\"fuel\":%6,\"gps\":%7,"
                    "\"lat\":%8,\"lon\":%9,\"sat\":%10}")
                    .arg(++netSeq)
                    .arg(steady_ms())
                    .arg(QString::number(app.vehicle_data.speed_kmh, 'f', 1))
                    .arg(app.vehicle_data.rpm)
                    .arg(QString::number(app.vehicle_data.coolant_c, 'f', 1))
                    .arg(app.vehicle_data.fuel_percent)
                    .arg(app.fix.valid ? 1 : 0)
                    .arg(QString::number(app.fix.lat, 'f', 6))
                    .arg(QString::number(app.fix.lon, 'f', 6))
                    .arg(app.fix.satellites);
                const QByteArray payload = frame.toUtf8();
                net_client_send(netClient, payload.constData(),
                                static_cast<size_t>(payload.size()));
            }
            if (netTick % 50 == 0) {
                const char ping[] = "PING UI";
                net_client_send(netClient, ping, sizeof(ping) - 1);
            }
        }

    });

    auto toggle_audio = [&]() {
        switch (global_audio_state) {
            case AudioIdle:
            case AudioError:
                if (mediaPlayer->state() == QMediaPlayer::StoppedState) {
                    start_current_track();
                }
                break;
            case AudioPlaying:
                mediaPlayer->pause();
                global_audio_state = AudioPaused;
                set_play_icon(false);
                set_audio_status("Paused");
                break;
            case AudioPaused:
                mediaPlayer->play();
                global_audio_state = AudioPlaying;
                set_play_icon(true);
                set_audio_status("Playing");
                break;
            case AudioStarting:
                /* 过渡态忽略重复点击，避免重复 start 竞态 */
                break;
        }
    };

    auto replay_audio = [&]() {
        if (mediaIsVideo || mediaPlayer->mediaStatus() == QMediaPlayer::NoMedia) {
            start_current_track();
            return;
        }
        mediaPlayer->setPosition(0);
        mediaPlayer->play();
        global_audio_state = AudioPlaying;
        set_play_icon(true);
        set_audio_status("Playing");
    };

    QObject::connect(dashPlayButton, &QPushButton::clicked, toggle_audio);
    QObject::connect(au_playButton, &QPushButton::clicked, toggle_audio);
    QObject::connect(au_replayButton, &QPushButton::clicked, replay_audio);

    /* ======================== 视频播放 ======================== */

    /*
     * 视频与音频共用 mediaPlayer，视频输出固定到 DropVideoSurface。
     * 不使用 QVideoWidget/QPainterVideoSurface 的 ready 单帧握手，
     * 繁忙帧在自定义 surface 内直接丢弃，不再升级为管道错误。
     */
    bool videoFullscreen = false;

    auto hide_fs_controls = [&]() {
        fsOverlay->hide();
        fsControlsTimer.stop();
    };
    auto show_fs_controls = [&]() {
        if (!videoFullscreen) return;
        const int h = 120;
        fsOverlay->setGeometry(0, fullscreenWindow->height() - h,
                               fullscreenWindow->width(), h);
        fsOverlay->raise();
        fsOverlay->show();
        fsControlsTimer.start(3000);
    };
    QObject::connect(&fsControlsTimer, &QTimer::timeout, hide_fs_controls);
    fullscreenVideo->controlsVisible = [&]() {
        return fsOverlay->isVisible();
    };
    fullscreenVideo->onHideControls = [&]() { hide_fs_controls(); };
    fullscreenVideo->onClick = [&]() { show_fs_controls(); };

    auto update_video_icons = [&](bool playing) {
        const QIcon icon = make_media_icon(playing ? MediaPause : MediaPlay);
        videoPlayButton->setIcon(icon);
        fsPlayButton->setIcon(icon);
        videoPlayButton->setToolTip(playing ? "Pause" : "Play");
        fsPlayButton->setToolTip(playing ? "Pause" : "Play");
    };

    auto stop_video = [&]() {
        if (mediaIsVideo) {
            mediaPlayer->stop();
            mediaPlayer->setMedia(QMediaContent());
        }
        mediaIsVideo = false;
        videoSeeking = false;
        videoSeekTarget = -1;
        videoSeekPoll.stop();
        videoFullscreen = false;
        fsAdjustIndicator->hide();
        fsAdjustTimer->stop();
        hide_fs_controls();
        fullscreenWindow->hide();
        fullscreenVideo->clearFrame();
        update_video_icons(false);
    };

    auto load_video_media = [&]() {
        mediaPlayer->stop();
        mediaPlayer->setMedia(QMediaContent(QUrl::fromLocalFile(currentVideoPath)));
    };

    auto begin_video_playback = [&]() {
        mediaIsVideo = true;
        videoSeeking = false;
        videoSeekTarget = -1;
        videoSeekPoll.stop();
        fsAdjustIndicator->hide();
        fsAdjustTimer->stop();
        fsFileName->setText(QFileInfo(currentVideoPath).fileName());
        load_video_media();
        videoFullscreen = true;
        fullscreenVideo->clearFrame();
        fullscreenWindow->showFullScreen();
        hide_fs_controls();
        mediaPlayer->play();
        update_video_icons(true);
    };

    auto play_or_pause_video = [&]() {
        if (mediaIsVideo && mediaPlayer->state() == QMediaPlayer::PlayingState) {
            mediaPlayer->pause();
            update_video_icons(false);
            return;
        }
        if (mediaIsVideo && mediaPlayer->state() == QMediaPlayer::PausedState) {
            mediaPlayer->play();
            update_video_icons(true);
            return;
        }

        /* 真正开始视频时才停音乐；仅切到 Video 视图不影响正在播放的音频。
         * 先 stop 让音频 sink 退出，再延迟加载视频，避免 setMedia 与
         * 音频 sink 的异步 teardown 竞争。 */
        if (!mediaIsVideo && mediaPlayer->state() != QMediaPlayer::StoppedState) {
            mediaPlayer->stop();
            QTimer::singleShot(250, &window, [&]() {
                if (mediaModes->currentIndex() == 1 && !mediaIsVideo)
                    begin_video_playback();
            });
            return;
        }

        begin_video_playback();
    };

    auto seek_video_relative = [&](int dx) {
        if (!mediaIsVideo) return;
        const qint64 duration = mediaPlayer->duration();
        if (duration <= 0 || fullscreenVideo->width() <= 0) return;
        const qint64 delta = duration * dx / fullscreenVideo->width() / 2;
        const qint64 target = qBound<qint64>(
            0, mediaPlayer->position() + delta, duration);
        start_video_seek(target);
        hide_fs_controls();
    };

    fullscreenVideo->onDoubleClick = [&]() {
        if (!mediaIsVideo) return;
        play_or_pause_video();
        hide_fs_controls();
    };
    /* 横滑条件已由画布检查；每次预览都以调用时的播放进度计算目标。 */
    auto show_seek_preview = [&](int dx) {
        if (!mediaIsVideo) return;
        const qint64 duration = mediaPlayer->duration();
        if (duration <= 0 || fullscreenVideo->width() <= 0) return;
        const qint64 delta = duration * dx / fullscreenVideo->width() / 2;
        const qint64 target = qBound<qint64>(
            0, mediaPlayer->position() + delta, duration);
        fsAdjustIndicator->setText(
            QString("SEEK  %1 / %2")
                .arg(format_time(target), format_time(duration)));
        fsAdjustIndicator->move(
            (fullscreenWindow->width() - fsAdjustIndicator->width()) / 2, 70);
        fsAdjustIndicator->raise();
        fsAdjustIndicator->show();
        fsAdjustTimer->start(1200);
    };
    fullscreenVideo->onHorizontalPreview = [&](int dx) {
        show_seek_preview(dx);
    };
    fullscreenVideo->onSeekCancel = [&]() {
        fsAdjustIndicator->hide();
        fsAdjustTimer->stop();
    };
    fullscreenVideo->onSwipe = [&](int dx) {
        /* 松手时播放可能已推进：重新提示本次目标，然后提交一次实际跳转。 */
        show_seek_preview(dx);
        seek_video_relative(dx);
    };

    auto switch_video = [&](int step) {
        if (videoList->count() <= 1) return;
        const bool wasVideo = mediaIsVideo;
        int row = videoList->currentRow() + step;
        if (row < 0) row = videoList->count() - 1;
        if (row >= videoList->count()) row = 0;
        videoList->setCurrentRow(row);

        const QListWidgetItem* item = videoList->currentItem();
        if (!item) return;
        currentVideoPath = item->data(Qt::UserRole).toString();
        fsFileName->setText(QFileInfo(currentVideoPath).fileName());

        /* 列表选中信号会先 stop_video；这里用切换前的状态决定是否重新进全屏。 */
        if (wasVideo) {
            begin_video_playback();
            show_fs_controls();
        }
    };

    QObject::connect(videoPlayButton, &QPushButton::clicked, play_or_pause_video);
    QObject::connect(videoPrevButton, &QPushButton::clicked, [&]() { switch_video(-1); });
    QObject::connect(videoNextButton, &QPushButton::clicked, [&]() { switch_video(1); });
    QObject::connect(fsPrevButton, &QPushButton::clicked, [&]() {
        show_fs_controls();
        switch_video(-1);
    });
    QObject::connect(fsNextButton, &QPushButton::clicked, [&]() {
        show_fs_controls();
        switch_video(1);
    });

    auto set_video_fullscreen = [&](bool fullscreen) {
        if (videoFullscreen == fullscreen) return;
        videoFullscreen = fullscreen;
        if (fullscreen) {
            fullscreenWindow->showFullScreen();
            hide_fs_controls();
        } else {
            stop_video();
            fullscreenWindow->hide();
        }
    };

    QObject::connect(fsPlayButton, &QPushButton::clicked, [&]() {
        show_fs_controls();
        play_or_pause_video();
    });
    QObject::connect(fsExitButton, &QPushButton::clicked, [&]() { set_video_fullscreen(false); });

    QObject::connect(videoList, &QListWidget::itemSelectionChanged, [&]() {
        QListWidgetItem* item = videoList->currentItem();
        if (!item) return;
        if (mediaIsVideo) stop_video();
        currentVideoPath = item->data(Qt::UserRole).toString();
        videoFileLabel->setText(QFileInfo(currentVideoPath).fileName());
        videoPoster->setText(QFileInfo(currentVideoPath).fileName());
        fsFileName->setText(QFileInfo(currentVideoPath).fileName());
    });

    videoFileLabel->setText(QFileInfo(currentVideoPath).fileName());

    /* 离开 Media：音乐继续；视频停止。 */
    QObject::connect(pages, &QStackedWidget::currentChanged, [&](int index) {
        if (index != 1 && mediaIsVideo) stop_video();
        if (index == 3) refresh_trip_list();
    });

    auto switch_media_mode = [&](bool video) {
        if (video) {
            /* 只切视图，不自动停止音乐。 */
            mediaModes->setCurrentIndex(1);
            audioModeButton->setChecked(false);
            videoModeButton->setChecked(true);
        } else {
            if (mediaIsVideo) stop_video();
            mediaModes->setCurrentIndex(0);
            audioModeButton->setChecked(true);
            videoModeButton->setChecked(false);
        }
    };

    QObject::connect(audioModeButton, &QPushButton::clicked, [&]() { switch_media_mode(false); });
    QObject::connect(videoModeButton, &QPushButton::clicked, [&]() { switch_media_mode(true); });

    QObject::connect(mediaModes, &QStackedWidget::currentChanged, [&](int index) {
        if (index != 1 && mediaIsVideo) stop_video();
    });


    /* 统一媒体状态：按当前视图决定更新音频还是视频 UI。 */
    QObject::connect(mediaPlayer, &QMediaPlayer::stateChanged,
                     [&](QMediaPlayer::State state) {
        if (mediaIsVideo) {
            if (state == QMediaPlayer::PlayingState) {
                update_video_icons(true);
                fsProgress->setEnabled(true);
            } else if (state == QMediaPlayer::PausedState) {
                update_video_icons(false);
                fsProgress->setEnabled(true);
            } else {
                update_video_icons(false);
                fsProgress->setEnabled(false);
            }
            return;
        }

        if (state == QMediaPlayer::PlayingState) {
            global_audio_state = AudioPlaying;
            set_play_icon(true);
            audioProgress->setEnabled(true);
            set_audio_status("Playing");
        } else if (state == QMediaPlayer::PausedState) {
            global_audio_state = AudioPaused;
            set_play_icon(false);
            audioProgress->setEnabled(true);
            set_audio_status("Paused");
        } else if (state == QMediaPlayer::StoppedState) {
            if (global_audio_state != AudioError) {
                global_audio_state = AudioIdle;
                set_play_icon(false);
                audioProgress->setEnabled(false);
                set_audio_status("Stopped");
            }
        }
    });

    QObject::connect(mediaPlayer, &QMediaPlayer::mediaStatusChanged,
                     [&](QMediaPlayer::MediaStatus status) {
        if (status != QMediaPlayer::EndOfMedia) return;

        if (mediaIsVideo) {
            update_video_icons(false);
            return;
        }

        if (repeatMode == AUDIO_REPEAT_ONE) {
            global_audio_state = AudioStarting;
            set_play_icon(true);
            set_audio_status("Starting");
            QTimer::singleShot(0, &window, [&]() {
                if (mediaIsVideo || shuttingDown) return;
                mediaPlayer->setPosition(0);
                mediaPlayer->play();
            });
        } else if (repeatMode == AUDIO_REPEAT_ALL) {
            /* 不在 mediaStatusChanged 信号栈内直接 setMedia，避免状态信号丢失。 */
            QTimer::singleShot(0, &window, [&]() {
                if (mediaIsVideo || shuttingDown) return;
                currentTrack = (currentTrack + 1) % playlist.size();
                start_current_track();
            });
        } else {
            global_audio_state = AudioIdle;
            set_play_icon(false);
            set_audio_status("Stopped");
        }
    });

    QObject::connect(mediaPlayer,
                     static_cast<void (QMediaPlayer::*)(QMediaPlayer::Error)>(&QMediaPlayer::error),
                     [&](QMediaPlayer::Error error) {
        const QString errorText = mediaPlayer->errorString();
        if (mediaIsVideo) {
            update_video_icons(false);
            qWarning() << "video error:" << error << errorText;
        } else {
            global_audio_state = AudioError;
            set_play_icon(false);
            set_audio_status("Playback error");
            qWarning() << "audio error:" << error << errorText;
        }
    });

    QObject::connect(trackList, &QListWidget::itemClicked, [&](QListWidgetItem* item) {
        skip_to_track(trackList->row(item));
    });

    QObject::connect(dashPrevButton, &QPushButton::clicked, [&]() { step_track(-1); });
    QObject::connect(dashNextButton, &QPushButton::clicked, [&]() { step_track(1); });
    QObject::connect(au_prevButton, &QPushButton::clicked, [&]() { step_track(-1); });
    QObject::connect(au_nextButton, &QPushButton::clicked, [&]() { step_track(1); });

    QObject::connect(au_repeatButton, &QPushButton::clicked, [&]() {
        if (repeatMode == AUDIO_REPEAT_ALL) {
            repeatMode = AUDIO_REPEAT_ONE;
            au_repeatButton->setIcon(make_media_icon(MediaRepeatOne));
            au_repeatButton->setToolTip("Repeat: One");
        } else if (repeatMode == AUDIO_REPEAT_ONE) {
            repeatMode = AUDIO_REPEAT_OFF;
            au_repeatButton->setIcon(make_media_icon(MediaRepeatOff));
            au_repeatButton->setToolTip("Repeat: Off");
        } else {
            repeatMode = AUDIO_REPEAT_ALL;
            au_repeatButton->setIcon(make_media_icon(MediaRepeat));
            au_repeatButton->setToolTip("Repeat: All");
        }
    });

    /*
     * 统一刷新音量显示：
     *   设置失败 -> 各处显示 ERR；保存失败 -> 保留已应用值，另提示 save failed。
     * UI 保存 0..100 的感知位置；写 ALSA 前经 volume_raw_percent 做 sqrt 映射，
     * 界面始终显示百分比，硬件整数刻度只能近似。
     */
    auto sync_volume_ui = [&]() {
        const int volume = app.settings.volume_headphone;
        const QString text = volumesApplied
            ? QString("VOL %1%").arg(volume) : "VOL ERR";
        dashVolumeLabel->setText(text);
        volumeChip->setText(text);
        miniVolumeBar->setValue(volumesApplied ? volume : 0);
        volumePanelValue->setText(volumesApplied ? QString("%1%").arg(volume) : "ERR");
        settingsVolumeValue->setText(volumesApplied ? QString("%1%").arg(volume) : "ERR");
        if (!volumeSlider->isSliderDown())
            volumeSlider->setValue(volumesApplied ? volume : 0);
        if (!settingsVolume->isSliderDown())
            settingsVolume->setValue(volumesApplied ? volume : 0);
    };
    sync_volume_ui();

    auto set_volume_live = [&](int next) {
        if (next < 0) next = 0;
        if (next > 100) next = 100;

        if (!volumesApplied || next != app.settings.volume_headphone) {
            volumeApplyResult = audio_mixer_apply_volumes(
                app.settings.volume_playback, volume_raw_percent(next));
            if (volumeApplyResult != AUDIO_MIXER_OK) {
                volumesApplied = false;
                sync_volume_ui();
                return false;
            }
            app.settings.volume_headphone = next;
            app.settings.volume_speaker = next;
            volumesApplied = true;
        }
        sync_volume_ui();
        return true;
    };

    auto save_volume = [&]() {
        volumeSaveFailed = settings_save(&app.settings, SETTINGS) != 0;
        if (volumeSaveFailed) {
            qWarning() << "settings_save failed:" << std::strerror(errno);
            settingsStatus->setText("Volume applied, but settings save failed.");
        } else {
            settingsStatus->setText("Volume applied and saved.");
        }
        sync_volume_ui();
    };

    auto apply_volume = [&](int next) {
        if (set_volume_live(next))
            save_volume();
    };

    auto change_volume = [&](int delta) {
        apply_volume(app.settings.volume_headphone + delta);
    };

    QObject::connect(volumeChip, &QPushButton::clicked, [&]() {
        if (volumePanel->isVisible()) {
            volumePanel->hide();
            return;
        }
        volumePanel->adjustSize();
        volumePanel->move(window.width() - volumePanel->width() - 18, 64);
        volumePanel->raise();
        volumePanel->show();
    });
    QObject::connect(volumeMinus, &QPushButton::clicked, [&]() { change_volume(-5); });
    QObject::connect(volumePlus, &QPushButton::clicked, [&]() { change_volume(5); });
    QObject::connect(volumeSlider, &QSlider::valueChanged, [&](int value) {
        if (set_volume_live(value))
            settingsStatus->setText(
                QString("Volume preview: %1% (release to save)").arg(value));
    });
    QObject::connect(volumeSlider, &QSlider::sliderReleased, [&]() {
        if (set_volume_live(volumeSlider->value()))
            save_volume();
    });
    QObject::connect(settingsVolume, &QSlider::valueChanged, [&](int value) {
        settingsVolumeValue->setText(QString::number(value) + "%");
        if (set_volume_live(value))
            settingsStatus->setText(
                QString("Volume preview: %1% (release to save)").arg(value));
    });
    QObject::connect(settingsVolume, &QSlider::sliderReleased, [&]() {
        if (set_volume_live(settingsVolume->value()))
            save_volume();
    });

    auto adjust_vertical = [&](int x, int dy) {
        if (!mediaIsVideo || dy == 0) return;
        const int delta = -dy / 5;
        if (x < fullscreenVideo->width() / 2) {
            const int target = qBound(kBrightnessMin, app.settings.brightness + delta, 100);
            if (write_brightness(target)) {
                app.settings.brightness = target;
                fsAdjustIndicator->setText(
                    QString("BRIGHTNESS  %1%").arg(target));
            }
        } else {
            const int target = qBound(0, app.settings.volume_headphone + delta, 100);
            if (set_volume_live(target)) {
                fsAdjustIndicator->setText(
                    QString("VOLUME  %1%").arg(target));
            }
        }
        fsAdjustIndicator->move(
            (fullscreenWindow->width() - fsAdjustIndicator->width()) / 2, 70);
        fsAdjustIndicator->raise();
        fsAdjustIndicator->show();
        fsAdjustTimer->start(1200);
    };

    fullscreenVideo->onVerticalMove = [&](int x, int dy) {
        adjust_vertical(x, dy);
    };
    fullscreenVideo->onVerticalEnd = [&](int x) {
        if (x < fullscreenVideo->width() / 2)
            apply_brightness(app.settings.brightness);
        else
            save_volume();
    };

    QObject::connect(dashVolPlus, &QPushButton::clicked, [&]() { change_volume(5); });
    QObject::connect(dashVolMinus, &QPushButton::clicked, [&]() { change_volume(-5); });

    /* 退出时先停媒体，再释放 GPS/配置。 */
    QObject::connect(&qt_app, &QCoreApplication::aboutToQuit, [&]() {
        shuttingDown = true;
        stop_video();
        trip_recorder_close(&trip);
    });

    /* ======================== 样式 ======================== */
    /* QSS：#name 匹配 objectName，[tone="warn"] 匹配动态属性。 */

    window.setStyleSheet(
        "QWidget {"
        "  background-color: #070c12;"
        "  color: #eef6fc;"
        "  font-family: 'DejaVu Sans';"
        "}"
        "QLabel {"
        "  background: transparent;"
        "}"
        "QWidget#rail {"
        "  background-color: #0b131b;"
        "  border-right: 1px solid #223447;"
        "}"
        "QLabel#logo {"
        "  background-color: #3ea6ff;"
        "  color: #04121f;"
        "  border-radius: 13px;"
        "  font-size: 18px;"
        "  font-weight: bold;"
        "}"
        "QLabel#railAvatar {"
        "  background-color: #1a2b3c;"
        "  color: #8ea6bb;"
        "  border: 1px solid #2b455c;"
        "  border-radius: 17px;"
        "  font-size: 12px;"
        "}"
        "QPushButton#railNav {"
        "  width: 68px;"
        "  height: 62px;"
        "  margin-left: 13px;"
        "  background: transparent;"
        "  border: none;"
        "  border-left: 3px solid transparent;"
        "  color: #6f879c;"
        "  font-size: 11px;"
        "  text-align: center;"
        "}"
        "QPushButton#railNav:checked {"
        "  color: #ffffff;"
        "  background-color: #152b40;"
        "  border-left: 3px solid #3ea6ff;"
        "}"
        "QWidget#statusBar {"
        "  background-color: #0a1118;"
        "  border-bottom: 1px solid #223447;"
        "}"
        "QLabel#clock {"
        "  font-size: 18px;"
        "  font-weight: bold;"
        "  color: #eef6fc;"
        "}"
        "QLabel#date {"
        "  font-size: 10px;"
        "  color: #5e7488;"
        "}"
        "QLabel#chip {"
        "  background-color: #0c1620;"
        "  border: 1px solid #223447;"
        "  border-radius: 10px;"
        "  padding: 7px 11px;"
        "  font-size: 11px;"
        "  color: #9fb3c7;"
        "}"
        "QPushButton#chip {"
        "  background-color: #0c1620;"
        "  border: 1px solid #223447;"
        "  border-radius: 10px;"
        "  padding: 7px 11px;"
        "  font-size: 11px;"
        "  color: #9fb3c7;"
        "}"
        "QFrame#card {"
        "  background-color: #101a24;"
        "  border: 1px solid #223447;"
        "  border-radius: 18px;"
        "}"
        "QLabel#eyebrow {"
        "  font-size: 10px;"
        "  color: #8ea6bb;"
        "}"
        "QLabel#modeText {"
        "  font-size: 11px;"
        "  color: #5ce1a4;"
        "}"
        "QLabel#speedValue {"
        "  font-size: 104px;"
        "  font-weight: bold;"
        "  color: #ffffff;"
        "}"
        "QLabel#speedUnit {"
        "  font-size: 15px;"
        "  color: #8ea6bb;"
        "  padding-bottom: 12px;"
        "}"
        "QLabel#heroMeta {"
        "  font-size: 10px;"
        "  color: #5e7488;"
        "}"
        "QLabel#statLabel {"
        "  font-size: 10px;"
        "  color: #7f97ab;"
        "}"
        "QLabel#statValue {"
        "  font-size: 28px;"
        "  font-weight: bold;"
        "  color: #eef6fc;"
        "}"
        "QLabel#statValue[tone=\"green\"] { color: #5ce1a4; }"
        "QLabel#cardTitle {"
        "  font-size: 10px;"
        "  color: #9fb3c7;"
        "}"
        "QLabel#albumArt {"
        "  background: qlineargradient(x1:0, y1:0, x2:1, y2:1,"
        "    stop:0 #2563eb, stop:0.55 #7c3aed, stop:1 #db2777);"
        "  border-radius: 12px;"
        "}"
        "QLabel#trackTitle {"
        "  font-size: 16px;"
        "  font-weight: bold;"
        "  color: #eef6fc;"
        "}"
        "QLabel#trackArtist {"
        "  font-size: 10px;"
        "  color: #8ea6bb;"
        "}"
        "QLabel#bigTrackTitle {"
        "  font-size: 24px;"
        "  font-weight: bold;"
        "  color: #eef6fc;"
        "}"
        "QListWidget#trackList {"
        "  background-color: #0c1620;"
        "  border: 1px solid #223447;"
        "  border-radius: 12px;"
        "  color: #c7d8e8;"
        "  font-size: 13px;"
        "  padding: 4px;"
        "  outline: 0;"
        "}"
        "QListWidget#trackList::item {"
        "  padding: 8px 10px;"
        "  border-radius: 8px;"
        "}"
        "QListWidget#trackList::item:selected {"
        "  background-color: #18324a;"
        "  color: #ffffff;"
        "}"
        "QLabel#miniVolume {"
        "  font-size: 10px;"
        "  color: #8ea6bb;"
        "}"
        "QProgressBar#miniVolumeBar {"
        "  background-color: #223447;"
        "  border: none;"
        "  border-radius: 2px;"
        "}"
        "QProgressBar#miniVolumeBar::chunk {"
        "  background-color: #5ce1a4;"
        "  border-radius: 2px;"
        "}"
        "QPushButton#miniPlay {"
        "  background-color: #3ea6ff;"
        "  color: #04121f;"
        "  border: none;"
        "  border-radius: 17px;"
        "  padding: 0;"
        "}"
        "QPushButton#miniStep {"
        "  background-color: #1d2b39;"
        "  color: #d7e5f2;"
        "  border: 1px solid #2e4357;"
        "  border-radius: 13px;"
        "  font-size: 16px;"
        "  font-weight: bold;"
        "  padding: 0;"
        "}"
        "QLabel#healthOk {"
        "  font-size: 16px;"
        "  color: #5ce1a4;"
        "}"
        "QLabel#healthOk[tone=\"warn\"] { color: #ffc857; }"
        "QLabel#warningText {"
        "  font-size: 13px;"
        "  color: #a9bccd;"
        "}"
        "QLabel#pageTitle {"
        "  font-size: 24px;"
        "  font-weight: bold;"
        "  color: #ffffff;"
        "}"
        "QLabel#infoText {"
        "  font-size: 14px;"
        "  color: #8ea6bb;"
        "}"
        "QPushButton#modeTab {"
        "  background-color: #101a24;"
        "  border: 1px solid #223447;"
        "  border-radius: 12px;"
        "  color: #8ea6bb;"
        "  font-size: 14px;"
        "  padding: 8px 20px;"
        "}"
        "QPushButton#modeTab:checked {"
        "  background-color: #3ea6ff;"
        "  color: #04121f;"
        "  border-color: #3ea6ff;"
        "}"
        "QLabel#videoPoster {"
        "  background: qlineargradient(x1:0, y1:0, x2:1, y2:1,"
        "    stop:0 #101a24, stop:0.5 #1d2b39, stop:1 #101a24);"
        "  border: 1px solid #223447;"
        "  border-radius: 12px;"
        "  color: #8ea6bb;"
        "  font-size: 22px;"
        "}"
        "QListWidget#videoList {"
        "  background-color: #0c1620;"
        "  border: 1px solid #223447;"
        "  border-radius: 12px;"
        "  color: #c7d8e8;"
        "  font-size: 13px;"
        "  padding: 4px;"
        "  outline: 0;"
        "}"
        "QListWidget#videoList::item {"
        "  padding: 10px;"
        "  border-radius: 8px;"
        "}"
        "QListWidget#videoList::item:selected {"
        "  background-color: #18324a;"
        "  color: #ffffff;"
        "}"
        "QListWidget#tripList {"
        "  background-color: #0c1620;"
        "  border: 1px solid #223447;"
        "  border-radius: 12px;"
        "  color: #c7d8e8;"
        "  font-size: 13px;"
        "  padding: 4px;"
        "  outline: 0;"
        "}"
        "QListWidget#tripList::item {"
        "  padding: 10px;"
        "  border-radius: 8px;"
        "}"
        "QListWidget#tripList::item:selected {"
        "  background-color: #18324a;"
        "  color: #ffffff;"
        "}"
        "QSlider#audioProgress::groove:horizontal {"
        "  height: 6px;"
        "  background: #223447;"
        "  border-radius: 3px;"
        "}"
        "QSlider#audioProgress::sub-page:horizontal {"
        "  background: #3ea6ff;"
        "  border-radius: 3px;"
        "}"
        "QSlider#audioProgress::handle:horizontal {"
        "  width: 24px;"
        "  margin: -9px 0;"
        "  border-radius: 12px;"
        "  background: #eef6fc;"
        "}"
        "QSlider#fsProgress::groove:horizontal {"
        "  height: 6px;"
        "  background: #223447;"
        "  border-radius: 3px;"
        "}"
        "QSlider#fsProgress::sub-page:horizontal {"
        "  background: #3ea6ff;"
        "  border-radius: 3px;"
        "}"
        "QSlider#fsProgress::handle:horizontal {"
        "  width: 28px;"
        "  margin: -11px 0;"
        "  border-radius: 14px;"
        "  background: #eef6fc;"
        "}"
        "QFrame#volumePanel {"
        "  background-color: #0d1822;"
        "  border: 1px solid #2b455c;"
        "  border-radius: 12px;"
        "}"
        "QWidget#fsOverlay {"
        "  background-color: rgba(0, 0, 0, 185);"
        "}"
        "QSlider#volumeSlider::groove:horizontal {"
        "  height: 6px;"
        "  background: #223447;"
        "  border-radius: 3px;"
        "}"
        "QSlider#volumeSlider::sub-page:horizontal {"
        "  background: #3ea6ff;"
        "  border-radius: 3px;"
        "}"
        "QSlider#volumeSlider::handle:horizontal {"
        "  width: 22px;"
        "  margin: -8px 0;"
        "  border-radius: 11px;"
        "  background: #eef6fc;"
        "}"
        "QLabel#sectionTitle {"
        "  font-size: 17px;"
        "  font-weight: 600;"
        "  color: #eef6fc;"
        "}"
        "QSlider#settingsSlider::groove:horizontal {"
        "  height: 6px;"
        "  background: #223447;"
        "  border-radius: 3px;"
        "}"
        "QSlider#settingsSlider::sub-page:horizontal {"
        "  background: #3ea6ff;"
        "  border-radius: 3px;"
        "}"
        "QSlider#settingsSlider::handle:horizontal {"
        "  width: 22px;"
        "  margin: -8px 0;"
        "  border-radius: 11px;"
        "  background: #eef6fc;"
        "}"
        "QScrollBar:vertical {"
        "  background: #0c1620;"
        "  width: 12px;"
        "  margin: 0;"
        "  border: none;"
        "}"
        "QScrollBar::handle:vertical {"
        "  background: #3a566e;"
        "  min-height: 28px;"
        "  border-radius: 5px;"
        "}"
        "QScrollBar::handle:vertical:hover {"
        "  background: #4d718e;"
        "}"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {"
        "  height: 0;"
        "  border: none;"
        "  background: none;"
        "}"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {"
        "  background: none;"
        "}"
        "QPushButton#primaryButton {"
        "  background-color: #3ea6ff;"
        "  color: #04121f;"
        "  border: none;"
        "  border-radius: 10px;"
        "  font-size: 18px;"
        "  font-weight: bold;"
        "  padding: 0;"
        "}"
        "QPushButton#transportButton {"
        "  background-color: #1d2b39;"
        "  color: #d7e5f2;"
        "  border: 1px solid #2e4357;"
        "  border-radius: 10px;"
        "  padding: 0;"
        "}"
        "QPushButton#secondaryButton {"
        "  background-color: #1d2b39;"
        "  color: #d7e5f2;"
        "  border: 1px solid #2e4357;"
        "  border-radius: 10px;"
        "  font-size: 15px;"
        "  padding: 12px 16px;"
        "}"
    );

    /* 开始周期刷新并进入事件循环，处理触摸、定时器和子进程信号。 */
    timer_ui.start(TIMING_UI);

    window.show();

    int rc = qt_app.exec();

    /* 播放停止请求已在 aboutToQuit 中处理；此处保存配置并回收 GPS。 */
    net_client_destroy(netClient);
    app_shutdown(&app);
    return rc;
}
