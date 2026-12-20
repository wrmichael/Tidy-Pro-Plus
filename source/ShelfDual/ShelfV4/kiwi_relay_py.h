// kiwi-relay.py embedded for download from /websdr (generated from shelf-relay/kiwi-relay.py)
#pragma once
static const char KIWI_RELAY_PY[] = R"KIWI(#!/usr/bin/env python3
"""KiwiSDR -> Shelf relay. Run on a PC on the same Wi-Fi as The Shelf.

One personal KiwiSDR connection (identified as the --user callsign, default
AC9HP), audio re-served as a WAV stream on the LAN for The Shelf speaker.
Respect the receiver owner's slot/time limits: one session, Stop frees it.
WebSDR is NOT supported: its author has not sanctioned third-party clients.

  python kiwi-relay.py            # listens on 0.0.0.0:8766
Shelf: set PC IP + Kiwi host at http://<shelf>/websdr, then Radio -> KiwiSDR.
Endpoints: /kiwi.wav?host=&port=8073&freq=7100&mode=lsb&bw=2400&user=AC9HP
           /tune?freq=&mode=&bw=   /status   /stop
Stdlib only. KiwiSDR SND protocol: ws://host:port/<ts>/SND, SET commands,
binary SND frames (10-byte header + s16le PCM at 12 kHz with compression=0).
"""
import argparse, base64, hashlib, os, socket, struct, subprocess, sys, tempfile, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

MODES = {  # mode -> (low, high) as fraction of bw around carrier (kiwiclient defaults)
    "am": (-0.5, 0.5), "lsb": (-1.0, -0.125), "usb": (0.125, 1.0), "cw": (0.125, 0.3),
}
# IMA ADPCM (KiwiSDR compressed SND frames, flag 0x10) - tables per kiwiclient
_STEP=(7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767)
_IDX=(-1,-1,-1,-1,2,4,6,8,-1,-1,-1,-1,2,4,6,8)
class Adpcm:
    def __init__(self): self.index=0; self.prev=0
    def _one(self,code):
        step=_STEP[self.index]; self.index=max(0,min(len(_STEP)-1,self.index+_IDX[code]))
        d=step>>3
        if code&1: d+=step>>2
        if code&2: d+=step>>1
        if code&4: d+=step
        if code&8: d=-d
        self.prev=max(-32768,min(32767,self.prev+d)); return self.prev
    def decode(self,data):
        out=bytearray()
        for b in data:
            out+=struct.pack("<hh",self._one(b&15),self._one(b>>4))
        return bytes(out)

