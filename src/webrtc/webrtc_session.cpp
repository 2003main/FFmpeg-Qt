#define GST_USE_UNSTABLE_API

#pragma push_macro("signals")
#undef signals

#include <gst/gst.h>
#include <gst/webrtc/webrtc.h>
#include <gst/sdp/gstsdpmessage.h>
#include <libsoup/soup.h>

#pragma pop_macro("signals")

#include "webrtc_session.h"

#include <QDebug>
#include <cstring>
#include <gst/app/gstappsink.h>

// ─── Helpers ──────────────────────────────────────────────────

static GstElement *make_element(const char *name) {
    GstElement *e = gst_element_factory_make(name, nullptr);
    if (!e)
        qWarning("WebRTC: cannot create element %s", name);
    return e;
}

// ─── Constructor / Destructor ─────────────────────────────

WebRTCSession::WebRTCSession(QObject *parent) : QObject(parent) {}

WebRTCSession::~WebRTCSession() {
    stop();
}

// ─── GMainLoop thread ────────────────────────────────────

static void *gmain_thread_func(void *user) {
    GMainLoop *loop = (GMainLoop *)user;
    g_main_loop_run(loop);
    return nullptr;
}

void WebRTCSession::startGMainLoop() {
    if (m_glibLoop) return;
    m_glibLoop = g_main_loop_new(nullptr, FALSE);
    m_glibThread = g_thread_new("webrtc-gmain", gmain_thread_func, m_glibLoop);
}

// ─── Bus handler ──────────────────────────────────────────

int WebRTCSession::onBusMessage(GstBus *bus, GstMessage *msg, void *user) {
    Q_UNUSED(bus);
    auto *self = (WebRTCSession *)user;
    switch (GST_MESSAGE_TYPE(msg)) {
    case GST_MESSAGE_ERROR: {
        GError *err = nullptr;
        gchar *debug = nullptr;
        gst_message_parse_error(msg, &err, &debug);
        emit self->errorOccurred(QString::fromUtf8(err->message));
        g_error_free(err);
        g_free(debug);
        self->m_state = Failed;
        emit self->stateChanged(Failed);
        break;
    }
    case GST_MESSAGE_EOS:
        qDebug("WebRTC: EOS");
        break;
    default:
        break;
    }
    return 0;
}

// ─── Pipeline setup ───────────────────────────────────────

bool WebRTCSession::setupPipeline() {
    gst_init(nullptr, nullptr);
    m_pipeline = gst_pipeline_new("webrtc-pipeline");
    m_webrtcbin = make_element("webrtcbin");
    if (!m_webrtcbin) { emit errorOccurred("Failed to create webrtcbin"); return false; }

    g_object_set(m_webrtcbin, "stun-server", "stun://stun.l.google.com:19302", nullptr);

    gst_bin_add(GST_BIN(m_pipeline), m_webrtcbin);

    // Video sink
    m_videoSink = make_element("appsink");
    if (m_videoSink) {
        g_object_set(m_videoSink, "emit-signals", TRUE, "max-buffers", 8, "drop", TRUE, nullptr);
        g_signal_connect(m_videoSink, "new-sample", G_CALLBACK(onVideoSample), this);
    }

    // Audio sink
    m_audioSink = make_element("appsink");
    if (m_audioSink) {
        g_object_set(m_audioSink, "emit-signals", TRUE, "max-buffers", 16, "drop", TRUE, nullptr);
        g_signal_connect(m_audioSink, "new-sample", G_CALLBACK(onAudioSample), this);
    }

    // Bus
    GstBus *bus = gst_element_get_bus(m_pipeline);
    gst_bus_add_watch(bus, onBusMessage, this);
    gst_object_unref(bus);

    // Signals
    g_signal_connect(m_webrtcbin, "pad-added", G_CALLBACK(onPadAdded), this);
    g_signal_connect(m_webrtcbin, "on-ice-candidate", G_CALLBACK(onIceCandidate), this);

    gst_element_set_state(m_pipeline, GST_STATE_PLAYING);
    return true;
}

// ─── Pad-added: dynamic decoder linking ───────────────────

