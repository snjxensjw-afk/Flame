import hashlib
import hmac
import json
import os
import time
import urllib.error
import urllib.parse
import urllib.request


BASE_URL = os.environ.get("FLAME_TEST_URL", "http://127.0.0.1:3099")
BOT_TOKEN = os.environ["BOT_TOKEN"]
USER_ID = 900000000101
SHARED_USER_ID = 900000000102
UNRELATED_USER_ID = 900000000103


def make_init_data(user_id: int, auth_date: int | None = None) -> str:
    fields = {
        "auth_date": str(int(time.time()) if auth_date is None else auth_date),
        "user": json.dumps(
            {"id": user_id, "first_name": "CI User", "username": f"ci_{user_id}"},
            separators=(",", ":"),
        ),
    }
    check_string = "\n".join(f"{key}={fields[key]}" for key in sorted(fields))
    secret = hmac.new(b"WebAppData", BOT_TOKEN.encode(), hashlib.sha256).digest()
    fields["hash"] = hmac.new(secret, check_string.encode(), hashlib.sha256).hexdigest()
    return urllib.parse.urlencode(fields)


def request(path: str, user_id: int | None = USER_ID, init_data: str | None = None, method: str = "GET", body=None):
    headers = {}
    if init_data is not None:
        headers["Authorization"] = "Bearer " + init_data
    elif user_id is not None:
        headers["Authorization"] = "Bearer " + make_init_data(user_id)
    data = json.dumps(body).encode() if body is not None else (b"" if method == "POST" else None)
    if body is not None:
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(BASE_URL + path, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=10) as response:
            return response.status, json.loads(response.read().decode())
    except urllib.error.HTTPError as error:
        return error.code, json.loads(error.read().decode())


status, me = request("/api/me")
assert status == 200 and me["telegramId"] == str(USER_ID), (status, me)

status, groups = request("/api/groups")
assert status == 200 and len(groups["groups"]) == 1, (status, groups)
group = groups["groups"][0]
assert group["telegramId"] == "-900000000101", group
assert group["todayComplete"] is True, group
assert group["flameCount"] == group["currentDays"], group
assert group["currentDuration"] == "0 дней", group
assert group["bestDuration"] == "6 дней", group
assert group["restoreFlameCount"] == 5 and group["restoreDuration"] == "5 дней", group
assert group["restoreCost"] == 50, group
assert group["activeTodayCount"] == 2 and group["requiredTodayCount"] == 2, group

status, achievements = request("/api/achievements")
assert status == 200 and achievements["activeDays"] == 1, (status, achievements)
first_badge = next(item for item in achievements["achievements"] if item["code"] == "first_activity")
assert first_badge["unlocked"] is True and first_badge.get("unlockedAt"), first_badge
first_unlocked_at = first_badge["unlockedAt"]
status, achievements_again = request("/api/achievements")
assert status == 200, (status, achievements_again)
first_badge_again = next(item for item in achievements_again["achievements"] if item["code"] == "first_activity")
assert first_badge_again["unlockedAt"] == first_unlocked_at, first_badge_again
status, leaderboard = request("/api/groups/-900000000101/leaderboard")
assert status == 200 and len(leaderboard["entries"]) == 2, (status, leaderboard)
assert {entry["telegramId"] for entry in leaderboard["entries"]} == {str(USER_ID), str(SHARED_USER_ID)}
status, denied_leaderboard = request("/api/groups/-900000000101/leaderboard", user_id=UNRELATED_USER_ID)
assert status == 403, (status, denied_leaderboard)

status, members = request("/api/groups/-900000000101/members")
assert status == 200 and len(members["members"]) == 2, (status, members)
assert {member["telegramId"] for member in members["members"]} == {
    str(USER_ID), str(SHARED_USER_ID)
}, members

status, profile = request(f"/api/profile/{SHARED_USER_ID}")
assert status == 200 and profile["telegramId"] == str(SHARED_USER_ID), (status, profile)

status, hidden = request(f"/api/profile/{UNRELATED_USER_ID}")
assert status == 404, (status, hidden)

status, malformed_profile = request("/api/profile/--900000000103")
assert status == 400 and malformed_profile["error"] == "invalid_id", (status, malformed_profile)

status, overflowing_profile = request("/api/profile/999999999999999999999999999999999999")
assert status == 400 and overflowing_profile["error"] == "invalid_id", (status, overflowing_profile)

status, denied_members = request("/api/groups/-900000000101/members", user_id=UNRELATED_USER_ID)
assert status == 403, (status, denied_members)

status, denied = request("/api/groups", user_id=None)
assert status == 401, (status, denied)

expired_auth = make_init_data(USER_ID, int(time.time()) - 86401)
status, expired = request("/api/me", init_data=expired_auth)
assert status == 401, (status, expired)

future_auth = make_init_data(USER_ID, int(time.time()) + 60)
status, future = request("/api/me", init_data=future_auth)
assert status == 401, (status, future)

tampered_auth = make_init_data(USER_ID).replace(f"ci_{USER_ID}", f"xx_{USER_ID}")
status, tampered = request("/api/me", init_data=tampered_auth)
assert status == 401, (status, tampered)

status, malformed_group = request("/api/groups/--900000000101/members")
assert status == 400 and malformed_group["error"] == "invalid_group_id", (status, malformed_group)

status, overflowing_group = request("/api/groups/999999999999999999999999999999999999/members")
assert status == 400 and overflowing_group["error"] == "invalid_group_id", (status, overflowing_group)

print("Flame API integration checks passed")

