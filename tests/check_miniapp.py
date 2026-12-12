#!/usr/bin/env python3
"""Validate the inline JavaScript shipped with the Telegram Mini App."""
from pathlib import Path
import re
import subprocess
import tempfile

html = Path("web/index.html").read_text(encoding="utf-8")
scripts = re.findall(r"<script(?:\s[^>]*)?>([\s\S]*?)</script>", html, flags=re.IGNORECASE)
inline = [script for script in scripts if script.strip()]
if not inline:
    raise SystemExit("No inline Mini App JavaScript found")
required_ids = ["groups", "balance", "walletBalance", "transactions", "friendsList", "profile"]
missing_ids = [element_id for element_id in required_ids if f'id="{element_id}"' not in html]
if missing_ids:
    raise SystemExit("Missing Mini App elements: " + ", ".join(missing_ids))
if "initDataUnsafe" in html:
    raise SystemExit("Mini App must not use initDataUnsafe as an authentication source")
for endpoint in ["/api/me", "/api/groups", "/api/wallet", "/api/achievements", "/leaderboard", "/restore/quote", "/members"]:
    if endpoint not in html:
        raise SystemExit("Missing expected API integration: " + endpoint)
with tempfile.TemporaryDirectory() as tmp:
    for index, script in enumerate(inline):
        path = Path(tmp) / f"miniapp-{index}.js"
        path.write_text(script, encoding="utf-8")
        subprocess.run(["node", "--check", str(path)], check=True)
print(f"Validated {len(inline)} inline Mini App script(s)")
