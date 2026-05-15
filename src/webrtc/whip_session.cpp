#define GST_USE_UNSTABLE_API

#pragma push_macro("signals")
#undef signals

#include <gst/gst.h>
#include <gst/webrtc/webrtc.h>
#include <gst/sdp/gstsdpmessage.h>
#include <gst/app/gstappsink.h>
#include <libsoup/soup.h>

#pragma pop_macro("signals")

#include "whip_session.h"

#include <QDebug>
#include <QImage>
#include <cstring>

static GstElement *make_element(const char *name) {
    GstElement *e = gst_element_factory_make(name, nullptr);
    if (!e)
        qWarning("WHIP: cannot create element %s", name);
    return e;
}

WHIPSession::WHIPSession(QObject *parent) : QObject(parent) {}

WHIPSession::~WHIPSession() { stop(); }

static void *gmain_thread_func(void *user) {
    GMainLoop *loop = (GMainLoop *)user;
    g_main_loop_run(loop);
    return nullptr;
}

void WHIPSession::startGMainLoop() {
    if (m_glibLoop) return;
    m_glibLoop = g_main_loop_new(nullptr, FALSE);
    m_glibThread = g_thread_new("whip-gmain", gmain_thread_func, m_glibLoop);
}

bool WHIPSession::setupPipeline() {
    gst_init(nullptr, nullptr);
    m_pipeline = gst_pipeline_new("whip-pipeline");
    m_webrtcbin = make_element("webrtcbin");
    if (!m_webrtcbin) { emit errorOccurred("Failed to create webrtcbin"); return false; }

    g_object_set(m_webrtcbin, "stun-server", "stun://stun.l.google.com:19302", nullptr);
    gst_bin_add(GST_BIN(m_pipeline), m_webrtcbin);

    // ── Video source ──
    GstElement *videoSrc = nullptr;
    if (m_sourceType == "testsrc" || m_sourceType.isEmpty()) {
        videoSrc = make_element("videotestsrc");
        if (!videoSrc) { emit errorOccurred("Failed to create videotestsrc"); return false; }
        g_object_set(videoSrc, "is-live", TRUE, nullptr);
    } else if (m_sourceType.startsWith("camera")) {
        QString device = "/dev/video0";
        if (m_sourceType.contains(":"))
            device = m_sourceType.section(":", 1).trimmed();
        qDebug("WHIP: using camera device: %s", qPrintable(device));
        videoSrc = make_element("v4l2src");
        if (!videoSrc) { emit errorOccurred("Failed to create v4l2src"); return false; }
        g_object_set(videoSrc, "device", device.toUtf8().constData(), nullptr);
    } else {
        emit errorOccurred("Unknown video source: " + m_sourceType);
        return false;
    }

    GstElement *vc_src = make_element("videoconvert");
    GstElement *tee = make_element("tee");
    if (!vc_src || !tee) { emit errorOccurred("Failed to create tee"); return false; }

    // ── Preview branch: queue → videoconvert → appsink ──
    // Linked to tee FIRST so preview is not blocked by network congestion
    GstElement *q_pre = make_element("queue");
    GstElement *vc_pre = make_element("videoconvert");
    m_videoSink = make_element("appsink");
    if (!q_pre || !vc_pre || !m_videoSink) {
        emit errorOccurred("Failed to create preview elements");
        return false;
    }
    g_object_set(m_videoSink, "emit-signals", TRUE, "max-buffers", 8, "drop", TRUE, nullptr);
    g_signal_connect(m_videoSink, "new-sample", G_CALLBACK(onVideoSample), this);
    {
        GstCaps *previewCaps = gst_caps_new_simple("video/x-raw",
            "format", G_TYPE_STRING, "RGB", nullptr);
        gst_app_sink_set_caps(GST_APP_SINK(m_videoSink), previewCaps);
        gst_caps_unref(previewCaps);
    }

    // ── Network branch: queue → vp8enc → rtpvp8pay → webrtcbin ──
    GstElement *q_net = make_element("queue");
    GstElement *ve = make_element("vp8enc");
    GstElement *vp = make_element("rtpvp8pay");
    if (!q_net || !ve || !vp) { emit errorOccurred("Failed to create encoder elements"); return false; }

    g_object_set(ve, "deadline", 1, nullptr);
    g_object_set(ve, "max-bitrate", 2000000, nullptr);
    g_object_set(ve, "min-quantizer", 2, nullptr);
    g_object_set(ve, "max-quantizer", 56, nullptr);
    g_object_set(q_net, "leaky", 2, nullptr);

    gst_bin_add_many(GST_BIN(m_pipeline), videoSrc, vc_src, tee,
                     q_pre, vc_pre, m_videoSink, q_net, ve, vp, nullptr);
    gst_element_link_many(videoSrc, vc_src, tee, nullptr);

    // Link tee → preview queue (first pad = preview gets priority)
    {
        GstPad *ts = gst_element_request_pad_simple(tee, "src_%u");
        GstPad *qs = gst_element_get_static_pad(q_pre, "sink");
        if (!ts || !qs || gst_pad_link(ts, qs) != GST_PAD_LINK_OK)
            qWarning("WHIP: tee→q_pre link failed");
        if (ts) gst_object_unref(ts);
        if (qs) gst_object_unref(qs);
    }
    gst_element_link_many(q_pre, vc_pre, m_videoSink, nullptr);

    // Link tee → network queue (second pad)
    {
        GstPad *ts = gst_element_request_pad_simple(tee, "src_%u");
        GstPad *qs = gst_element_get_static_pad(q_net, "sink");
        if (!ts || !qs || gst_pad_link(ts, qs) != GST_PAD_LINK_OK)
            qWarning("WHIP: tee→q_net link failed");
        if (ts) gst_object_unref(ts);
        if (qs) gst_object_unref(qs);
    }
    gst_element_link_many(q_net, ve, vp, nullptr);

    // Link VP8 payloader → webrtcbin
    {
        GstPad *vp_src = gst_element_get_static_pad(vp, "src");
        GstPad *webrtc_sink = gst_element_request_pad_simple(m_webrtcbin, "sink_%u");
        if (vp_src && webrtc_sink) {
            if (gst_pad_link(vp_src, webrtc_sink) != GST_PAD_LINK_OK)
                qWarning("WHIP: failed to link video to webrtcbin");
            gst_object_unref(vp_src);
            gst_object_unref(webrtc_sink);
        }
    }

    GstElement *as = make_element("audiotestsrc");
    GstElement *ae = make_element("opusenc");
    GstElement *ap = make_element("rtpopuspay");
    GstElement *aq = make_element("queue");
    if (!as || !ae || !ap || !aq) {
        emit errorOccurred("Failed to create audio elements");
        return false;
    }
    g_object_set(as, "is-live", TRUE, nullptr);
    gst_bin_add_many(GST_BIN(m_pipeline), as, ae, ap, aq, nullptr);
    gst_element_link_many(as, ae, ap, aq, nullptr);
    gst_pad_link(gst_element_get_static_pad(aq, "src"),
                 gst_element_request_pad_simple(m_webrtcbin, "sink_%u"));

    g_signal_connect(m_webrtcbin, "on-negotiation-needed",
                     G_CALLBACK(onNegotiationNeeded), this);
    g_signal_connect(m_webrtcbin, "on-ice-candidate",
                     G_CALLBACK(onIceCandidate), this);

    gst_element_set_state(m_pipeline, GST_STATE_PLAYING);
    return true;
}