class Kiwi:
    def __init__(self):
        self.sock = None; self.lock = threading.Lock()
        self.host = ""; self.freq = 0; self.mode = ""; self.bw = 0
        self.rssi = None; self.err = ""; self.clients = 0
        self.cond = threading.Condition(); self.buf = bytearray(); self.gen = 0; self.adpcm = Adpcm(); self.rate = 12000

    def _ws_connect(self, host, port):
        s = socket.create_connection((host, port), timeout=10)
        key = base64.b64encode(os.urandom(16)).decode()
        path = f"/{int(time.time()*1000)}/SND"
        s.sendall((f"GET {path} HTTP/1.1\r\nHost: {host}:{port}\r\nUpgrade: websocket\r\n"
                   f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n"
                   f"User-Agent: ShelfKiwiRelay/1.0 (personal, AC9HP)\r\n\r\n").encode())
        resp = b""
        while b"\r\n\r\n" not in resp:
            chunk = s.recv(4096)
            if not chunk: raise IOError("KiwiSDR closed during handshake")
            resp += chunk
        if b" 101" not in resp.split(b"\r\n")[0]:
            raise IOError("KiwiSDR refused websocket: " + resp.split(b"\r\n")[0].decode(errors="replace"))
        s.settimeout(30)
        return s

    def _send(self, text):
        data = text.encode(); mask = os.urandom(4)
        hdr = bytearray([0x81])
        if len(data) < 126: hdr.append(0x80 | len(data))
        elif len(data) < 65536: hdr.append(0x80 | 126); hdr += struct.pack(">H", len(data))
        else: hdr.append(0x80 | 127); hdr += struct.pack(">Q", len(data))
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
        self.sock.sendall(bytes(hdr) + mask + masked)

    def _frames(self):
        buf = b""
        while True:
            while len(buf) < 2:
                chunk = self.sock.recv(65536)
                if not chunk: return
                buf += chunk
            op = buf[0] & 0x0F; ln = buf[1] & 0x7F; at = 2
            if ln == 126:
                while len(buf) < at + 2: buf += self.sock.recv(65536)
                ln = struct.unpack(">H", buf[at:at+2])[0]; at += 2
            elif ln == 127:
                while len(buf) < at + 8: buf += self.sock.recv(65536)
                ln = struct.unpack(">Q", buf[at:at+8])[0]; at += 8
            while len(buf) < at + ln:
                chunk = self.sock.recv(65536)
                if not chunk: return
                buf += chunk
            payload, buf = buf[at:at+ln], buf[at+ln:]
            if op == 8: return
            if op == 9: continue
            yield payload

    def tune_cmd(self, freq, mode, bw):
        lo_f, hi_f = MODES.get(mode, MODES["am"])
        return (f"SET mod={mode} low_cut={int(bw*lo_f)} high_cut={int(bw*hi_f)} freq={freq:.3f}")

    def start(self, host, port, freq, mode, bw, user, password=""):
        with self.lock:
            self.stop_locked()
            self.sock = self._ws_connect(host, port)
            self.host, self.freq, self.mode, self.bw = host, freq, mode, bw
            self.err = ""; self.gen += 1; gen = self.gen
            self._send(f"SET auth t=kiwi p={password}")
            self._send(f"SET ident_user={user}")
            self._send("SET compression=0")
            self._send(self.tune_cmd(freq, mode, bw))
            self._send("SET agc=1 hang=0 thresh=-100 slope=6 decay=1000 manGain=50")
            self._send("SET squelch=0 max=0")
            threading.Thread(target=self._pump, args=(gen,), daemon=True).start()
            threading.Thread(target=self._keepalive, args=(gen,), daemon=True).start()

    def _keepalive(self, gen):
        while gen == self.gen and self.sock:
            time.sleep(5)
            try:
                with self.lock:
                    if gen == self.gen and self.sock: self._send("SET keepalive")
            except Exception:
                return

    def _pump(self, gen):
        try:
            for payload in self._frames():
                if gen != self.gen: return
                if payload[:3] == b"SND" and len(payload) > 10:
                    flags = payload[3]
                    self.rssi = 0.1 * struct.unpack(">H", payload[8:10])[0] - 127
                    data = payload[10:]
                    if flags & 0x10:      # compressed: IMA ADPCM nibbles
                        data = self.adpcm.decode(data)
                    else:                 # uncompressed PCM is BIG-endian on the wire
                        ba = bytearray(data[:len(data)//2*2]); ba[0::2], ba[1::2] = ba[1::2], ba[0::2]; data = bytes(ba)
                    with self.cond:
                        self.buf += data
                        if len(self.buf) > 12000 * 2 * 4: del self.buf[:len(self.buf) - 12000 * 2 * 2]
                        self.cond.notify_all()
                elif payload[:3] == b"MSG":
                    msg = payload[4:].decode(errors="replace") if len(payload) > 4 else ""
                    for pair in msg.split(" "):
                        if pair.startswith("audio_rate="):
                            try:
                                with self.lock: self._send(f"SET AR OK in={int(float(pair[11:]))} out=44100")
                            except Exception: pass
                        elif pair.startswith("sample_rate="):
                            try: self.rate = int(float(pair[12:]))
                            except Exception: pass
                        elif pair.startswith("audio_adpcm_state="):
                            try:
                                i, p = pair[18:].split(","); self.adpcm.index, self.adpcm.prev = int(i), int(p)
                            except Exception: pass
                    if "too_busy" in msg or "password" in msg or "time_limit" in msg:
                        self.err = msg.strip()
                        print("KiwiSDR:", msg.strip(), flush=True)
        except Exception as e:
            if gen == self.gen: self.err = str(e); print("KiwiSDR pump:", e, flush=True)

    def tune(self, freq, mode, bw):
        with self.lock:
            if not self.sock: raise IOError("no KiwiSDR session; Play first")
            self.freq, self.mode, self.bw = freq, mode, bw
            self._send(self.tune_cmd(freq, mode, bw))

    def stop_locked(self):
        self.gen += 1
        if self.sock:
            try: self.sock.close()
            except Exception: pass
            self.sock = None
        with self.cond:
            self.buf.clear(); self.cond.notify_all()

    def stop(self):
        with self.lock: self.stop_locked()

KIWI = Kiwi()

def wav_header(rate=12000):
    return (b"RIFF" + struct.pack("<I", 0xFFFFFFFF) + b"WAVEfmt " +
            struct.pack("<IHHIIHH", 16, 1, 1, rate, rate * 2, 2, 16) +
            b"data" + struct.pack("<I", 0xFFFFFFFF))

def tts_wav(text):
    """Read-aloud for the Gutenberg reader: Windows SAPI, else espeak. None if neither."""
    with tempfile.TemporaryDirectory() as d:
        txt = os.path.join(d, "t.txt"); out = os.path.join(d, "t.wav")
        open(txt, "w", encoding="utf-8").write(text)
        if sys.platform.startswith("win"):
            ps = ("Add-Type -AssemblyName System.Speech; "
                  "$s = New-Object System.Speech.Synthesis.SpeechSynthesizer; "
                  f"$s.SetOutputToWaveFile('{out}'); "
                  f"$s.Speak([IO.File]::ReadAllText('{txt}')); $s.Dispose()")
            r = subprocess.run(["powershell", "-NoProfile", "-Command", ps],
                               capture_output=True, timeout=120)
        else:
            r = subprocess.run(["espeak", "-f", txt, "-w", out],
                               capture_output=True, timeout=120)
        if r.returncode == 0 and os.path.exists(out):
            return open(out, "rb").read()
    return None

class H(BaseHTTPRequestHandler):
    def log_message(self, fmt, *a): print(self.address_string(), fmt % a, flush=True)
    def _q(self): return {k: v[0] for k, v in parse_qs(urlparse(self.path).query).items()}
    def _send(self, code, data, ctype="text/plain"):
        self.send_response(code); self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data))); self.end_headers()
        self.wfile.write(data)
    def do_GET(self):
        path = urlparse(self.path).path; q = self._q()
        try:
            if path == "/status":
                return self._send(200, (f"host={KIWI.host} freq={KIWI.freq} mode={KIWI.mode} "
                                        f"bw={KIWI.bw} rssi={KIWI.rssi} err={KIWI.err}\n").encode())
            if path == "/stop":
                KIWI.stop(); return self._send(200, b"stopped\n")
            if path == "/tune":
                KIWI.tune(float(q.get("freq", KIWI.freq)), q.get("mode", KIWI.mode or "am"),
                          int(float(q.get("bw", KIWI.bw or 2400))))
                return self._send(200, b"tuned\n")
            if path == "/kiwi.wav":
                host = q.get("host", ""); 
                if not host: return self._send(400, b"host required\n")
                KIWI.start(host, int(q.get("port", 8073)), float(q.get("freq", 7100)),
                           q.get("mode", "lsb"), int(float(q.get("bw", 2400))),
                           q.get("user", "AC9HP"), q.get("password", ""))
                self.send_response(200); self.send_header("Content-Type", "audio/wav")
                self.end_headers(); self.wfile.write(wav_header())
                gen = KIWI.gen; pos = 0
                while gen == KIWI.gen:
                    with KIWI.cond:
                        if not KIWI.cond.wait_for(lambda: len(KIWI.buf) > 0 or gen != KIWI.gen, timeout=10):
                            continue
                        data = bytes(KIWI.buf); KIWI.buf.clear()
                    if data: self.wfile.write(data)
                return
            if path == "/tts.wav":
                text = q.get("text", "")[:2000]
                if not text: return self._send(400, b"text required\n")
                wav = tts_wav(text)
                if wav is None:
                    return self._send(501, b"TTS unavailable on this PC (Windows SAPI or espeak needed)\n")
                return self._send(200, wav, "audio/wav")
            return self._send(404, b"kiwi-relay: /kiwi.wav /tune /status /stop /tts.wav\n")
        except (BrokenPipeError, ConnectionResetError):
            KIWI.stop()
        except Exception as e:
            try: self._send(502, f"KiwiSDR relay error: {e}\n".encode())
            except Exception: pass

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8766)
    ap.add_argument("--bind", default="0.0.0.0")
    a = ap.parse_args()
    print(f"KiwiSDR relay http://{a.bind}:{a.port}/  (Shelf /websdr: set this PC's LAN IP)")
    print("One personal session, identified as AC9HP. Ctrl+C to stop.")
    ThreadingHTTPServer((a.bind, a.port), H).serve_forever()
)KIWI";
