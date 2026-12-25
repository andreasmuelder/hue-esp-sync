#!/usr/bin/env python3
"""Hue-Ambilight for the desktop: sends the colours of TizenAmbilight to Philips Hue lamps.

TV (TizenAmbilight) --UDP--> this computer --Hue Entertainment--> bridge --> lamps
"""
import argparse
import errno
import json
import math
import os
import signal
import socket
import ssl
import sys
import threading
import time
import urllib.error
import urllib.request
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

try:
    from mbedtls import tls
    from mbedtls.exceptions import TLSError
except ImportError:
    sys.exit("Missing package, please run:  python -m pip install python-mbedtls==2.10.1")

WEB = Path(__file__).resolve().parent.parent / "firmware/web"
FILES = {"/": ("index.html", "text/html; charset=utf-8"), "/manifest.json": ("manifest.json", "application/manifest+json"),
         **{f"/icon-{n}.png": (f"icon-{n}.png", "image/png") for n in (180, 192, 512)}}
SAVED = Path.home() / ".hue_ambilight.json"
AREA_NAME = "TV Ambilight"
RATE = 50          # packets per second to the bridge
NO_DATA = 5        # seconds without TV data before the lamps are released
REACH = 0.25       # how far a lamp looks along the picture edge (picture width = 2)
GAMMA = 2.2
ALL_BLACK = 60     # seconds of pure black before the lamps are released
DEFAULTS = {"on": True, "brightness": 1.0, "saturation": 1.0, "smoothing": 0.82,
            "offset": 0, "reverse": False}
LIMITS = {"brightness": (0.1, 2), "saturation": (0, 2.5), "smoothing": (0, 0.97)}


class HueError(Exception):
    pass


def explain(e):
    reason = getattr(e, "reason", e)
    if sys.platform == "darwin" and getattr(reason, "errno", None) == errno.EHOSTUNREACH:
        return ("Kein Weg zur Bridge. Bitte in den Systemeinstellungen unter Datenschutz & Sicherheit > "
                "Lokales Netzwerk das Programm erlauben, aus dem du startest (Terminal oder VS Code).")
    return str(e) or type(e).__name__


# ---------------------------------------------------------------- Hue Bridge