void WHIPSession::onNegotiationNeeded(GstElement *webrtcbin, void *user) {
    auto *self = (WHIPSession *)user;
    qDebug("WHIP: negotiation needed");
    GstPromise *promise = gst_promise_new_with_change_func(onOfferCreated, self, nullptr);
    g_signal_emit_by_name(webrtcbin, "create-offer", nullptr, promise);
}

void WHIPSession::onOfferCreated(GstPromise *promise, void *user) {
    auto *self = (WHIPSession *)user;
    const GstStructure *reply = gst_promise_get_reply(promise);
    if (!reply) {
        emit self->errorOccurred("Failed to create offer");
        self->m_state = Failed;
        emit self->stateChanged(Failed);
        return;
    }

    GstWebRTCSessionDescription *offer = nullptr;
    gst_structure_get(reply, "offer", GST_TYPE_WEBRTC_SESSION_DESCRIPTION, &offer, nullptr);
    if (!offer) {
        emit self->errorOccurred("Offer is NULL");
        self->m_state = Failed;
        emit self->stateChanged(Failed);
        return;
    }

    gchar *sdpText = gst_sdp_message_as_text(offer->sdp);
    QByteArray offerBody(sdpText, strlen(sdpText));
    g_free(sdpText);

    // Set local description (fire-and-forget, avoid blocking GStreamer thread)
    GstPromise *localP = gst_promise_new();
    g_signal_emit_by_name(self->m_webrtcbin, "set-local-description", offer, localP);
    gst_promise_unref(localP);

    qDebug("WHIP: POSTing offer (%d bytes) to %s", offerBody.size(), qPrintable(self->m_whipUrl));

    SoupSession *soup = soup_session_new();
    SoupMessage *msg = soup_message_new("POST", self->m_whipUrl.toUtf8().constData());
    soup_message_set_flags(msg, SOUP_MESSAGE_NO_REDIRECT);
    soup_message_headers_append(msg->request_headers, "Content-Type", "application/sdp");
    soup_message_set_request(msg, "application/sdp",
                             SOUP_MEMORY_COPY, offerBody.constData(), offerBody.size());
    int status = soup_session_send_message(soup, msg);

    if (status != 201) {
        qWarning("WHIP: POST failed with status %d", status);
        g_object_unref(msg);
        g_object_unref(soup);
        emit self->errorOccurred(QString("WHIP POST failed: HTTP %1").arg(status));
        self->m_state = Failed;
        emit self->stateChanged(Failed);
        gst_webrtc_session_description_free(offer);
        return;
    }

    QByteArray answerBody((const char *)msg->response_body->data,
                           msg->response_body->length);
    g_object_unref(msg);
    g_object_unref(soup);

    GstSDPMessage *sdp = nullptr;
    if (gst_sdp_message_new_from_text(answerBody.constData(), &sdp) != GST_SDP_OK) {
        emit self->errorOccurred("Failed to parse SDP answer");
        self->m_state = Failed;
        emit self->stateChanged(Failed);
        gst_webrtc_session_description_free(offer);
        return;
    }

    GstWebRTCSessionDescription *answer = gst_webrtc_session_description_new(
        GST_WEBRTC_SDP_TYPE_ANSWER, sdp);

    GstPromise *remoteP = gst_promise_new();
    g_signal_emit_by_name(self->m_webrtcbin, "set-remote-description", answer, remoteP);
    gst_promise_unref(remoteP);

    gst_webrtc_session_description_free(answer);
    gst_webrtc_session_description_free(offer);

    self->m_state = Connected;
    emit self->stateChanged(Connected);
    qDebug("WHIP: connected and pushing stream");
}

