#pragma once

#include <QObject>
#include <QString>
#include <QByteArray>
#include <QUrl>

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

class WHIPSession : public QObject {
    Q_OBJECT
public:
    explicit WHIPSession(QObject *parent = nullptr);
    ~WHIPSession() override;

    enum State { Idle, Negotiating, Connected, Failed };
    State state() const { return m_state; }

    bool startWHIP(const QString &whipUrl, const QString &sourceType = "testsrc");
    void stop();
    bool isRunning() const { return m_running; }

signals:
    void stateChanged(WHIPSession::State state);
    void errorOccurred(const QString &message);
    void frameReady(QImage image);

private:
    static void onNegotiationNeeded(GstElement *webrtcbin, void *user);
    static void onOfferCreated(GstPromise *promise, void *user);
    static void onIceCandidate(GstElement *webrtcbin, guint sdpMLineIndex,
                               char *candidate, void *user);
    static int onVideoSample(GstElement *sink, void *user);

    void handleVideoSample(GstSample *sample);
    bool setupPipeline();
    void startGMainLoop();

    State m_state = Idle;
    bool m_running = false;

    GstElement *m_pipeline = nullptr;
    GstElement *m_webrtcbin = nullptr;
    GstElement *m_videoSink = nullptr;
    GMainLoop *m_glibLoop = nullptr;
    GThread *m_glibThread = nullptr;

    QString m_whipUrl;
    QString m_sourceType;
};
