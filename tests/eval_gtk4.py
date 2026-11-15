#!/usr/bin/env python3
"""Paired GTK 3 (5007220) vs minimal GTK 4 viewer modernization benchmark."""
import argparse
import json
import math
import os
import shutil
import statistics
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

EXPECTED_SCENARIOS = [
    'half-pan',
    'fullscreen-pan',
    'rapid-zoom',
    'zoom-with-pauses',
    'fullscreen-pan-repeat',
]

STAGE0_CANVAS = (764, 736)
FS_CANVAS = (1536, 766)
VIEWER_FS_CANVAS = (1536, 827)
LAYOUT_PROFILES = {
    'editor-header': FS_CANVAS,
    'hidden-titlebar': VIEWER_FS_CANVAS,
}
LAYOUT_PROFILE_CHOICES = ('auto', 'current', 'historical', 'editor-header', 'hidden-titlebar')
EXPECTED_SCALE = 2
BENCH_CHECKPOINTS = (0.0, 0.25, 0.50, 0.75, 1.0)
LD_MIN_ZOOM = 0.00001
LD_MAX_ZOOM = 8.0

DRM_CARD_DIR = Path('/sys/class/drm/card1/device')
UNIT_MULT = {
    'B': 1,
    'KiB': 1024,
    'MiB': 1024 * 1024,
    'GiB': 1024 * 1024 * 1024,
    'KB': 1000,
    'MB': 1000 * 1000,
    'GB': 1000 * 1000 * 1000,
}
FDINFO_KEYS = (
    'drm-total-vram',
    'drm-resident-vram',
    'drm-shared-vram',
    'drm-total-gtt',
    'drm-resident-gtt',
    'drm-shared-gtt',
    'drm-total-cpu',
    'drm-resident-cpu',
    'drm-memory-vram',
    'drm-memory-gtt',
    'drm-memory-cpu',
    'amd-requested-vram',
    'amd-requested-gtt',
    'amd-evicted-vram',
)


def _read_int(path):
    try:
        return int(Path(path).read_text().strip())
    except OSError:
        return None


def _parse_drm_size(val):
    parts = val.strip().split()
    if not parts:
        return 0
    num = float(parts[0])
    if len(parts) == 1:
        return int(num)
    return int(num * UNIT_MULT.get(parts[1], 1))


def read_sysfs_drm():
    if not DRM_CARD_DIR.exists():
        return None
    return {
        'vram_total': _read_int(DRM_CARD_DIR / 'mem_info_vram_total'),
        'vram_used': _read_int(DRM_CARD_DIR / 'mem_info_vram_used'),
        'vis_vram_used': _read_int(DRM_CARD_DIR / 'mem_info_vis_vram_used'),
        'gtt_total': _read_int(DRM_CARD_DIR / 'mem_info_gtt_total'),
        'gtt_used': _read_int(DRM_CARD_DIR / 'mem_info_gtt_used'),
        'gpu_busy_percent': _read_int(DRM_CARD_DIR / 'gpu_busy_percent'),
    }


def read_tree_fdinfo_drm(pids):
    """Aggregate DRM fdinfo across PIDs, deduplicated by (drm-pdev, drm-client-id)."""
    clients = {}
    for pid in pids:
        fdinfo_dir = Path(f'/proc/{pid}/fdinfo')
        try:
            entries = list(fdinfo_dir.iterdir())
        except OSError:
            continue
        for entry in entries:
            try:
                text = entry.read_text()
            except OSError:
                continue
            if 'drm-driver:' not in text:
                continue
            parsed = {}
            for line in text.splitlines():
                if ':' not in line:
                    continue
                k, v = line.split(':', 1)
                parsed[k.strip()] = v.strip()
            cid = (parsed.get('drm-pdev', ''), parsed.get('drm-client-id', f'{pid}:{entry.name}'))
            if cid in clients:
                continue
            metrics = {key: _parse_drm_size(parsed[key]) for key in FDINFO_KEYS if key in parsed}
            metrics['driver'] = parsed.get('drm-driver', '')
            clients[cid] = metrics

    totals = {k: 0 for k in FDINFO_KEYS}
    drivers = sorted({m['driver'] for m in clients.values() if m.get('driver')})
    for metrics in clients.values():
        for k in FDINFO_KEYS:
            totals[k] += metrics.get(k, 0)
    return {
        'drm_clients': len(clients),
        'drm_drivers': drivers,
        'bytes': totals,
    }


def float_and_size_window(pid, width=764, height=834, polls=100, poll_interval=0.05):
    """Float and size the benchmark window reliably on Hyprland."""
    if not os.environ.get('HYPRLAND_INSTANCE_SIGNATURE') or not shutil.which('hyprctl'):
        return True
    scale = max(1, min(3, int(os.environ.get('GDK_SCALE', '1'))))
    for _ in range(polls):
        try:
            clients = json.loads(subprocess.check_output(['hyprctl', '-j', 'clients'], timeout=2))
            for client in clients:
                if client.get('pid') != pid:
                    continue
                address = 'address:' + client['address']
                code = (
                    f'local w=hl.get_window("{address}"); '
                    f'if w and w.pid=={pid} then '
                    'if not w.floating then '
                    'hl.dispatch(hl.dsp.window.float({action="toggle",window=w})) end; '
                    f'hl.dispatch(hl.dsp.window.resize({{x={width * scale},y={height * scale},relative=false,window=w}})) end'
                )
                reply = subprocess.run(['hyprctl', 'eval', code], capture_output=True, text=True, timeout=2, check=True)
                if 'error:' in reply.stdout:
                    raise ValueError(reply.stdout)
                return True
        except (OSError, ValueError, subprocess.SubprocessError):
            pass
        time.sleep(poll_interval)
    return False


