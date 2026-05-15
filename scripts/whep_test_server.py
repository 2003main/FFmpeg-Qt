#!/usr/bin/env python3
"""Minimal WHEP test server for ffplay-qt.

Usage:
    python3 whep_test_server.py [port]
"""

import sys, os, uuid, time, json, socket, select, struct, threading
from http.server import HTTPServer, BaseHTTPRequestHandler

import gi
gi.require_version('Gst', '1.0')
gi.require_version('GstWebRTC', '1.0')
gi.require_version('GstSdp', '1.0')
from gi.repository import Gst, GstWebRTC, GstSdp, GLib

Gst.init(None)

sessions_lock = threading.Lock()
sessions = {}
whip_sessions_lock = threading.Lock()
whip_sessions = {}


def make_session(session_id):
    pipeline = Gst.Pipeline.new('send')
    webrtc = Gst.ElementFactory.make('webrtcbin', 'webrtc')
    webrtc.set_property('bundle-policy', 'max-bundle')
    webrtc.set_property('stun-server', 'stun://stun.l.google.com:19302')

    # Video
    vs = Gst.ElementFactory.make('videotestsrc', None)
    vs.set_property('is-live', True)
    ve = Gst.ElementFactory.make('vp8enc', None)
    ve.set_property('deadline', 1)
    vp = Gst.ElementFactory.make('rtpvp8pay', None)
    vq = Gst.ElementFactory.make('queue', None)

    # Audio
    a_src = Gst.ElementFactory.make('audiotestsrc', None)
    a_src.set_property('is-live', True)
    ae = Gst.ElementFactory.make('opusenc', None)
    ap = Gst.ElementFactory.make('rtpopuspay', None)
    aq = Gst.ElementFactory.make('queue', None)

    for e in [vs, ve, vp, vq, a_src, ae, ap, aq, webrtc]:
        if not e:
            raise RuntimeError("Failed to create element")
        pipeline.add(e)

    # Link video
    vs.link(ve); ve.link(vp); vp.link(vq)
    vq.get_static_pad('src').link(webrtc.get_request_pad('sink_%u'))

    # Link audio
    a_src.link(ae); ae.link(ap); ap.link(aq)
    aq.get_static_pad('src').link(webrtc.get_request_pad('sink_%u'))

    result = {'sdp': None}

    def on_neg(webrtc_elem):
        print(f"[{session_id}] Negotiation needed")
        def on_offer_created(*args):
            promise = args[0]
            reply = promise.get_reply()
            offer = reply.get_value('offer')
            # Extract SDP text immediately (do NOT defer to nested callback)
            sdp_text = offer.sdp.as_text()
            result['sdp'] = sdp_text
            print(f"[{session_id}] Offer created ({len(sdp_text)} bytes)")
            # Set local description (fire-and-forget, no need to wait)
            p2 = Gst.Promise.new_with_change_func(lambda *a: None)
            webrtc.emit('set-local-description', offer, p2)
        prom = Gst.Promise.new_with_change_func(on_offer_created)
        webrtc_elem.emit('create-offer', None, prom)

    def on_ice(webrtc_elem, mline, cand):
        pass

    webrtc.connect('on-negotiation-needed', on_neg)
    webrtc.connect('on-ice-candidate', on_ice)

    pipeline.set_state(Gst.State.PLAYING)
    bus = pipeline.get_bus()

    deadline = time.time() + 15
    while result['sdp'] is None and time.time() < deadline:
        msg = bus.timed_pop_filtered(
            100 * Gst.MSECOND,
            Gst.MessageType.ERROR | Gst.MessageType.WARNING |
            Gst.MessageType.STATE_CHANGED)
        if msg and msg.type == Gst.MessageType.ERROR:
            err, dbg = msg.parse_error()
            pipeline.set_state(Gst.State.NULL)
            raise RuntimeError(f"GStreamer: {err.message}")

    if result['sdp'] is None:
        pipeline.set_state(Gst.State.NULL)
        raise RuntimeError("Timeout creating SDP offer")

    return pipeline, webrtc, result['sdp']


