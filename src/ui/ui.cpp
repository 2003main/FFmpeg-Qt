#include "ui/ui.h"

#include <QFileDialog>

VideoWidget::VideoWidget(QWidget *parent) : QWidget(parent) {
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMinimumSize(320, 240);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void VideoWidget::showFrame(const QImage &img) {
    {
        QMutexLocker l(&m_mtx);
        m_img = img;
    }
    update();
}

void VideoWidget::paintEvent(QPaintEvent *) {
    QPainter p(this);
    QRect r = rect();
    p.fillRect(r, Qt::black);

    QImage img;
    { QMutexLocker l(&m_mtx); img = m_img; }

    if (!img.isNull()) {
        QImage sc = img.scaled(r.size(), Qt::KeepAspectRatio, Qt::FastTransformation);
        p.drawImage((r.width() - sc.width()) / 2, (r.height() - sc.height()) / 2, sc);
    }
}

MainWindow::MainWindow() {
    setWindowTitle("FFplay-QT");
    resize(960, 640);

    auto *mb = menuBar();
    auto *fm = mb->addMenu("&File");
    auto *openAct = fm->addAction("&Open File...");
    openAct->setShortcut(QKeySequence::Open);
    connect(openAct, &QAction::triggered, this, &MainWindow::openFileDialog);

    auto *openUrlAct = fm->addAction("Open &URL...");
    openUrlAct->setShortcut(QKeySequence("Ctrl+N"));
    connect(openUrlAct, &QAction::triggered, [this]() {
        urlInput->setFocus();
        urlInput->selectAll();
    });

    auto *cw = new QWidget(this);
    auto *vl = new QVBoxLayout(cw);
    vl->setContentsMargins(0, 0, 0, 0);
    vl->setSpacing(0);

    // URL bar
    auto *urlLayout = new QHBoxLayout;
    urlLayout->setContentsMargins(8, 4, 8, 4);
    urlInput = new QLineEdit(this);
    urlInput->setPlaceholderText("Enter RTMP/RTSP/HLS/HTTP URL...");
    openUrlBtn = new QPushButton("Open", this);
    openUrlBtn->setFixedWidth(60);
    urlLayout->addWidget(urlInput, 1);
    urlLayout->addWidget(openUrlBtn);
    vl->addLayout(urlLayout);
    connect(urlInput, &QLineEdit::returnPressed, this, &MainWindow::openUrl);
    connect(openUrlBtn, &QPushButton::clicked, this, &MainWindow::openUrl);

    vw = new VideoWidget(this);
    vl->addWidget(vw, 1);

    auto *sl = new QHBoxLayout;
    sl->setContentsMargins(8, 2, 8, 2);
    seekSlider = new QSlider(Qt::Horizontal, this);
    seekSlider->setRange(0, 10000);
    seekSlider->setValue(0);
    timeLabel = new QLabel("00:00 / 00:00", this);
    timeLabel->setFixedWidth(140);
    sl->addWidget(seekSlider, 1);
    sl->addWidget(timeLabel);
    vl->addLayout(sl);

    auto *hl = new QHBoxLayout;
    hl->setContentsMargins(8, 2, 8, 4);
    playBtn = new QPushButton(QStringLiteral("\u25B6"), this);
    playBtn->setFixedWidth(40);
    speedBtn = new QPushButton("1.0x", this);
    speedBtn->setFixedWidth(52);
    status = new QLabel("Ready", this);
    hl->addWidget(playBtn);
    hl->addWidget(speedBtn);
    hl->addWidget(status, 1);
    vl->addLayout(hl);

    setCentralWidget(cw);
}

void MainWindow::setLiveMode(bool live) {
    isLiveStream = live;
    seekSlider->setEnabled(!live);
    timeLabel->setVisible(!live);
    if (live) {
        playBtn->setEnabled(false);
    } else {
        playBtn->setEnabled(true);
    }
}

void MainWindow::openFileDialog() {
    QString path = QFileDialog::getOpenFileName(this, "Open Media",
        QString(),
        "Media Files (*.mp4 *.mkv *.avi *.mov *.flv *.wmv *.ts *.webm);;All Files (*)");
    if (!path.isEmpty())
        emit openFileRequested(path);
}

void MainWindow::openUrl() {
    QString url = urlInput->text().trimmed();
    if (!url.isEmpty())
        emit openUrlRequested(url);
}
