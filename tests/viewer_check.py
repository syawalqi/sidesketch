"""End-to-end automated verification for sidesketch-viewer."""
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MCP_BIN = str(ROOT / "build" / "sidesketch")
DEFAULT_VIEWER_BIN = str(ROOT / "build" / "sidesketch-viewer")


def viewer_bin():
    return os.environ.get("SIDESKETCH_VIEWER_BIN", DEFAULT_VIEWER_BIN)


def is_sanitizer_bin(path):
    return "sanitize" in Path(path).name


def make_isolated_env(tmp_dir, wayland=True, extra=None):
    tmp = Path(tmp_dir)
    run_dir = tmp / "run"
    data_dir = tmp / "data"
    cfg_dir = tmp / "config"
    run_dir.mkdir(parents=True, exist_ok=True)
    os.chmod(run_dir, 0o700)
    data_dir.mkdir(parents=True, exist_ok=True)
    cfg_dir.mkdir(parents=True, exist_ok=True)
    env = os.environ | {
        "XDG_DATA_HOME": str(data_dir),
        "XDG_CONFIG_HOME": str(cfg_dir),
        "XDG_RUNTIME_DIR": str(run_dir),
    }
    if wayland:
        real_run = os.environ.get("XDG_RUNTIME_DIR", "")
        wl = os.environ.get("WAYLAND_DISPLAY", "wayland-1")
        sock = os.path.join(real_run, wl) if real_run else ""
        if sock and os.path.exists(sock):
            os.symlink(sock, str(run_dir / wl))
            env["WAYLAND_DISPLAY"] = wl
    else:
        env.pop("WAYLAND_DISPLAY", None)
    if extra:
        env.update(extra)
    return env


def read_ppm_header_and_rgb(path):
    raw = Path(path).read_bytes()
    # Format: P6\n<w> <h>\n255\n<binary>
    idx = raw.find(b"\n")
    assert raw[:idx] == b"P6", f"Expected P6 PPM, got {raw[:16]!r}"
    idx2 = raw.find(b"\n", idx + 1)
    w_s, h_s = raw[idx + 1 : idx2].decode().split()
    idx3 = raw.find(b"\n", idx2 + 1)
    maxv = int(raw[idx2 + 1 : idx3].decode())
    assert maxv == 255
    rgb = raw[idx3 + 1 :]
    w, h = int(w_s), int(h_s)
    assert len(rgb) == w * h * 3
    return w, h, rgb


