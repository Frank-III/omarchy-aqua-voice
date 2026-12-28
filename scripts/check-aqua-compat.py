#!/usr/bin/env python3
"""Compare static protocol anchors with an extracted desktop release."""
import json
import re
import sys
from pathlib import Path

if len(sys.argv) != 2:
    sys.exit("usage: check-aqua-compat.py <extracted Aqua app directory>")
root = Path(sys.argv[1])
main = (root / ".webpack/main/index.js").read_text()
renderer = (root / ".webpack/renderer/main_window/index.js").read_text()
package = root / "package.json"
anchors = [
  ["realtime WebSocket", main, "wss://realtime.aquavoice.com"],
  ["PCM audio format", renderer, 'audio_format:"pcm_s16le"'],
  ["stop request", renderer, 'type:"stop_request"'],
  ["annotated document text", renderer, "display_text_annotated"],
  ["session ID message", renderer, "set_session_id"],
  ["original-session recovery", renderer, "session-recovery/"],
  ["recovery close code", renderer, "=4003"],
  ["HTTP retranscription", renderer, "websocket_fallback"],
  ["recovery outcome reporting", main, "recovery-outcome/"],
  ["dictionary revision", main, "x-transcript-customizations-revision"],
  ["replacement operation", main, "replacement_upsert"],
  ["dictionary endpoint", main, "/users/transcript-customizations/"],
  ["profile validation", main, "users/profile/"],
  ["desktop sign-in", renderer, "/sign-in?origin="],
  ["Aqua callback scheme", main, 'PROTOCOL_NAME||"aquavoice"'],
  ["token callback", main, '://token`'],
]
checks = [{"name": name, "found": anchor in source} for name, source, anchor in anchors]
missing = [check["name"] for check in checks if not check["found"]]
print(json.dumps({
    "compatible": not missing,
    "verificationScope": "Static anchor presence only",
    "sendsStreamingModelOverride": "streaming_model:" in main,
    "retiredSettings": {key: bool(re.search(r"delete \w+\." + key, main))
                        for key in ("memory", "promptSet")},
    "aquaVersion": json.loads(package.read_text()).get("version") if package.exists() else None,
    "checks": checks,
    "missing": missing,
}, indent=2))
sys.exit(bool(missing))