int WHIPSession::onVideoSample(GstElement *sink, void *user) {
    auto *self = (WHIPSession *)user;
    GstSample *sample = gst_app_sink_pull_sample(GST_APP_SINK(sink));
    if (sample) {
        self->handleVideoSample(sample);
        gst_sample_unref(sample);
    }
    return GST_FLOW_OK;
}

void WHIPSession::handleVideoSample(GstSample *sample) {
    GstCaps *caps = gst_sample_get_caps(sample);
    GstBuffer *buf = gst_sample_get_buffer(sample);
    if (!caps || !buf) return;

    GstStructure *s = gst_caps_get_structure(caps, 0);
    int w = 0, h = 0;
    gst_structure_get_int(s, "width", &w);
    gst_structure_get_int(s, "height", &h);
    if (w <= 0 || h <= 0) return;

    GstMapInfo map;
    if (!gst_buffer_map(buf, &map, GST_MAP_READ)) return;

    QImage img(map.data, w, h, w * 3, QImage::Format_RGB888);
    emit frameReady(img.copy());

    gst_buffer_unmap(buf, &map);
}

void WHIPSession::onIceCandidate(GstElement *webrtcbin, guint sdpMLineIndex,
                                  char *candidate, void *user) {
    Q_UNUSED(webrtcbin);
    Q_UNUSED(sdpMLineIndex);
    Q_UNUSED(candidate);
    Q_UNUSED(user);
    qDebug("WHIP: ICE candidate mline=%d candidate=%s", sdpMLineIndex, candidate);
}

bool WHIPSession::startWHIP(const QString &url, const QString &sourceType) {
    if (m_running) stop();
    m_whipUrl = url;
    m_sourceType = sourceType;
    m_state = Negotiating;
    emit stateChanged(Negotiating);

    startGMainLoop();

    if (!setupPipeline()) {
        m_state = Failed;
        emit stateChanged(Failed);
        return false;
    }

    m_running = true;
    return true;
}

void WHIPSession::stop() {
    m_running = false;
    m_state = Idle;

    if (m_pipeline) {
        gst_element_set_state(m_pipeline, GST_STATE_NULL);
        gst_object_unref(m_pipeline);
        m_pipeline = nullptr;
        m_webrtcbin = nullptr;
    }

    if (m_glibLoop) {
        g_main_loop_quit(m_glibLoop);
        if (m_glibThread) {
            g_thread_join(m_glibThread);
            m_glibThread = nullptr;
        }
        g_main_loop_unref(m_glibLoop);
        m_glibLoop = nullptr;
    }
}