def make_whip_session(session_id, offer_sdp_text):
    """Create a WHIP receiving session from a client's SDP offer."""
    pipeline = Gst.Pipeline.new('whip-recv')
    webrtc = Gst.ElementFactory.make('webrtcbin', 'webrtc')
    webrtc.set_property('bundle-policy', 'max-bundle')
    webrtc.set_property('stun-server', 'stun://stun.l.google.com:19302')

    pipeline.add(webrtc)

    # Set the remote offer
    ret, sdp_msg = GstSdp.SDPMessage.new_from_text(offer_sdp_text)
    if ret != GstSdp.SDPResultType.OK:
        raise RuntimeError("Failed to parse SDP offer")
    offer = GstWebRTC.WebRTCSessionDescription.new(
        GstWebRTC.WebRTCSDPType.OFFER, sdp_msg)
    prom = Gst.Promise.new()
    webrtc.emit('set-remote-description', offer, prom)
    prom.wait()

    # Add fakesink for incoming streams (we don't need to display them)
    # The webrtcbin will negotiate and receive media automatically

    result = {'answer_sdp': None}

    def on_answer_created(promise):
        reply = promise.get_reply()
        answer = reply.get_value('answer')
        sdp_text = answer.sdp.as_text()
        result['answer_sdp'] = sdp_text
        print(f"[{session_id}] Answer created ({len(sdp_text)} bytes)")
        p2 = Gst.Promise.new_with_change_func(lambda *a: None)
        webrtc.emit('set-local-description', answer, p2)

    def on_ice(webrtc_elem, mline, cand):
        print(f"[{session_id}] ICE candidate: mline={mline}")

    # Connect pad-added to route incoming streams to fakesink
    def on_pad_added(webrtc_elem, pad):
        name = pad.get_name()
        print(f"[{session_id}] Incoming pad: {name}")
        caps = pad.get_current_caps()
        if caps:
            s = caps.get_structure(0)
            media = s.get_string('media') if s.has_field('media') else None
            print(f"[{session_id}]   media={media}")
        # Link to fakesink for now
        sink = Gst.ElementFactory.make('fakesink', None)
        pipeline.add(sink)
        sink.sync_state_with_parent()
        pad.link(sink.get_static_pad('sink'))

    webrtc.connect('on-ice-candidate', on_ice)
    webrtc.connect('pad-added', on_pad_added)

    pipeline.set_state(Gst.State.PLAYING)

    # Create answer
    prom2 = Gst.Promise.new_with_change_func(on_answer_created)
    webrtc.emit('create-answer', None, prom2)

    deadline = time.time() + 15
    while result['answer_sdp'] is None and time.time() < deadline:
        msg = pipeline.get_bus().timed_pop_filtered(
            100 * Gst.MSECOND,
            Gst.MessageType.ERROR | Gst.MessageType.WARNING)
        if msg and msg.type == Gst.MessageType.ERROR:
            err, dbg = msg.parse_error()
            pipeline.set_state(Gst.State.NULL)
            raise RuntimeError(f"GStreamer: {err.message}")

    if result['answer_sdp'] is None:
        pipeline.set_state(Gst.State.NULL)
        raise RuntimeError("Timeout creating answer")

    return pipeline, webrtc, result['answer_sdp']


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        if self.path == '/whep':
            sid = uuid.uuid4().hex[:12]
            try:
                pipe, webrtc, sdp = make_session(sid)
                with sessions_lock:
                    sessions[sid] = {
                        'pipeline': pipe, 'webrtc': webrtc,
                        'sdp': sdp, 'created': time.time()
                    }
                body = sdp.encode()
                self.send_response(200)
                self.send_header('Content-Type', 'application/sdp')
                self.send_header('Location', f'/whep/{sid}')
                self.send_header('Access-Control-Allow-Origin', '*')
                self.send_header('Access-Control-Expose-Headers', 'Location')
                self.end_headers()
                self.wfile.write(body)
                print(f"[HTTP] GET /whep -> {sid} ({len(body)} bytes)")
            except RuntimeError as e:
                self.send_error(500, str(e))
        else:
            self.send_error(404)

    def do_POST(self):
        if self.path == '/whip':
            cl = int(self.headers.get('Content-Length', 0))
            body = self.rfile.read(cl)
            offer_text = body.decode('utf-8')
            sid = uuid.uuid4().hex[:12]
            print(f"[HTTP] POST /whip -> {sid} ({len(offer_text)} bytes)")
            try:
                pipe, webrtc, answer_sdp = make_whip_session(sid, offer_text)
                with whip_sessions_lock:
                    whip_sessions[sid] = {
                        'pipeline': pipe, 'webrtc': webrtc,
                        'created': time.time()
                    }
                body = answer_sdp.encode()
                self.send_response(201)
                self.send_header('Content-Type', 'application/sdp')
                self.send_header('Location', f'/whip/{sid}')
                self.send_header('Access-Control-Allow-Origin', '*')
                self.send_header('Access-Control-Expose-Headers', 'Location')
                self.end_headers()
                self.wfile.write(body)
                print(f"[HTTP] POST /whip -> answer sent ({len(body)} bytes)")
            except RuntimeError as e:
                self.send_error(500, str(e))
        else:
            self.send_error(404)

    def do_PATCH(self):
        if self.path.startswith('/whep/'):
            sid = self.path.split('/')[-1]
            with sessions_lock:
                s = sessions.get(sid)
            if not s:
                self.send_error(404)
                return
            cl = int(self.headers.get('Content-Length', 0))
            body = self.rfile.read(cl)
            sdp_text = body.decode('utf-8')
            ret, sdp_msg = GstSdp.SDPMessage.new_from_text(sdp_text)
            if ret != GstSdp.SDPResultType.OK:
                self.send_error(400, 'Bad SDP')
                return
            answer = GstWebRTC.WebRTCSessionDescription.new(
                GstWebRTC.WebRTCSDPType.ANSWER, sdp_msg)
            prom = Gst.Promise.new()
            s['webrtc'].emit('set-remote-description', answer, prom)
            prom.wait()
            self.send_response(204)
            self.send_header('Access-Control-Allow-Origin', '*')
            self.end_headers()
            print(f"[HTTP] PATCH {self.path} -> answer set")
        else:
            self.send_error(404)

    def do_OPTIONS(self):
        self.send_response(204)
        self.send_header('Access-Control-Allow-Origin', '*')
        self.send_header('Access-Control-Allow-Methods',
                         'GET, POST, PATCH, OPTIONS')
        self.send_header('Access-Control-Allow-Headers', '*')
        self.end_headers()


if __name__ == '__main__':
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8080
    server = HTTPServer(('0.0.0.0', port), Handler)
    print(f"WHEP: http://localhost:{port}/whep")
    print(f"WHIP: http://localhost:{port}/whip")
    print(f"Open in ffplay-qt URL bar:")
    print(f"  Play stream:  whep://localhost:{port}/whep")
    print(f"  Push stream:  whip://localhost:{port}/whip")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nShutdown")
        for s in list(sessions.values()):
            s['pipeline'].set_state(Gst.State.NULL)
        for s in list(whip_sessions.values()):
            s['pipeline'].set_state(Gst.State.NULL)
        server.server_close()