class MCPClient:
    def __init__(self, env):
        self.proc = subprocess.Popen(
            [MCP_BIN, "mcp"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
            text=True,
            bufsize=1,
            cwd=str(ROOT),
        )
        self.seq = 0
        self.call_raw("initialize", {
            "protocolVersion": "2024-11-05",
            "capabilities": {},
            "clientInfo": {"name": "viewer_check", "version": "1"},
        })
        self.proc.stdin.write(
            json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n"
        )
        self.proc.stdin.flush()

    def call_raw(self, method, params=None):
        self.seq += 1
        req = {"jsonrpc": "2.0", "id": self.seq, "method": method}
        if params is not None:
            req["params"] = params
        self.proc.stdin.write(json.dumps(req) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            raise RuntimeError(f"MCP EOF: {self.proc.stderr.read()}")
        return json.loads(line)

    def tool(self, tool_name, /, **arguments):
        resp = self.call_raw("tools/call", {"name": tool_name, "arguments": arguments})
        res = resp["result"]
        if res.get("isError"):
            raise AssertionError(f"MCP {tool_name} error: {res}")
        return json.loads(res["content"][0]["text"])

    def close(self):
        self.proc.terminate()
        try:
            self.proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        for f in (self.proc.stdin, self.proc.stdout, self.proc.stderr):
            if f:
                f.close()


class ViewerTests(unittest.TestCase):
    def test_01_nonblank_shm_pixel_render(self):
        with tempfile.TemporaryDirectory(prefix="ss-vchk-px-") as tmp:
            env = make_isolated_env(tmp)
            drawing = Path(tmp) / "colors.ldv.json"
            drawing.write_text(json.dumps({
                "version": 5,
                "id": "px-test",
                "name": "Pixel Render",
                "objects": [
                    {"id": "amber", "type": "rectangle", "x": 0, "y": 0, "w": 360, "h": 240,
                     "fill": "#f59e0b", "stroke": "#f59e0b", "label": "Amber"},
                    {"id": "emerald", "type": "rectangle", "x": 420, "y": 0, "w": 360, "h": 240,
                     "fill": "#10b981", "stroke": "#10b981", "label": "Emerald"},
                ],
            }))
            ppm = Path(tmp) / "frame.ppm"
            proc = subprocess.Popen(
                [viewer_bin(), str(drawing), "--verify-render-ppm", str(ppm)],
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            try:
                deadline = time.monotonic() + 10.0
                while time.monotonic() < deadline and not ppm.exists():
                    if proc.poll() is not None:
                        raise AssertionError(f"Viewer exited early ({proc.returncode}): {proc.stderr.read().decode()}")
                    time.sleep(0.05)
                self.assertTrue(ppm.exists(), "Viewer never emitted settled SHM PPM")
                w, h, rgb = read_ppm_header_and_rgb(ppm)
                self.assertGreater(w, 100)
                self.assertGreater(h, 100)
                amber = 0
                emerald = 0
                for i in range(0, len(rgb) - 2, 12):
                    r, g, b = rgb[i], rgb[i + 1], rgb[i + 2]
                    if r > 220 and 135 <= g <= 185 and b < 45:
                        amber += 1
                    elif r < 45 and g > 155 and 100 <= b <= 155:
                        emerald += 1
                self.assertGreater(amber, 150, f"Amber shape missing in SHM render (count={amber})")
                self.assertGreater(emerald, 150, f"Emerald shape missing in SHM render (count={emerald})")
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=15)
                err_txt = proc.stderr.read().decode() if proc.stderr else ""
                for f in (proc.stdout, proc.stderr):
                    if f:
                        f.close()
                self.assertEqual(proc.returncode, 0, f"Non-zero viewer exit: {err_txt}")

    def test_02_open_existing_error_codes(self):
        with tempfile.TemporaryDirectory(prefix="ss-vchk-err-") as tmp:
            env = make_isolated_env(tmp)
            vbin = viewer_bin()

            # 1. Missing file -> FILE_ACCESS
            r1 = subprocess.run([vbin, "--open-existing", str(Path(tmp) / "nope.ldv.json")],
                                env=env, capture_output=True, text=True, timeout=10)
            self.assertNotEqual(r1.returncode, 0)
            j1 = json.loads(r1.stdout.strip())
            self.assertFalse(j1["ready"])
            self.assertTrue(j1["message"].startswith("FILE_ACCESS:"), j1)

            # 2. Corrupt JSON -> LOAD_FAILED
            corrupt = Path(tmp) / "corrupt.ldv.json"
            corrupt.write_text("{not valid json")
            r2 = subprocess.run([vbin, "--open-existing", str(corrupt)],
                                env=env, capture_output=True, text=True, timeout=10)
            self.assertNotEqual(r2.returncode, 0)
            j2 = json.loads(r2.stdout.strip())
            self.assertFalse(j2["ready"])
            self.assertTrue(j2["message"].startswith("LOAD_FAILED:"), j2)

            # 3. Valid file without Wayland display -> DISPLAY_UNAVAILABLE
            good = Path(tmp) / "good.ldv.json"
            good.write_text(json.dumps({"version": 5, "id": "good-1", "name": "Good", "objects": []}))
            no_wl_env = make_isolated_env(tmp + "-nowl", wayland=False)
            r3 = subprocess.run([vbin, "--open-existing", str(good)],
                                env=no_wl_env, capture_output=True, text=True, timeout=10)
            self.assertNotEqual(r3.returncode, 0)
            j3 = json.loads(r3.stdout.strip())
            self.assertFalse(j3["ready"])
            self.assertTrue(j3["message"].startswith("DISPLAY_UNAVAILABLE:"), j3)

            # 4. Already locked -> LOCKED
            holder = subprocess.Popen(
                [vbin, "--open-existing", str(good)],
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            try:
                ready_line = holder.stdout.readline()
                self.assertTrue(json.loads(ready_line)["ready"], ready_line)
                r4 = subprocess.run([vbin, "--open-existing", str(good)],
                                    env=env, capture_output=True, text=True, timeout=10)
                self.assertNotEqual(r4.returncode, 0)
                j4 = json.loads(r4.stdout.strip())
                self.assertFalse(j4["ready"])
                self.assertTrue(j4["message"].startswith("LOCKED:"), j4)
            finally:
                holder.terminate()
                holder.wait(timeout=15)
                err_txt = holder.stderr.read() if holder.stderr else ""
                for f in (holder.stdout, holder.stderr):
                    if f:
                        f.close()
                self.assertEqual(holder.returncode, 0, err_txt)

    def test_03_live_mcp_full_workflow(self):
        with tempfile.TemporaryDirectory(prefix="ss-vchk-mcp-") as tmp:
            vbin = viewer_bin()
            env = make_isolated_env(tmp, extra={"SIDESKETCH_VIEWER_BIN": vbin})
            mcp = MCPClient(env)
            pid = None
            try:
                created = mcp.tool("create_canvas", name="Workflow Check")
                pid = created["pid"]
                cmd = Path(f"/proc/{pid}/cmdline").read_bytes().replace(b"\x00", b" ").decode()
                self.assertIn(Path(vbin).name, cmd)
                c = created["canvas"]

                res1 = mcp.tool("apply_edits", canvas=c, include_image=False, commands=[
                    {"op": "create", "shape": {"id": "scr-1", "type": "frame", "x": 0, "y": 0, "w": 600, "h": 400, "label": "Screen 1", "prototype_start": True}},
                    {"op": "create", "shape": {"id": "pen-1", "type": "pen", "x": 40, "y": 80, "w": 80, "h": 40, "points": [[40, 80], [80, 100], [120, 120]], "stroke": "#83baff", "width": 2.5}},
                ])
                c = res1["canvas"]

                res2 = mcp.tool("compose", canvas=c, include_image=False, items=[
                    {"id": "n1", "kind": "primitive", "screen": "scr-1",
                     "shape": {"type": "rectangle", "label": "Node A", "w": 160, "h": 60}},
                    {"id": "n2", "kind": "primitive", "screen": "scr-1",
                     "shape": {"type": "rectangle", "label": "Node B", "w": 160, "h": 60}},
                ], layout={"mode": "row", "gap": 32, "x": 160, "y": 120})
                c = res2["canvas"]

                res3 = mcp.tool("compose_html", canvas=c, include_image=False, page_id="card1", x=680, y=0, width=360,
                                html='<!doctype html><html><body style="background:#0f172a;color:#f8fafc;padding:20px;font-family:sans-serif"><h2 id="hdr">Live HTML</h2><button id="cta" style="background:#f59e0b;color:#0b1220;padding:10px;border-radius:8px;width:140px">Click</button></body></html>')
                c = res3["canvas"]

                res4 = mcp.tool("style", canvas=c, include_image=False, targets=[{"id": "n1"}], changes={"stroke": "#fbbf24"})
                c = res4["canvas"]

                res5 = mcp.tool("arrange", canvas=c, include_image=False, layout={"mode": "align", "axis": "y", "alignment": "center"}, targets=[{"id": "n1"}, {"id": "n2"}])
                c = res5["canvas"]

                res6 = mcp.tool("focus_canvas", canvas=c, include_image=False, scope={"kind": "frame", "id": "scr-1"})
                c = res6["canvas"]

                res7 = mcp.tool("undo", canvas=c, include_image=False)
                c = res7["canvas"]
                res8 = mcp.tool("redo", canvas=c, include_image=False)
                c = res8["canvas"]

                png_path = Path(tmp) / "export.png"
                mcp.tool("export_canvas", canvas=c, output=str(png_path), format="png", scale=1)
                self.assertTrue(png_path.exists() and png_path.stat().st_size > 1000)

                mcp.tool("save_canvas", canvas=c)
                insp = mcp.tool("inspect_canvas", canvas=c, include_image=False, limit=5)
                saved_path = insp["path"]
                count_before = insp["object_count"]
                self.assertGreater(count_before, 5)

                # Re-open saved file via open_canvas
                os.kill(pid, signal.SIGTERM)
                deadline = time.monotonic() + 5.0
                while time.monotonic() < deadline and Path(f"/proc/{pid}").exists():
                    time.sleep(0.05)
                pid = None

                reopened = mcp.tool("open_canvas", path=saved_path)
                pid = reopened["pid"]
                re_insp = mcp.tool("inspect_canvas", canvas=reopened["canvas"], include_image=False, limit=1)
                self.assertEqual(re_insp["object_count"], count_before)
            finally:
                if pid:
                    try:
                        os.kill(pid, signal.SIGTERM)
                    except ProcessLookupError:
                        pass
                mcp.close()

    def test_04_10k_stress_and_resource_gates(self):
        src = ROOT.parent / "sidesketch" / "build" / "stress-study-artifacts" / "10000-distributed.ldv.json"
        if not src.exists():
            src = ROOT / "build" / "stress-study-artifacts" / "10000-distributed.ldv.json"
        if not src.exists():
            self.skipTest("10000-distributed.ldv.json fixture not present")

        with tempfile.TemporaryDirectory(prefix="ss-vchk-10k-") as tmp:
            vbin = viewer_bin()
            san = is_sanitizer_bin(vbin)
            env = make_isolated_env(tmp, extra={"SIDESKETCH_VIEWER_BIN": vbin})
            scratch = Path(tmp) / "fixture-10000.ldv.json"
            shutil.copy2(src, scratch)
            first_id = json.loads(scratch.read_text())["objects"][0]["id"]
            ppm = Path(tmp) / "10k.ppm"

            viewer = subprocess.Popen(
                [vbin, str(scratch), "--verify-render-ppm", str(ppm)],
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            try:
                deadline = time.monotonic() + (25.0 if san else 15.0)
                while time.monotonic() < deadline and not ppm.exists():
                    if viewer.poll() is not None:
                        raise AssertionError(f"10k viewer exited early: {viewer.stderr.read().decode()}")
                    time.sleep(0.05)
                self.assertTrue(ppm.exists(), "10k progressive render never settled to emit PPM")
                w, h, _ = read_ppm_header_and_rgb(ppm)
                self.assertGreater(w, 100)
                self.assertGreater(h, 100)

                mcp = MCPClient(env)
                try:
                    listed = mcp.tool("list_canvases")
                    item = next(it for it in listed["items"] if it["pid"] == viewer.pid)
                    mcp.tool("style", canvas=item["canvas"], include_image=False,
                             targets=[{"id": first_id}], changes={"stroke": "#52b788"})
                finally:
                    mcp.close()

                time.sleep(3.5)
                smaps = Path(f"/proc/{viewer.pid}/smaps_rollup").read_text()
                rss_kb = pss_kb = 0
                for line in smaps.splitlines():
                    if line.startswith("Rss:"):
                        rss_kb = int(line.split()[1])
                    elif line.startswith("Pss:"):
                        pss_kb = int(line.split()[1])
                rss_mib = rss_kb / 1024.0
                pss_mib = pss_kb / 1024.0

                def ticks():
                    st = Path(f"/proc/{viewer.pid}/stat").read_text().split()
                    return int(st[13]) + int(st[14])

                t0 = ticks()
                time.sleep(2.0)
                t1 = ticks()
                hz = os.sysconf(os.sysconf_names["SC_CLK_TCK"])
                idle_pct = (t1 - t0) / (2.0 * hz) * 100.0

                rss_cap = 700.0 if san else 95.0
                self.assertLess(rss_mib, rss_cap, f"10k RSS too high: {rss_mib:.2f} MiB")
                if not san:
                    self.assertLess(pss_mib, 70.0, f"10k PSS too high: {pss_mib:.2f} MiB")
                self.assertLess(idle_pct, 0.5, f"10k idle CPU too high: {idle_pct:.2f}%")
                print(f"[10k {'asan' if san else 'rel'} RSS={rss_mib:.2f}MiB PSS={pss_mib:.2f}MiB idle={idle_pct:.2f}%]", end=" ", flush=True)
            finally:
                if viewer.poll() is None:
                    viewer.terminate()
                    viewer.wait(timeout=15)
                err_txt = viewer.stderr.read().decode() if viewer.stderr else ""
                for f in (viewer.stdout, viewer.stderr):
                    if f:
                        f.close()
                self.assertEqual(viewer.returncode, 0, err_txt)

    def test_05_full_editor_env_fallback(self):
        with tempfile.TemporaryDirectory(prefix="ss-vchk-fb-") as tmp:
            env = make_isolated_env(tmp, extra={"SIDESKETCH_FULL_EDITOR": "1", "GSK_RENDERER": "cairo"})
            mcp = MCPClient(env)
            pid = None
            try:
                created = mcp.tool("create_canvas", name="Full Editor Fallback")
                pid = created["pid"]
                cmd = Path(f"/proc/{pid}/cmdline").read_bytes().replace(b"\x00", b" ").decode()
                exe_name = Path(cmd.split()[0]).name
                self.assertEqual(exe_name, "sidesketch", cmd)
            finally:
                if pid:
                    try:
                        os.kill(pid, signal.SIGTERM)
                    except ProcessLookupError:
                        pass
                mcp.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
