"""Saved-file opening against temporary drawings; never edits a user's canvas."""
import concurrent.futures
import fcntl
import hashlib
import json
import os
from pathlib import Path
import signal
import subprocess
import time
import unittest
from integration import BIN, Connection, RunningApp
from mcp import MCP
from startup import startup_interposer, paused_environment


class SavedOpenTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = RunningApp()
        cls.client = MCP(cls.app.env)
        state = cls.app.state()
        ref = {"session": state["session"], "document": state["id"],
               "generation": state["generation"], "revision": state["revision"]}
        page = cls.client.data("compose_html", canvas=ref, width=360, x=0, y=0,
                               html='<html><body><button id="go">Go</button></body></html>')
        edited = cls.client.data("apply_edits", canvas=page["canvas"], include_image=False,
                                commands=[{"op": "create", "shape": shape} for shape in (
                                    {"id": "a", "type": "rectangle", "label": "Start"},
                                    {"id": "b", "type": "rectangle", "x": 300},
                                    {"id": "link", "type": "arrow", "from": "a", "to": "b"})])
        cls.client.data("save_canvas", canvas=edited["canvas"])
        cls.fixture = Path(cls.app.state()["path"]).read_bytes()
        cls.saved = json.loads(cls.fixture)
        cls.interposer = startup_interposer(cls.app.root)

    @classmethod
    def tearDownClass(cls):
        cls.client.close()
        cls.app.close()

    def setUp(self):
        self.children = []

    def tearDown(self):
        for result in self.children:
            try: os.kill(result["pid"], signal.SIGTERM)
            except ProcessLookupError: pass
        for result in self.children:
            socket = self.socket_path(result["canvas"])
            deadline = time.monotonic() + 5
            while socket.exists() and time.monotonic() < deadline:
                time.sleep(.02)
            self.assertFalse(socket.exists(), "Temporary editor did not close")

    def file(self, name):
        path = self.app.root / (name + ".ldv.json")
        path.write_bytes(self.fixture)
        return path

    def socket_path(self, canvas):
        return self.app.socket_dir / ("live-" + canvas["session"] + ".sock")

    def state(self, canvas):
        connection = Connection(self.socket_path(canvas))
        try: return connection.request(method="state")["result"]
        finally: connection.close()

    def opened(self, path, client=None):
        result = (client or self.client).data("open_canvas", path=str(path))
        if not result["reused"]:
            self.children.append(result)
        return result

    def error(self, path, code, client=None):
        reply = (client or self.client).call("open_canvas", path=str(path))["result"]
        self.assertTrue(reply["isError"], reply)
        self.assertEqual(reply["structuredContent"]["code"], code, reply)

    def test_01_preserve_file_and_reuse_live_state(self):
        path = self.file("saved drawing with spaces")
        original = self.app.state()
        opened = self.opened(path)
        self.assertFalse(opened["reused"])
        loaded = self.state(opened["canvas"])
        self.assertEqual(loaded["id"], self.saved["id"])
        self.assertEqual(loaded["revision"], self.saved["revision"])
        self.assertEqual(loaded["objects"], self.saved["objects"])
        self.assertFalse(loaded["can_undo"])
        memory = {}
        for line in Path(f'/proc/{opened["pid"]}/smaps_rollup').read_text().splitlines():
            if line.startswith(("Rss:", "Pss:")):
                key, value, unit = line.split()
                memory[key.rstrip(":") + "_KiB"] = int(value)
        Path("build/saved-open-memory.json").write_text(json.dumps(
            {"object_count": len(loaded["objects"]), "editor_idle": memory}, indent=2) + "\n")
        self.assertEqual(path.read_bytes(), self.fixture)
        self.assertFalse(Path(str(path) + ".bak").exists())
        for page_id, page in self.saved["html_pages"].items():
            info = self.client.data("inspect_html", canvas=opened["canvas"], page_id=page_id)
            self.assertEqual(info["html_page"], page | {"object_count": len(page["members"])})
        edited = self.client.data("apply_edits", canvas=opened["canvas"], include_image=False,
                                  commands=[{"op": "move", "id": "a", "dx": 17}])
        alias = self.app.root / "alias.ldv.json"
        alias.symlink_to(path)
        before = self.state(edited["canvas"])
        reused = self.opened(alias)
        after = self.state(reused["canvas"])
        self.assertTrue(reused["reused"])
        self.assertEqual(reused["canvas"], edited["canvas"])
        self.assertEqual(reused["path"], str(path.resolve()))
        for field in ("objects", "selection", "viewport", "zoom", "can_undo"):
            self.assertEqual(before[field], after[field])
        current = self.app.state()
        for field in ("id", "revision", "objects", "selection", "viewport"):
            self.assertEqual(original[field], current[field])

    def test_02_failures_do_not_recover_or_create(self):
        self.error("relative.ldv.json", "FILE_ACCESS")
        missing = self.app.root / "missing.ldv.json"
        self.error(missing, "FILE_NOT_FOUND")
        self.assertFalse(missing.exists())
        self.error(self.app.root, "FILE_ACCESS")
        bad = self.app.root / "broken.ldv.json"
        bad.write_text("broken")
        backup = Path(str(bad) + ".bak")
        backup.write_bytes(self.fixture)
        before = self.client.data("list_canvases")["items"]
        self.error(bad, "LOAD_FAILED")
        self.assertEqual(bad.read_text(), "broken")
        self.assertEqual(backup.read_bytes(), self.fixture)
        locked = self.file("locked")
        with open(str(locked) + ".lock", "w") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.error(locked, "LOCKED")
        locked.chmod(0)
        try: self.error(locked, "FILE_ACCESS")
        finally: locked.chmod(0o600)
        oversized = self.app.root / "oversized.ldv.json"
        with oversized.open("wb") as stream: stream.truncate(32 * 1024 * 1024 + 1)
        self.error(oversized, "LOAD_FAILED")
        after = self.client.data("list_canvases")["items"]
        self.assertEqual({x["session"] for x in before}, {x["session"] for x in after})

    def test_03_display_failure_and_cli(self):
        path = self.file("no-display")
        client = MCP(self.app.env | {"DISPLAY": "", "WAYLAND_DISPLAY": "", "GDK_BACKEND": "x11"})
        try: self.error(path, "DISPLAY_UNAVAILABLE", client)
        finally: client.close()
        self.assertEqual(path.read_bytes(), self.fixture)
        # An inaccessible discovery directory must fail before attempting launch.
        runtime = self.app.root / "bad-runtime"
        runtime.mkdir()
        (runtime / "sidesketch").write_text("not a directory")
        client = MCP(self.app.env | {"XDG_RUNTIME_DIR": str(runtime), "GDK_BACKEND": "x11"})
        try: self.error(path, "FILE_ACCESS", client)
        finally: client.close()
        self.assertEqual(path.read_bytes(), self.fixture)
        # The failed open left no lock behind; CLI uses exactly the same tool.
        result = subprocess.run([BIN, "bridge", "agent", "open_canvas"],
                                input=json.dumps({"path": str(path)}), text=True,
                                capture_output=True, env=self.app.env, timeout=15)
        self.assertEqual(result.returncode, 0, result.stderr)
        opened = json.loads(result.stdout)
        self.children.append(opened)
        self.assertFalse(opened["reused"])

    def test_04_concurrent_openers(self):
        path = self.file("concurrent")
        other = MCP(self.app.env)
        try:
            with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
                futures = [pool.submit(client.data, "open_canvas", path=str(path))
                           for client in (self.client, other)]
                results = []
                failures = []
                for future in futures:
                    try:
                        result = future.result(timeout=15)
                        results.append(result)
                        if not any(x["pid"] == result["pid"] for x in self.children):
                            self.children.append(result)
                    except Exception as error:
                        failures.append(error)
            if failures:
                raise failures[0]
            self.assertEqual(results[0]["canvas"], results[1]["canvas"])
            self.assertEqual(sorted(x["reused"] for x in results), [False, True])
            self.assertEqual(path.read_bytes(), self.fixture)
        finally: other.close()

    def test_05_timeout_and_cancelled_open_can_finish(self):
        for cancel in (False, True):
            with self.subTest(cancel=cancel):
                path = self.file("cancel" if cancel else "timeout")
                marker = self.app.root / ("cancel.pid" if cancel else "timeout.pid")
                client = MCP(paused_environment(self.app.env, self.interposer, marker))
                pid = None
                try:
                    client.write({"jsonrpc": "2.0", "id": "opening", "method": "tools/call",
                                  "params": {"name": "open_canvas", "arguments": {"path": str(path)}}})
                    deadline = time.monotonic() + 4
                    while not marker.exists() and time.monotonic() < deadline: time.sleep(.01)
                    self.assertTrue(marker.exists(), "Editor did not reach startup pause")
                    pid = int(marker.read_text())
                    if cancel:
                        client.write({"jsonrpc": "2.0", "method": "notifications/cancelled",
                                      "params": {"requestId": "opening"}})
                        # Ping is serviced while cancellation releases the worker.
                        self.assertEqual(client.rpc("ping", {})["result"], {})
                        # Discovery queues behind the cancelled worker.
                        client.data("list_canvases")
                    else:
                        reply = client.read(timeout=12)
                        self.assertEqual(reply["result"]["structuredContent"]["code"], "TIMEOUT")
                    # Resuming after the parent closed its pipe must not SIGPIPE.
                    os.kill(pid, signal.SIGCONT)
                    deadline = time.monotonic() + 5
                    found = None
                    while time.monotonic() < deadline:
                        found = next((s for s in self.client.data("list_canvases")["items"]
                                      if s["pid"] == pid), None)
                        if found: break
                        time.sleep(.02)
                    self.assertIsNotNone(found, "Late successful editor did not survive pipe closure")
                    self.children.append(found)
                    pid = None
                    self.assertEqual(path.read_bytes(), self.fixture)
                finally:
                    if pid:
                        os.kill(pid, signal.SIGCONT)
                        os.kill(pid, signal.SIGTERM)
                    client.close()

    def test_06_draft_ownership_markers_and_saved_isolation(self):
        draft_state = self.app.state()
        draft_path = Path(draft_state["path"])
        self.assertTrue(draft_path.exists())
        marker_path = Path(str(draft_path) + ".draft")
        self.assertTrue(marker_path.exists(), "New app-created draft must have .draft marker")
        marker = json.loads(marker_path.read_text())
        self.assertEqual(marker["version"], 1)
        self.assertEqual(marker["kind"], "sidesketch-internal-draft")
        self.assertEqual(marker["document_id"], draft_state["id"])
        self.assertEqual(marker["filename"], draft_path.name)

        # Normal saved external files never receive .draft ownership markers.
        named = self.file("named external")
        opened = self.opened(named)
        self.assertFalse(Path(str(named) + ".draft").exists())
        self.client.data("save_canvas", canvas=opened["canvas"])
        self.assertFalse(Path(str(named) + ".draft").exists())

    def test_07_future_version_unfamiliar_shape_cli_and_both_mcp_versions(self):
        payload = json.dumps({
            "objects": [{"id": "u1", "type": "future_table", "columns": 4, "custom": {"nested": True}}],
            "version": 7,
            "id": "future-v7-doc",
            "name": "Future Schema v7",
            "revision": 9,
        })
        fut_path = self.app.root / "future-unfamiliar.ldv.json"
        fut_bak = Path(str(fut_path) + ".bak")
        fut_v6bak = Path(str(fut_path) + ".v6.bak")
        fut_path.write_text(payload)
        fut_bak.write_bytes(self.fixture)
        fut_v6bak.write_bytes(self.fixture)

        h_doc = hashlib.sha256(fut_path.read_bytes()).hexdigest()
        h_bak = hashlib.sha256(fut_bak.read_bytes()).hexdigest()
        h_v6 = hashlib.sha256(fut_v6bak.read_bytes()).hexdigest()

        # 1. CLI export & CLI open_canvas both return UNSUPPORTED_VERSION with upgrade guidance
        ex = subprocess.run([BIN, "export", str(fut_path), "--output", str(self.app.root / "fut.svg")],
                            text=True, capture_output=True, env=self.app.env, timeout=15)
        self.assertNotEqual(ex.returncode, 0)
        self.assertIn("UNSUPPORTED_VERSION", ex.stderr + ex.stdout)
        self.assertIn("upgrade", (ex.stderr + ex.stdout).lower())

        cli_open = subprocess.run([BIN, "bridge", "agent", "open_canvas"],
                                  input=json.dumps({"path": str(fut_path)}), text=True,
                                  capture_output=True, env=self.app.env, timeout=15)
        self.assertNotEqual(cli_open.returncode, 0)
        self.assertIn("UNSUPPORTED_VERSION", cli_open.stderr + cli_open.stdout)
        self.assertIn("upgrade", (cli_open.stderr + cli_open.stdout).lower())

        # 2. Both MCP protocol versions (2025-11-25 and 2026-07-28) return UNSUPPORTED_VERSION
        for proto in ("2025-11-25", "2026-07-28"):
            client = MCP(self.app.env, version=proto)
            try:
                reply = client.call("open_canvas", path=str(fut_path))
                self.assertNotIn("error", reply, reply)
                res = reply["result"]
                self.assertTrue(res["isError"], reply)
                sc = res["structuredContent"]
                self.assertEqual(sc["code"], "UNSUPPORTED_VERSION", reply)
                self.assertIn("upgrade", sc["message"].lower(), reply)
            finally:
                client.close()

        # 3. Primary drawing and backup bytes survive all attempted opens
        self.assertEqual(hashlib.sha256(fut_path.read_bytes()).hexdigest(), h_doc)
        self.assertEqual(hashlib.sha256(fut_bak.read_bytes()).hexdigest(), h_bak)
        self.assertEqual(hashlib.sha256(fut_v6bak.read_bytes()).hexdigest(), h_v6)

        # 4. Version above the old 1,000,000 cap (1,000,001) also returns UNSUPPORTED_VERSION
        fut_path.write_text(json.dumps({
            "objects": [{"id": "u2", "type": "future_table", "columns": 6}],
            "version": 1000001,
            "id": "future-v1m1-doc",
            "name": "Future Schema 1000001",
            "revision": 2,
        }))
        h_doc_hi = hashlib.sha256(fut_path.read_bytes()).hexdigest()
        ex_hi = subprocess.run([BIN, "export", str(fut_path), "--output", str(self.app.root / "fut-hi.svg")],
                               text=True, capture_output=True, env=self.app.env, timeout=15)
        self.assertNotEqual(ex_hi.returncode, 0)
        self.assertIn("UNSUPPORTED_VERSION", ex_hi.stderr + ex_hi.stdout)
        self.assertIn("upgrade", (ex_hi.stderr + ex_hi.stdout).lower())
        for proto in ("2025-11-25", "2026-07-28"):
            client = MCP(self.app.env, version=proto)
            try:
                reply = client.call("open_canvas", path=str(fut_path))
                self.assertNotIn("error", reply, reply)
                res = reply["result"]
                self.assertTrue(res["isError"], reply)
                sc = res["structuredContent"]
                self.assertEqual(sc["code"], "UNSUPPORTED_VERSION", reply)
                self.assertIn("upgrade", sc["message"].lower(), reply)
            finally:
                client.close()
        self.assertEqual(hashlib.sha256(fut_path.read_bytes()).hexdigest(), h_doc_hi)
        self.assertEqual(hashlib.sha256(fut_bak.read_bytes()).hexdigest(), h_bak)
        self.assertEqual(hashlib.sha256(fut_v6bak.read_bytes()).hexdigest(), h_v6)


if __name__ == "__main__":
    unittest.main(verbosity=2)