class SynchronizedSampler:
    """Single-loop sampler capturing process RAM, DRM fdinfo, and amdgpu sysfs on the same tick."""

    def __init__(self, pid, interval=0.04):
        self.root = pid
        self.interval = interval
        self.started = time.monotonic()
        self.known = {}
        self.cpu_ticks = {}
        self.unreadable = set()
        self.error = None

        self.samples = 0
        self.peak_mem = {'rss_bytes': 0, 'pss_bytes': 0, 'processes': []}
        self.peak_pss = 0
        self.peak_hwm = 0
        self.bound = 0
        self.last_rss = 0
        self.last_pss = 0

        self.baseline = read_sysfs_drm()
        self.fd_peak = {k: 0 for k in FDINFO_KEYS}
        self.fd_last = {k: 0 for k in FDINFO_KEYS}
        self.fd_clients_max = 0
        self.drivers = set()
        self.sys_peak_delta = {'vram_used': 0, 'vis_vram_used': 0, 'gtt_used': 0}
        self.sys_last_delta = {'vram_used': 0, 'vis_vram_used': 0, 'gtt_used': 0}
        self.gpu_busy_samples = []

        self.simul_upper_bound_peak = 0
        self.at_peak_rss = None
        self.at_peak_drm_resident = None
        self.peak_drm_resident_sum = -1
        self.last_snapshot = None

        self.stopping = threading.Event()
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()

    def _scan_processes(self):
        todo = [self.root, *self.known]
        seen = set()
        parts = []
        while todo:
            pid = todo.pop()
            if pid in seen:
                continue
            seen.add(pid)
            p = Path('/proc') / str(pid)
            try:
                fields = (p / 'stat').read_text().rsplit(')', 1)[1].split()
                birth = fields[19]
                if pid in self.known and self.known[pid] != birth:
                    continue
                self.known[pid] = birth
                self.cpu_ticks[(pid, birth)] = max(
                    self.cpu_ticks.get((pid, birth), 0),
                    int(fields[11]) + int(fields[12]),
                )
                for task in (p / 'task').iterdir():
                    try:
                        todo.extend(map(int, (task / 'children').read_text().split()))
                    except FileNotFoundError:
                        pass
                part = {'pid': pid, 'name': (p / 'comm').read_text().strip()}
                for line in (p / 'smaps_rollup').read_text().splitlines():
                    key, _, value = line.partition(':')
                    if key in ('Rss', 'Pss'):
                        part[key] = int(value.split()[0]) * 1024
                for line in (p / 'status').read_text().splitlines():
                    if line.startswith('VmHWM:'):
                        part['hwm'] = int(line.split()[1]) * 1024
                parts.append(part)
            except PermissionError:
                self.unreadable.add(pid)
            except (FileNotFoundError, ProcessLookupError):
                pass
        return parts

    def _sample_once(self):
        t = time.monotonic() - self.started
        parts = self._scan_processes()
        pids = [p['pid'] for p in parts]
        fd = read_tree_fdinfo_drm(pids) if pids else {'drm_clients': 0, 'drm_drivers': [], 'bytes': {k: 0 for k in FDINFO_KEYS}}
        cur_sys = read_sysfs_drm()

        rss = sum(p.get('Rss', 0) for p in parts)
        pss = sum(p.get('Pss', 0) for p in parts)
        hwm = sum(p.get('hwm', 0) for p in parts)
        bound = sum(max(p.get('hwm', 0), p.get('Rss', 0)) for p in parts)

        if parts:
            self.last_rss = rss
            self.last_pss = pss
            self.peak_pss = max(self.peak_pss, pss)
            self.peak_hwm = max(self.peak_hwm, hwm)
            self.bound = max(self.bound, bound)

        fd_bytes = fd['bytes']
        self.fd_clients_max = max(self.fd_clients_max, fd['drm_clients'])
        self.drivers.update(fd['drm_drivers'])
        for k, val in fd_bytes.items():
            if pids:
                self.fd_last[k] = val
            self.fd_peak[k] = max(self.fd_peak[k], val)

        drm_res_vram = fd_bytes.get('drm-resident-vram', 0)
        drm_res_gtt = fd_bytes.get('drm-resident-gtt', 0)
        drm_res_sum = drm_res_vram + drm_res_gtt

        sys_deltas = {}
        if cur_sys and self.baseline:
            for k in ('vram_used', 'vis_vram_used', 'gtt_used'):
                if cur_sys.get(k) is not None and self.baseline.get(k) is not None:
                    delta = cur_sys[k] - self.baseline[k]
                    sys_deltas[k] = delta
                    if pids:
                        self.sys_last_delta[k] = delta
                    self.sys_peak_delta[k] = max(self.sys_peak_delta[k], delta)
            if cur_sys.get('gpu_busy_percent') is not None:
                self.gpu_busy_samples.append(cur_sys['gpu_busy_percent'])

        snapshot = {
            't_sec': round(t, 3),
            'rss_bytes': rss,
            'pss_bytes': pss,
            'hwm_bytes': hwm,
            'drm_resident_vram_bytes': drm_res_vram,
            'drm_shared_vram_bytes': fd_bytes.get('drm-shared-vram', 0),
            'drm_resident_gtt_bytes': drm_res_gtt,
            'drm_shared_gtt_bytes': fd_bytes.get('drm-shared-gtt', 0),
            'sysfs_vram_delta_bytes': sys_deltas.get('vram_used'),
            'sysfs_gtt_delta_bytes': sys_deltas.get('gtt_used'),
        }
        if parts:
            self.last_snapshot = snapshot
            self.simul_upper_bound_peak = max(self.simul_upper_bound_peak, rss + drm_res_sum)
            if rss > self.peak_mem['rss_bytes']:
                self.peak_mem = {'rss_bytes': rss, 'pss_bytes': pss, 'processes': parts}
                self.at_peak_rss = snapshot
            if drm_res_sum > self.peak_drm_resident_sum:
                self.peak_drm_resident_sum = drm_res_sum
                self.at_peak_drm_resident = snapshot

        self.samples += 1

    def _run(self):
        try:
            while not self.stopping.is_set():
                self._sample_once()
                self.stopping.wait(self.interval)
        except Exception as exc:
            self.error = exc

    def close(self):
        self.stopping.set()
        self.thread.join()
        if self.error:
            raise RuntimeError('Synchronized memory/GPU sampling failed') from self.error
        seconds = sum(self.cpu_ticks.values()) / os.sysconf('SC_CLK_TCK')
        wall = time.monotonic() - self.started
        return {
            'memory': {
                'samples': self.samples,
                'peak': self.peak_mem,
                'peak_pss_bytes': self.peak_pss,
                'peak_hwm_bytes': self.peak_hwm,
                'conservative_peak_bytes': self.bound,
                'last_rss_bytes': self.last_rss,
                'last_pss_bytes': self.last_pss,
                'sampled_cpu_seconds': seconds,
                'wall_seconds': wall,
                'unreadable_pids': sorted(self.unreadable),
            },
            'gpu': {
                'samples': self.samples,
                'drivers': sorted(self.drivers),
                'drm_clients_max': self.fd_clients_max,
                'fdinfo_peak_bytes': self.fd_peak,
                'fdinfo_last_bytes': self.fd_last,
                'sysfs_baseline': self.baseline,
                'sysfs_peak_delta_bytes': self.sys_peak_delta,
                'sysfs_last_delta_bytes': self.sys_last_delta,
                'gpu_busy_percent_peak': max(self.gpu_busy_samples) if self.gpu_busy_samples else None,
                'gpu_busy_percent_mean': statistics.mean(self.gpu_busy_samples) if self.gpu_busy_samples else None,
            },
            'synchronized': {
                'samples': self.samples,
                'simultaneous_rss_plus_drm_resident_upper_bound_bytes': self.simul_upper_bound_peak,
                'simultaneous_bound_note': (
                    'Overlap-unadjusted upper bound only: GTT mappings may also appear in process RSS, '
                    'and zero process DRM fdinfo (e.g. GTK3/wl_shm or GSK cairo) does not imply zero compositor GPU cost.'
                ),
                'at_peak_rss': self.at_peak_rss,
                'at_peak_drm_resident': self.at_peak_drm_resident,
                'at_end': self.last_snapshot,
            },
        }


DEFAULT_CASES = {
    'fixture-7616': {
        'path': '/home/galih/Documents/SideSketch/UI Refinement Plan/evidence/CP0/frozen/fixture-7616.ldv.json',
        'x': 10291.532362621145,
        'y': 7372.7023196963728,
    },
    'fixture-10000': {
        'path': '/home/galih/Documents/SideSketch/UI Refinement Plan/evidence/CP0/frozen/fixture-10000.ldv.json',
        'x': 10291.532362621145,
        'y': 7372.7023196963728,
    },
    'real-ui-design': {
        'path': '/home/galih/Documents/SideSketch/drawing UI design.ldv.json',
        'x': 400.0,
        'y': 5400.0,
    },
}

