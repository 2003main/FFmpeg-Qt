#pragma once

#include <QObject>
#include <QImage>
#include <QString>
#include <QByteArray>
#include <QUrl>
#include <functional>

// GStreamer types forward-declared to avoid Qt signals macro conflict
typedef struct _GstElement GstElement;
typedef struct _GstSample GstSample;
typedef struct _GstBuffer GstBuffer;
typedef struct _GstCaps GstCaps;
typedef struct _GstPad GstPad;
typedef struct _GstPromise GstPromise;
typedef struct _GstBus GstBus;
typedef struct _GstMessage GstMessage;
typedef struct _GMainLoop GMainLoop;
typedef struct _GThread GThread;
typedef unsigned int guint;

class WebRTCSession : public QObject {
    Q_OBJECT
public:
    explicit WebRTCSession(QObject *parent = nullptr);
    ~WebRTCSession() override;

    enum State { Idle, Negotiating, Connected, Failed };
    State state() const { return m_state; }

    bool startWHEP(const QString &whepUrl);
    void stop();
    bool isRunning() const { return m_running; }

    int videoWidth() const { return m_vw; }
    int videoHeight() const { return m_vh; }

signals:
    void frameReady(QImage image);
    void audioData(const uint8_t *data, int size, int sampleRate, int channels);
    void stateChanged(WebRTCSession::State state);
    void errorOccurred(const QString &message);

private:
    static int onVideoSample(GstElement *sink, void *user);
    static int onAudioSample(GstElement *sink, void *user);
    static void onPadAdded(GstElement *webrtcbin, GstPad *pad, void *user);
    static void onIceCandidate(GstElement *webrtcbin, guint sdpMLineIndex,
                               char *candidate, void *user);
    static int onBusMessage(GstBus *bus, GstMessage *msg, void *user);

    void handleVideoSample(GstSample *sample);
    void handleAudioSample(GstSample *sample);
    bool setupPipeline();
    void startGMainLoop();

    State m_state = Idle;
    bool m_running = false;
    int m_vw = 0, m_vh = 0;

    GstElement *m_pipeline = nullptr;
    GstElement *m_webrtcbin = nullptr;
    GstElement *m_videoSink = nullptr;
    GstElement *m_audioSink = nullptr;
    GMainLoop *m_glibLoop = nullptr;
    GThread *m_glibThread = nullptr;

    QString m_whepUrl;
    QByteArray m_answerBody;
};
