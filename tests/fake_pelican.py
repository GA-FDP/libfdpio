#!/usr/bin/env python3
"""A one-port Pelican federation for libfdpio's tests: discovery, director, origin.

Namespace /ns is served from a temp directory:
  /ns/small.txt         b"hello pelican\n"
  /ns/big.bin           3 MiB, byte i = (i * 7 + 3) % 251
  /ns/dir/a.bin, /ns/dir/b.bin, /ns/dir/sub/ , /ns/dir/odd:name.bin
  /ns/secure/s.txt      needs "Authorization: Bearer testtoken"
Test endpoints outside the namespace:
  /norange.bin          ~256 MiB, ignores Range (always 200); counts bytes sent
  /html404              404 with a ~10 KB HTML body
  /flaky/<code>/<id>    <code> on the first request for <id>, then 200 b"ok"
  /redirect-ftp         302 to an ftp:// URL
Prints the port on stdout, then serves until killed.
"""
import email.utils
import json
import os
import sys
import tempfile
import threading
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = tempfile.mkdtemp(prefix="fake_pelican_")
STATS = {"director": 0, "discovery": 0, "origin": 0, "norange_sent": 0, "norange_done": 0}
FLAKY = set()
# Period 251 like big.bin, so byte i of /norange.bin is (i * 7 + 3) % 251.
NORANGE_CHUNK = bytes((i * 7 + 3) % 251 for i in range(251 * 256))
NORANGE_CHUNKS = 4096
LOCK = threading.Lock()


def _fill():
    ns = os.path.join(ROOT, "ns")
    os.makedirs(os.path.join(ns, "dir", "sub"))
    os.makedirs(os.path.join(ns, "secure"))
    with open(os.path.join(ns, "small.txt"), "wb") as f:
        f.write(b"hello pelican\n")
    with open(os.path.join(ns, "big.bin"), "wb") as f:
        f.write(bytes((i * 7 + 3) % 251 for i in range(3 * 1024 * 1024)))
    for name in ("a.bin", "b.bin", "odd:name.bin"):
        with open(os.path.join(ns, "dir", name), "wb") as f:
            f.write(name.encode())
    with open(os.path.join(ns, "secure", "s.txt"), "wb") as f:
        f.write(b"secret\n")