DEFAULT_VARIANTS = {
    'gtk3_5007220': {
        'binary': '/home/galih/Projects/Tools/sidesketch-ui/build/test-navigation-ui',
        'env': {},
        'scope': 'full_editor_gtk3',
    },
    'gtk3_canonical': {
        'binary': '/home/galih/Projects/Tools/sidesketch-modern/build/test-navigation-ui',
        'env': {
            'SIDESKETCH_BENCH_CANONICAL': '1',
        },
        'scope': 'full_editor_gtk3_canonical_driver',
    },
    'gtk4_vulkan': {
        'binary': '/home/galih/Projects/Tools/sidesketch-modern/build/sidesketch-viewer4',
        'env': {
            'GSK_RENDERER': 'vulkan',
            'SIDESKETCH_BENCH_CANONICAL': '1',
            'SIDESKETCH_BENCH_CANVAS_STAGE0': f'{STAGE0_CANVAS[0]}x{STAGE0_CANVAS[1]}',
            'SIDESKETCH_BENCH_CANVAS_FS': f'{VIEWER_FS_CANVAS[0]}x{VIEWER_FS_CANVAS[1]}',
        },
        'scope': 'minimal_viewer_gtk4',
    },
    'gtk4_gl': {
        'binary': '/home/galih/Projects/Tools/sidesketch-modern/build/sidesketch-viewer4',
        'env': {
            'GSK_RENDERER': 'gl',
            'SIDESKETCH_BENCH_CANONICAL': '1',
            'SIDESKETCH_BENCH_CANVAS_STAGE0': f'{STAGE0_CANVAS[0]}x{STAGE0_CANVAS[1]}',
            'SIDESKETCH_BENCH_CANVAS_FS': f'{VIEWER_FS_CANVAS[0]}x{VIEWER_FS_CANVAS[1]}',
        },
        'scope': 'minimal_viewer_gtk4',
    },
    'gtk4_cairo': {
        'binary': '/home/galih/Projects/Tools/sidesketch-modern/build/sidesketch-viewer4',
        'env': {
            'GSK_RENDERER': 'cairo',
            'SIDESKETCH_BENCH_CANONICAL': '1',
            'SIDESKETCH_BENCH_CANVAS_STAGE0': f'{STAGE0_CANVAS[0]}x{STAGE0_CANVAS[1]}',
            'SIDESKETCH_BENCH_CANVAS_FS': f'{VIEWER_FS_CANVAS[0]}x{VIEWER_FS_CANVAS[1]}',
        },
        'scope': 'minimal_viewer_gtk4',
    },
    'gtk4_vulkan_1x': {
        'binary': '/home/galih/Projects/Tools/sidesketch-modern/build/sidesketch-viewer4',
        'env': {
            'GSK_RENDERER': 'vulkan',
            'SIDESKETCH_GTK4_IGNORE_SCALE': '1',
            'SIDESKETCH_BENCH_CANONICAL': '1',
            'SIDESKETCH_BENCH_CANVAS_STAGE0': f'{STAGE0_CANVAS[0]}x{STAGE0_CANVAS[1]}',
            'SIDESKETCH_BENCH_CANVAS_FS': f'{VIEWER_FS_CANVAS[0]}x{VIEWER_FS_CANVAS[1]}',
        },
        'scope': 'minimal_viewer_gtk4',
    },
    'gtk4_editor_vulkan': {
        'binary': '/home/galih/Projects/Tools/sidesketch-gtk4/build/test-navigation-ui',
        'env': {
            'GSK_RENDERER': 'vulkan',
            'SIDESKETCH_BENCH_CANONICAL': '1',
        },
        'scope': 'full_editor_gtk4',
    },
    'gtk4_editor_gl': {
        'binary': '/home/galih/Projects/Tools/sidesketch-gtk4/build/test-navigation-ui',
        'env': {
            'GSK_RENDERER': 'gl',
            'SIDESKETCH_BENCH_CANONICAL': '1',
        },
        'scope': 'full_editor_gtk4',
    },
    'gtk4_editor_cairo': {
        'binary': '/home/galih/Projects/Tools/sidesketch-gtk4/build/test-navigation-ui',
        'env': {
            'GSK_RENDERER': 'cairo',
            'SIDESKETCH_BENCH_CANONICAL': '1',
        },
        'scope': 'full_editor_gtk4',
    },
}


def expected_canonical_camera(stage_idx, initial_zoom, ox, oy, s0_w, s0_h, cur_w, cur_h, u, long_pan=False):
    dx = 32.0 if long_pan else 0.8
    dy = 8.0 if long_pan else 0.6
    u = max(0.0, min(1.0, u))
    pos = u * 90.0

    def pan_dist(p):
        phase = math.fmod(p, 80.0)
        return min(phase, 80.0 - phase)

    if stage_idx == 0:
        d = pan_dist(pos)
        return (initial_zoom, -ox * initial_zoom + d * dx, -oy * initial_zoom + d * dy)

    s1_start_px = (-ox * initial_zoom + 10.0 * dx) + (cur_w - s0_w) * 0.5
    s1_start_py = (-oy * initial_zoom + 10.0 * dy) + (cur_h - s0_h) * 0.5
    if stage_idx == 1:
        d = pan_dist(pos)
        return (initial_zoom, s1_start_px + d * dx, s1_start_py + d * dy)

    cx, cy = cur_w * 0.5, cur_h * 0.5
    s1_end_px = s1_start_px + 10.0 * dx
    s1_end_py = s1_start_py + 10.0 * dy
    wcx = (cx - s1_end_px) / initial_zoom
    wcy = (cy - s1_end_py) / initial_zoom

    if stage_idx == 2:
        phase = math.fmod(pos, 32.0)
        exp = min(phase, 32.0 - phase)
        z = max(LD_MIN_ZOOM, min(LD_MAX_ZOOM, initial_zoom * pow(1.2, exp)))
        return (z, cx - wcx * z, cy - wcy * z)

    if stage_idx == 3:
        s3_base = max(LD_MIN_ZOOM, min(LD_MAX_ZOOM, initial_zoom * pow(1.2, 6.0)))
        phase = math.fmod(pos, 32.0)
        exp = min(phase, 6.0) if phase < 16.0 else 6.0 - min(phase - 16.0, 6.0)
        z = max(LD_MIN_ZOOM, min(LD_MAX_ZOOM, s3_base * pow(1.15, exp)))
        return (z, cx - wcx * z, cy - wcy * z)

    d = pan_dist(pos)
    return (initial_zoom, -ox * initial_zoom + d * dx, -oy * initial_zoom + d * dy)


def validate_renderer(job, allow_legacy_metadata=False):
    if not job['variant'].startswith('gtk4_'):
        return
    base_name = job['variant'].removesuffix('_before')
    requested = DEFAULT_VARIANTS[base_name]['env']['GSK_RENDERER']
    expected = {'vulkan': 'GskVulkanRenderer', 'gl': 'GskGLRenderer',
                'cairo': 'GskCairoRenderer'}[requested]
    fields = ('toolkit', 'gsk_renderer', 'draw_callback_role')
    for stage in job.get('stages', []):
        if allow_legacy_metadata and not any(key in stage for key in fields):
            continue  # Historical camera/memory checks only; backend is unconfirmed.
        if stage.get('toolkit') != 'gtk4':
            raise AssertionError(f'{job["variant"]}: missing/incorrect toolkit metadata')
        actual = stage.get('gsk_renderer')
        if actual != expected:
            raise AssertionError(
                f'{job["variant"]}: requested {requested}, actual renderer {actual!r}; '
                f'expected {expected}. Backend unavailable or fallback; not a matched run.')
        if stage.get('draw_callback_role') != 'cairo_recording_only':
            raise AssertionError(f'{job["variant"]}: incorrect draw_callback_role metadata')


def _resolve_layout_mode(mode, variant):
    if mode in LAYOUT_PROFILES:
        return mode
    if mode == 'historical':
        return 'hidden-titlebar'
    if mode == 'current':
        base_name = variant.removesuffix('_before')
        cfg = DEFAULT_VARIANTS.get(base_name, {})
        return 'editor-header' if cfg.get('scope') == 'full_editor_gtk4' else 'hidden-titlebar'
    raise AssertionError(f'Unknown layout profile {mode!r} for {variant}')


def resolve_layout_profile(variant, job=None, layout_profile='auto', before_layout_profile=None):
    """Resolve explicit layout profile for current, historical, or before-build runs."""
    job_profile = job.get('layout_profile') if job else None
    if job_profile is not None and job_profile not in LAYOUT_PROFILES:
        raise AssertionError(f'Unknown recorded layout_profile {job_profile!r} in {variant}')
    if variant.endswith('_before'):
        if before_layout_profile not in (None, 'auto'):
            return _resolve_layout_mode(before_layout_profile, variant)
        if layout_profile not in (None, 'auto'):
            return _resolve_layout_mode(layout_profile, variant)
        if job_profile is not None:
            return job_profile
        return _resolve_layout_mode('current', variant)
    if layout_profile not in (None, 'auto'):
        return _resolve_layout_mode(layout_profile, variant)
    if job_profile is not None:
        return job_profile
    return _resolve_layout_mode('current', variant)


def expected_fs_canvas(variant, job=None, layout_profile='auto', before_layout_profile=None):
    """Return expected logical fullscreen canvas dimensions for explicit layout profile."""
    profile = resolve_layout_profile(
        variant, job=job, layout_profile=layout_profile,
        before_layout_profile=before_layout_profile,
    )
    return LAYOUT_PROFILES[profile]