class Bridge:
    """REST access. The bridge certificate is remembered on first contact."""

    def __init__(self, ip, cert=None, key=None, clientkey=None):
        self.ip, self.key, self.clientkey = ip, key, clientkey
        host, _, port = ip.partition(":")
        self.host = host
        self.cert = cert or ssl.get_server_certificate((host, int(port or 443)), timeout=5)
        ctx = ssl.create_default_context(cadata=self.cert)
        ctx.check_hostname = False  # the certificate names the bridge id, not the IP
        ctx.verify_flags |= ssl.VERIFY_X509_PARTIAL_CHAIN
        ctx.verify_flags &= ~getattr(ssl, "VERIFY_X509_STRICT", 0)
        self.opener = urllib.request.build_opener(
            urllib.request.ProxyHandler({}), urllib.request.HTTPSHandler(context=ctx))

    def call(self, method, path, body=None):
        req = urllib.request.Request(f"https://{self.ip}{path}", method=method)
        if self.key:
            req.add_header("hue-application-key", self.key)
        if body is not None:
            req.data = json.dumps(body).encode()
            req.add_header("Content-Type", "application/json")
        try:
            with self.opener.open(req, timeout=8) as r:
                text = r.read()
                return (json.loads(text) if text.strip() else None), r.headers
        except urllib.error.HTTPError as e:
            raise HueError(f"Bridge meldet Fehler {e.code}: {e.read()[:300].decode(errors='replace')}")

    def pair(self):
        """One attempt. False means the button has not been pressed yet."""
        answer, _ = self.call("POST", "/api", {"devicetype": "hue_ambilight#pc", "generateclientkey": True})
        item = answer[0]
        if "success" in item:
            self.key, self.clientkey = item["success"]["username"], item["success"]["clientkey"]
            return True
        if item.get("error", {}).get("type") == 101:
            return False
        raise HueError(f"Koppeln fehlgeschlagen: {item.get('error', {}).get('description', item)}")

    def get(self, kind):
        return self.call("GET", f"/clip/v2/resource/{kind}")[0]["data"]

    def switch(self, area_id, action):
        self.call("PUT", f"/clip/v2/resource/entertainment_configuration/{area_id}", {"action": action})

    def lamps(self):
        """All lamps of the bridge with room and capabilities."""
        lights = {x["id"]: x for x in self.get("light")}
        ent = {x["id"]: x for x in self.get("entertainment")}
        rooms = {c["rid"]: r["metadata"]["name"] for r in self.get("room") for c in r["children"]}
        result = []
        for dev in self.get("device"):
            own = [s["rid"] for s in dev["services"]]
            light = next((lights[r] for r in own if r in lights), None)
            if light is None:
                continue
            service = next((r for r in own if r in ent and ent[r].get("renderer")), None)
            segments = (ent[service].get("segments") or {}).get("max_segments", 1) if service else 1
            result.append({"id": service or dev["id"], "device": dev["id"], "name": dev["metadata"]["name"],
                           "room": rooms.get(dev["id"], "Ohne Raum"), "sync": bool(service),
                           "color": "color" in light, "product": (dev.get("product_data") or {}).get("product_name", ""), "segments": segments})
        return sorted(result, key=lambda x: (x["room"].lower(), x["name"].lower()))

    def save_area(self, area_id, placed, segments):
        """Create or update our own entertainment area. Other areas stay untouched."""
        def locations(ends):
            out = []
            for sid, p in placed.items():
                x, z = (max(-1, min(1, p[k])) for k in "xz")
                spots = [x]
                if ends and segments.get(sid, 1) > 1:
                    spots = [max(-1, x - p["spread"]), min(1, x + p["spread"])]
                out.append({"service": {"rid": sid, "rtype": "entertainment"},
                            "positions": [{"x": sx, "y": 0.8, "z": z} for sx in spots]})
            return {"service_locations": out}

        path = "/clip/v2/resource/entertainment_configuration"
        exists = area_id in [a["id"] for a in self.get("entertainment_configuration")]
        for ends in (True, False):  # some light strips want two end points, others only one
            try:
                if exists:
                    self.call("PUT", f"{path}/{area_id}", {"locations": locations(ends)})
                    return area_id
                answer, _ = self.call("POST", path, {
                    "type": "entertainment_configuration", "metadata": {"name": AREA_NAME},
                    "configuration_type": "screen", "stream_proxy": {"mode": "auto"},
                    "locations": locations(ends)})
                return answer["data"][0]["rid"]
            except HueError:
                if not ends:
                    raise

    def channels(self, area_id):
        """{channel number: (lamp, segment)}"""
        area = next(a for a in self.get("entertainment_configuration") if a["id"] == area_id)
        return {c["channel_id"]: (c["members"][0]["service"]["rid"], c["members"][0].get("index", 0))
                for c in area["channels"] if c["members"]}

    def psk_identity(self):
        try:
            return self.call("GET", "/auth/v1")[1].get("hue-application-id") or self.key
        except HueError:
            return self.key


def reachable(ip):
    try:
        socket.create_connection((ip, 443), timeout=1).close()
        return True
    except OSError:
        return False


def find_local(target=("224.0.0.251", 5353), wait=1.5):
    """Look for bridges on the local network (mDNS). The sender of the answer is the bridge."""
    query = b"\0\0\0\0\0\1\0\0\0\0\0\0" + b"\4_hue\4_tcp\5local\0" + b"\0\x0c\0\1"
    found, end = [], time.monotonic() + wait
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        try:
            sock.sendto(query, target)
            while (left := end - time.monotonic()) > 0:
                sock.settimeout(left)
                data, (ip, _) = sock.recvfrom(4096)
                if b"_hue" in data and ip not in found:
                    found.append(ip)
        except OSError:
            pass
    return found


def find_bridges():
    local = find_local()
    if local:
        return local
    ctx = ssl.create_default_context()
    if not ctx.get_ca_certs() and Path("/etc/ssl/cert.pem").exists():
        ctx.load_verify_locations("/etc/ssl/cert.pem")  # python.org builds ship no certificates on macOS
    try:
        with urllib.request.urlopen("https://discovery.meethue.com/", timeout=8, context=ctx) as r:
            found = [b["internalipaddress"] for b in json.load(r)]
    except (OSError, ValueError, KeyError):
        return []
    return sorted(found, key=reachable, reverse=True)


