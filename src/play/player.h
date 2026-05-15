#pragma once

#include <QObject>
#include <QImage>

#include <pthread.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/time.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <SDL2/SDL.h>
}

class WebRTCSession;

#define PKT_QUEUE_SIZE 512
#define MAX_AUDIO_FRAME_SIZE 192000

struct PacketQueue {
    AVPacket *pkts[PKT_QUEUE_SIZE];
    int head = 0, tail = 0, count = 0;
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;

    void push(AVPacket *pkt, const volatile int *quit);
    int pop(AVPacket *pkt, int block, const volatile int *quit,
            const volatile int *seeking);
    void flush();
};

struct SharedState {
    AVFormatContext *fmt_ctx = nullptr;
    int video_stream = -1, audio_stream = -1;
    AVCodecContext *video_ctx = nullptr, *audio_ctx = nullptr;

    int vw = 0, vh = 0;
    double frame_dur = 0.04;
    double total_duration = 0;

    PacketQueue vq, aq;
    SDL_AudioDeviceID audio_dev = 0;

    uint8_t *ring = nullptr;
    size_t ring_len = 0, ring_w = 0, ring_r = 0;

    volatile int quit = 0, paused = 0, seeking = 0, running = 0;
    int is_live = 0;
    char protocol[16] = {0};
    int64_t bitrate = 0;
    double aclock = 0;
    volatile double speed = 1.0;

    pthread_t demux_id{}, audio_id{}, video_id{};

    void cleanup();
};

struct WorkerArg {
    SharedState *st;
    const volatile int *quit;
};

double get_aclock(const SharedState *s);

class VideoPlayer : public QObject {
    Q_OBJECT
public:
    SharedState *st = nullptr;
    double speeds[5] = { 0.5, 1.0, 1.5, 2.0, 3.0 };
    int speed_idx = 1;

    VideoPlayer();
    ~VideoPlayer() override;

    bool openFile(const QString &path);
    bool openWebRTC(const QString &url);
    void startPlayback();
    void stopPlayback();
    void seekTo(double secs);
    void closeWebRTC();

    static bool isNetworkStream(const QString &path);
    static void setupProtocolOpts(const QString &path, AVDictionary **dict);

    bool hasWebRTC() const { return m_webrtc != nullptr; }

public slots:
    void togglePause();
    void cycleSpeed();

signals:
    void frameReady(QImage image);

private:
    static void *video_tramp(void *p) { return ((VideoPlayer *)p)->videoLoop(); }
    void *videoLoop();
    void pushAudioWebRTC(const uint8_t *data, int size, int sampleRate, int channels);

    WebRTCSession *m_webrtc = nullptr;
    int64_t m_lastFrameTime = 0;
};
