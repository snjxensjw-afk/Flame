#!/usr/bin/env python3
"""Validate the inline JavaScript shipped with the Telegram Mini App."""
from pathlib import Path
import re
import subprocess
import tempfile

html = Path("web/index.html").read_text(encoding="utf-8")
scripts = re.findall(r"<script(?:\\s[^>]*)?>([\\s\\S]*?)</script>", html, flags=re.IGNORECASE)
inline = [script for script in scripts if script.strip()]
if not inline:
    raise SystemExit("No inline Mini App JavaScript found")
with tempfile.TemporaryDirectory() as tmp:
    for index, script in enumerate(inline):
        path = Path(tmp) / f"miniapp-{index}.js"
        path.write_text(script, encoding="utf-8")
        subprocess.run(["node", "--check", str(path)], check=True)
print(f"Validated {len(inline)} inline Mini App script(s)")