class Stream:
    """Encrypted connection (DTLS) for fast colour changes."""

    def __init__(self, bridge, area_id, identity, port=2100):
        self.bridge, self.area_id, self.seq, self.sock = bridge, area_id, 0, None
        bridge.switch(area_id, "start")
        try:
            conf = tls.DTLSConfiguration(
                pre_shared_key=(identity, bytes.fromhex(bridge.clientkey)),
                ciphers=["TLS-PSK-WITH-AES-128-GCM-SHA256"], validate_certificates=False)
            raw = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            raw.settimeout(2)
            self.sock = tls.ClientContext(conf).wrap_socket(raw, server_hostname=None)
            self.sock.connect((bridge.host, port))
            end = time.monotonic() + 10
            while True:
                try:
                    self.sock.do_handshake()
                    break
                except (tls.WantReadError, tls.WantWriteError, socket.timeout):
                    if time.monotonic() > end:
                        raise HueError("Bridge antwortet nicht auf Port 2100 (UDP). Firewall oder VPN?")
        except Exception:
            self.release()
            raise

    def send(self, colors):
        msg = bytearray(b"HueStream" + bytes([2, 0, self.seq, 0, 0, 1, 0]) + self.area_id.encode())
        for channel, rgb in colors.items():
            msg.append(channel)
            for v in to_xy(rgb):
                msg += round(max(0.0, min(1.0, v)) * 65535).to_bytes(2, "big")
        self.seq = (self.seq + 1) % 256
        self.sock.send(bytes(msg))

    def release(self):
        if self.sock:
            try:
                self.sock.shutdown(socket.SHUT_RDWR)  # tell the bridge that the connection ends
            except (OSError, TLSError, tls.WantReadError, tls.WantWriteError):
                pass
            self.sock.close()
            self.sock = None
        try:
            self.bridge.switch(self.area_id, "stop")
        except (HueError, OSError):
            pass


# ---------------------------------------------------------------- picture -> lamps

def led_positions(count, offset=0, reverse=False):
    """Position of each LED on the picture edge: x left -1 .. right 1, z bottom -1 .. top 1."""
    top = round(count * 4 / 14)
    right = (count - 2 * top) // 2
    sides = [top, right, top, count - 2 * top - right]
    ring = []
    for side, n in enumerate(sides):  # clockwise from the top left
        for i in range(n):
            t = (i + 0.5) / n * 2 - 1
            ring.append([(t, 1), (1, -t), (-t, -1), (-1, t)][side])
    step = -1 if reverse else 1
    return [ring[(offset + step * i) % count] for i in range(count)]


def lamp_weights(lamp, leds):
    """Near LEDs count a lot, far ones little. Mixed too widely, red next to blue turns purple."""
    dist = [(lamp[0] - x) ** 2 + (lamp[1] - z) ** 2 for x, z in leds]
    w = [math.exp((min(dist) - d) / (2 * REACH ** 2)) for d in dist]
    total = sum(w)
    return [v / total for v in w]


def mix(weights, leds):
    """Mixes like light (linear), not with the screen values."""
    return [sum(w * (led[k] / 255) ** GAMMA for w, led in zip(weights, leds)) ** (1 / GAMMA) for k in range(3)]


def to_xy(rgb):
    """Screen colour (sRGB) as chromaticity x, y and brightness, so the bridge has nothing to guess."""
    r, g, b = (v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4 for v in rgb)
    x = 0.4124 * r + 0.3576 * g + 0.1805 * b
    y = 0.2126 * r + 0.7152 * g + 0.0722 * b
    z = 0.0193 * r + 0.1192 * g + 0.9505 * b
    total = x + y + z
    if total <= 0:
        return 0.3127, 0.3290, 0.0
    return x / total, y / total, max(rgb)


def ease(old, goal, smooth):
    """Two stages in a row: a change starts softly and ends softly."""
    first, second = old
    first = [a + (b - a) * (1 - smooth) for a, b in zip(first, goal)]
    return first, [a + (b - a) * (1 - smooth) for a, b in zip(second, first)]


