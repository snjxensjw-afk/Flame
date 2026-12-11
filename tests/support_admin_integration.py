import json
import os
import urllib.request

BASE_URL = os.environ.get("FLAME_TEST_URL", "http://127.0.0.1:3099")
SECRET = "ci-webhook-secret"
ADMIN_ID = int(os.environ["SUPPORT_ADMIN_TEST_ID"])
TICKET_ID = int(os.environ["SUPPORT_TEST_TICKET_ID"])


def post(update_id: int, text: str):
    body = json.dumps({
        "update_id": update_id,
        "message": {
            "message_id": update_id,
            "from": {"id": ADMIN_ID, "first_name": "CI Support Admin"},
            "chat": {"id": ADMIN_ID, "type": "private"},
            "text": text,
        },
    }).encode()
    request = urllib.request.Request(
        BASE_URL + "/telegram/webhook",
        data=body,
        headers={
            "Content-Type": "application/json",
            "X-Telegram-Bot-Api-Secret-Token": SECRET,
        },
        method="POST",
    )
    with urllib.request.urlopen(request, timeout=10) as response:
        assert response.status == 200
        assert json.loads(response.read().decode())["ok"] is True


post(700000000123, f"/reply {TICKET_ID} CI reply")
post(700000000124, f"/close {TICKET_ID}")
print("Flame support admin commands passed")
