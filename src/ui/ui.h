#pragma once

#include <QMainWindow>
#include <QWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QLabel>
#include <QSlider>
#include <QImage>
#include <QPaintEvent>
#include <QPainter>
#include <QMutex>
#include <QMutexLocker>
#include <QMenuBar>
#include <QAction>
#include <QLineEdit>

class VideoWidget : public QWidget {
    Q_OBJECT
public:
    explicit VideoWidget(QWidget *parent = nullptr);
    void showFrame(const QImage &img);

protected:
    void paintEvent(QPaintEvent *) override;

private:
    QImage m_img;
    QMutex m_mtx;
};

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    VideoWidget *vw;
    QLineEdit *urlInput;
    QPushButton *openUrlBtn;
    QPushButton *playBtn;
    QSlider *seekSlider;
    QLabel *timeLabel;
    QPushButton *speedBtn;
    QLabel *status;
    bool isLiveStream = false;

    MainWindow();
    void setLiveMode(bool live);

signals:
    void openFileRequested(const QString &path);
    void openUrlRequested(const QString &url);

private slots:
    void openFileDialog();
    void openUrl();
};