def validate_single_run(job, enforce_strict=True, allow_legacy_metadata=False,
                        layout_profile='auto', before_layout_profile=None):
    """Assert single-run canvas dimensions, HiDPI scale, zoom trajectory, and idle stability."""
    stages = job.get('stages', [])
    names = [s.get('scenario') for s in stages]
    if names != EXPECTED_SCENARIOS:
        raise AssertionError(f'Unexpected stages for {job["case"]} {job["variant"]}: {names}')

    validate_renderer(job, allow_legacy_metadata=allow_legacy_metadata)
    if not enforce_strict:
        return

    req_zoom = job['zoom']
    profile_name = resolve_layout_profile(
        job['variant'], job=job, layout_profile=layout_profile,
        before_layout_profile=before_layout_profile,
    )
    fs_canvas = LAYOUT_PROFILES[profile_name]
    for idx, st in enumerate(stages):
        exp_w, exp_h = STAGE0_CANVAS if idx == 0 else fs_canvas
        if st.get('width') != exp_w or st.get('height') != exp_h:
            hint = (
                ' (or pass --layout-profile historical for pre-toolbar historical reports)'
                if job.get('layout_profile') is None and (st.get('width'), st.get('height')) == VIEWER_FS_CANVAS
                else ''
            )
            raise AssertionError(
                f'{job["case"]} {job["variant"]} run={job["run"]} stage={st["scenario"]}: '
                f'expected canvas {exp_w}x{exp_h} (profile={profile_name}), '
                f'got {st.get("width")}x{st.get("height")}{hint}'
            )
        if st.get('scale') != EXPECTED_SCALE:
            raise AssertionError(
                f'{job["case"]} {job["variant"]} run={job["run"]} stage={st["scenario"]}: '
                f'expected scale={EXPECTED_SCALE}, got {st.get("scale")}'
            )
        if abs(st.get('requested_initial_zoom', -1) - req_zoom) > 1e-9:
            raise AssertionError(
                f'{job["case"]} {job["variant"]} run={job["run"]} stage={st["scenario"]}: '
                f'requested_initial_zoom={st.get("requested_initial_zoom")} != {req_zoom}'
            )
        if idx in (0, 1, 4):
            for zkey in ('stage_start_zoom', 'stage_end_zoom'):
                if abs(st.get(zkey, -1) - req_zoom) > 1e-6:
                    raise AssertionError(
                        f'{job["case"]} {job["variant"]} run={job["run"]} stage={st["scenario"]}: '
                        f'{zkey}={st.get(zkey)} != {req_zoom}'
                    )
        if st.get('camera_updates', 0) <= 0:
            raise AssertionError(
                f'{job["case"]} {job["variant"]} run={job["run"]} stage={st["scenario"]}: '
                f'camera_updates={st.get("camera_updates")}'
            )

    s_rapid = stages[2]
    s_pause = stages[3]
    if s_rapid.get('stage_end_zoom', 0) <= req_zoom * 1.5:
        raise AssertionError(
            f'{job["case"]} {job["variant"]} run={job["run"]} rapid-zoom ended too low: '
            f'{s_rapid.get("stage_end_zoom")} for base={req_zoom}'
        )
    if abs(s_pause.get('stage_start_zoom', 0) - s_rapid.get('stage_end_zoom', 0)) > 1e-6:
        raise AssertionError(
            f'{job["case"]} {job["variant"]} run={job["run"]} zoom-with-pauses start mismatch'
        )
    if abs(s_pause.get('stage_end_zoom', 0) - s_pause.get('stage_start_zoom', 0)) > 1e-6:
        raise AssertionError(
            f'{job["case"]} {job["variant"]} run={job["run"]} zoom-with-pauses end drifted: '
            f'{s_pause.get("stage_start_zoom")} -> {s_pause.get("stage_end_zoom")}'
        )
    if stages[-1].get('idle_draws', -1) != 0:
        raise AssertionError(
            f'{job["case"]} {job["variant"]} run={job["run"]} idle_draws={stages[-1].get("idle_draws")}'
        )

    # Strict canonical camera route & keyframe curve verification
    case_cfg = DEFAULT_CASES[job['case']]
    ox, oy = case_cfg['x'], case_cfg['y']
    for idx, st in enumerate(stages):
        if not st.get('canonical_route'):
            raise AssertionError(
                f'{job["case"]} {job["variant"]} run={job["run"]} stage={st["scenario"]}: '
                'missing canonical_route=True'
            )
        cur_w, cur_h = st['width'], st['height']
        s0_w, s0_h = STAGE0_CANVAS
        ez0, epx0, epy0 = expected_canonical_camera(idx, req_zoom, ox, oy, s0_w, s0_h, cur_w, cur_h, 0.0)
        ez1, epx1, epy1 = expected_canonical_camera(idx, req_zoom, ox, oy, s0_w, s0_h, cur_w, cur_h, 1.0)
        for label, actual, exp, tol in (
            ('stage_start_zoom', st.get('stage_start_zoom'), ez0, 1e-6),
            ('stage_start_pan_x', st.get('stage_start_pan_x'), epx0, 1e-2),
            ('stage_start_pan_y', st.get('stage_start_pan_y'), epy0, 1e-2),
            ('stage_end_zoom', st.get('stage_end_zoom'), ez1, 1e-6),
            ('stage_end_pan_x', st.get('stage_end_pan_x'), epx1, 1e-2),
            ('stage_end_pan_y', st.get('stage_end_pan_y'), epy1, 1e-2),
        ):
            if actual is None or abs(actual - exp) > tol:
                raise AssertionError(
                    f'{job["case"]} {job["variant"]} run={job["run"]} stage={st["scenario"]} '
                    f'{label}={actual} != expected={exp} (tol={tol})'
                )
        kfs = st.get('keyframes', [])
        if [k.get('checkpoint_u') for k in kfs] != list(BENCH_CHECKPOINTS):
            raise AssertionError(
                f'{job["case"]} {job["variant"]} run={job["run"]} stage={st["scenario"]}: '
                f'unexpected keyframe checkpoints {[k.get("checkpoint_u") for k in kfs]}'
            )
        prev_u = -1.0
        for k in kfs:
            au = k.get('actual_u', -1.0)
            cp = k['checkpoint_u']
            if au < prev_u or (cp == 1.0 and abs(au - 1.0) > 1e-9) or (cp < 1.0 and abs(au - cp) > 0.06):
                raise AssertionError(
                    f'{job["case"]} {job["variant"]} run={job["run"]} stage={st["scenario"]}: '
                    f'checkpoint {cp} actual_u={au} out of bounds'
                )
            prev_u = au
            kz, kpx, kpy = expected_canonical_camera(idx, req_zoom, ox, oy, s0_w, s0_h, cur_w, cur_h, au)
            if abs(k['zoom'] - kz) > 1e-6 or abs(k['pan_x'] - kpx) > 1e-2 or abs(k['pan_y'] - kpy) > 1e-2:
                raise AssertionError(
                    f'{job["case"]} {job["variant"]} run={job["run"]} stage={st["scenario"]} '
                    f'keyframe u={au:.4f} off-curve: got=({k["zoom"]:.6f},{k["pan_x"]:.3f},{k["pan_y"]:.3f}) '
                    f'vs exp=({kz:.6f},{kpx:.3f},{kpy:.3f})'
                )


def _validate_paired_runs(case, zoom, variant, run_id, jb, jv):
    """Verify two paired runs executed on equal viewports, workload, camera, and visibility."""
    for sb, sv in zip(jb['stages'], jv['stages']):
        if sb['objects'] != sv['objects']:
            raise AssertionError(f'Object count mismatch ({case}, z={zoom}, run={run_id})')
        bw, bh = sb.get('width'), sb.get('height')
        vw, vh = sv.get('width'), sv.get('height')
        if (bw, bh) != (vw, vh):
            raise AssertionError(
                f'Viewport mismatch ({case}, z={zoom}, {variant} vs {jb["variant"]} '
                f'run={run_id} {sb["scenario"]}): '
                f'base={bw}x{bh} vs var={vw}x{vh} '
                '(matched performance acceptance requires equal viewports)'
            )
        for key, tol in (
            ('stage_start_zoom', 1e-6),
            ('stage_end_zoom', 1e-6),
            ('stage_start_pan_x', 1e-2),
            ('stage_start_pan_y', 1e-2),
            ('stage_end_pan_x', 1e-2),
            ('stage_end_pan_y', 1e-2),
        ):
            if abs(sb[key] - sv[key]) > tol:
                raise AssertionError(
                    f'Camera mismatch ({case}, z={zoom}, {variant} run={run_id} {sb["scenario"]} {key}): '
                    f'base={sb[key]} vs var={sv[key]}'
                )
        if sb['scenario'] in ('half-pan', 'fullscreen-pan', 'fullscreen-pan-repeat'):
            vb = sb['visible_candidates_max_sampled']
            vv = sv['visible_candidates_max_sampled']
            tol = max(5, int(0.15 * max(1, vb)))
            if abs(vb - vv) > tol:
                raise AssertionError(
                    f'Visibility divergence ({case}, z={zoom}, {variant} run={run_id} {sb["scenario"]}): '
                    f'base={vb} vs var={vv} (tol={tol})'
                )


