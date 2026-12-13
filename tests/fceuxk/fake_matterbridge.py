#!/usr/bin/env python3
"""A small fake of Matterbridge's API gateway for the FCEUXK chat tests (Linux/macOS; the
Windows tests use fake_matterbridge.ps1, which behaves the same).

Usage: fake_matterbridge.py PORT TOKEN GATEWAY     (TOKEN "" = no token required)
Serves on 127.0.0.1:PORT until POST /test/stop:
  GET  /api/messages   the messages buffered since the previous GET as a JSON array, then the
                       buffer is cleared (Matterbridge's API buffer works this way)
  POST /api/message    accepts {"username","text","gateway"} as Matterbridge does and records it
  Both need "Authorization: Bearer TOKEN" when a token is set (401 otherwise).
Test control (no token needed):
  POST /test/inject    adds a message object (JSON) to the buffer, as if another bridge sent it
  GET  /test/received  the messages posted to /api/message so far
  GET  /test/stats     {"gets":n,"posts":n,"unauthorized":n}
Posted messages are also put into the buffer with "protocol":"api" and "account":"api.fceuxk",
the way a second API client on the same gateway would see them; the client must filter them.
"""
import http.server
import json
import sys
import threading

PORT = int(sys.argv[1])
TOKEN = sys.argv[2] if len(sys.argv) > 2 else ""
GATEWAY = sys.argv[3] if len(sys.argv) > 3 else "fkgateway"
lock = threading.Lock()
state = {"buffer": [], "received": [], "gets": 0, "posts": 0, "unauthorized": 0, "next": 1}
KEYS = ["text", "channel", "username", "userid", "avatar", "account", "event", "protocol", "gateway", "parent_id", "id"]


def message(fields):
    out = {}
    for k in KEYS:
        if k in fields:
            out[k] = str(fields[k])
        elif k == "gateway":
            out[k] = GATEWAY
        elif k == "id":
            out[k] = str(state["next"])
            state["next"] += 1
        else:
            out[k] = ""
    out["timestamp"] = "2026-01-01T00:00:00Z"
    out["Extra"] = None
    return out


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def reply(self, status, body):
        data = json.dumps(body).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=UTF-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(data)
        self.close_connection = True

    def authorized(self):
        return not TOKEN or self.headers.get("Authorization") == "Bearer " + TOKEN

    def body(self):
        n = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(n) if n else b""
        try:
            return json.loads(raw.decode("utf-8")) if raw else {}
        except ValueError:
            return {}

    def do_GET(self):
        with lock:
            if self.path == "/api/messages":
                if not self.authorized():
                    state["unauthorized"] += 1
                    return self.reply(401, {"message": "Unauthorized"})
                state["gets"] += 1
                out, state["buffer"] = state["buffer"], []
                return self.reply(200, out)
            if self.path == "/test/received":
                return self.reply(200, state["received"])
            if self.path == "/test/stats":
                return self.reply(200, {k: state[k] for k in ("gets", "posts", "unauthorized")})
        self.reply(404, {})

    def do_POST(self):
        body = self.body()
        with lock:
            if self.path == "/api/message":
                if not self.authorized():
                    state["unauthorized"] += 1
                    return self.reply(401, {"message": "Unauthorized"})
                state["posts"] += 1
                state["received"].append({"username": body.get("username", ""), "text": body.get("text", ""),
                                          "gateway": body.get("gateway", "")})
                copy = dict(body)
                copy["protocol"] = "api"
                copy["account"] = "api.fceuxk"
                m = message(copy)
                state["buffer"].append(m)
                return self.reply(200, m)
            if self.path == "/test/inject":
                state["buffer"].append(message(body))
                return self.reply(200, {})
            if self.path == "/test/stop":
                threading.Thread(target=server.shutdown).start()
                return self.reply(200, {})
        self.reply(404, {})


server = http.server.ThreadingHTTPServer(("127.0.0.1", PORT), Handler)
print("fake Matterbridge on 127.0.0.1:%d" % PORT, flush=True)
server.serve_forever()
