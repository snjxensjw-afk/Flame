#!/usr/bin/env python3
import json
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ADMIN_ID = int(os.environ["MOCK_ADMIN_ID"])
PORT = int(os.environ.get("MOCK_PORT", "3088"))

class Handler(BaseHTTPRequestHandler):
    admin_failure_sent = False
    copy_failure_sent = False
    successful_summaries = 0
    copy_attempts = 0
    webhook_url = None
    menu_button = None
    commands = []

    def do_GET(self):
        data = json.dumps({
            "webhookUrl": Handler.webhook_url,
            "menuButton": Handler.menu_button,
            "commands": Handler.commands,
            "successfulSummaries": Handler.successful_summaries,
            "copyAttempts": Handler.copy_attempts,
        }).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        payload = json.loads(self.rfile.read(length) or b"{}")
        method = self.path.rsplit("/", 1)[-1]
        response = {"ok": True, "result": {"message_id": 1}}
        if method == "setWebhook":
            Handler.webhook_url = payload.get("url")
        elif method == "setChatMenuButton":
            Handler.menu_button = payload.get("menu_button")
        elif method == "setMyCommands":
            Handler.commands = payload.get("commands", [])
        elif method == "sendMessage" and int(payload.get("chat_id", 0)) == ADMIN_ID:
            if not Handler.admin_failure_sent and str(payload.get("text", "")).startswith("📩"):
                Handler.admin_failure_sent = True
                response = {"ok": False, "description": "simulated temporary Telegram outage"}
            elif str(payload.get("text", "")).startswith("📩"):
                Handler.successful_summaries += 1
        elif method == "copyMessage" and int(payload.get("chat_id", 0)) == ADMIN_ID:
            Handler.copy_attempts += 1
            if not Handler.copy_failure_sent:
                Handler.copy_failure_sent = True
                response = {"ok": False, "description": "simulated temporary copy failure"}
        data = json.dumps(response).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *_):
        pass

ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