def validate_paired_cohorts(jobs, min_runs=3, baseline_variant='gtk3_canonical',
                            allow_legacy_metadata=False, layout_profile='auto',
                            before_layout_profile=None):
    """Verify >= min_runs alternating pairs and exact canonical camera parity against baseline."""
    by_key = {(j['case'], j['zoom'], j['variant'], j['run']): j for j in jobs}
    combos = sorted({(j['case'], j['zoom'], j['variant']) for j in jobs if j['variant'] != baseline_variant})
    if not combos:
        raise AssertionError('No comparison cohorts found')

    summary = []
    for case, zoom, variant in combos:
        base_runs = sorted(j['run'] for j in jobs if j['case'] == case and j['zoom'] == zoom and j['variant'] == baseline_variant)
        var_runs = sorted(j['run'] for j in jobs if j['case'] == case and j['zoom'] == zoom and j['variant'] == variant)
        shared = sorted(set(base_runs) & set(var_runs))
        if len(shared) < min_runs:
            raise AssertionError(
                f'Cohort ({case}, z={zoom}, {variant} vs {baseline_variant}) has {len(shared)} paired runs, need >= {min_runs}'
            )
        seen_base_first = 0
        seen_var_first = 0
        for r in shared:
            jb = by_key[(case, zoom, baseline_variant, r)]
            jv = by_key[(case, zoom, variant, r)]
            validate_single_run(
                jb, enforce_strict=True, allow_legacy_metadata=allow_legacy_metadata,
                layout_profile=layout_profile, before_layout_profile=before_layout_profile,
            )
            validate_single_run(
                jv, enforce_strict=True, allow_legacy_metadata=allow_legacy_metadata,
                layout_profile=layout_profile, before_layout_profile=before_layout_profile,
            )
            tb = jb.get('started_at_epoch')
            tv = jv.get('started_at_epoch')
            if tb is not None and tv is not None:
                if tb < tv:
                    seen_base_first += 1
                else:
                    seen_var_first += 1
            _validate_paired_runs(case, zoom, variant, r, jb, jv)
        if seen_base_first + seen_var_first == len(shared) and (seen_base_first == 0 or seen_var_first == 0):
            raise AssertionError(
                f'Cohort ({case}, z={zoom}, {variant}) did not alternate order across runs: '
                f'base_first={seen_base_first}, var_first={seen_var_first}'
            )
        summary.append(
            f'{case} z={zoom} {variant}: {len(shared)} paired runs OK '
            f'(order: base_first={seen_base_first}, var_first={seen_var_first})'
        )
    return summary


MAX_PROCESS_BYTES = 250 * 1000 * 1000
MAX_RASTER_MIB = 32.0
MAX_FRAME_P95_MS = 18.5
MAX_PRES_P95_MS = 20.0
MIN_SHARPEN_GATE_MS = 500.0
MAX_CPU_REGRESSION_PCT = 5.0
MAX_IDLE_CPU_PCT = 1.0


def _require_finite_number(mapping, key, ctx, *, min_value=None, positive=False):
    if not isinstance(mapping, dict) or key not in mapping:
        raise AssertionError(f'{ctx}: missing measurement {key}')
    val = mapping[key]
    if isinstance(val, bool) or not isinstance(val, (int, float)):
        raise AssertionError(f'{ctx}: invalid measurement {key}={val!r}')
    num = float(val)
    if not math.isfinite(num):
        raise AssertionError(f'{ctx}: non-finite measurement {key}={val!r}')
    if positive and num <= 0.0:
        raise AssertionError(f'{ctx}: non-positive measurement {key}={num}')
    if min_value is not None and num < min_value:
        raise AssertionError(f'{ctx}: out-of-range measurement {key}={num} < {min_value}')
    return num


def _job_ctx(job, stage=None):
    base = f'{job.get("case")} z={job.get("zoom")} {job.get("variant")} run={job.get("run")}'
    return f'{base} {stage["scenario"]}' if stage is not None else base


def _job_process_cpu(job):
    ctx = _job_ctx(job)
    stages = job.get('stages') or []
    mem = job.get('memory')
    if stages and 'process_cpu_seconds' in stages[-1]:
        return _require_finite_number(stages[-1], 'process_cpu_seconds', ctx, positive=True)
    if isinstance(mem, dict) and 'sampled_cpu_seconds' in mem:
        return _require_finite_number(mem, 'sampled_cpu_seconds', ctx, positive=True)
    raise AssertionError(f'{ctx}: missing whole-process CPU measurement')


def _validate_job_telemetry(job):
    ctx = _job_ctx(job)
    mem = job.get('memory')
    _require_finite_number(mem, 'conservative_peak_bytes', ctx, positive=True)
    _job_process_cpu(job)
    stages = job.get('stages') or []
    if len(stages) != len(EXPECTED_SCENARIOS):
        raise AssertionError(f'{ctx}: expected {len(EXPECTED_SCENARIOS)} stages, got {len(stages)}')
    last = stages[-1]
    last_ctx = _job_ctx(job, last)
    idle_draws = _require_finite_number(last, 'idle_draws', last_ctx, min_value=0.0)
    if not idle_draws.is_integer():
        raise AssertionError(f'{last_ctx}: non-integer measurement idle_draws={idle_draws}')
    _require_finite_number(last, 'idle_cpu_percent_one_core', last_ctx, min_value=0.0)
    _require_finite_number(last, 'settled_raster_MiB', last_ctx, min_value=0.0)
    for st in stages:
        st_ctx = _job_ctx(job, st)
        _require_finite_number(st, 'raster_MiB', st_ctx, min_value=0.0)
        if 'settled_raster_MiB' in st:
            _require_finite_number(st, 'settled_raster_MiB', st_ctx, min_value=0.0)
        for key in (
            'cpu_percent_one_core',
            'settle_ms',
            'frame_interval_p95_ms',
            'presentation_interval_p95_ms',
        ):
            _require_finite_number(st, key, st_ctx, positive=True)


