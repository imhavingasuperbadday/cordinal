"""Open Cardinal Grove locally and share only the saved points total."""
from http.server import BaseHTTPRequestHandler, HTTPServer
import base64
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import sys
import time
import webbrowser
import zlib


class Reader:
    def __init__(self, data):
        self.data = memoryview(data)
        self.pos = 0

    def take(self, count):
        end = self.pos + count
        if end > len(self.data):
            raise ValueError("Truncated record")
        result = self.data[self.pos:end]
        self.pos = end
        return result

    def number(self, limit=(1 << 64) - 1):
        value = 0
        for shift in range(0, 70, 7):
            if self.pos == len(self.data):
                break
            byte = self.data[self.pos]
            self.pos += 1
            value |= (byte & 127) << shift
            if byte < 128:
                if value <= limit:
                    return value
                break
        raise ValueError("Invalid integer")

    def block(self):
        return self.take(self.number())

    def finish(self):
        if self.pos != len(self.data):
            raise ValueError("Trailing bytes")


def read_points(data):
    # Follow the v2 framing in librarydb.cpp. Never decode music paths or tags.
    r = Reader(data)
    if r.take(8) != b"CDLB\x02\0\0\0":
        raise ValueError("Unsupported database")
    for _ in range(r.number(len(data))):
        r.block()
    tracks = r.number(len(data) // 34)
    for _ in range(tracks * 34):
        r.number()
    for _ in range(r.number(len(data) // 4)):
        r.number()
        r.block()
        r.block()
        for _ in range(r.number(len(data))):
            r.number(tracks - 1)
    total = None
    while True:
        start = r.pos
        tag = r.number()
        if not tag:
            raise ValueError("Missing checksum")
        section = r.block()
        if tag == 12:
            if len(section) != 4 or zlib.crc32(r.data[:start]) != int.from_bytes(section, "little"):
                raise ValueError("Checksum mismatch")
            r.number(0)
            r.finish()
            return total or 0
        if tag != 2:
            continue
        p = Reader(section)
        if total is not None or p.number() != 1:
            raise ValueError("Unsupported points record")
        total = p.number(2**53 - 1)
        for _ in range(4):
            p.number()
        for _ in range(p.number(len(section) // 2)):
            p.number()
            p.number()
        for _ in range(p.number(len(section) // 4)):
            p.number(9)
            p.number()
            p.number(tracks)
            p.number()
        p.finish()


def library():
    if os.getenv("CORDINAL_DATA"):
        folder = Path(os.environ["CORDINAL_DATA"])
    elif os.name == "nt":
        folder = Path(os.environ["APPDATA"]) / "cordinal"
    else:
        folder = Path(os.getenv("XDG_DATA_HOME") or Path.home() / ".local/share") / "cordinal"
    return folder / "library.cdb"


def snapshot(path):
    # Open a fresh handle on each poll because the player replaces its saved file.
    with path.open("rb") as source:
        size = os.fstat(source.fileno()).st_size
        if size > 128 * 1024 * 1024:
            raise ValueError("Library exceeds companion limit")
        return read_points(source.read(size + 1))


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        app = self.server
        if self.headers.get("Host") != app.host:
            return self.send_error(403)
        if self.path == app.route:
            body = app.page
            mime = "text/html"
        elif self.path == app.route + "points" and self.headers.get("X-Grove") == "1":
            try:
                value = snapshot(app.path)
            except (ValueError, OSError):
                value = None
            body = json.dumps({"centi": value}).encode()
            mime = "application/json"
        else:
            return self.send_error(404)
        app.last = time.monotonic()
        self.send_response(200)
        self.send_header("Content-Type", mime + "; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Content-Security-Policy", "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; media-src data:; img-src data:; connect-src 'self' https://api.open-meteo.com; frame-ancestors 'none'")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def page():
    root = Path(__file__).resolve().parent
    html = (root / "index.html").read_text(encoding="utf-8")
    names = "base world newtree actors colors effects cycle weather light family view hud start"
    source = [(root / "three.min.js").read_text(encoding="utf-8"),
              "const song = " + (root / "env.json").read_text(encoding="utf-8")]
    for name in names.split():
        source.append((root / (name + ".js")).read_text(encoding="utf-8"))
    html = html.replace("SCRIPT_HERE", "(() => {\n" + "\n;\n".join(source) + "\n})();")
    html = html.replace("LICENSE_HERE", (root / "THREE-LICENSE.txt").read_text(encoding="utf-8"))
    for name, token in [("song", "MP3"), ("rain", "RAIN"), ("wind", "WIND")]:
        clip = (root / (name + ".mp3")).read_bytes()
        html = html.replace(token + "_HERE", base64.b64encode(clip).decode("ascii"))
    return html.encode("utf-8")


class Grove(HTTPServer):
    def get_request(self):
        sock, peer = super().get_request()
        sock.settimeout(3)
        return sock, peer

    def __init__(self, path, port=47641):
        self.page = page()
        self.route = "/" + secrets.token_urlsafe(24) + "/"
        self.path = path
        self.last = time.monotonic()
        super().__init__(("127.0.0.1", port), Handler)
        self.host = "127.0.0.1:" + str(self.server_port)
        self.url = "http://" + self.host + self.route
        self.timeout = 2


def game_browser():
    if os.name == "nt":
        for root in ("ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA"):
            if root in os.environ:
                for folder in ("Google/Chrome/Application/chrome.exe", "Microsoft/Edge/Application/msedge.exe"):
                    exe = Path(os.environ[root]) / folder
                    if exe.is_file():
                        return str(exe)
    else:
        for name in ("chromium", "google-chrome", "chromium-browser", "microsoft-edge"):
            exe = shutil.which(name)
            if exe:
                return exe
    return None


class PlayerWindow:
    """Keep the game with its owning player, like the other modeless games."""
    def __init__(self, owner):
        import ctypes
        from ctypes import wintypes as w
        self.owner = owner
        self.win = ctypes.WinDLL("user32", use_last_error=True)
        self.win.FindWindowExW.argtypes = [w.HWND, w.HWND, w.LPCWSTR, w.LPCWSTR]
        self.win.FindWindowExW.restype = w.HWND
        self.win.GetWindow.argtypes = [w.HWND, w.UINT]
        self.win.GetWindow.restype = w.HWND
        self.win.SetWindowLongPtrW.argtypes = [w.HWND, ctypes.c_int, w.HWND]
        self.win.SetWindowLongPtrW.restype = w.HWND
        self.win.IsIconic.argtypes = [w.HWND]
        self.win.ShowWindow.argtypes = [w.HWND, ctypes.c_int]
        self.win.SetForegroundWindow.argtypes = [w.HWND]
        self.win.IsWindow.argtypes = [w.HWND]
        self.win.GetWindowTextW.argtypes = [w.HWND, w.LPWSTR, ctypes.c_int]
        self.title = ctypes.create_unicode_buffer(256)
        self.hwnd = None

    def find(self, marker=None):
        handle = None
        while True:
            handle = self.win.FindWindowExW(None, handle, "Chrome_WidgetWin_1", None)
            if not handle:
                return None
            self.win.GetWindowTextW(handle, self.title, len(self.title))
            if marker and self.title.value.startswith(marker):
                return handle
            if not marker and self.win.GetWindow(handle, 4) == self.owner and "Cardinal Grove" in self.title.value:
                return handle

    def attach(self, marker):
        if not self.win.IsWindow(self.owner):
            return
        handle = self.find(marker)
        if handle:
            self.win.SetWindowLongPtrW(handle, -8, self.owner)
            if self.win.GetWindow(handle, 4) == self.owner:
                self.hwnd = handle

    def focus(self):
        handle = self.find()
        if not handle:
            return False
        if self.win.IsIconic(handle):
            self.win.ShowWindow(handle, 9)
        self.win.SetForegroundWindow(handle)
        return True


def run(path, game=False, owner=0):
    window = PlayerWindow(owner) if owner and os.name == "nt" else None
    if window and window.focus():
        return
    # Keep a stable origin for the browser save. A standalone session can also be open.
    try:
        server = Grove(path)
    except OSError as error:
        import errno
        if error.errno not in (errno.EADDRINUSE, 10048):
            raise
        server = Grove(path, 47642)
    with server:
        browser = game_browser() if game else None
        if browser:
            marker = "Cardinal Grove " + secrets.token_hex(6)
            if window:
                server.page = server.page.replace(b"<title>Cardinal Grove</title>",
                                                  b"<title>" + marker.encode() + b"</title><script>setTimeout(()=>document.title='Cardinal Grove',12000)</script>")
                server.timeout = .2
            subprocess.Popen([browser, "--app=" + server.url, "--window-size=1152,720",
                              "--no-first-run", "--no-default-browser-check"])
        elif "--no-browser" not in sys.argv:
            webbrowser.open(server.url)
        if sys.stdout:
            print("Keep this window open while playing. Press Ctrl+C to stop.")
            print(server.url, flush=True)
        try:
            while time.monotonic() - server.last < 180:
                server.handle_request()
                if window and browser:
                    if not window.hwnd:
                        window.attach(marker)
                    elif not window.win.IsWindow(window.hwnd) or not window.win.IsWindow(owner):
                        return
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "--game":
        try:
            run(Path(sys.argv[2]), True, int(sys.argv[3]))
        except OSError:
            if os.name != "nt":
                raise
            import ctypes
            ctypes.windll.user32.MessageBoxW(int(sys.argv[3]), "Close any other Grove windows and try again.",
                                            "Cardinal Grove", 0x30)
    else:
        run(library())
