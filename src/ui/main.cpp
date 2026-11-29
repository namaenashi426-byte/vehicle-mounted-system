/*
 * Qt 车机界面入口：创建控件、连接用户操作、周期刷新车辆数据，并管理 aplay 子进程。
 *
 * 结构：
 *   QHBoxLayout
 *     ├── 左侧常驻导航栏（HOME / MEDIA / SETTINGS）
 *     └── 右侧主区域
 *           ├── 顶部状态栏（时间、GPS、音量）
 *           └── QStackedWidget
 *                 ├── Dashboard：速度表 + 车辆卡片 + 媒体小卡
 *                 ├── Media：完整播放/音量
 *                 └── Settings：占位
 *
 * 阅读顺序：main 初始化/布局 -> 音频回调 -> change_volume -> aboutToQuit。
 * UI 在主线程，串口读取在 GPS 线程，播放交给 aplay 进程。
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
#include <QProcess>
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
#include <QFileInfo>
#include <QListWidget>
#include <QVector>
#include <QLockFile>

#include <cmath>
#include <csignal>
#include <cstring>
#include <unistd.h>
#include <sys/prctl.h>

extern "C" {
    #include <app/app.h>
    #include <services/audio_mixer.h>
    #include <services/audio_policy.h>
}

#define DEBUG    LOG_LEVEL_DEBUG

#define WINDOW_HEIGHT    600
#define WINDOW_WIDTH     1024
#define TIMING_UI        100
#define AUDIO_COMMAND    "aplay"
#define AUDIO_DIR        "/opt/vehicle/media"
#define AUDIO_TEST_FILE  "/opt/vehicle/media/test.wav"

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
 *   Starting  —— 已调用 start，等待 started/finished
 *   Playing   —— aplay 正在运行，按钮显示 Stop（当前后端没有暂停恢复）
 *   Stopping  —— 已请求 terminate，等待 finished
 *   Error     —— 启动失败/异常退出，按钮恢复 Play
 *
 * QProcess::state() 仍是子进程真实状态；这个状态机只负责 UI 和切歌逻辑。
 */
typedef enum {
    AudioIdle,
    AudioStarting,
    AudioPlaying,
    AudioStopping,
    AudioError,
} AudioState;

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
    MediaStop,
    MediaPrev,
    MediaNext,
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
    } else if (type == MediaStop) {
        painter.drawRoundedRect(QRectF(9, 9, 14, 14), 1, 1);
    } else if (type == MediaPrev) {
        painter.drawRoundedRect(QRectF(7, 8, 3, 16), 1, 1);
        QPolygonF triangle;
        triangle << QPointF(24, 8) << QPointF(11, 16) << QPointF(24, 24);
        painter.drawPolygon(triangle);
    } else {
        QPolygonF triangle;
        triangle << QPointF(8, 8) << QPointF(21, 16) << QPointF(8, 24);
        painter.drawPolygon(triangle);
        painter.drawRoundedRect(QRectF(22, 8, 3, 16), 1, 1);
    }

    painter.end();
    return QIcon(pixmap);
}

/* ======================== 子进程生命周期 ======================== */

/*
 * aplay 的退出处理：
 *   正常关闭/Ctrl+C：aboutToQuit 请求停止，超时后发 SIGKILL。
 *   父进程退出：PR_SET_PDEATHSIG 让内核发送 SIGKILL，不依赖子进程响应 TERM。
 */
class AudioProcess : public QProcess
{
public:
    explicit AudioProcess(QObject* parent = nullptr)
        : QProcess(parent), m_parentPid(::getpid())
    {
    }

protected:
    void setupChildProcess() override
    {
#ifdef __linux__
        /* fork 会继承 UI 的信号处理器；先恢复子进程信号的默认行为 */
        ::signal(SIGINT, SIG_DFL);
        ::signal(SIGTERM, SIG_DFL);
        /* 以下任一条件成立就 _exit(127)，不再执行 aplay：
         *   prctl 失败：无法设置父死亡信号。
         *   父 PID 已变：已失去原 UI；补查它在 prctl 设置前就退出的情况，
         *               因为内核不会为此前的父进程退出补发信号。 */
        if (::prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || ::getppid() != m_parentPid) {
            ::_exit(127);
        }
#endif
    }

private:
    const pid_t m_parentPid;
};