void WebRTCSession::onPadAdded(GstElement *webrtcbin, GstPad *pad, void *user) {
    auto *self = (WebRTCSession *)user;

    GstCaps *caps = gst_pad_get_current_caps(pad);
    if (!caps) caps = gst_pad_query_caps(pad, nullptr);
    if (!caps || gst_caps_is_empty(caps)) { if (caps) gst_caps_unref(caps); return; }

    GstStructure *s = gst_caps_get_structure(caps, 0);
    const gchar *media = gst_structure_get_string(s, "media");
    const gchar *encoding = gst_structure_get_string(s, "encoding-name");
    if (!media) { gst_caps_unref(caps); return; }

    qDebug("WebRTC: pad-added media=%s encoding=%s", media, encoding);

    GstElement *depay = nullptr, *decoder = nullptr, *convert = nullptr;

    if (g_strcmp0(media, "video") == 0) {
        if (!encoding || g_ascii_strcasecmp(encoding, "VP8") == 0) {
            depay = make_element("rtpvp8depay");
            decoder = make_element("vp8dec");
        } else if (g_ascii_strcasecmp(encoding, "VP9") == 0) {
            depay = make_element("rtpvp9depay");
            decoder = make_element("vp9dec");
        } else if (g_ascii_strcasecmp(encoding, "H264") == 0) {
            depay = make_element("rtph264depay");
            decoder = make_element("avdec_h264");
        }
        if (decoder) convert = make_element("videoconvert");
    } else if (g_strcmp0(media, "audio") == 0) {
        if (!encoding || g_ascii_strcasecmp(encoding, "OPUS") == 0) {
            depay = make_element("rtpopusdepay");
            decoder = make_element("opusdec");
        } else if (g_ascii_strcasecmp(encoding, "PCMU") == 0) {
            depay = make_element("rtppcmudepay");
            decoder = make_element("mulawdec");
        } else if (g_ascii_strcasecmp(encoding, "PCMA") == 0) {
            depay = make_element("rtppcmadepay");
            decoder = make_element("alawdec");
        }
        if (decoder) convert = make_element("audioconvert");
    }

    if (!depay || !decoder || !convert) {
        qWarning("WebRTC: unsupported codec %s/%s", media, encoding ? encoding : "?");
        if (depay) gst_object_unref(depay);
        if (decoder) gst_object_unref(decoder);
        if (convert) gst_object_unref(convert);
        gst_caps_unref(caps);
        return;
    }

    GstElement *sink = (g_strcmp0(media, "video") == 0) ? self->m_videoSink : self->m_audioSink;

    // Add to pipeline
    GstBin *bin = GST_BIN(gst_element_get_parent(webrtcbin));
    gst_bin_add(bin, depay);
    gst_bin_add(bin, decoder);
    gst_bin_add(bin, convert);

    gst_element_sync_state_with_parent(depay);
    gst_element_sync_state_with_parent(decoder);
    gst_element_sync_state_with_parent(convert);

    // Link: webrtc_pad → depay → decoder → convert → sink
    GstPad *depay_sink = gst_element_get_static_pad(depay, "sink");
    if (depay_sink) {
        gst_pad_link(pad, depay_sink);
        gst_object_unref(depay_sink);
    }

    gst_element_link(depay, decoder);
    gst_element_link(decoder, convert);
    gst_element_link(convert, sink);

    gst_object_unref(bin);
    gst_caps_unref(caps);
}

// ─── AppSink callbacks ────────────────────────────────────

int WebRTCSession::onVideoSample(GstElement *sink, void *user) {
    auto *self = (WebRTCSession *)user;
    GstSample *sample = gst_app_sink_pull_sample(GST_APP_SINK(sink));
    if (sample) {
        self->handleVideoSample(sample);
        gst_sample_unref(sample);
    }
    return GST_FLOW_OK;
}

int WebRTCSession::onAudioSample(GstElement *sink, void *user) {
    auto *self = (WebRTCSession *)user;
    GstSample *sample = gst_app_sink_pull_sample(GST_APP_SINK(sink));
    if (sample) {
        self->handleAudioSample(sample);
        gst_sample_unref(sample);
    }
    return GST_FLOW_OK;
}

void WebRTCSession::handleVideoSample(GstSample *sample) {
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

    m_vw = w;
    m_vh = h;
    QImage img(map.data, w, h, w * 3, QImage::Format_RGB888);
    emit frameReady(img.copy());

    gst_buffer_unmap(buf, &map);
}

void WebRTCSession::handleAudioSample(GstSample *sample) {
    GstCaps *caps = gst_sample_get_caps(sample);
    GstBuffer *buf = gst_sample_get_buffer(sample);
    if (!caps || !buf) return;

    GstStructure *s = gst_caps_get_structure(caps, 0);
    int rate = 0, channels = 0;
    gst_structure_get_int(s, "rate", &rate);
    gst_structure_get_int(s, "channels", &channels);
    if (rate <= 0) rate = 48000;
    if (channels <= 0) channels = 2;

    GstMapInfo map;
    if (!gst_buffer_map(buf, &map, GST_MAP_READ)) return;

    emit audioData(map.data, (int)map.size, rate, channels);

    gst_buffer_unmap(buf, &map);
}

// ─── ICE Candidate handler ────────────────────────────────

void WebRTCSession::onIceCandidate(GstElement *webrtcbin, guint sdpMLineIndex,
                                    char *candidate, void *user) {
    Q_UNUSED(webrtcbin);
    Q_UNUSED(sdpMLineIndex);
    Q_UNUSED(candidate);
    Q_UNUSED(user);
    qDebug("WebRTC: ICE candidate mline=%d candidate=%s", sdpMLineIndex, candidate);
}