def _evaluate_cohort_metrics(case, zoom, baseline_name, variant_name, b_jobs, v_jobs,
                             rel_settle_factor=1.1):
    """Evaluate all resource, pacing, settle, idle, active CPU, and whole-process CPU gates."""
    for j in b_jobs:
        _validate_job_telemetry(j)
    for j in v_jobs:
        _validate_job_telemetry(j)

    failures = []
    max_cons_bytes = max(int(j['memory']['conservative_peak_bytes']) for j in v_jobs)
    if max_cons_bytes > MAX_PROCESS_BYTES:
        failures.append(f'conservative_peak_bytes={max_cons_bytes} > {MAX_PROCESS_BYTES}')

    max_raster = max(
        max(
            float(s['raster_MiB']),
            float(s['settled_raster_MiB']) if 'settled_raster_MiB' in s else 0.0,
        )
        for j in v_jobs for s in j['stages']
    )
    if max_raster > MAX_RASTER_MIB:
        failures.append(f'max_raster_MiB={max_raster:.2f} > {MAX_RASTER_MIB}')

    idle_draws = max(int(j['stages'][-1]['idle_draws']) for j in v_jobs)
    idle_cpu = max(float(j['stages'][-1]['idle_cpu_percent_one_core']) for j in v_jobs)
    if idle_draws != 0 or idle_cpu >= MAX_IDLE_CPU_PCT:
        failures.append(f'idle_draws={idle_draws}, idle_cpu={idle_cpu:.3f}%')

    base_whole_cpu = statistics.median(_job_process_cpu(j) for j in b_jobs)
    var_whole_cpu = statistics.median(_job_process_cpu(j) for j in v_jobs)
    whole_cpu_pct = (var_whole_cpu - base_whole_cpu) / base_whole_cpu * 100.0
    if whole_cpu_pct > MAX_CPU_REGRESSION_PCT:
        failures.append(
            f'whole_process_cpu +{whole_cpu_pct:.1f}% ({var_whole_cpu:.2f}s vs {base_whole_cpu:.2f}s) > +{MAX_CPU_REGRESSION_PCT:.1f}%'
        )

    stage_lines = []
    for idx, scenario in enumerate(EXPECTED_SCENARIOS):
        b_cpu = statistics.median(float(j['stages'][idx]['cpu_percent_one_core']) for j in b_jobs)
        v_cpu = statistics.median(float(j['stages'][idx]['cpu_percent_one_core']) for j in v_jobs)
        active_pct = (v_cpu - b_cpu) / b_cpu * 100.0

        b_settle = statistics.median(float(j['stages'][idx]['settle_ms']) for j in b_jobs)
        v_settle = statistics.median(float(j['stages'][idx]['settle_ms']) for j in v_jobs)
        settle_limit = max(MIN_SHARPEN_GATE_MS, rel_settle_factor * b_settle) if rel_settle_factor else MIN_SHARPEN_GATE_MS

        v_frame_p95 = statistics.median(float(j['stages'][idx]['frame_interval_p95_ms']) for j in v_jobs)
        v_pres_p95 = statistics.median(float(j['stages'][idx]['presentation_interval_p95_ms']) for j in v_jobs)

        if active_pct > MAX_CPU_REGRESSION_PCT:
            failures.append(f'{scenario} active_stage_cpu +{active_pct:.1f}% > +{MAX_CPU_REGRESSION_PCT:.1f}%')
        if v_settle > settle_limit:
            failures.append(f'{scenario} settle_ms={v_settle:.1f}ms > limit={settle_limit:.1f}ms')
        if v_frame_p95 > MAX_FRAME_P95_MS:
            failures.append(f'{scenario} frame_p95={v_frame_p95:.2f}ms > {MAX_FRAME_P95_MS}')
        if v_pres_p95 > MAX_PRES_P95_MS:
            failures.append(f'{scenario} pres_p95={v_pres_p95:.2f}ms > {MAX_PRES_P95_MS}')

        stage_lines.append({
            'scenario': scenario,
            'active_cpu_base_pct': b_cpu,
            'active_cpu_var_pct': v_cpu,
            'active_cpu_delta_pct': active_pct,
            'settle_base_ms': b_settle,
            'settle_var_ms': v_settle,
            'settle_limit_ms': settle_limit,
            'frame_p95_ms': v_frame_p95,
            'pres_p95_ms': v_pres_p95,
        })

    return {
        'case': case,
        'zoom': zoom,
        'baseline': baseline_name,
        'variant': variant_name,
        'runs': len(v_jobs),
        'passed': not failures,
        'failures': failures,
        'max_conservative_bytes': max_cons_bytes,
        'max_raster_MiB': max_raster,
        'idle_draws': idle_draws,
        'idle_cpu_percent': idle_cpu,
        'whole_process_cpu_base_s': base_whole_cpu,
        'whole_process_cpu_var_s': var_whole_cpu,
        'whole_process_cpu_delta_pct': whole_cpu_pct,
        'stages': stage_lines,
    }


def evaluate_performance_gates(jobs, baseline_variant='gtk3_canonical', min_runs=3,
                               allow_legacy_metadata=False, layout_profile='auto',
                               before_layout_profile=None):
    """Evaluate resource, pacing, settle, active-stage CPU, and whole-process CPU gates."""
    validate_paired_cohorts(
        jobs, min_runs=min_runs, baseline_variant=baseline_variant,
        allow_legacy_metadata=allow_legacy_metadata, layout_profile=layout_profile,
        before_layout_profile=before_layout_profile,
    )
    by_key = {(j['case'], j['zoom'], j['variant'], j['run']): j for j in jobs}
    combos = sorted({(j['case'], j['zoom'], j['variant']) for j in jobs if j['variant'] != baseline_variant})

    reports = []
    for case, zoom, variant in combos:
        base_runs = {j['run'] for j in jobs if j['case'] == case and j['zoom'] == zoom and j['variant'] == baseline_variant}
        var_runs = {j['run'] for j in jobs if j['case'] == case and j['zoom'] == zoom and j['variant'] == variant}
        shared = sorted(base_runs & var_runs)
        b_jobs = [by_key[(case, zoom, baseline_variant, r)] for r in shared]
        v_jobs = [by_key[(case, zoom, variant, r)] for r in shared]
        rel = None if baseline_variant.endswith('_before') else 1.1
        reports.append(_evaluate_cohort_metrics(case, zoom, baseline_variant, variant, b_jobs, v_jobs, rel))

    all_failures = [f'{r["case"]} z={r["zoom"]} {r["variant"]}: {msg}' for r in reports for msg in r['failures']]
    if all_failures:
        raise AssertionError('Performance gates FAILED: ' + '; '.join(all_failures))
    return reports


def evaluate_before_after_reports(before_jobs, after_jobs, min_runs=1,
                                  layout_profile='auto', before_layout_profile=None):
    """Evaluate two single/multi-run reports as paired before/after candidates."""
    by_b = {(j['case'], j['zoom'], j['variant'], j['run']): j for j in before_jobs}
    by_a = {(j['case'], j['zoom'], j['variant'], j['run']): j for j in after_jobs}
    grouped = {}
    for key in sorted(set(by_b) & set(by_a)):
        grouped.setdefault(key[:3], []).append(key[3])
    if not grouped:
        raise AssertionError('No overlapping before/after runs found')

    reports = []
    for (case, zoom, variant), runs in sorted(grouped.items()):
        if len(runs) < min_runs:
            raise AssertionError(f'Before/after ({case}, z={zoom}, {variant}) has {len(runs)} runs, need >= {min_runs}')
        b_jobs = [by_b[(case, zoom, variant, r)] for r in sorted(runs)]
        a_jobs = [by_a[(case, zoom, variant, r)] for r in sorted(runs)]
        for jb, ja in zip(b_jobs, a_jobs):
            validate_single_run(
                jb, enforce_strict=True,
                layout_profile=before_layout_profile or layout_profile,
                before_layout_profile=before_layout_profile,
            )
            validate_single_run(
                ja, enforce_strict=True, layout_profile=layout_profile,
                before_layout_profile=before_layout_profile,
            )
            _validate_paired_runs(case, zoom, variant, jb['run'], jb, ja)
            if jb is not b_jobs[0]:
                _validate_paired_runs(case, zoom, variant, jb['run'], b_jobs[0], jb)
        reports.append(_evaluate_cohort_metrics(case, zoom, f'{variant}_before', variant, b_jobs, a_jobs, None))

    all_failures = [f'{r["case"]} z={r["zoom"]} {r["variant"]}: {msg}' for r in reports for msg in r['failures']]
    if all_failures:
        raise AssertionError('Before/after gates FAILED: ' + '; '.join(all_failures))
    return reports


def diagnose_unequal_viewport_runs(jobs, baseline_variant='gtk3_canonical', min_runs=1,
                                   allow_legacy_metadata=False, layout_profile='auto',
                                   before_layout_profile=None):
    """Produce explicitly non-acceptance diagnostics for unequal-viewport comparisons."""
    by_key = {(j['case'], j['zoom'], j['variant'], j['run']): j for j in jobs}
    combos = sorted({(j['case'], j['zoom'], j['variant']) for j in jobs if j['variant'] != baseline_variant})
    if not combos:
        raise AssertionError('No comparison cohorts found')

    diags = []
    for case, zoom, variant in combos:
        base_runs = sorted(j['run'] for j in jobs if j['case'] == case and j['zoom'] == zoom and j['variant'] == baseline_variant)
        var_runs = sorted(j['run'] for j in jobs if j['case'] == case and j['zoom'] == zoom and j['variant'] == variant)
        shared = sorted(set(base_runs) & set(var_runs))
        if len(shared) < min_runs:
            raise AssertionError(
                f'Cohort ({case}, z={zoom}, {variant} vs {baseline_variant}) has {len(shared)} paired runs, need >= {min_runs}'
            )
        b_jobs = [by_key[(case, zoom, baseline_variant, r)] for r in shared]
        v_jobs = [by_key[(case, zoom, variant, r)] for r in shared]
        for j in b_jobs + v_jobs:
            validate_single_run(
                j, enforce_strict=True, allow_legacy_metadata=allow_legacy_metadata,
                layout_profile=layout_profile, before_layout_profile=before_layout_profile,
            )
            _validate_job_telemetry(j)
        for jb, jv in zip(b_jobs, v_jobs):
            for sb, sv in zip(jb['stages'], jv['stages']):
                if sb['objects'] != sv['objects']:
                    raise AssertionError(f'Object count mismatch ({case}, z={zoom}, run={jb["run"]})')
        b_fs = (b_jobs[0]['stages'][1]['width'], b_jobs[0]['stages'][1]['height'])
        v_fs = (v_jobs[0]['stages'][1]['width'], v_jobs[0]['stages'][1]['height'])
        b_cpu = statistics.median(_job_process_cpu(j) for j in b_jobs)
        v_cpu = statistics.median(_job_process_cpu(j) for j in v_jobs)
        diags.append({
            'status': 'diagnostic_unequal_viewports',
            'matched_benchmark': False,
            'accepted': False,
            'case': case,
            'zoom': zoom,
            'baseline': baseline_variant,
            'variant': variant,
            'runs': len(shared),
            'base_fullscreen_canvas': b_fs,
            'var_fullscreen_canvas': v_fs,
            'pixel_area_ratio': (v_fs[0] * v_fs[1]) / max(1, b_fs[0] * b_fs[1]),
            'whole_process_cpu_base_s': b_cpu,
            'whole_process_cpu_var_s': v_cpu,
            'max_conservative_bytes': max(int(j['memory']['conservative_peak_bytes']) for j in v_jobs),
            'max_raster_MiB': max(float(s['raster_MiB']) for j in v_jobs for s in j['stages']),
            'idle_draws': max(int(j['stages'][-1]['idle_draws']) for j in v_jobs),
        })
    return diags