static const char* audio_process_error_name(QProcess::ProcessError error)
{
    switch (error) {
    case QProcess::FailedToStart: return "FailedToStart";
    case QProcess::Crashed: return "Crashed";
    case QProcess::Timedout: return "Timedout";
    case QProcess::WriteError: return "WriteError";
    case QProcess::ReadError: return "ReadError";
    case QProcess::UnknownError: return "UnknownError";
    }
    return "UnhandledError";
}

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

    /*
     * 启动音量：先统一配置，再应用整组控件。
     *   旧值不同：取较小值，如 35/80 -> 35/35，避免突然调高音量。
     *   应用失败：界面显示错误，按 +/- 重试 Playback 和两个输出。
     * settings 保存的是目标百分比，只有整组设置成功才显示为已应用。
     */
    const int outputVolume = settings_link_output_volumes(&app.settings);
    int volumeApplyResult = outputVolume < 0 ? AUDIO_MIXER_ERROR :
        audio_mixer_apply_volumes(app.settings.volume_playback, outputVolume);
    bool volumesApplied = volumeApplyResult == AUDIO_MIXER_OK;
    bool volumeSaveFailed = false;
    if (!volumesApplied) log_warn("initial volume group was not applied", "Audio");
    
    
    /*
     * 播放列表是 UI 侧状态，不改变底层 aplay 的职责。
     * currentTrack 指向 playlist 的当前条目；pendingTrack 用于“切歌时先终止旧进程”的过渡。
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
    bool manualStop = false;
    int pendingTrack = -1;
    bool processFailed = false;
    bool shuttingDown = false;         // 退出清理必须先禁止 finished 自动续播

    QWidget window;
    window.resize(WINDOW_WIDTH, WINDOW_HEIGHT);

    /* ======================== 外层：左栏 + 主区 ======================== */
    /* 加入布局后控件由 Qt 父子关系管理；objectName 用于 QSS 样式匹配。 */

    QHBoxLayout* rootLayout = new QHBoxLayout(&window);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    /*
     * 左侧常驻栏：
     *   94px 宽，顶部 logo，下面三个导航项，底部头像/菜单占位。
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
    QPushButton* settingsNav  = new QPushButton("⚙  SETTINGS");

    dashboardNav->setObjectName("railNav");
    mediaNav->setObjectName("railNav");
    settingsNav->setObjectName("railNav");

    dashboardNav->setCheckable(true);
    mediaNav->setCheckable(true);
    settingsNav->setCheckable(true);
    dashboardNav->setChecked(true);

    dashboardNav->setFocusPolicy(Qt::NoFocus);
    mediaNav->setFocusPolicy(Qt::NoFocus);
    settingsNav->setFocusPolicy(Qt::NoFocus);

    QVBoxLayout* navLayout = new QVBoxLayout;
    navLayout->setContentsMargins(0, 38, 0, 0);
    navLayout->setSpacing(8);
    navLayout->addWidget(dashboardNav);
    navLayout->addWidget(mediaNav);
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
    tempChip->setToolTip("Ambient temperature sensor is not connected");
    QLabel* volumeChip = make_chip("VOL --");

    statusLayout->addWidget(readyChip);
    statusLayout->addWidget(gpsChip);
    statusLayout->addWidget(tempChip);
    statusLayout->addWidget(volumeChip);

    mainLayout->addWidget(statusBar);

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

    rightColumn->addWidget(mediaCard, 1);
    rightColumn->addWidget(healthCard, 0);

    dashRoot->addLayout(leftColumn, 2);
    dashRoot->addLayout(rightColumn, 1);

    /* ======================== Media 页 ======================== */

    QWidget* mediaPage = new QWidget;
    QVBoxLayout* mediaLayout = new QVBoxLayout(mediaPage);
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
    bigAlbum->setFixedHeight(132);
    mediaLayout->addWidget(bigAlbum);

    QLabel* bigTrack = new QLabel(playlist.at(currentTrack).title);
    bigTrack->setObjectName("bigTrackTitle");
    QLabel* bigArtist = new QLabel(
        QString("Stopped · ") + playlist.at(currentTrack).title);
    bigArtist->setToolTip(playlist.at(currentTrack).path);
    bigArtist->setObjectName("trackArtist");
    mediaLayout->addWidget(bigTrack);
    mediaLayout->addWidget(bigArtist);

    /*
     * 播放列表直接展示 AUDIO_DIR 目录下的 WAV 文件。
     * 单击一项就切歌；列表行号就是 playlist 索引，不额外维护第二份映射。
     */
    QListWidget* trackList = new QListWidget;
    trackList->setObjectName("trackList");
    trackList->setFixedHeight(116);
    for (int i = 0; i < playlist.size(); ++i) {
        QListWidgetItem* item = new QListWidgetItem(playlist.at(i).title);
        item->setData(Qt::UserRole, playlist.at(i).path);
        trackList->addItem(item);
    }
    trackList->setCurrentRow(currentTrack);
    mediaLayout->addWidget(trackList);

    QPushButton* au_prevButton     = new QPushButton;
    QPushButton* au_playButton     = new QPushButton;
    QPushButton* au_nextButton     = new QPushButton;
    QPushButton* au_repeatButton   = new QPushButton("Repeat: All");
    QPushButton* au_plusButton     = new QPushButton("Volume +");
    QPushButton* au_subtractButton = new QPushButton("Volume -");
    QLabel* volumeLabel  = new QLabel("Volume: --");

    au_prevButton->setIcon(make_media_icon(MediaPrev));
    au_playButton->setIcon(make_media_icon(MediaPlay));
    au_nextButton->setIcon(make_media_icon(MediaNext));
    au_prevButton->setIconSize(QSize(20, 20));
    au_playButton->setIconSize(QSize(26, 26));
    au_nextButton->setIconSize(QSize(20, 20));
    au_prevButton->setFixedSize(52, 44);
    au_playButton->setFixedSize(64, 44);
    au_nextButton->setFixedSize(52, 44);
    au_prevButton->setToolTip("Previous track");
    au_playButton->setToolTip("Play");
    au_nextButton->setToolTip("Next track");

    au_prevButton->setObjectName("transportButton");
    au_playButton->setObjectName("primaryButton");
    au_nextButton->setObjectName("transportButton");
    au_repeatButton->setObjectName("secondaryButton");
    au_plusButton->setObjectName("secondaryButton");
    au_subtractButton->setObjectName("secondaryButton");
    au_prevButton->setFocusPolicy(Qt::NoFocus);
    au_playButton->setFocusPolicy(Qt::NoFocus);
    au_nextButton->setFocusPolicy(Qt::NoFocus);
    au_repeatButton->setFocusPolicy(Qt::NoFocus);
    au_plusButton->setFocusPolicy(Qt::NoFocus);
    au_subtractButton->setFocusPolicy(Qt::NoFocus);
    volumeLabel->setObjectName("infoText");
    volumeLabel->setText(
        QString("Volume: ") + QString::number(app.settings.volume_headphone));

    QHBoxLayout* transportRow = new QHBoxLayout;
    transportRow->setSpacing(10);
    transportRow->addWidget(au_prevButton);
    transportRow->addWidget(au_playButton, 2);
    transportRow->addWidget(au_nextButton);
    transportRow->addWidget(au_repeatButton);
    mediaLayout->addLayout(transportRow);

    QHBoxLayout* volumeRow = new QHBoxLayout;
    volumeRow->setSpacing(10);
    volumeRow->addWidget(au_subtractButton);
    volumeRow->addWidget(au_plusButton);
    volumeRow->addWidget(volumeLabel);
    volumeRow->addStretch();
    mediaLayout->addLayout(volumeRow);

    /* ======================== Settings 页 ======================== */

    QWidget* settingsPage = new QWidget;
    QVBoxLayout* settingsLayout = new QVBoxLayout(settingsPage);
    settingsLayout->setContentsMargins(26, 20, 26, 20);

    QLabel* settingsTitle = new QLabel("SETTINGS");
    settingsTitle->setObjectName("pageTitle");
    settingsLayout->addWidget(settingsTitle);

    QLabel* settingsPlaceholder = new QLabel("Settings page reserved for the next module.");
    settingsPlaceholder->setObjectName("infoText");
    settingsLayout->addWidget(settingsPlaceholder);
    settingsLayout->addStretch();

    pages->addWidget(dashboardPage);
    pages->addWidget(mediaPage);
    pages->addWidget(settingsPage);

    /* [&] 引用 main 内的同一组控件，变量须覆盖事件循环的整个运行期。 */
    auto setPage = [&](int index) {
        pages->setCurrentIndex(index);
        dashboardNav->setChecked(index == 0);
        mediaNav->setChecked(index == 1);
        settingsNav->setChecked(index == 2);
    };

    QObject::connect(dashboardNav, &QPushButton::clicked, [&]() { setPage(0); });
    QObject::connect(mediaNav,     &QPushButton::clicked, [&]() { setPage(1); });
    QObject::connect(settingsNav,  &QPushButton::clicked, [&]() { setPage(2); });

    /* ======================== 音频与数据 ======================== */

    /* QProcess 回调在主线程执行；start/terminate 只发请求，以信号确认结果。
     * 日常切歌用定时器超时处理，只有应用退出时等待进程回收。 */
    AudioProcess* audio_play = new AudioProcess(&window);
    QString audio_program(AUDIO_COMMAND);

    QTimer timer_ui;
    QTimer audio_stop_timer;
    audio_stop_timer.setSingleShot(true);
    QObject::connect(&audio_stop_timer, &QTimer::timeout, [&]() {
        if (audio_play->state() != QProcess::NotRunning) {
            log_warn("aplay did not stop within 1s; killing it", "Audio");
            audio_play->kill();        // 日常切歌不 wait，继续由 finished 收尾
        }
    });

    /*
     * 播放按钮使用 make_media_icon 绘制的图标：
     *   - Idle/Error：Play 图标；
     *   - Starting/Playing：Stop 图标；停止后重新播放从头开始。
     * 两个按钮共用同一套图标状态，避免 Dashboard 和 Media 页不一致。
     */
    auto set_play_icon = [&](bool playing) {
        const QIcon icon = make_media_icon(playing ? MediaStop : MediaPlay);
        dashPlayButton->setIcon(icon);
        au_playButton->setIcon(icon);
        dashPlayButton->setToolTip(playing ? "Stop" : "Play");
        au_playButton->setToolTip(playing ? "Stop" : "Play");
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

    /* 先设置状态，再异步 start；启动错误和非零退出是两种不同的失败入口。 */
    auto start_current_track = [&]() {
        if (shuttingDown) return;
        QStringList args;
        args << playlist.at(currentTrack).path;
        manualStop = false;
        pendingTrack = -1;
        processFailed = false;
        global_audio_state = AudioStarting;
        set_play_icon(true);
        update_track_ui();
        set_audio_status("Starting");
        audio_play->start(audio_program, args);
    };

    /* terminate 请求 aplay 正常退出；1 秒未退出由 audio_stop_timer 发 kill。
     * 这里不直接切到 Idle，真正的状态收尾必须等 finished 确认进程结束。 */
    auto request_audio_stop = [&]() {
        global_audio_state = AudioStopping;
        set_audio_status("Stopping");
        audio_stop_timer.start(1000);
        audio_play->terminate();
    };

    /*
     * 切歌：
     *   - 没有进程时直接更新 currentTrack；
     *   - 正在播放时先记录 pendingTrack，再 terminate，等 finished 后启动新曲目。
     * 这样不会在旧 aplay 还没退出时又启动新进程，避免两个 aplay 抢声卡。
     */
    auto skip_to_track = [&](int index) {
        if (playlist.isEmpty()) return;
        if (global_audio_state == AudioStarting || global_audio_state == AudioStopping) return;
        if (index < 0) index = playlist.size() - 1;
        if (index >= playlist.size()) index = 0;

        if (audio_play->state() != QProcess::NotRunning) {
            pendingTrack = index;
            manualStop = true;
            request_audio_stop();
        } else {
            currentTrack = index;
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
            gauge->setValue(0);
            return;
        }

        const double speed = app.vehicle_data.speed_kmh;

        speedValue->setText(QString::number(speed, 'f', 0));
        gauge->setValue(speed);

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

        if (app.fix.valid) {
            gpsChip->setText("GPS · FIX");
        } else {
            gpsChip->setText("GPS · NO FIX");
        }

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

    });

    auto toggle_audio = [&]() {
        switch (global_audio_state) {
            case AudioIdle:
            case AudioError:
                if (audio_play->state() == QProcess::NotRunning) {
                    start_current_track();
                }
                break;
            case AudioPlaying:
                manualStop = true;
                pendingTrack = -1;
                request_audio_stop();
                break;
            case AudioStarting:
            case AudioStopping:
                /* 过渡态忽略重复点击，避免 start/terminate 竞态 */
                break;
        }
    };

    QObject::connect(dashPlayButton, &QPushButton::clicked, toggle_audio);
    QObject::connect(au_playButton, &QPushButton::clicked, toggle_audio);

    /*
     * started 只表示 aplay 进程启动成功；
     * 并不等于 WAV/声卡已经正常出声；finished 还要检查退出码。
     */
    QObject::connect(audio_play, &QProcess::started, [&]() {
        global_audio_state = AudioPlaying;
        set_play_icon(true);
        set_audio_status("Playing");
    });

    /* 转换函数指针以选中带退出码的 finished 重载，策略函数负责决定是否续播。 */
    QObject::connect(audio_play,
                     static_cast<void (QProcess::*)(int, QProcess::ExitStatus)>(&QProcess::finished),
                     [&](int exitCode, QProcess::ExitStatus exitStatus) {
        audio_stop_timer.stop();
        const AudioFinishContext context = {
            playlist.size(), currentTrack, pendingTrack, manualStop, shuttingDown,
            processFailed, exitCode, exitStatus == QProcess::NormalExit, repeatMode
        };
        const AudioFinishDecision decision = audio_finish_decide(&context);
        pendingTrack = -1;
        manualStop = false;
        if (shuttingDown) return;
        if (decision.action == AUDIO_FINISH_START_TRACK) {
            currentTrack = decision.next_track;
            start_current_track();
            return;
        }
        set_play_icon(false);
        if (decision.action == AUDIO_FINISH_ERROR) {
            global_audio_state = AudioError;
            set_audio_status("Playback error");
            qWarning() << "aplay failed: exitCode=" << exitCode
                       << "exitStatus=" << exitStatus
                       << audio_play->readAllStandardError();
        } else {
            global_audio_state = AudioIdle;
            set_audio_status("Stopped");
        }
    });

    QObject::connect(audio_play, &QProcess::errorOccurred, [&](QProcess::ProcessError error) {
        /* 手动操作触发的 terminate/超时 kill 会引发 Crashed 。
         * 此时应视作主动停止，而非发生进程错误。
         * 否则切歌先收到 errorrOccurred 再收到 finished 时，pendingTrack 会被误清除。 */
        if (shuttingDown || (error == QProcess::Crashed && manualStop)) return;
        
        // if (audio_play->state() == QProcess::NotRunning) {
        //     audio_stop_timer.stop();
        // }  // 判断为没必要

        /* 非手动 Crashed 以及其它进程错误*/
        pendingTrack = -1;
        processFailed = true;
        global_audio_state = AudioError;
        set_play_icon(false);
        set_audio_status("Playback error");
        qWarning() << "QProcess error:" << audio_process_error_name(error)
                   << audio_play->errorString();
        /* 发生 Crashed 进程错误时进程已死，不需要再停止，但进程状态可能仍为 Running；
         * 发生非 Crashed 进程错误且进程仍在运行时，停止该进程 */ 
        if (error != QProcess::Crashed && audio_play->state() != QProcess::NotRunning) {
            audio_stop_timer.start(1000);
            audio_play->terminate();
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
            au_repeatButton->setText("Repeat: One");
        } else if (repeatMode == AUDIO_REPEAT_ONE) {
            repeatMode = AUDIO_REPEAT_OFF;
            au_repeatButton->setText("Repeat: Off");
        } else {
            repeatMode = AUDIO_REPEAT_ALL;
            au_repeatButton->setText("Repeat: All");
        }
    });

    /*
     * 统一刷新音量显示：
     *   设置失败 -> 各处显示 ERR；保存失败 -> 保留已应用值，另提示 save failed。
     * 百分比表示目标值，硬件整数刻度可能只能近似表示。
     */
    auto sync_volume_ui = [&]() {
        const int volume = app.settings.volume_headphone;
        const QString text = volumesApplied ? QString("VOL %1").arg(volume) : "VOL ERR";
        dashVolumeLabel->setText(text);
        volumeChip->setText(text);
        miniVolumeBar->setValue(volumesApplied ? volume : 0);
        volumeLabel->setText(volumesApplied ?
            QString("Volume: %1%2").arg(volume).arg(volumeSaveFailed ? " (save failed)" : "") :
            "Volume: error (retry +/-)");
        volumeLabel->setToolTip(volumesApplied ?
            "Headphone and speaker share this target; actual loudness may differ." :
            (volumeApplyResult == AUDIO_MIXER_STATE_UNKNOWN ?
             "Volume change and restoration failed. Press +/- to reapply all volumes." :
             "Volume group was not applied. Press +/- to retry."));
    };
    sync_volume_ui();

    auto change_volume = [&](int delta) {
        int next = app.settings.volume_headphone + delta;
        if (next < 0) next = 0;
        if (next > 100) next = 100;

        /* 到达 0/100 后重复点击不再写声卡或配置。
         * 若之前应用或保存失败，仍允许同一按键重试，不能被边界判断挡住。 */
        if (volumesApplied && next == app.settings.volume_headphone && !volumeSaveFailed) return;
        if (!volumesApplied || next != app.settings.volume_headphone) {
            volumeApplyResult = audio_mixer_apply_volumes(app.settings.volume_playback, next);
            if (volumeApplyResult != AUDIO_MIXER_OK) {
                volumesApplied = false;
                sync_volume_ui();
                return;               // 保留原设置，不把部分成功写进配置
            }
            app.settings.volume_headphone = next;
            app.settings.volume_speaker = next;
            volumesApplied = true;
        }
        /* 先改声卡成功，再保存目标值。保存失败不撤销用户已经听到的音量变化。
         * 若下一次只是重试相同值的保存，不必再次访问声卡。 */
        volumeSaveFailed = settings_save(&app.settings, SETTINGS) != 0;
        if (volumeSaveFailed) qWarning() << "settings_save failed:" << std::strerror(errno);
        sync_volume_ui();
    };

    QObject::connect(au_plusButton, &QPushButton::clicked, [&]() { change_volume(5); });
    QObject::connect(au_subtractButton, &QPushButton::clicked, [&]() { change_volume(-5); });
    QObject::connect(dashVolPlus, &QPushButton::clicked, [&]() { change_volume(5); });
    QObject::connect(dashVolMinus, &QPushButton::clicked, [&]() { change_volume(-5); });

    /* waitForFinished 也可能触发 finished；先设 shuttingDown，禁止退出时自动续播。 */
    QObject::connect(&qt_app, &QCoreApplication::aboutToQuit, [&]() {
        shuttingDown = true;          // 必须先置位，waitForFinished 也可能触发 finished 回调
        pendingTrack = -1;
        manualStop = true;
        audio_stop_timer.stop();
        if (audio_play->state() != QProcess::NotRunning) {
            audio_play->terminate();
            if (!audio_play->waitForFinished(1000)) {
                audio_play->kill();
                audio_play->waitForFinished(1000);
            }
        }
        if (audio_play->state() != QProcess::NotRunning) {
            log_warn("aplay still running after exit cleanup", "Audio");
        }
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
    app_shutdown(&app);
    return rc;
}
