#include "play/player.h"
#include "webrtc/webrtc_session.h"

#include <cstring>

// ─── Packet Queue ─────────────────────────────────────────────

void PacketQueue::push(AVPacket *pkt, const volatile int *quit) {
    pthread_mutex_lock(&mutex);
    while (count >= PKT_QUEUE_SIZE && !*quit)
        pthread_cond_wait(&cond, &mutex);
    if (!*quit) {
        pkts[tail] = av_packet_alloc();
        av_packet_ref(pkts[tail], pkt);
        tail = (tail + 1) % PKT_QUEUE_SIZE;
        count++;
        pthread_cond_signal(&cond);
    }
    pthread_mutex_unlock(&mutex);
}

int PacketQueue::pop(AVPacket *pkt, int block, const volatile int *quit,
                      const volatile int *seeking) {
    int ret = 0;
    pthread_mutex_lock(&mutex);
    while (count == 0 && block && !*quit && !*seeking)
        pthread_cond_wait(&cond, &mutex);
    if (count > 0) {
        av_packet_move_ref(pkt, pkts[head]);
        av_packet_free(&pkts[head]);
        head = (head + 1) % PKT_QUEUE_SIZE;
        count--;
        pthread_cond_signal(&cond);
        ret = 1;
    }
    pthread_mutex_unlock(&mutex);
    return ret;
}

void PacketQueue::flush() {
    pthread_mutex_lock(&mutex);
    for (int i = 0; i < count; i++)
        av_packet_free(&pkts[(head + i) % PKT_QUEUE_SIZE]);
    head = tail = count = 0;
    pthread_cond_signal(&cond);
    pthread_mutex_unlock(&mutex);
}

// ─── SharedState ──────────────────────────────────────────────

void SharedState::cleanup() {
    if (audio_dev) { SDL_PauseAudioDevice(audio_dev, 1); SDL_CloseAudioDevice(audio_dev); }
    avcodec_free_context(&video_ctx);
    avcodec_free_context(&audio_ctx);
    avformat_close_input(&fmt_ctx);
    av_free(ring);
}

// ─── Audio clock ──────────────────────────────────────────────

double get_aclock(const SharedState *s) {
    size_t pending = s->ring_w - s->ring_r;
    int ch = (s->audio_ctx && s->audio_ctx->channels > 0) ? s->audio_ctx->channels : 2;
    int rate = s->audio_ctx ? s->audio_ctx->sample_rate : 48000;
    int bps = rate * ch * (int)sizeof(int16_t);
    if (bps <= 0) bps = 48000 * 2 * 2;
    return s->aclock - (double)pending / bps;
}

// ─── SDL Audio Callback ───────────────────────────────────────

static void sdl_audio(void *user, Uint8 *stream, int len) {
    SharedState *s = (SharedState *)user;
    SDL_memset(stream, 0, len);
    size_t avail = s->ring_w - s->ring_r;
    size_t copy = avail < (size_t)len ? avail : (size_t)len;
    SDL_memcpy(stream, s->ring + s->ring_r, copy);
    s->ring_r += copy;
    if (s->ring_r >= s->ring_len / 2) {
        size_t rem = s->ring_w - s->ring_r;
        memmove(s->ring, s->ring + s->ring_r, rem);
        s->ring_w = rem;
        s->ring_r = 0;
    }
}

// ─── Protocol helpers ─────────────────────────────────────────

bool VideoPlayer::isNetworkStream(const QString &path) {
    return path.contains("://");
}

void VideoPlayer::setupProtocolOpts(const QString &path, AVDictionary **dict) {
    QString proto = path.section("://", 0, 0).toLower();

    // General optimizations for network streams
    av_dict_set(dict, "probesize", "5000000", 0);
    av_dict_set(dict, "max_delay", "500000", 0);
    av_dict_set(dict, "stimeout", "5000000", 0);  // 5s socket timeout

    if (proto == "rtmp" || proto == "rtmps") {
        av_dict_set(dict, "rtmp_live", "live", 0);
        av_dict_set(dict, "rtmp_buffer", "1000000", 0);
        av_dict_set(dict, "tcp_nodelay", "1", 0);
    } else if (proto == "rtsp") {
        av_dict_set(dict, "rtsp_transport", "tcp", 0);
        av_dict_set(dict, "buffer_size", "65536", 0);
        av_dict_set(dict, "max_delay", "300000", 0);
    } else if (proto == "http" || proto == "https") {
        av_dict_set(dict, "user_agent", "FFplay-QT/1.0", 0);
        av_dict_set(dict, "seekable", "0", 0);
        av_dict_set(dict, "multiple_requests", "1", 0);
        // HLS specific
        av_dict_set(dict, "hls_live_duration", "5", 0);
        av_dict_set(dict, "analyzeduration", "5000000", 0);
    }
}