def boost(rgb, saturation, brightness):
    """Colours that are too bright are limited as a whole, which keeps the hue."""
    grey = sum(rgb) / 3
    out = [max(0.0, (grey + (v - grey) * saturation) * brightness) for v in rgb]
    top = max(1.0, *out)
    return [v / top for v in out]


class Receiver:
    def __init__(self, port):
        self.leds, self.count = [], 0
        self.last = self.last_light = 0.0
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("", port))
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        while True:
            try:
                data, _ = self.sock.recvfrom(4096)
            except ConnectionResetError:
                continue
            if len(data) < 5 or data[0] != 2:  # only DRGB, the format of the TV app
                continue
            leds = [data[i:i + 3] for i in range(2, len(data) - 2, 3)]
            now = time.monotonic()
            if any(max(c) > 8 for c in leds):
                self.last_light = now
            self.leds, self.last = leds, now

    def active(self):
        now = time.monotonic()
        return bool(self.leds) and now - self.last < NO_DATA and now - self.last_light < ALL_BLACK


# ---------------------------------------------------------------- control

class App:
    def __init__(self, receiver, stream_port):
        self.lock = threading.RLock()
        self.receiver, self.stream_port = receiver, stream_port
        self.bridge = self.pending = None
        self.lamps, self.status, self.colors, self.ring = [], "Starte ...", {}, []
        self.retry_at = 0.0
        self.data = {"placed": {}, "settings": dict(DEFAULTS), "area": None}
        if SAVED.exists():
            self.data.update(json.loads(SAVED.read_text(encoding="utf-8")))
        self.data["settings"] = {**DEFAULTS, **self.data["settings"]}
        self.dirty = True  # the area on the bridge may not match the selection

    def save(self):
        tmp = SAVED.with_suffix(".tmp")
        tmp.write_text(json.dumps(self.data), encoding="utf-8")
        if os.name != "nt":
            tmp.chmod(0o600)
        tmp.replace(SAVED)

    # --- calls from the web interface

    def connect_saved(self):
        d = self.data
        if d.get("key"):
            bridge = Bridge(d["ip"], d["cert"], d["key"], d["clientkey"])
            lamps = bridge.lamps()
            with self.lock:
                self.bridge, self.lamps = bridge, lamps

    def keep_connecting(self):
        """Connect the saved bridge even when nobody opens the web interface."""
        while self.bridge is None:
            try:
                self.setup()
            except HueError as e:
                print(e, flush=True)
            time.sleep(5)

    def setup(self, _=None):
        if self.bridge is None and self.data.get("key"):
            try:
                self.connect_saved()
            except (HueError, OSError, LookupError) as e:
                raise HueError(f"Bridge {self.data['ip']} ist nicht erreichbar: {explain(e)}")
        with self.lock:
            return {"paired": self.bridge is not None, "ip": self.data.get("ip"), "lamps": self.lamps,
                    "placed": self.data["placed"], "settings": self.data["settings"]}

    def find(self, _):
        return {"bridges": find_bridges()}

    def pair(self, body):
        ip = str(body["ip"]).strip()
        if self.pending is None or self.pending.ip != ip:
            self.pending = Bridge(ip)
        if not self.pending.pair():
            return {"paired": False}
        bridge, self.pending = self.pending, None
        lamps = bridge.lamps()
        with self.lock:
            if self.data.get("ip") != ip:
                self.data.update(area=None)
            self.data.update(ip=ip, cert=bridge.cert, key=bridge.key, clientkey=bridge.clientkey)
            self.bridge, self.lamps, self.dirty = bridge, lamps, True
            self.suggest_play_bars()
            self.save()
        return {"paired": True}

    def suggest_play_bars(self):
        """Exactly two Play bars and nothing placed yet: put them left and right below the TV."""
        bars = [x for x in self.lamps if x["sync"] and x["segments"] == 1
                and "play" in (x["name"] + x["product"]).lower()]
        if len(bars) != 2 or self.data["placed"]:
            return
        bars.sort(key=lambda x: any(w in x["name"].lower() for w in ("rechts", "right")))
        for bar, x in zip(bars, (-0.7, 0.7)):
            self.data["placed"][bar["id"]] = {"x": x, "z": -1.35, "brightness": 1.0, "spread": 0.8}

    def refresh(self, _):
        self.lamps = self.bridge.lamps()
        return self.setup()

    def place(self, body):
        with self.lock:
            sid, placed = body["id"], self.data["placed"]
            if body.get("remove"):
                self.dirty |= placed.pop(sid, None) is not None
            else:
                if not any(x["id"] == sid and x["sync"] for x in self.lamps):
                    raise HueError("Diese Lampe kann nicht synchronisiert werden.")
                old = placed.get(sid)
                self.dirty |= old is None
                new = dict(old or {"x": 0, "z": 0, "brightness": 1.0, "spread": 0.8})
                for k, low, high in (("x", -2.2, 2.2), ("z", -2, 2), ("brightness", 0, 1.5), ("spread", 0, 1.5)):
                    if k in body:
                        new[k] = max(low, min(high, float(body[k])))
                placed[sid] = new
            self.retry_at = 0
            self.save()
        return {"ok": True}

    def settings(self, body):
        with self.lock:
            s = self.data["settings"]
            for k in ("on", "reverse"):
                if k in body:
                    s[k] = bool(body[k])
            for k, (low, high) in LIMITS.items():
                if k in body:
                    s[k] = max(low, min(high, float(body[k])))
            if "offset" in body:
                s["offset"] = int(body["offset"])
            self.retry_at = 0
            self.save()
        return {"ok": True}

    def blink(self, body):
        lamp = next((x for x in self.lamps if x["id"] == body["id"]), None)
        if lamp:
            self.bridge.call("PUT", f"/clip/v2/resource/device/{lamp['device']}",
                             {"identify": {"action": "identify"}})
        return {"ok": True}

    def state(self, _=None):
        return {"status": self.status, "leds": self.ring, "lamps": self.colors}

    # --- colour loop

    def open_stream(self):
        with self.lock:
            known = {x["id"] for x in self.lamps}
            placed = {k: dict(v) for k, v in self.data["placed"].items() if k in known}
            area, dirty, self.dirty = self.data["area"], self.dirty, False
        if dirty:
            try:
                area = self.bridge.save_area(area, placed, {x["id"]: x["segments"] for x in self.lamps})
            except BaseException:
                self.dirty = True
                raise
            with self.lock:
                self.data["area"] = area
                self.save()
        try:
            channels = self.bridge.channels(area)
        except StopIteration:  # the area was deleted in the Hue app
            self.dirty = True
            raise HueError("Bereich fehlt auf der Bridge, wird neu angelegt.")
        return Stream(self.bridge, area, self.bridge.psk_identity(), self.stream_port), channels

    def run(self):
        stream, channels, current, layout, leds_at, fails = None, {}, {}, None, [], 0
        try:
            while True:
                begin = time.monotonic()
                with self.lock:
                    s = dict(self.data["settings"])
                    placed = {k: dict(v) for k, v in self.data["placed"].items()}
                    dirty = self.dirty
                leds, active = self.receiver.leds, self.receiver.active()
                if leds and layout != (len(leds), s["offset"], s["reverse"]):
                    layout = (len(leds), s["offset"], s["reverse"])
                    leds_at = led_positions(len(leds), s["offset"], s["reverse"])
                self.ring = [[x, z, *c] for (x, z), c in zip(leds_at, leds)] if active else []

                want = bool(self.bridge and s["on"] and placed and active)
                if stream and (not want or dirty):
                    stream.release()
                    stream, current, self.colors = None, {}, {}
                if not want:
                    self.status = ("Bridge noch nicht verbunden." if not self.bridge
                                   else "Pausiert." if not s["on"]
                                   else "Zieh eine Lampe an ihren Platz." if not placed
                                   else "Warte auf Farben vom Fernseher.")
                    time.sleep(0.1)
                    continue
                if stream is None:
                    if begin < self.retry_at:
                        time.sleep(0.1)
                        continue
                    self.status = "Verbinde Lampen ..."
                    try:
                        stream, channels = self.open_stream()
                    except (HueError, OSError, TLSError, LookupError) as e:
                        fails += 1  # right after switching, the bridge is sometimes not ready yet
                        if fails > 2:
                            self.status = f"Fehler: {explain(e)}"
                            print(self.status, flush=True)
                        self.retry_at = time.monotonic() + (1 if fails < 3 else 5)
                        continue
                    self.status, fails = "Lampen folgen dem Bild.", 0

                count = {}
                for sid, _ in channels.values():
                    count[sid] = count.get(sid, 0) + 1
                view = {}
                for c, (sid, index) in channels.items():
                    p = placed.get(sid)
                    if p is None:
                        continue
                    x = p["x"]
                    if count[sid] > 1:  # light strip: spread the segments from left to right
                        x += p["spread"] * (index / (count[sid] - 1) * 2 - 1)
                    w = lamp_weights((x, p["z"]), leds_at)
                    goal = boost(mix(w, leds), s["saturation"], s["brightness"] * p["brightness"])
                    current[c] = ease(current.get(c, ([0.0] * 3, [0.0] * 3)), goal, s["smoothing"])
                    view.setdefault(sid, []).append([round(v * 255) for v in current[c][1]])
                try:
                    stream.send({c: steps[1] for c, steps in current.items()})
                except (OSError, TLSError, tls.WantReadError, tls.WantWriteError) as e:
                    print(f"Connection lost ({e}), reconnecting.", flush=True)
                    stream.release()
                    stream, self.retry_at = None, time.monotonic() + 1
                    continue
                self.colors = view
                time.sleep(max(0, 1 / RATE - (time.monotonic() - begin)))
        finally:
            if stream:
                stream.release()


