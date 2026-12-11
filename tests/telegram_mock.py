#!/usr/bin/env python3
import json
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ADMIN_ID = int(os.environ["MOCK_ADMIN_ID"])
PORT = int(os.environ.get("MOCK_PORT", "3088"))

class Handler(BaseHTTPRequestHandler):
    admin_failure_sent = False

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        payload = json.loads(self.rfile.read(length) or b"{}")
        method = self.path.rsplit("/", 1)[-1]
        if method == "sendMessage" and int(payload.get("chat_id", 0)) == ADMIN_ID and not Handler.admin_failure_sent:
            Handler.admin_failure_sent = True
            response = {"ok": False, "description": "simulated temporary Telegram outage"}
        else:
            response = {"ok": True, "result": {"message_id": 1}}
        data = json.dumps(response).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *_):
        pass

ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
