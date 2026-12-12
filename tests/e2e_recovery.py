#!/usr/bin/env python3
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ADMIN_ID = 900000000199
USER_ID = 900000000101
BASE_URL = "http://127.0.0.1:3099"
DB_URL = "postgresql://flame:flame_ci_password@localhost:5432/flame_test"

def sql(query):
    return subprocess.check_output(["psql", "-At", "-d", DB_URL, "-c", query], text=True).strip()

def wait_until(check, description, timeout=40):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if check():
            return
        time.sleep(1)
    raise RuntimeError("Timed out waiting for " + description)

def http_get(path, origin=None):
    headers = {}
    if origin:
        headers["Origin"] = origin
    request = urllib.request.Request(BASE_URL + path, headers=headers)
    try:
        with urllib.request.urlopen(request, timeout=5) as response:
            return response.status, response.headers
    except urllib.error.HTTPError as error:
        return error.code, error.headers

def ready():
    try:
        return http_get("/ready")[0] == 200
    except (urllib.error.URLError, TimeoutError, ConnectionError):
        return False

def mock_state():
    with urllib.request.urlopen("http://127.0.0.1:3088/state", timeout=5) as response:
        return json.loads(response.read().decode())

def mock_ready():
    try:
        mock_state()
        return True
    except urllib.error.URLError:
        return False

def main():
    env = os.environ.copy()
    env.update({
        "DATABASE_URL": DB_URL,
        "BOT_TOKEN": "ci-test-token",
        "TELEGRAM_API_BASE_URL": "http://127.0.0.1:3088",
        "FLAME_RESTORE_COINS_PER_DAY": "10",
        "FLAME_RESTORE_WINDOW_HOURS": "24",
        "FLAME_DAILY_REWARD_COINS": "5",
        "FLAME_SUPPORT_OUTBOX_POLL_SECONDS": "1",
        "FLAME_SUPPORT_OUTBOX_RETRY_SECONDS": "1",
        "TELEGRAM_WEBHOOK_SECRET": "ci-webhook-secret",
        "SUPPORT_ADMIN_IDS": str(ADMIN_ID),
        "WEBAPP_URL": "https://mini.example",
        "PUBLIC_API_URL": "https://api.example",
        "PORT": "3099",
    })
    mock_env = env.copy()
    mock_env.update({"MOCK_ADMIN_ID": str(ADMIN_ID), "MOCK_PORT": "3088"})
    mock = subprocess.Popen([sys.executable, os.path.join(ROOT, "tests/telegram_mock.py")], env=mock_env)
    app = None
    try:
        wait_until(mock_ready, "Telegram API mock readiness")
        app = subprocess.Popen([os.path.join(ROOT, "build/flame-api")], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        wait_until(ready, "backend readiness")
        assert http_get("/health")[0] == 200
        assert http_get("/ready")[0] == 200
        app_status, app_headers = http_get("/app")
        assert app_status == 200
        assert "text/html" in app_headers.get("Content-Type", "")
        assert "frame-ancestors https://web.telegram.org" in app_headers.get("Content-Security-Policy", "")
        with urllib.request.urlopen(BASE_URL + "/app", timeout=5) as app_response:
            app_html = app_response.read().decode("utf-8")
        assert "Твоя серия" in app_html and "Активность группы" in app_html
        assert 'id="groups"' in app_html and 'id="walletBalance"' in app_html
        _, allowed_headers = http_get("/health", "https://mini.example")
        assert allowed_headers.get("Access-Control-Allow-Origin") == "https://mini.example"
        _, blocked_headers = http_get("/health", "https://attacker.example")
        assert blocked_headers.get("Access-Control-Allow-Origin") is None
        assert sql("SELECT version FROM flame_schema_migrations WHERE version=9") == "9"
        wait_until(lambda: mock_state()["webhookUrl"] == "https://api.example/telegram/webhook", "Telegram webhook registration")
        wait_until(lambda: mock_state()["menuButton"] == {"type": "web_app", "text": "🔥 Flame", "web_app": {"url": "https://mini.example"}}, "persistent Telegram Mini App menu button")
        wait_until(lambda: {item["command"] for item in mock_state()["commands"]} >= {"start", "help", "join", "leave", "status"}, "Telegram bot command registration")
        bad_webhook = urllib.request.Request(BASE_URL + "/telegram/webhook", data=b'{"update_id":123}', headers={"Content-Type":"application/json"}, method="POST")
        try:
            urllib.request.urlopen(bad_webhook, timeout=5)
            raise AssertionError("Webhook accepted a request without the Telegram secret")
        except urllib.error.HTTPError as error:
            assert error.code == 401

        api_env = env.copy()
        subprocess.run([sys.executable, os.path.join(ROOT, "tests/api_integration.py")], env=api_env, check=True)

        wait_until(
            lambda: sql("SELECT COUNT(*) FROM flame_support_outbox WHERE admin_telegram_id=900000000199 AND delivered_at IS NOT NULL AND summary_sent_at IS NOT NULL AND attempts >= 3") == "1",
            "support summary and original-message copy retry after temporary Telegram failures",
        )
        state = mock_state()
        assert state["successfulSummaries"] == 1, state
        assert state["copyAttempts"] >= 2, state
        ticket_id = sql("SELECT id FROM flame_support_tickets WHERE message='CI support request' ORDER BY id DESC LIMIT 1")
        admin_env = env.copy()
        admin_env.update({"SUPPORT_TEST_TICKET_ID": ticket_id, "SUPPORT_ADMIN_TEST_ID": str(ADMIN_ID)})
        subprocess.run([sys.executable, os.path.join(ROOT, "tests/support_admin_integration.py")], env=admin_env, check=True)
        assert sql("SELECT status FROM flame_support_tickets WHERE id=" + ticket_id) == "CLOSED"
        assert sql("SELECT COUNT(*) FROM flame_support_ticket_messages WHERE ticket_id=" + ticket_id + " AND body='CI reply'") == "1"
        wait_until(lambda: sql("SELECT COUNT(*) FROM flame_support_user_outbox WHERE delivered_at IS NOT NULL") == "2",
                   "support reply and closure notifications")

        sql("INSERT INTO flame_support_user_outbox(ticket_id,recipient_telegram_id,message_text) VALUES (" + ticket_id + ",900000000101,'restart-pending-test')")
        app.terminate()
        app.wait(timeout=15)
        app = subprocess.Popen([os.path.join(ROOT, "build/flame-api")], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        wait_until(ready, "readiness after restart")
        assert http_get("/health")[0] == 200
        wait_until(
            lambda: sql("SELECT COUNT(*) FROM flame_support_user_outbox WHERE message_text='restart-pending-test' AND delivered_at IS NOT NULL") == "1",
            "pending support notification delivery after restart",
        )
        assert sql("SELECT status FROM flame_support_tickets WHERE id=" + ticket_id) == "CLOSED"
        print("Flame end-to-end recovery, support and restart checks passed")
    finally:
        if app is not None and app.poll() is None:
            app.terminate()
            try:
                app.wait(timeout=15)
            except subprocess.TimeoutExpired:
                app.kill()
                app.wait()
        mock.terminate()
        try:
            mock.wait(timeout=5)
        except subprocess.TimeoutExpired:
            mock.kill()
            mock.wait()

if __name__ == "__main__":
    main()