# ---------------------------------------------------------------- web interface

def start_web(port, app):
    hosts = {f"localhost:{port}", f"127.0.0.1:{port}"}

    class Handler(BaseHTTPRequestHandler):
        def reply(self, code, body, kind="application/json"):
            self.send_response(code)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def answer(self, action, body=None):
            try:
                self.reply(200, json.dumps(action(body)).encode())
            except (HueError, OSError, ValueError, KeyError, TypeError) as e:
                self.reply(400, json.dumps({"error": explain(e)}).encode())

        def do_GET(self):
            if self.headers.get("Host") not in hosts:
                self.reply(403, b"{}")
            elif self.path in FILES:
                name, kind = FILES[self.path]
                self.reply(200, (WEB / name).read_bytes(), kind)
            elif self.path in ("/state", "/setup"):
                self.answer(getattr(app, self.path[1:]))
            else:
                self.reply(404, b"{}")

        def do_POST(self):
            # check host and content type, so other web sites cannot switch anything
            body = self.rfile.read(min(int(self.headers.get("Content-Length") or 0), 65536))
            if self.headers.get("Host") not in hosts or self.headers.get("Content-Type") != "application/json":
                self.reply(403, b"{}")
            elif self.path in ("/find", "/pair", "/refresh", "/place", "/settings", "/blink"):
                self.answer(lambda _: getattr(app, self.path[1:])(json.loads(body or b"{}")))
            else:
                self.reply(404, b"{}")

        def log_message(self, *args):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()