// ─── Demuxer Thread ───────────────────────────────────────────

static void *demux_worker(void *arg) {
    WorkerArg *w = (WorkerArg *)arg;
    SharedState *s = w->st;
    const volatile int *q = w->quit;
    AVPacket *pkt = av_packet_alloc();
    int retry = 0, max_retry = 3;

    while (!*q) {
        if (s->seeking) {
            s->vq.flush();
            s->aq.flush();
            SDL_Delay(5);
            continue;
        }
        int r = av_read_frame(s->fmt_ctx, pkt);
        if (r < 0) {
            av_packet_unref(pkt);
            if (s->is_live) {
                retry++;
                if (retry > max_retry) {
                    break;
                }
                SDL_Delay(100);
                continue;
            }
            SDL_Delay(10);
            continue;
        }
        retry = 0;
        if (pkt->stream_index == s->video_stream) s->vq.push(pkt, q);
        else if (pkt->stream_index == s->audio_stream) s->aq.push(pkt, q);
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    return nullptr;
}

// ─── Audio Decoder Thread ─────────────────────────────────────

static void *audio_worker(void *arg) {
    WorkerArg *w = (WorkerArg *)arg;
    SharedState *s = w->st;
    const volatile int *q = w->quit;

    AVFrame *fr = av_frame_alloc();
    AVPacket *pkt = av_packet_alloc();

    while (!*q) {
        if (s->seeking) { SDL_Delay(5); continue; }
        if (s->paused) { SDL_Delay(10); continue; }

        size_t free = s->ring_len - s->ring_w;
        if (free < MAX_AUDIO_FRAME_SIZE * 4) { SDL_Delay(1); continue; }
        if (!s->aq.pop(pkt, 1, q, &s->seeking)) continue;

        if (avcodec_send_packet(s->audio_ctx, pkt) < 0) { av_packet_unref(pkt); continue; }
        av_packet_unref(pkt);
        if (avcodec_receive_frame(s->audio_ctx, fr) < 0) continue;

        int rate = s->audio_ctx->sample_rate;
        uint64_t chl = s->audio_ctx->channel_layout;
        if (!chl) chl = av_get_default_channel_layout(s->audio_ctx->channels);

        int out_samples = (int)(fr->nb_samples / s->speed + 0.5);
        if (out_samples < 64) out_samples = fr->nb_samples;

        SwrContext *swr = swr_alloc_set_opts(nullptr, chl, AV_SAMPLE_FMT_S16, rate,
                                              chl, s->audio_ctx->sample_fmt, rate, 0, nullptr);
        if (!swr || swr_init(swr) < 0) { swr_free(&swr); av_frame_unref(fr); continue; }

        int sz = av_samples_get_buffer_size(nullptr, av_get_channel_layout_nb_channels(chl),
                                             out_samples, AV_SAMPLE_FMT_S16, 0);
        if (sz < 0) { swr_free(&swr); av_frame_unref(fr); continue; }

        uint8_t *out = (uint8_t *)av_malloc(sz);
        if (!out) { swr_free(&swr); av_frame_unref(fr); continue; }

        int conv = swr_convert(swr, &out, out_samples,
                               (const uint8_t **)fr->extended_data, fr->nb_samples);
        if (conv < 0) { av_free(out); swr_free(&swr); av_frame_unref(fr); continue; }

        int actual = av_samples_get_buffer_size(nullptr, av_get_channel_layout_nb_channels(chl),
                                                 conv, AV_SAMPLE_FMT_S16, 0);
        memcpy(s->ring + s->ring_w, out, actual);
        s->ring_w += actual;
        s->aclock += (double)fr->nb_samples / rate;

        av_free(out);
        swr_free(&swr);
        av_frame_unref(fr);
    }
    av_frame_free(&fr);
    av_packet_free(&pkt);
    return nullptr;
}

// ─── VideoPlayer ──────────────────────────────────────────────

VideoPlayer::VideoPlayer() {
    st = new SharedState;
    memset(st, 0, sizeof(*st));
    st->video_stream = st->audio_stream = -1;
    st->speed = 1.0;
}

VideoPlayer::~VideoPlayer() {
    closeWebRTC();
    stopPlayback();
    delete st;
}

bool VideoPlayer::openFile(const QString &path) {
    closeWebRTC();
    stopPlayback();

    // Detect WHEP URLs → use WebRTC path
    QString proto = path.section("://", 0, 0).toLower();
    if (proto == "whep") {
        st->is_live = 1;
        strncpy(st->protocol, "whep", sizeof(st->protocol) - 1);
        // Convert whep://host:port/path → http://host:port/path
        QString url = "http://" + path.section("://", 1);
        return openWebRTC(url);
    }

    memset(st, 0, sizeof(*st));
    st->video_stream = st->audio_stream = -1;
    st->speed = 1.0;
    speed_idx = 1;

    bool is_net = isNetworkStream(path);
    QByteArray b = path.toUtf8();

    AVDictionary *dict = nullptr;
    if (is_net) {
        setupProtocolOpts(path, &dict);
        strncpy(st->protocol, proto.toUtf8().constData(), sizeof(st->protocol) - 1);
    }

    int ret = avformat_open_input(&st->fmt_ctx, b.constData(), nullptr, &dict);
    av_dict_free(&dict);
    if (ret < 0) return false;

    if (avformat_find_stream_info(st->fmt_ctx, nullptr) < 0)
        return false;

    if (st->fmt_ctx->duration != AV_NOPTS_VALUE)
        st->total_duration = (double)st->fmt_ctx->duration / AV_TIME_BASE;

    st->is_live = (st->total_duration <= 0) ? 1 : 0;
    if (st->fmt_ctx->bit_rate > 0)
        st->bitrate = st->fmt_ctx->bit_rate;

    for (unsigned i = 0; i < st->fmt_ctx->nb_streams; i++) {
        AVCodecParameters *cp = st->fmt_ctx->streams[i]->codecpar;
        if (cp->codec_type == AVMEDIA_TYPE_VIDEO && st->video_stream < 0) {
            const AVCodec *c = avcodec_find_decoder(cp->codec_id);
            if (!c) continue;
            st->video_stream = i;
            st->video_ctx = avcodec_alloc_context3(c);
            avcodec_parameters_to_context(st->video_ctx, cp);
            avcodec_open2(st->video_ctx, c, nullptr);
            st->vw = cp->width;
            st->vh = cp->height;
            AVStream *s = st->fmt_ctx->streams[i];
            st->frame_dur = av_q2d(s->avg_frame_rate) > 0
                ? 1.0 / av_q2d(s->avg_frame_rate) : 0.04;
        } else if (cp->codec_type == AVMEDIA_TYPE_AUDIO && st->audio_stream < 0) {
            const AVCodec *c = avcodec_find_decoder(cp->codec_id);
            if (!c) continue;
            st->audio_stream = i;
            st->audio_ctx = avcodec_alloc_context3(c);
            avcodec_parameters_to_context(st->audio_ctx, cp);
            avcodec_open2(st->audio_ctx, c, nullptr);
        }
    }

    if (st->video_stream < 0) return false;

    st->ring_len = MAX_AUDIO_FRAME_SIZE * 16;
    st->ring = (uint8_t *)av_malloc(st->ring_len);

    if (st->audio_stream >= 0) {
        SDL_AudioSpec want, have;
        SDL_zero(want);
        want.freq = st->audio_ctx->sample_rate;
        want.format = AUDIO_S16SYS;
        want.channels = st->audio_ctx->channels > 0 ? st->audio_ctx->channels : 2;
        want.samples = 1024;
        want.callback = sdl_audio;
        want.userdata = st;
        st->audio_dev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
        if (st->audio_dev) SDL_PauseAudioDevice(st->audio_dev, 0);
    }

    return true;
}

void VideoPlayer::startPlayback() {
    // WebRTC mode uses its own threads, skip FFmpeg pipeline threads
    if (m_webrtc) return;

    st->quit = 0;
    st->seeking = 0;
    st->paused = 0;
    st->aclock = 0;
    st->ring_w = st->ring_r = 0;

    static WorkerArg wa{ st, &st->quit };
    pthread_create(&st->demux_id, nullptr, demux_worker, &wa);
    pthread_create(&st->audio_id, nullptr, audio_worker, &wa);
    pthread_create(&st->video_id, nullptr, video_tramp, this);
    st->running = 1;
}

void VideoPlayer::stopPlayback() {
    if (!st->running) return;
    st->quit = 1;
    pthread_cond_signal(&st->vq.cond);
    pthread_cond_signal(&st->aq.cond);

    pthread_join(st->demux_id, nullptr);
    st->vq.flush();
    st->aq.flush();
    pthread_join(st->video_id, nullptr);
    pthread_join(st->audio_id, nullptr);

    st->cleanup();
    st->running = 0;
}

void VideoPlayer::closeWebRTC() {
    if (!m_webrtc) return;
    if (st->audio_dev) {
        SDL_PauseAudioDevice(st->audio_dev, 1);
        SDL_CloseAudioDevice(st->audio_dev);
        st->audio_dev = 0;
    }
    m_webrtc->stop();
    delete m_webrtc;
    m_webrtc = nullptr;
    st->running = 0;
    st->vw = st->vh = 0;
}

bool VideoPlayer::openWebRTC(const QString &url) {
    closeWebRTC();

    memset(st, 0, sizeof(*st));
    st->video_stream = st->audio_stream = -1;
    st->speed = 1.0;
    st->is_live = 1;
    speed_idx = 1;
    strncpy(st->protocol, "whep", sizeof(st->protocol) - 1);

    // Allocate ring buffer for audio
    st->ring_len = MAX_AUDIO_FRAME_SIZE * 16;
    st->ring = (uint8_t *)av_malloc(st->ring_len);

    // Delay SDL audio device creation until we know the format from the stream
    // (we'll set it up on the first audioData callback)

    m_lastFrameTime = 0;
    m_webrtc = new WebRTCSession(this);
    QObject::connect(m_webrtc, &WebRTCSession::frameReady, this,
        [this](const QImage &img) {
            st->vw = m_webrtc->videoWidth();
            st->vh = m_webrtc->videoHeight();
            int64_t now = av_gettime_relative();
            double minInterval = st->frame_dur > 0 ? st->frame_dur : 0.033;
            if (m_lastFrameTime != 0 &&
                (now - m_lastFrameTime) < (int64_t)(minInterval * 1e6 * 0.8))
                return;
            m_lastFrameTime = now;
            emit frameReady(img);
        });
    QObject::connect(m_webrtc, &WebRTCSession::audioData, this,
        [this](const uint8_t *data, int size, int sampleRate, int channels) {
            pushAudioWebRTC(data, size, sampleRate, channels);
        });
    QObject::connect(m_webrtc, &WebRTCSession::errorOccurred, this,
        [this](const QString &msg) {
            qWarning("WebRTC error: %s", qPrintable(msg));
        });

    st->running = 1;
    return m_webrtc->startWHEP(url);
}

void VideoPlayer::pushAudioWebRTC(const uint8_t *data, int size,
                                   int sampleRate, int channels) {
    // Lazy-init SDL audio device on first audio data
    if (!st->audio_dev && st->ring) {
        SDL_AudioSpec want, have;
        SDL_zero(want);
        want.freq = sampleRate;
        want.format = AUDIO_S16SYS;
        want.channels = channels > 0 ? channels : 2;
        want.samples = 1024;
        want.callback = sdl_audio;
        want.userdata = st;
        st->audio_dev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
        if (st->audio_dev) SDL_PauseAudioDevice(st->audio_dev, 0);

        // For WebRTC we use the actual sample rate
        // Store for clock calculation (st->audio_ctx is null in this path)
        st->aclock = 0;
    }

    if (!st->audio_dev || !st->ring) return;

    // Wait for ring buffer space
    size_t free = st->ring_len - st->ring_w;
    while (free < (size_t)size && !st->quit) {
        SDL_Delay(1);
        free = st->ring_len - st->ring_w;
    }
    if (st->quit) return;

    memcpy(st->ring + st->ring_w, data, size);
    st->ring_w += size;
    st->aclock += (double)size / (sampleRate * channels * (int)sizeof(int16_t));
}

void VideoPlayer::seekTo(double secs) {
    if (!st->fmt_ctx) return;
    st->seeking = 1;
    SDL_Delay(20);

    st->vq.flush();
    st->aq.flush();

    avcodec_send_packet(st->video_ctx, nullptr);
    avcodec_flush_buffers(st->video_ctx);
    if (st->audio_ctx) {
        avcodec_send_packet(st->audio_ctx, nullptr);
        avcodec_flush_buffers(st->audio_ctx);
    }

    int64_t ts = av_rescale_q((int64_t)(secs * AV_TIME_BASE),
                               av_get_time_base_q(),
                               st->fmt_ctx->streams[st->video_stream]->time_base);
    av_seek_frame(st->fmt_ctx, st->video_stream, ts, AVSEEK_FLAG_BACKWARD);

    st->aclock = secs;
    st->ring_w = st->ring_r = 0;
    st->seeking = 0;
}

void VideoPlayer::togglePause() {
    st->paused = !st->paused;
    if (st->audio_dev) SDL_PauseAudioDevice(st->audio_dev, st->paused);
}

void VideoPlayer::cycleSpeed() {
    speed_idx = (speed_idx + 1) % 5;
    st->speed = speeds[speed_idx];
}

void *VideoPlayer::videoLoop() {
    AVFrame *fr = av_frame_alloc();
    AVPacket *pkt = av_packet_alloc();
    SwsContext *sws = nullptr;
    uint8_t *rgb = nullptr;
    uint8_t *dst[4] = {0};
    int stride[4] = {0};

    int w = st->vw, h = st->vh;
    sws = sws_getContext(w, h, st->video_ctx->pix_fmt, w, h, AV_PIX_FMT_RGB24,
                          SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (sws) {
        int sz = av_image_get_buffer_size(AV_PIX_FMT_RGB24, w, h, 1);
        rgb = (uint8_t *)av_malloc(sz);
        if (rgb) av_image_fill_arrays(dst, stride, rgb, AV_PIX_FMT_RGB24, w, h, 1);
    }

    while (!st->quit && rgb && sws) {
        if (st->seeking) { SDL_Delay(5); continue; }
        if (st->paused) { SDL_Delay(10); continue; }
        if (!st->vq.pop(pkt, 1, &st->quit, &st->seeking)) continue;

        int r = avcodec_send_packet(st->video_ctx, pkt);
        av_packet_unref(pkt);
        if (r < 0) continue;
        r = avcodec_receive_frame(st->video_ctx, fr);
        if (r == AVERROR(EAGAIN)) continue;
        if (r < 0) continue;

        double pts = (fr->pts != AV_NOPTS_VALUE)
            ? fr->pts * av_q2d(st->fmt_ctx->streams[st->video_stream]->time_base) : 0;

        double delay = st->frame_dur / st->speed;
        if (!st->is_live && st->audio_ctx) {
            double diff = pts - get_aclock(st);
            if (diff > 0.01) {
                delay += diff;
                if (delay > 0.1) delay = 0.1;
            } else if (diff < -0.01) {
                delay = 0;
            }
        }
        if (delay > 0 && delay < 1.0)
            av_usleep((int)(delay * 1e6));

        sws_scale(sws, (const uint8_t *const *)fr->data, fr->linesize,
                  0, h, dst, stride);

        QImage img(rgb, w, h, stride[0], QImage::Format_RGB888);
        emit frameReady(img.copy());

        av_frame_unref(fr);
    }

    av_free(rgb);
    sws_freeContext(sws);
    av_frame_free(&fr);
    av_packet_free(&pkt);
    return nullptr;
}