// ─── WHEP signaling ───────────────────────────────────────

bool WebRTCSession::startWHEP(const QString &url) {
    if (m_running) stop();
    m_whepUrl = url;
    m_state = Negotiating;
    emit stateChanged(Negotiating);

    if (!setupPipeline()) {
        m_state = Failed;
        emit stateChanged(Failed);
        return false;
    }

    startGMainLoop();
    m_running = true;

    // Phase 1: GET the WHEP endpoint to receive the SDP offer
    qDebug("WebRTC: Fetching WHEP offer from %s", qPrintable(url));

    SoupSession *soup = soup_session_new();
    SoupMessage *msg = soup_message_new("GET", url.toUtf8().constData());
    soup_message_set_flags(msg, SOUP_MESSAGE_NO_REDIRECT);
    int status = soup_session_send_message(soup, msg);

    if (status != 200) {
        qWarning("WebRTC: WHEP GET failed with status %d", status);
        g_object_unref(msg);
        g_object_unref(soup);
        m_state = Failed;
        emit stateChanged(Failed);
        emit errorOccurred(QString("WHEP GET failed: HTTP %1").arg(status));
        return false;
    }

    QByteArray offerBody((const char *)msg->response_body->data,
                          msg->response_body->length);
    g_object_unref(msg);

    // Parse SDP offer and set as remote description
    qDebug("WebRTC: Received SDP offer (%d bytes)", offerBody.size());

    GstSDPMessage *sdp = nullptr;
    if (gst_sdp_message_new_from_text(offerBody.constData(), &sdp) != GST_SDP_OK) {
        g_object_unref(soup);
        m_state = Failed;
        emit stateChanged(Failed);
        emit errorOccurred("Failed to parse SDP offer");
        return false;
    }

    GstWebRTCSessionDescription *offer = gst_webrtc_session_description_new(
        GST_WEBRTC_SDP_TYPE_OFFER, sdp);

    // Set remote description
    GstPromise *promise = gst_promise_new();
    g_signal_emit_by_name(m_webrtcbin, "set-remote-description", offer, promise);
    gst_promise_wait(promise);
    gst_promise_unref(promise);

    gst_webrtc_session_description_free(offer);

    // Create answer
    GstPromise *ansPromise = gst_promise_new_with_change_func(
        [](GstPromise *p, void *user) {
            auto *self = (WebRTCSession *)user;
            GstWebRTCSessionDescription *answer = nullptr;
            const GstStructure *reply = gst_promise_get_reply(p);
            if (!reply) {
                emit self->errorOccurred("Failed to create answer");
                self->m_state = Failed;
                emit self->stateChanged(Failed);
                return;
            }
            gst_structure_get(reply, "answer",
                GST_TYPE_WEBRTC_SESSION_DESCRIPTION, &answer, nullptr);
            if (!answer) {
                emit self->errorOccurred("Answer is NULL");
                self->m_state = Failed;
                emit self->stateChanged(Failed);
                return;
            }

            // Set local description
            GstPromise *localP = gst_promise_new();
            g_signal_emit_by_name(self->m_webrtcbin, "set-local-description",
                                  answer, localP);
            gst_promise_wait(localP);
            gst_promise_unref(localP);

            // Get SDP text
            gchar *sdpText = gst_sdp_message_as_text(answer->sdp);
            QByteArray answerBody(sdpText, strlen(sdpText));
            g_free(sdpText);

            // Send answer back via PATCH
            qDebug("WebRTC: Sending answer back to WHEP endpoint");
            SoupSession *soup2 = soup_session_new();
            SoupMessage *patch = soup_message_new("PATCH",
                self->m_whepUrl.toUtf8().constData());
            soup_message_headers_append(patch->request_headers,
                "Content-Type", "application/sdp");
            soup_message_set_request(patch, "application/sdp",
                SOUP_MEMORY_COPY, answerBody.constData(), answerBody.size());
            int st = soup_session_send_message(soup2, patch);
            if (st != 200 && st != 204) {
                qWarning("WebRTC: PATCH answer failed: HTTP %d", st);
            } else {
                qDebug("WebRTC: Answer accepted, connection established");
            }
            g_object_unref(patch);
            g_object_unref(soup2);

            self->m_state = Connected;
            emit self->stateChanged(Connected);

            gst_webrtc_session_description_free(answer);
        }, this, nullptr);

    g_signal_emit_by_name(m_webrtcbin, "create-answer", nullptr, ansPromise);

    g_object_unref(soup);
    return true;
}

void WebRTCSession::stop() {
    m_running = false;
    m_state = Idle;

    if (m_pipeline) {
        gst_element_set_state(m_pipeline, GST_STATE_NULL);
        gst_object_unref(m_pipeline);
        m_pipeline = nullptr;
        m_webrtcbin = nullptr;
        m_videoSink = nullptr;
        m_audioSink = nullptr;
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

    m_vw = m_vh = 0;
}
