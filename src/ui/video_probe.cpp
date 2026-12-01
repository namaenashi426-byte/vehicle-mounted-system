#include <QApplication>
#include <QDebug>
#include <QFileInfo>
#include <QMediaContent>
#include <QMediaPlayer>
#include <QTimer>
#include <QUrl>
#include <QVideoWidget>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    if (argc < 2) {
        qCritical() << "usage:" << argv[0] << "<video-file>";
        return 1;
    }

    const QString path = QString::fromLocal8Bit(argv[1]);
    if (!QFileInfo::exists(path)) {
        qCritical() << "video not found:" << path;
        return 1;
    }

    QMediaPlayer player;
    QVideoWidget video;

    video.setAspectRatioMode(Qt::KeepAspectRatio);
    if (argc > 2 && QString::fromLocal8Bit(argv[2]) == "--windowed") {
        video.resize(480, 270);
        video.show();
    } else {
        video.showFullScreen();
    }

    player.setVideoOutput(&video);
    player.setMedia(QMediaContent(QUrl::fromLocalFile(path)));
    player.setVolume(50);

    QObject::connect(&player, &QMediaPlayer::stateChanged,
                     [](QMediaPlayer::State state) {
        qInfo() << "state:" << state;
    });

    QObject::connect(&player, &QMediaPlayer::mediaStatusChanged,
                     [](QMediaPlayer::MediaStatus status) {
        qInfo() << "media status:" << status;
    });

    QObject::connect(&player,
                     QOverload<QMediaPlayer::Error>::of(&QMediaPlayer::error),
                     [&](QMediaPlayer::Error error) {
        qCritical() << "player error:" << error << player.errorString();
        QCoreApplication::exit(2);
    });

    QObject::connect(&player, &QMediaPlayer::mediaStatusChanged,
                     [&](QMediaPlayer::MediaStatus status) {
        if (status == QMediaPlayer::EndOfMedia) {
            QCoreApplication::quit();
        }
    });

    /* 探针只跑 15 秒，避免测试时忘记退出。 */
    QTimer::singleShot(15000, &app, &QCoreApplication::quit);

    /* 先让窗口完成 expose/初始化，再开始送视频帧；
     * 用于验证“首帧早于 QVideoWidget ready”是否会导致 qgst 下游报错。 */
    QTimer::singleShot(3000, &player, [&player]() {
        player.play();
    });
    return app.exec();
}
