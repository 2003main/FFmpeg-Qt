#include "play/player.h"
#include "ui/ui.h"
#include "webrtc/whip_session.h"

#include <QApplication>
#include <QTimer>
#include <QMessageBox>
#include <QUrl>
#include <QUrlQuery>

static QString fmtTime(double t) {
    if (t < 0) t = 0;
    int m = (int)t / 60;
    int s = (int)t % 60;
    return QString("%1:%2").arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
}

static QString fmtBitrate(int64_t bps) {
    if (bps < 1000) return QString("%1bps").arg(bps);
    if (bps < 1000000) return QString("%1kbps").arg(bps / 1000);
    return QString("%1Mbps").arg(double(bps) / 1000000, 0, 'f', 1);
}

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    SDL_Init(SDL_INIT_AUDIO);

    MainWindow win;
    VideoPlayer player;
    WHIPSession *whip = nullptr;
    bool slider_dragging = false;
    QTimer *timer = new QTimer(&win);

    auto updateLiveUI = [&]() {
        win.setLiveMode(player.st->is_live);
        if (player.st->is_live) {
            QString info = QString("  LIVE [%1]").arg(player.st->protocol);
            if (player.st->bitrate > 0)
                info += QString("  %1kbps").arg(player.st->bitrate / 1000);
            info += QString("  %1x%2").arg(player.st->vw).arg(player.st->vh);
            win.status->setText(info);
            win.setWindowTitle("FFplay-QT - Live [" + QString(player.st->protocol) + "]");
        } else {
            win.status->setText(QString("  %1x%2  %3fps")
                .arg(player.st->vw).arg(player.st->vh)
                .arg(player.st->frame_dur > 0 ? qRound(1.0 / player.st->frame_dur) : 0));
        }
    };

    // Display video frame
    QObject::connect(&player, &VideoPlayer::frameReady, &win,
        [&](const QImage &img) { win.vw->showFrame(img); });

    // Seek
    QObject::connect(win.seekSlider, &QSlider::sliderPressed, [&]() {
        slider_dragging = true;
    });
    QObject::connect(win.seekSlider, &QSlider::sliderReleased, [&]() {
        slider_dragging = false;
        if (player.st->total_duration > 0) {
            double t = win.seekSlider->value() / 10000.0 * player.st->total_duration;
            player.seekTo(t);
        }
    });

    // Play/pause
    QObject::connect(win.playBtn, &QPushButton::clicked, [&]() {
        player.togglePause();
        win.playBtn->setText(player.st->paused
            ? QStringLiteral("\u25B6") : QStringLiteral("\u23F8"));
    });

    // Speed
    QObject::connect(win.speedBtn, &QPushButton::clicked, [&]() {
        player.cycleSpeed();
        win.speedBtn->setText(QString("%1x").arg(player.st->speed, 0, 'f', 1));
    });

    // Timer for seekbar + time
    QObject::connect(timer, &QTimer::timeout, [&]() {
        if (!player.st->is_live && !slider_dragging && player.st->total_duration > 0 && !player.st->seeking) {
            double cur = get_aclock(player.st);
            if (cur < 0) cur = 0;
            if (cur <= player.st->total_duration) {
                win.seekSlider->setValue((int)(cur / player.st->total_duration * 10000));
                win.timeLabel->setText(fmtTime(cur) + " / " + fmtTime(player.st->total_duration));
            }
        }
    });

    auto loadFile = [&](const QString &path) {
        timer->stop();

        QString proto = path.section("://", 0, 0).toLower();

        // WHIP push mode
        if (proto == "whip") {
            if (whip) { whip->stop(); delete whip; whip = nullptr; }

            // Parse options from query string
            QString sourceType = "testsrc";
            QUrl qurl(path);
            QUrlQuery query(qurl);
            if (query.hasQueryItem("source")) {
                QString src = query.queryItemValue("source");
                if (src == "camera") {
                    sourceType = "camera";
                    if (query.hasQueryItem("device"))
                        sourceType += ":" + query.queryItemValue("device");
                }
            }

            // Strip query from URL for the HTTP request
            QString base = "http://" + path.section("://", 1).section("?", 0, 0);
            win.setWindowTitle("FFplay-QT - WHIP [" + sourceType.section(":", 0, 0) + "]");
            win.setLiveMode(true);
            win.seekSlider->setValue(0);
            win.timeLabel->setText("00:00 / 00:00");
            win.vw->showFrame(QImage());
            win.status->setText("WHIP: connecting...");

            whip = new WHIPSession(&win);
            QObject::connect(whip, &WHIPSession::frameReady, &win,
                [&](const QImage &img) { win.vw->showFrame(img); });
            QObject::connect(whip, &WHIPSession::stateChanged, &win,
                [&](WHIPSession::State s) {
                    switch (s) {
                    case WHIPSession::Negotiating:
                        win.status->setText("WHIP: negotiating...");
                        break;
                    case WHIPSession::Connected:
                        win.status->setText("WHIP: connected - pushing stream");
                        break;
                    case WHIPSession::Failed:
                        win.status->setText("WHIP: failed");
                        break;
                    default:
                        win.status->setText("WHIP: idle");
                        break;
                    }
                });
            QObject::connect(whip, &WHIPSession::errorOccurred, &win,
                [&](const QString &msg) {
                    win.status->setText("WHIP error: " + msg);
                });

            if (whip->startWHIP(base, sourceType)) {
                win.urlInput->setText(path);
                win.status->setText("WHIP: connecting...");
            } else {
                win.status->setText("WHIP: failed to start");
            }
            return;
        }

        win.seekSlider->setValue(0);
        win.timeLabel->setText("00:00 / 00:00");
        win.vw->showFrame(QImage());
        win.setLiveMode(false);

        // Stop WHIP push if active
        if (whip) { whip->stop(); delete whip; whip = nullptr; }

        if (!player.openFile(path)) {
            QMessageBox::critical(&win, "Error", "Failed to open:\n" + path);
            win.status->setText("Error opening file");
            return;
        }

        if (player.st->is_live) {
            win.setWindowTitle("FFplay-QT - Live [" + QString(player.st->protocol) + "]");
        } else {
            win.setWindowTitle("FFplay-QT - " + path.section('/', -1));
        }

        updateLiveUI();
        if (!player.hasWebRTC()) {
            win.playBtn->setText(QStringLiteral("\u23F8"));
            player.st->paused = 0;
            player.st->speed = 1.0;
            win.speedBtn->setText("1.0x");
            player.speed_idx = 1;
            if (player.st->audio_dev)
                SDL_PauseAudioDevice(player.st->audio_dev, 0);
            timer->start(250);
            player.startPlayback();
        } else {
            timer->start(250);
            player.startPlayback();
        }
    };

    // Load from URL bar
    QObject::connect(&win, &MainWindow::openUrlRequested, loadFile);

    // Load from File > Open
    QObject::connect(&win, &MainWindow::openFileRequested, loadFile);

    // CLI arg or wait
    if (argc >= 2) {
        loadFile(argv[1]);
        QString p = argv[1];
        if (player.st->is_live || p.startsWith("whip://", Qt::CaseInsensitive))
            win.urlInput->setText(p);
    } else {
        win.status->setText("Enter a URL or File > Open to play");
    }

    win.show();
    return app.exec();
}