def _print_gate_reports(reports):
    for r in reports:
        print(
            f'[gates ] {r["case"]} z={r["zoom"]} {r["variant"]} vs {r["baseline"]} ({r["runs"]} runs): '
            f'whole_process_cpu={r["whole_process_cpu_var_s"]:.2f}s vs {r["whole_process_cpu_base_s"]:.2f}s '
            f'({r["whole_process_cpu_delta_pct"]:+.1f}%) cons={r["max_conservative_bytes"]/1e6:.2f}MB '
            f'raster={r["max_raster_MiB"]:.2f}MiB idle_draws={r["idle_draws"]}'
        )
        for s in r['stages']:
            print(
                f'         {s["scenario"]:22s} active_cpu={s["active_cpu_var_pct"]:.1f}% '
                f'({s["active_cpu_delta_pct"]:+.1f}% vs {s["active_cpu_base_pct"]:.1f}%) '
                f'settle={s["settle_var_ms"]:.1f}ms (base={s["settle_base_ms"]:.1f}, lim={s["settle_limit_ms"]:.1f}) '
                f'f95={s["frame_p95_ms"]:.2f}ms p95={s["pres_p95_ms"]:.2f}ms'
            )


def _cleanup_child(proc):
    if proc.poll() is None:
        proc.kill()
    try:
        proc.communicate(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.communicate()


def run_job(case_name, case_cfg, zoom, variant_name, variant_cfg, run_index,
            idle_seconds, short_mode, enforce_strict=True):
    started_epoch = time.time()
    with tempfile.TemporaryDirectory(prefix='sidesketch-eval-') as tmp:
        tmp_path = Path(tmp)
        drawing_copy = tmp_path / Path(case_cfg['path']).name
        shutil.copy2(case_cfg['path'], drawing_copy)
        out_path = tmp_path / 'bench.json'
        home_dir = tmp_path / 'home'
        cfg_dir = tmp_path / 'cfg'
        data_dir = tmp_path / 'data'
        cache_dir = tmp_path / 'cache'
        for d in (home_dir, cfg_dir, data_dir, cache_dir):
            d.mkdir(parents=True, exist_ok=True)

        env = os.environ.copy()
        env.update({
            'HOME': str(home_dir),
            'XDG_CONFIG_HOME': str(cfg_dir),
            'XDG_DATA_HOME': str(data_dir),
            'XDG_CACHE_HOME': str(cache_dir),
            'SIDESKETCH_BENCH_OUTPUT': str(out_path),
            'SIDESKETCH_BENCH_X': repr(case_cfg['x']),
            'SIDESKETCH_BENCH_Y': repr(case_cfg['y']),
            'SIDESKETCH_BENCH_ZOOM': repr(zoom),
            'SIDESKETCH_BENCH_IDLE_SECONDS': str(idle_seconds),
        })
        if short_mode:
            env['SIDESKETCH_BENCH_SHORT'] = '1'
        else:
            env.pop('SIDESKETCH_BENCH_SHORT', None)
        env.update(variant_cfg['env'])

        proc = subprocess.Popen(
            [variant_cfg['binary'], str(drawing_copy)],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        sampler = None
        communicated = False
        try:
            sampler = SynchronizedSampler(proc.pid, interval=0.04)
            if not float_and_size_window(proc.pid, width=STAGE0_CANVAS[0], height=834):
                raise RuntimeError(f'Timed out waiting to size Hyprland window for pid={proc.pid}')
            stdout, stderr = proc.communicate(timeout=120)
            communicated = True
        except subprocess.TimeoutExpired as exc:
            _cleanup_child(proc)
            communicated = True
            raise RuntimeError(f'Timed out running {case_name} {variant_name} z={zoom}') from exc
        finally:
            try:
                if not communicated:
                    _cleanup_child(proc)
            finally:
                if sampler is not None:
                    sample_summary = sampler.close()

        if proc.returncode != 0:
            raise RuntimeError(
                f'Job {case_name} {variant_name} z={zoom} failed ({proc.returncode}): {stderr}')

        stages = json.loads(out_path.read_text())
        mem_summary = sample_summary['memory']
        gpu_summary = sample_summary['gpu']
        sync_summary = sample_summary['synchronized']
        peak_rss = mem_summary['peak']['rss_bytes']
        peak_pss = mem_summary['peak_pss_bytes']
        peak_hwm = mem_summary['peak_hwm_bytes']
        cons_peak = mem_summary['conservative_peak_bytes']
        budget_250mb_bytes = 250 * 1000 * 1000
        budget_250mib_bytes = 250 * 1024 * 1024
        job_layout_profile = resolve_layout_profile(
            variant_name,
            layout_profile=variant_cfg.get('layout_profile', 'auto'),
            before_layout_profile=variant_cfg.get('before_layout_profile'),
        )
        job = {
            'case': case_name,
            'zoom': zoom,
            'variant': variant_name,
            'scope': variant_cfg['scope'],
            'layout_profile': job_layout_profile,
            'run': run_index,
            'started_at_epoch': started_epoch,
            'finished_at_epoch': time.time(),
            'stages': stages,
            'memory': mem_summary,
            'gpu': gpu_summary,
            'synchronized': sync_summary,
            'stderr': stderr.strip(),
            'budget': {
                'peak_rss_MiB': peak_rss / 1048576.0,
                'peak_pss_MiB': peak_pss / 1048576.0,
                'peak_hwm_MiB': peak_hwm / 1048576.0,
                'conservative_peak_MiB': cons_peak / 1048576.0,
                'peak_rss_MB_decimal': peak_rss / 1e6,
                'conservative_peak_MB_decimal': cons_peak / 1e6,
                'within_250MB_decimal_conservative': cons_peak <= budget_250mb_bytes,
                'within_250MB_decimal_rss': peak_rss <= budget_250mb_bytes,
                'within_250MiB_rss': peak_rss <= budget_250mib_bytes,
            },
        }
        validate_single_run(job, enforce_strict=enforce_strict, layout_profile=job_layout_profile)
        return job


def save_report(path, jobs):
    path.parent.mkdir(parents=True, exist_ok=True)
    payload = {
        'generated_at': time.strftime('%Y-%m-%dT%H:%M:%S%z'),
        'jobs': jobs,
    }
    path.write_text(json.dumps(payload, indent=2) + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cases', nargs='+', choices=tuple(DEFAULT_CASES),
                        default=['fixture-7616', 'fixture-10000', 'real-ui-design'])
    parser.add_argument('--zooms', type=float, nargs='+', default=[0.1, 1.0])
    parser.add_argument('--variants', nargs='+', choices=tuple(DEFAULT_VARIANTS),
                        default=['gtk3_canonical', 'gtk4_vulkan'])
    baseline_choices = tuple(DEFAULT_VARIANTS) + tuple(f'{k}_before' for k in DEFAULT_VARIANTS)
    parser.add_argument('--baseline', choices=baseline_choices, default='gtk3_canonical')
    parser.add_argument('--runs', type=int, default=3)
    parser.add_argument('--idle-seconds', type=int, default=10)
    parser.add_argument('--full-frames', action='store_true')
    parser.add_argument('--no-strict', action='store_true')
    parser.add_argument('--resume', action='store_true')
    parser.add_argument('--validate', type=Path, help='Validate an existing comparison.json without running')
    parser.add_argument('--allow-legacy-metadata', action='store_true',
                        help='Offline validation only: allow historical reports without renderer metadata')
    parser.add_argument('--check-cohorts', action='store_true', help='Require >= 3 alternating paired cohorts at exit')
    parser.add_argument('--check-gates', action='store_true',
                        help='Evaluate sharpening, pacing, memory, raster, idle, active CPU, and whole-process CPU gates')
    parser.add_argument('--validate-before-after', nargs=2, type=Path, metavar=('BEFORE', 'AFTER'),
                        help='Evaluate two single/multi-run reports as paired before/after candidates')
    parser.add_argument('--before-binary', type=Path,
                        help='Alternate binary for paired alternating before/after runs of --variants')
    parser.add_argument('--layout-profile', choices=LAYOUT_PROFILE_CHOICES, default='auto',
                        help='Explicit fullscreen layout profile (auto, current, historical, editor-header, hidden-titlebar)')
    parser.add_argument('--before-layout-profile', choices=LAYOUT_PROFILE_CHOICES, default=None,
                        help='Explicit fullscreen layout profile for *_before runs or BEFORE reports')
    parser.add_argument('--diagnostic-unequal-viewports', action='store_true',
                        help='Emit non-acceptance diagnostic summary when comparing unequal viewports (disallows --check-cohorts/--check-gates)')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()

    if args.allow_legacy_metadata and not args.validate:
        parser.error('--allow-legacy-metadata is only valid with --validate')
    if args.diagnostic_unequal_viewports and (args.check_cohorts or args.check_gates):
        parser.error('--diagnostic-unequal-viewports cannot be combined with --check-cohorts or --check-gates')

    if args.validate_before_after:
        b_jobs = json.loads(args.validate_before_after[0].read_text()).get('jobs', [])
        a_jobs = json.loads(args.validate_before_after[1].read_text()).get('jobs', [])
        reports = evaluate_before_after_reports(
            b_jobs, a_jobs, min_runs=args.runs,
            layout_profile=args.layout_profile,
            before_layout_profile=args.before_layout_profile,
        )
        _print_gate_reports(reports)
        return

    if args.validate:
        if args.allow_legacy_metadata:
            print('[legacy] Missing renderer metadata allowed: backend identity is unconfirmed; '
                  'only camera/resource evidence is validated.')
        data = json.loads(args.validate.read_text())
        jobs = data.get('jobs', [])
        if args.diagnostic_unequal_viewports:
            diags = diagnose_unequal_viewport_runs(
                jobs, baseline_variant=args.baseline, min_runs=1,
                allow_legacy_metadata=args.allow_legacy_metadata,
                layout_profile=args.layout_profile,
                before_layout_profile=args.before_layout_profile,
            )
            for d in diags:
                b_w, b_h = d['base_fullscreen_canvas']
                v_w, v_h = d['var_fullscreen_canvas']
                print(
                    f'[diagnostic] UNEQUAL_VIEWPORTS (not matched / not accepted for performance gates): '
                    f'{d["case"]} z={d["zoom"]} {d["variant"]} ({v_w}x{v_h}) vs {d["baseline"]} ({b_w}x{b_h}) '
                    f'area_ratio={d["pixel_area_ratio"]:.3f} whole_cpu={d["whole_process_cpu_var_s"]:.2f}s vs '
                    f'{d["whole_process_cpu_base_s"]:.2f}s cons={d["max_conservative_bytes"]/1e6:.2f}MB '
                    f'raster={d["max_raster_MiB"]:.2f}MiB idle_draws={d["idle_draws"]}'
                )
            return
        for line in validate_paired_cohorts(jobs, baseline_variant=args.baseline,
                                            allow_legacy_metadata=args.allow_legacy_metadata,
                                            layout_profile=args.layout_profile,
                                            before_layout_profile=args.before_layout_profile):
            print('[valid]', line)
        if args.check_gates:
            reports = evaluate_performance_gates(jobs, baseline_variant=args.baseline,
                                                 allow_legacy_metadata=args.allow_legacy_metadata,
                                                 layout_profile=args.layout_profile,
                                                 before_layout_profile=args.before_layout_profile)
            _print_gate_reports(reports)
        return

    if not args.output:
        parser.error('--output is required unless --validate is used')

    variant_cfgs = {
        k: {
            **v,
            'layout_profile': resolve_layout_profile(k, layout_profile=args.layout_profile),
        }
        for k, v in DEFAULT_VARIANTS.items()
    }
    run_variants = list(args.variants)
    baseline = args.baseline
    if args.before_binary:
        if len(args.variants) != 1:
            parser.error('--before-binary requires exactly one target variant in --variants')
        target_v = args.variants[0]
        before_v = f'{target_v}_before'
        variant_cfgs[before_v] = {
            **DEFAULT_VARIANTS[target_v],
            'binary': str(args.before_binary),
            'layout_profile': resolve_layout_profile(
                before_v,
                layout_profile=args.layout_profile,
                before_layout_profile=args.before_layout_profile,
            ),
        }
        run_variants = [before_v, target_v]
        baseline = before_v

    jobs = []
    seen = set()
    if args.resume and args.output.exists():
        existing = json.loads(args.output.read_text())
        jobs = existing.get('jobs', [])
        for j in jobs:
            seen.add((j['case'], j['zoom'], j['variant'], j['run']))

    for run_idx in range(1, args.runs + 1):
        for case_name in args.cases:
            for zoom in args.zooms:
                order = list(run_variants)
                if run_idx % 2 == 0:
                    order.reverse()
                for variant_name in order:
                    key = (case_name, zoom, variant_name, run_idx)
                    if key in seen:
                        print(f'[skip] {key}', flush=True)
                        continue
                    print(f'[run ] {case_name} zoom={zoom} variant={variant_name} run={run_idx}',
                          flush=True)
                    job = run_job(case_name, DEFAULT_CASES[case_name], zoom,
                                  variant_name, variant_cfgs[variant_name],
                                  run_idx, args.idle_seconds,
                                  not args.full_frames,
                                  enforce_strict=not args.no_strict)
                    jobs.append(job)
                    seen.add(key)
                    save_report(args.output, jobs)
                    b = job['budget']
                    vram = job['gpu']['fdinfo_peak_bytes'].get('drm-resident-vram', 0) / 1048576.0
                    gtt = job['gpu']['fdinfo_peak_bytes'].get('drm-resident-gtt', 0) / 1048576.0
                    s0, s_last = job['stages'][0], job['stages'][-1]
                    print(
                        f'       {s0["width"]}x{s0["height"]}->{s_last["width"]}x{s_last["height"]}@{s0["scale"]} '
                        f'rss={b["peak_rss_MiB"]:.1f}MiB pss={b["peak_pss_MiB"]:.1f}MiB '
                        f'cons={b["conservative_peak_MiB"]:.1f}MiB '
                        f'vram={vram:.2f}MiB gtt={gtt:.2f}MiB '
                        f'cold={s0["cold_first_canvas_ms"]:.0f}ms idle_draws={s_last.get("idle_draws")} '
                        f'budget250MB={b["within_250MB_decimal_conservative"]}',
                        flush=True,
                    )

    if args.check_cohorts:
        for line in validate_paired_cohorts(jobs, min_runs=args.runs, baseline_variant=baseline,
                                            layout_profile=args.layout_profile,
                                            before_layout_profile=args.before_layout_profile):
            print('[valid]', line)
    if args.check_gates:
        reports = evaluate_performance_gates(jobs, min_runs=args.runs, baseline_variant=baseline,
                                             layout_profile=args.layout_profile,
                                             before_layout_profile=args.before_layout_profile)
        _print_gate_reports(reports)


if __name__ == '__main__':
    main()