def _bump(key):
    with LOCK:
        STATS[key] += 1


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def _send(self, code, body=b"", headers=None):
        self.send_response(code)
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def _base(self):
        return f"http://127.0.0.1:{self.server.server_address[1]}"

    def _route(self):
        # Always consume the request body: an unread body (PROPFIND answered
        # 403/404 early) would corrupt the next request on a kept-alive socket.
        self.rfile.read(int(self.headers.get("Content-Length", "0")))
        path = urllib.parse.unquote(urllib.parse.urlsplit(self.path).path)
        if path == "/.well-known/pelican-configuration":
            _bump("discovery")
            body = json.dumps({"director_endpoint": self._base() + "/director"}).encode()
            return self._send(200, body, {"Content-Type": "application/json"})
        if path == "/norange.bin":
            return self._norange()
        if path == "/html404":
            body = b"<html><body>" + b"<p>not found</p>" * 640 + b"</body></html>"
            return self._send(404, body, {"Content-Type": "text/html"})
        if path.startswith("/flaky/"):
            _, _, code, key = path.split("/", 3)
            key = code + "/" + key
            with LOCK:
                first = key not in FLAKY
                FLAKY.add(key)
            return self._send(int(code), b"flaky") if first else self._send(200, b"ok")
        if path == "/redirect-ftp":
            return self._send(302, b"", {"Location": "ftp://127.0.0.1:1/x"})
        if path == "/stats":
            return self._send(200, json.dumps(STATS).encode())
        if path.startswith("/director/api/v1.0/director/origin/"):
            _bump("director")
            target = path[len("/director/api/v1.0/director/origin"):]
            if target.startswith("/deadns"):    # an origin that is down
                loc = "http://127.0.0.1:1" + urllib.parse.quote(target)
                depth = len([c for c in target[len("/deadns"):].split("/") if c])
                link = f'<{loc}>; rel="duplicate"; pri=1; depth={depth}'
                return self._send(307, b"", {"Location": loc, "Link": link})
            if not target.startswith("/ns"):
                return self._send(404, b"no namespace")
            loc = self._base() + urllib.parse.quote(target)
            # As the real director does (docs/protocol-notes.md): the link is the
            # object URL, depth counts its path components below the namespace.
            depth = len([c for c in target[len("/ns"):].split("/") if c])
            link = f'<{loc}>; rel="duplicate"; pri=1; depth={depth}'
            # The real director copies a bearer token it is sent into Location
            # as ?authz= (docs/protocol-notes.md).
            auth = self.headers.get("Authorization", "")
            if auth.startswith("Bearer "):
                loc += "?authz=" + urllib.parse.quote(auth[len("Bearer "):])
            return self._send(307, b"", {"Location": loc, "Link": link})
        if path.startswith("/ns"):
            _bump("origin")
            return self._origin(path)
        return self._send(404)

    def _origin(self, path):
        if path.startswith("/ns/secure") and \
                self.headers.get("Authorization") != "Bearer testtoken":
            return self._send(403, b"forbidden")
        fs = os.path.join(ROOT, path.lstrip("/"))
        if not os.path.exists(fs):
            return self._send(404, b"not found")
        if self.command == "PROPFIND":
            return self._propfind(path, fs)
        if os.path.isdir(fs):
            return self._send(200, b"")
        size = os.path.getsize(fs)
        hdrs = {"Accept-Ranges": "bytes",
                "Last-Modified": email.utils.formatdate(os.path.getmtime(fs), usegmt=True)}
        rng = self.headers.get("Range")
        with open(fs, "rb") as f:
            data = f.read()
        if rng and rng.startswith("bytes="):
            first, last = rng[6:].split("-")
            first, last = int(first), min(int(last), size - 1)
            if first >= size:
                return self._send(416, b"", {"Content-Range": f"bytes */{size}"})
            hdrs["Content-Range"] = f"bytes {first}-{last}/{size}"
            return self._send(206, data[first:last + 1], hdrs)
        return self._send(200, data, hdrs)

    def _norange(self):
        self.send_response(200)
        self.send_header("Content-Length", str(len(NORANGE_CHUNK) * NORANGE_CHUNKS))
        self.end_headers()
        sent = 0
        try:
            if self.command != "HEAD":
                for _ in range(NORANGE_CHUNKS):
                    self.wfile.write(NORANGE_CHUNK)
                    sent += len(NORANGE_CHUNK)
                self.wfile.flush()
        except OSError:
            self.close_connection = True
        finally:
            with LOCK:
                STATS["norange_sent"] = sent
                STATS["norange_done"] += 1

    def _propfind(self, path, fs):
        depth = self.headers.get("Depth", "1")
        items = [(path, fs)]
        if depth == "1" and os.path.isdir(fs):
            for name in sorted(os.listdir(fs)):
                items.append((path.rstrip("/") + "/" + name, os.path.join(fs, name)))
        parts = ['<?xml version="1.0" encoding="utf-8"?><D:multistatus xmlns:D="DAV:" '
                 'xmlns:lp1="DAV:">']
        for p, f in items:
            href = urllib.parse.quote(p.rstrip("/") + ("/" if os.path.isdir(f) else ""))
            rt = "<D:collection/>" if os.path.isdir(f) else ""
            size = "" if os.path.isdir(f) else \
                f"<lp1:getcontentlength>{os.path.getsize(f)}</lp1:getcontentlength>"
            mod = email.utils.formatdate(os.path.getmtime(f), usegmt=True)
            parts.append(f"<D:response><D:href>{href}</D:href><D:propstat><D:prop>"
                         f"<lp1:resourcetype>{rt}</lp1:resourcetype>{size}"
                         f"<lp1:getlastmodified>{mod}</lp1:getlastmodified>"
                         f"</D:prop><D:status>HTTP/1.1 200 OK</D:status></D:propstat>"
                         f"</D:response>")
        parts.append("</D:multistatus>")
        return self._send(207, "".join(parts).encode(),
                          {"Content-Type": "application/xml; charset=utf-8"})

    do_GET = do_HEAD = do_PROPFIND = _route


if __name__ == "__main__":
    _fill()
    srv = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    print(srv.server_address[1], flush=True)
    srv.serve_forever()
