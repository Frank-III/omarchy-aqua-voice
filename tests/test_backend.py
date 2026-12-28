"""Run native clients in a private home with loopback-only Aqua fixtures."""
import base64
import hashlib
import json
import os
import shutil
import subprocess as sp
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path


def script(path, body):
    path.write_text("#!/bin/bash\n" + body + "\n")
    path.chmod(0o755)


class Aqua(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def respond(self, payload):
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(json.dumps(payload).encode())

    def do_POST(self):
        data = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.posts.append((self.path, data))
        if self.path == "/retranscribe":
            self.respond({"success": True, "transcription": "Recovered"})
        else:
            self.respond(self.server.settings)

    def do_HEAD(self):
        self.send_response(200)
        self.send_header("X-Transcript-Customizations-Revision", "42")
        self.end_headers()

    def do_GET(self):
        self.server.auth.append((self.path, self.headers.get("Authorization")))
        if self.path == "/session-recovery/42":
            return self.respond({"state": "ready", "text": "Recovered"})
        if self.path == "/users/profile/":
            return self.respond({"email": "example@example.invalid", "plan_type": "test"})
        if self.path != "/":
            return self.respond(self.server.settings)
        self.protocol_version = "HTTP/1.1"
        key = self.headers["Sec-WebSocket-Key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", base64.b64encode(hashlib.sha1(key.encode()).digest()).decode())
        self.end_headers()
        self.close_connection = True
        try:
            self.stream()
        except (ConnectionError, TimeoutError):
            pass

    def send_json(self, obj):
        payload = json.dumps(obj).encode()
        assert len(payload) < 126
        self.wfile.write(bytes([129, len(payload)]) + payload)

    def stream(self):
        self.connection.settimeout(5)
        while header := self.rfile.read(2):
            opcode = header[0] & 15
            size = header[1] & 127
            if size == 126:
                size = int.from_bytes(self.rfile.read(2), "big")
            assert size < 65536
            mask = self.rfile.read(4)
            data = bytes(b ^ mask[i % 4] for i, b in enumerate(self.rfile.read(size)))
            if opcode == 8:
                return
            if opcode == 2:
                self.server.packets.append(data)
                continue
            msg = json.loads(data)
            self.server.messages.append(msg)
            if msg["type"] == "start":
                self.send_json({"type": "set_session_id", "session_id": 42})
                if self.server.mode == "offline":
                    return
                if self.server.mode == "delayed":
                    time.sleep(.65)
                self.send_json({"type": "ready"})
            if msg["type"] == "stop_request":
                if self.server.mode == "recover":
                    return
                for _ in range(2):
                    self.send_json({"type": "document_update", "final": True,
                                    "display_text_annotated": ["Hello ", "世界"]})
            if msg["type"] == "stop":
                return


class Native(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        root = Path(cls.temp.name)
        cls.server = ThreadingHTTPServer(("127.0.0.1", 0), Aqua)
        cls.addClassCleanup(cls.server.server_close)
        cls.addClassCleanup(cls.server.shutdown)
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        # Only the test build uses loopback hosts. Production has no URL override.
        src = root / "src"
        src.mkdir()
        for name in ("install.sh", "aqua-voice.service", *Path(".").glob("*.desktop")):
            shutil.copy(name, src)
        for name in ("bin", "native", "backend"):
            shutil.copytree(name, src / name, ignore=shutil.ignore_patterns(".blood", "aqua"))
        for f in (src / "backend").glob("*"):
            if f.suffix in (".blood", ".c"):
                s = f.read_text()
                for host in ["https://core.aquavoice.com", "https://realtime.aquavoice.com",
                             "wss://realtime.aquavoice.com"]:
                    scheme = "ws" if host.startswith("ws") else "http"
                    s = s.replace(host, f"{scheme}://127.0.0.1:{cls.server.server_port}")
                f.write_text(s)
        cls.stage = root / "stage"
        sp.run(["bash", src / "install.sh", "--stage-only"], check=True,
               env={**os.environ, "HOME": str(cls.stage)})
        cls.tools = root / "tools"
        cls.tools.mkdir()
        for name in ["jq", "timeout", "cat", "sleep", "date", "xdg-mime", "bash"]:
            (cls.tools / name).symlink_to(shutil.which(name))
        script(cls.tools / "pw-record", """
printf '%s\\n' "$@" > "$HOME/recorder"
if [[ ! -e "$HOME/empty" ]]; then /usr/bin/head -c 3300 /dev/zero; fi
exec sleep 10""")
        script(cls.tools / "secret-tool", """
case "$1" in
lookup) cat "$HOME/secret";;
store) cat > "$HOME/secret";;
clear) : > "$HOME/secret";;
esac""")
        script(cls.tools / "systemctl", "exit 0")
        script(cls.tools / "pw-dump", """echo '[{"type":"PipeWire:Interface:Node","info":{"props":{"media.class":"Audio/Source","node.name":"usb-mic"}}}]'""")
        script(cls.tools / "hyprctl", """
case "$1" in
activewindow) if [[ -f "$HOME/focus" ]]; then cat "$HOME/focus"; exit; fi
echo '{"address":"0x1","class":"foot"}';;
getoption) echo 'str: altwin:swap_alt_win,ctrl:nocaps';;
dispatch) echo "$2" >> "$HOME/paste"; [[ ! -e "$HOME/rejected" ]] || exit 7; echo ok;;
esac""")
        script(cls.tools / "wl-paste", """
if [[ -f "$HOME/stale" ]]; then echo old; exit; fi
if [[ -f "$HOME/delay" && ! -e "$HOME/read" ]]; then : > "$HOME/read"; exit 1; fi
cat "$HOME/clipboard" """)
        script(cls.tools / "wl-copy", 'cat > "$HOME/clipboard"')

    def setUp(self):
        self.home = Path(tempfile.mkdtemp(dir=self.temp.name))
        shutil.copytree(self.stage, self.home, dirs_exist_ok=True)
        self.env = dict(PATH=str(self.tools), HOME=str(self.home), AQUA_DISABLE_INPUT="1",
                        AQUA_VOICE_SOCKET=str(self.home / "test.sock"),
                        XDG_DATA_HOME=str(self.home / ".local/share"))
        self.lib = self.home / ".local/lib/aqua-voice"
        self.bin = self.lib / "aqua-bridge"
        self.ctl = self.home / ".local/bin/aqua-voice-control"
        self.server.mode = "normal"
        self.server.auth, self.server.messages, self.server.packets, self.server.posts = [], [], [], []
        self.server.settings = {"revision": 42, "dictionary": ["Aqua"], "replacements": [], "customInstructions": ""}

    def call(self, *args, data="", ok=True):
        r = sp.run([self.ctl, *args], input=data, capture_output=True, text=True,
                   timeout=6, env=self.env)
        self.assertEqual(r.returncode == 0, ok, r.stderr)
        if ok:
            return json.loads(r.stdout)

    def start(self):
        (self.lib / ".setup-complete").touch()
        (self.home / "secret").write_text("test-only")
        proc = sp.Popen([self.bin], env=self.env)
        self.addCleanup(proc.wait, 5)
        self.addCleanup(proc.terminate)
        self.wait(lambda s: s.get("tokenPresent") and s.get("hotkeyDisplay"))

    def wait(self, predicate):
        for _ in range(150):
            state = self.call("status")
            if predicate(state):
                return state
            time.sleep(.02)
        self.fail(str(state))

    def test_setup_and_settings(self):
        self.assertTrue(self.call("status")["setupRequired"])
        self.assertEqual(self.bin.read_bytes()[:4], b"\x7fELF")
        self.assertFalse(list(self.lib.glob("*.js")))
        self.assertFalse((self.lib / "runtime").exists())
        self.assertGreater(len(self.call("settings")["settings"]["supportedLanguages"]), 40)
        self.call("settings", "set", "language", "ja")
        self.call("settings", "toggle", "privacyMode")
        self.call("settings", "set", "language", "invalid", ok=False)
        (self.lib / ".setup-complete").touch()
        status = self.call("status")
        self.assertEqual(status["phase"], "offline")
        self.assertTrue(status["settings"]["privacyMode"])
        self.assertEqual(status["settings"]["language"], "ja")

    def test_stream(self):
        self.call("settings", "set", "microphoneTarget", "usb-mic")
        self.start()
        self.assertEqual(self.call("trigger", "tap")["phase"], "armed")
        self.call("trigger", "tap")
        self.wait(lambda s: s["stage"] == "streaming" and self.server.packets)
        time.sleep(.15)
        self.call("trigger", "stop")
        result = self.wait(lambda s: s["phase"] == "complete" and s["history"])
        self.assertEqual(result["latestTranscript"], "Hello 世界")
        self.assertEqual(result["completion"], "Pasted")
        self.assertEqual((self.home / "paste").read_text().count("o.universal_paste()"), 1)
        self.assertIn('w.address=="0x1"', (self.home / "paste").read_text())
        self.assertIn("--target\nusb-mic", (self.home / "recorder").read_text())
        self.assertIn(("/", "Bearer test-only"), self.server.auth)
        self.assertEqual([len(p) for p in self.server.packets], [3208, 108])
        self.assertEqual(self.server.packets[0][:8], bytes([1,0,0,0,0,0,0,4]))
        self.assertEqual([m["type"] for m in self.server.messages], ["start", "stop_request", "stop"])
        self.assertEqual(self.server.messages[0]["metadata"]["version"], json.loads(Path("manifest.json").read_text())["version"])
        self.assertEqual(self.server.messages[1]["total_audio_chunks"], 2)
        self.assertEqual(len(result["history"]), 1)
        self.call("copy-history", result["history"][0]["id"])
        self.wait(lambda s:s["completion"]=="Copied")
        self.call("clear-history")
        self.wait(lambda s:s["history"]==[])

    def test_recovery(self):
        self.call("settings", "toggle", "privacyMode")
        self.start()
        for mode in ("recover","offline"):
            self.server.mode = mode
            self.call("trigger", "start")
            self.wait(lambda s:s["stage"] in ("streaming","recording-for-recovery"))
            time.sleep(.2)
            self.call("trigger", "stop")
            state = self.wait(lambda s:s["phase"]=="complete")
            self.assertEqual(state["latestTranscript"], "Recovered")
            self.assertEqual(state["history"], [])
        self.assertIn(("/session-recovery/42","Bearer test-only"), self.server.auth)
        uploads = [data for path,data in self.server.posts if path=="/retranscribe"]
        self.assertEqual(len(uploads),1)
        self.assertIn(b"RIFF", uploads[0])
        self.assertIn(b"websocket_fallback",uploads[0])
        self.wait(lambda _:sum(p=="/recovery-outcome/" for p,_ in self.server.posts)==2)

    def test_short_and_delayed(self):
        self.start()
        (self.home / "empty").touch()
        self.call("trigger","start")
        self.wait(lambda s:s["stage"]=="streaming")
        time.sleep(.15)
        self.call("trigger","stop")
        self.wait(lambda s:s["completion"]=="Too short")
        (self.home / "empty").unlink()
        self.server.mode="delayed"
        for cancel in (False, True):
            self.call("trigger","start")
            time.sleep(.25)
            self.call("trigger","stop")
            self.wait(lambda s:s["stage"]=="waiting-ready")
            if cancel:
                self.call("trigger","cancel")
                time.sleep(.7)
                self.assertEqual(self.call("status")["phase"],"idle")
            else:
                self.wait(lambda s:s["phase"]=="complete")
        self.assertFalse(any(path=="/retranscribe" for path,_ in self.server.posts))

    def test_account(self):
        self.call("auth","callback-stdin",data="aquavoice://token=bad%20value",ok=False)
        self.call("auth","callback-stdin",data="aquavoice://token=test-only/")
        status = self.call("auth","status")
        self.assertEqual(status["storage"],"Secret Service")
        self.assertNotIn("test-only",json.dumps(status))
        self.assertEqual(status["account"]["plan"],"test")
        self.call("auth","logout")
        self.assertFalse(self.call("auth","status")["connected"])

    def test_dictionary(self):
        (self.home / "secret").write_text("test-only")
        self.call("dictionary","probe")
        self.assertEqual(self.call("settings")["settings"]["dictionary"],["Aqua"])
        self.call("customize",data='{"type":"replacement_remove","from":" test "}\n')
        self.assertEqual(json.loads(self.server.posts[-1][1]),{"operation":{"type":"replacement_remove","from":"test"}})
        self.server.settings={"revision":43}
        self.call("dictionary","add",data="abc\n",ok=False)
        self.assertEqual(self.call("settings")["settings"]["dictionary"],["Aqua"])

    def test_import(self):
        source = self.home / "legacy.json"
        self.env["AQUA_LEGACY_SETTINGS_PATH"] = str(source)
        data = '{"language":"ja","token":"test-only","privacyMode":true}'
        source.write_text(data)
        self.call("auth", "import-existing")
        self.call("auth", "import-existing", ok=False)
        self.assertEqual(source.read_text(),data)
        dest=self.home/".config/aqua-voice/settings.json"
        self.assertNotIn("test-only",dest.read_text())
        self.assertEqual(json.loads(dest.read_text())["language"],"ja")
        self.assertEqual(dest.stat().st_mode & 0o777,0o600)

    def test_hotkey(self):
        path=self.home / "bindings.lua"
        path.write_text("-- preserve\n")
        self.env["AQUA_HYPR_BINDINGS_PATH"]=str(path)
        self.call("hotkey","ensure")
        self.call("hotkey","ensure")
        self.assertEqual(path.read_text().count("Swallow Aqua dictation hotkey"),1)
        self.assertIn("-- preserve",path.read_text())
        self.assertIn("code:201",path.read_text())
        self.assertEqual(self.call("hotkey")["hotkey"]["display"],"Shift+Super+F23")

    def test_auth_guard(self):
        result=sp.run([self.bin,"--worker","begin"],env=self.env,capture_output=True)
        self.assertNotEqual(result.returncode,0)
        self.assertFalse(result.stdout)
        self.call("auth","callback",ok=False)
        self.call("auth","login",ok=False)

    def test_dbus(self):
        flags=sp.check_output(["pkg-config","--cflags","--libs","gio-unix-2.0"],text=True).split()
        for name in ["sender","portal"]:
            sp.run(["cc",f"tests/{name}.c","-o",self.home/name,*flags],check=True)
        script(self.bin, 'printf "%s\\n" "$@" > "$HOME/argv"; cat > "$HOME/input"')
        env={**self.env,"PATH":"/usr/bin:/bin"}
        run=sp.run(["dbus-run-session","--","bash","-ec", """
          "$HOME/portal" &
          pid=$!
          trap 'kill "$pid"' EXIT
          for i in {1..100}; do [[ -f "$HOME/portal.json" ]] && break; sleep .02; done
          cb="$HOME/.local/lib/aqua-voice/aqua-voice-callback"
          "$cb" --refresh-registration
          jq -e '.selected=="io.github.FrankIII.AquaVoice.Login" and (.otherTouched|not)' "$HOME/portal.json"
          "$cb" --restore-portal prior-client
          "$cb" --refresh-registration
          jq -e '.selected=="prior-client" and (.otherTouched|not)' "$HOME/portal.json"
          "$HOME/sender" "$XDG_DATA_HOME/applications/io.github.FrankIII.AquaVoice.Login.desktop"
          for i in {1..100}; do [[ -s "$HOME/input" ]] && break; sleep .02; done
        """],env=env,input="aquavoice://token=TestOnly/",text=True,capture_output=True,timeout=10)
        self.assertEqual(run.returncode,0,run.stderr)
        self.assertEqual((self.home/"input").read_text(),"aquavoice://token=TestOnly/")
        self.assertEqual((self.home/"argv").read_text().splitlines(),["--auth","callback-stdin"])
        self.assertNotIn("TestOnly",run.stdout+run.stderr)

    def test_focus_and_clipboard(self):
        self.start()
        self.server.mode = "delayed"
        self.call("trigger", "start")
        time.sleep(.2)
        self.call("trigger", "stop")
        self.wait(lambda s:s["stage"]=="waiting-ready")
        time.sleep(.1)
        (self.home / "focus").write_text('{"class":"helium","address":"0x2"}')
        self.wait(lambda s:s["completion"]=="Copied")
        self.assertFalse((self.home / "paste").exists())
        self.assertEqual((self.home / "clipboard").read_text(), "Hello 世界")

        (self.home / "stale").touch()
        self.call("trigger","paste-last")
        self.wait(lambda s:s["completion"]=="Text ready in Aqua")
        self.assertFalse((self.home / "paste").exists())
        (self.home / "stale").unlink()

        (self.home / "delay").touch()
        self.call("trigger","paste-last")
        self.wait(lambda s:s["completion"]=="Pasted")
        self.assertIn('w.address=="0x2"', (self.home / "paste").read_text())
        self.assertTrue((self.home / "read").exists())
        (self.home / "rejected").touch()
        self.call("trigger","paste-last")
        self.wait(lambda s:s["completion"]=="Copied")
        self.assertEqual(len((self.home / "paste").read_text().splitlines()),2)