# A paid restoration is atomic, authenticated, and cannot be replayed for free.
status, wallet_before = request("/api/wallet")
assert status == 200 and wallet_before["balance"] == 100, (status, wallet_before)
status, quote = request("/api/groups/-900000000101/restore/quote")
assert status == 200 and quote["restoredDays"] == 5 and quote["duration"] == "5 дней" and quote["coinsRequired"] == 50 and quote["canAfford"] is True and quote["requiresConfirmation"] is True, (status, quote)
status, missing_confirmation = request("/api/groups/-900000000101/restore", method="POST")
assert status == 400 and missing_confirmation["error"] == "confirmation_required", (status, missing_confirmation)
status, stale_confirmation = request("/api/groups/-900000000101/restore", method="POST", body={"confirm": True, "expectedDays": 5, "expectedCost": 49})
assert status == 409 and stale_confirmation["error"] == "quote_changed", (status, stale_confirmation)
status, restored = request("/api/groups/-900000000101/restore", method="POST", body={"confirm": True, "expectedDays": 5, "expectedCost": 50})
assert status == 200 and restored["restoredDays"] == 5 and restored["currentDays"] == 6 and restored["todayCounted"] is True and restored["coinsSpent"] == 50 and restored["balance"] == 50, (status, restored)
status, wallet_after = request("/api/wallet")
assert status == 200 and wallet_after["balance"] == 55, (status, wallet_after)
assert any(row["delta"] == -50 and row["reason"] == "streak_restore" for row in wallet_after["transactions"]), wallet_after
assert any(row["delta"] == 5 and row["reason"] == "group_daily_streak_reward" for row in wallet_after["transactions"]), wallet_after
status, duplicate_restore = request("/api/groups/-900000000101/restore", method="POST", body={"confirm": True, "expectedDays": 5, "expectedCost": 50})
assert status == 409 and duplicate_restore["error"] == "streak_not_restorable", (status, duplicate_restore)

# Completing a group's daily streak grants each eligible participant one
# idempotent reward. Replaying the same Telegram update cannot pay twice.
def post_webhook(update):
    data = json.dumps(update).encode()
    headers = {
        "Content-Type": "application/json",
        "X-Telegram-Bot-Api-Secret-Token": "ci-webhook-secret",
    }
    req = urllib.request.Request(BASE_URL + "/telegram/webhook", data=data, headers=headers, method="POST")
    with urllib.request.urlopen(req, timeout=10) as response:
        return response.status, json.loads(response.read().decode())


group_update = {
    "update_id": 700000000111,
    "message": {
        "message_id": 1,
        "from": {"id": USER_ID, "first_name": "CI User", "username": f"ci_{USER_ID}"},
        "chat": {"id": -900000000101, "type": "supergroup", "title": "CI API Group"},
        "text": "daily activity",
    },
}
status, webhook_result = post_webhook(group_update)
assert status == 200 and webhook_result["ok"] is True, (status, webhook_result)
status, replay_result = post_webhook(group_update)
assert status == 200 and replay_result["ok"] is True, (status, replay_result)
status, wallet_rewarded = request("/api/wallet")
assert status == 200 and wallet_rewarded["balance"] == 55, (status, wallet_rewarded)
assert any(row["delta"] == 5 and row["reason"] == "group_daily_streak_reward" and row["balanceAfter"] == 55 for row in wallet_rewarded["transactions"]), wallet_rewarded
status, second_wallet = request("/api/wallet", user_id=SHARED_USER_ID)
assert status == 200 and second_wallet["balance"] == 5, (status, second_wallet)
status, groups_after_reward = request("/api/groups")
assert status == 200 and groups_after_reward["groups"][0]["currentDays"] == 6, (status, groups_after_reward)

# A failed debit must leave both the wallet and the broken streak untouched.
status, poor_quote = request("/api/groups/-900000000102/restore/quote", user_id=UNRELATED_USER_ID)
assert status == 200 and poor_quote["coinsRequired"] == 30 and poor_quote["canAfford"] is False, (status, poor_quote)
status, poor_restore = request("/api/groups/-900000000102/restore", user_id=UNRELATED_USER_ID, method="POST", body={"confirm": True, "expectedDays": 3, "expectedCost": 30})
assert status == 402 and poor_restore["error"] == "insufficient_coins", (status, poor_restore)
status, poor_wallet = request("/api/wallet", user_id=UNRELATED_USER_ID)
assert status == 200 and poor_wallet["balance"] == 0, (status, poor_wallet)

# Support intake persists a ticket and one durable outbox delivery per admin.
def post_callback(update):
    data = json.dumps(update).encode()
    headers = {"Content-Type": "application/json", "X-Telegram-Bot-Api-Secret-Token": "ci-webhook-secret"}
    req = urllib.request.Request(BASE_URL + "/telegram/webhook", data=data, headers=headers, method="POST")
    with urllib.request.urlopen(req, timeout=10) as response:
        return response.status, json.loads(response.read().decode())

# The CI fixture configures one admin; outbound Telegram delivery is disabled during tests.
support_user = 900000000101
status, callback = post_callback({"update_id": 700000000121, "callback_query": {
    "id": "ci-support-callback", "from": {"id": support_user, "first_name": "CI User"},
    "data": "support:start"
}})
assert status == 200 and callback["ok"] is True, (status, callback)
status, support_message = post_webhook({"update_id": 700000000122, "message": {
    "message_id": 2, "from": {"id": support_user, "first_name": "CI User"},
    "chat": {"id": support_user, "type": "private"}, "text": "CI support request"
}})
assert status == 200 and support_message["ok"] is True, (status, support_message)