def main():
    p = argparse.ArgumentParser(description="Sends the colours of the TV to Hue lamps.")
    p.add_argument("--reset", action="store_true", help="forget everything and set up again")
    p.add_argument("--web", type=int, default=8080, help="port of the web interface")
    p.add_argument("--no-browser", action="store_true", help="do not open the browser")
    p.add_argument("--udp", type=int, default=21324, help=argparse.SUPPRESS)
    p.add_argument("--stream-port", type=int, default=2100, help=argparse.SUPPRESS)
    args = p.parse_args()
    if args.reset and SAVED.exists():
        SAVED.unlink()
    try:
        app = App(Receiver(args.udp), args.stream_port)
        start_web(args.web, app)
    except OSError as e:
        sys.exit(f"Port in use ({e}). Is another instance still running?")
    url = f"http://localhost:{args.web}"
    print(f"Web interface: {url}\nStop with Ctrl+C", flush=True)
    if not args.no_browser:
        webbrowser.open(url)
    threading.Thread(target=app.keep_connecting, daemon=True).start()
    for name in ("SIGTERM", "SIGHUP"):  # release the lamps when the window is closed, too
        if hasattr(signal, name):
            signal.signal(getattr(signal, name), signal.default_int_handler)
    try:
        app.run()
    except KeyboardInterrupt:
        print("\nStopped.")


if __name__ == "__main__":
    main()
