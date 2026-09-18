#include <QApplication>
#include <QMediaPlayer>
#include <QTextStream>
#include <QTimer>
#include <QUrl>
#include <QVideoFrame>
#include <QVideoSink>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QTextStream output(stdout);
    QTextStream error(stderr);

    if (app.arguments().size() != 2) {
        error << "Usage: video_decode_smoke_test <video-path>\n";
        return 2;
    }

    QMediaPlayer player;
    QVideoSink sink;
    player.setAudioOutput(nullptr);
    player.setVideoOutput(&sink);

    QObject::connect(&sink, &QVideoSink::videoFrameChanged, &app, [&app, &output](const QVideoFrame &frame) {
        if (!frame.isValid()) return;
        output << "VIDEO_FRAME=" << frame.width() << 'x' << frame.height() << '\n';
        app.exit(0);
    });
    QObject::connect(&player, &QMediaPlayer::errorOccurred, &app,
                     [&app, &error](QMediaPlayer::Error, const QString &message) {
                         error << "VIDEO_ERROR=" << message << '\n';
                         app.exit(1);
                     });
    QTimer::singleShot(15000, &app, [&app, &error] {
        error << "VIDEO_ERROR=No decoded frame within 15 seconds.\n";
        app.exit(1);
    });

    player.setSource(QUrl::fromLocalFile(app.arguments().at(1)));
    player.play();
    return app.exec();
}
