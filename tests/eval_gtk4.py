#!/usr/bin/env python3
"""Paired GTK 3 (5007220) vs minimal GTK 4 viewer modernization benchmark."""
import argparse
import json
import os
import shutil
import statistics
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from process_memory import ProcessMemory
from window import size_test_window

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


def read_pid_fdinfo_drm(pid):
    fdinfo_dir = Path(f'/proc/{pid}/fdinfo')
    clients = {}
    try:
        entries = list(fdinfo_dir.iterdir())
    except OSError:
        return {}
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
        cid = (parsed.get('drm-pdev', ''), parsed.get('drm-client-id', entry.name))
        if cid in clients:
            continue
        metrics = {}
        for key in FDINFO_KEYS:
            if key in parsed:
                metrics[key] = _parse_drm_size(parsed[key])
        metrics['driver'] = parsed.get('drm-driver', '')
        clients[cid] = metrics
    totals = {k: 0 for k in FDINFO_KEYS}
    drivers = set()
    for metrics in clients.values():
        if metrics.get('driver'):
            drivers.add(metrics['driver'])
        for k in FDINFO_KEYS:
            totals[k] += metrics.get(k, 0)
    return {
        'drm_clients': len(clients),
        'drm_drivers': sorted(drivers),
        'bytes': totals,
    }


class GpuSampler:
    def __init__(self, pid, interval=0.05):
        self.pid = pid
        self.interval = interval
        self.stopping = threading.Event()
        self.baseline = read_sysfs_drm()
        self.fd_peak = {k: 0 for k in FDINFO_KEYS}
        self.fd_last = {k: 0 for k in FDINFO_KEYS}
        self.fd_clients_max = 0
        self.drivers = set()
        self.sys_peak_delta = {'vram_used': 0, 'vis_vram_used': 0, 'gtt_used': 0}
        self.sys_last_delta = {'vram_used': 0, 'vis_vram_used': 0, 'gtt_used': 0}
        self.gpu_busy_samples = []
        self.samples = 0
        self.thread = threading.Thread(target=self._loop, daemon=True)
        self.thread.start()

    def _sample_once(self):
        fd = read_pid_fdinfo_drm(self.pid)
        if fd:
            self.fd_clients_max = max(self.fd_clients_max, fd['drm_clients'])
            self.drivers.update(fd['drm_drivers'])
            for k, val in fd['bytes'].items():
                self.fd_last[k] = val
                self.fd_peak[k] = max(self.fd_peak[k], val)
        cur = read_sysfs_drm()
        if cur and self.baseline:
            for k in ('vram_used', 'vis_vram_used', 'gtt_used'):
                if cur.get(k) is not None and self.baseline.get(k) is not None:
                    delta = cur[k] - self.baseline[k]
                    self.sys_last_delta[k] = delta
                    self.sys_peak_delta[k] = max(self.sys_peak_delta[k], delta)
            if cur.get('gpu_busy_percent') is not None:
                self.gpu_busy_samples.append(cur['gpu_busy_percent'])
        self.samples += 1

    def _loop(self):
        while not self.stopping.is_set():
            self._sample_once()
            self.stopping.wait(self.interval)

    def close(self):
        self.stopping.set()
        self.thread.join()
        return {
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
    },
    'gtk4_vulkan': {
        'binary': '/home/galih/Projects/Tools/sidesketch-modern/build/sidesketch-viewer4',
        'env': {'GSK_RENDERER': 'vulkan'},
    },
    'gtk4_gl': {
        'binary': '/home/galih/Projects/Tools/sidesketch-modern/build/sidesketch-viewer4',
        'env': {'GSK_RENDERER': 'gl'},
    },
    'gtk4_cairo': {
        'binary': '/home/galih/Projects/Tools/sidesketch-modern/build/sidesketch-viewer4',
        'env': {'GSK_RENDERER': 'cairo'},
    },
    'gtk4_vulkan_1x': {
        'binary': '/home/galih/Projects/Tools/sidesketch-modern/build/sidesketch-viewer4',
        'env': {'GSK_RENDERER': 'vulkan', 'SIDESKETCH_GTK4_IGNORE_SCALE': '1'},
    },
}


def run_job(case_name, case_cfg, zoom, variant_name, variant_cfg, run_index,
            idle_seconds, short_mode):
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
        pmem = ProcessMemory(proc.pid, interval=0.05)
        gpu = GpuSampler(proc.pid, interval=0.05)
        try:
            size_test_window(proc.pid, width=764)
            stdout, stderr = proc.communicate(timeout=120)
        except subprocess.TimeoutExpired:
            proc.kill()
            stdout, stderr = proc.communicate()
            raise RuntimeError(f'Timed out running {case_name} {variant_name} z={zoom}')
        finally:
            mem_summary = pmem.close()
            gpu_summary = gpu.close()

        if proc.returncode != 0:
            raise RuntimeError(
                f'Job {case_name} {variant_name} z={zoom} failed ({proc.returncode}): {stderr}')

        stages = json.loads(out_path.read_text())
        peak_rss = mem_summary['peak']['rss_bytes']
        peak_pss = mem_summary['peak_pss_bytes']
        peak_hwm = sum(p.get('hwm', 0) for p in mem_summary['peak'].get('processes', []))
        cons_peak = mem_summary['conservative_peak_bytes']
        budget_250mb_bytes = 250 * 1000 * 1000
        budget_250mib_bytes = 250 * 1024 * 1024
        return {
            'case': case_name,
            'zoom': zoom,
            'variant': variant_name,
            'run': run_index,
            'stages': stages,
            'memory': mem_summary,
            'gpu': gpu_summary,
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
                        default=['gtk3_5007220', 'gtk4_vulkan'])
    parser.add_argument('--runs', type=int, default=1)
    parser.add_argument('--idle-seconds', type=int, default=10)
    parser.add_argument('--full-frames', action='store_true')
    parser.add_argument('--resume', action='store_true')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()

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
                # Alternate order cleanly on repeat runs
                order = list(args.variants)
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
                                  variant_name, DEFAULT_VARIANTS[variant_name],
                                  run_idx, args.idle_seconds,
                                  not args.full_frames)
                    jobs.append(job)
                    seen.add(key)
                    save_report(args.output, jobs)
                    b = job['budget']
                    vram = job['gpu']['fdinfo_peak_bytes'].get('drm-resident-vram', 0) / 1048576.0
                    gtt = job['gpu']['fdinfo_peak_bytes'].get('drm-resident-gtt', 0) / 1048576.0
                    s0, s_last = job['stages'][0], job['stages'][-1]
                    print(
                        f'       rss={b["peak_rss_MiB"]:.1f}MiB pss={b["peak_pss_MiB"]:.1f}MiB '
                        f'cons={b["conservative_peak_MiB"]:.1f}MiB ({b["conservative_peak_MB_decimal"]:.1f}MB) '
                        f'vram={vram:.2f}MiB gtt={gtt:.2f}MiB '
                        f'cold={s0["cold_first_canvas_ms"]:.0f}ms idle_draws={s_last.get("idle_draws")} '
                        f'budget250MB={b["within_250MB_decimal_conservative"]}',
                        flush=True,
                    )


if __name__ == '__main__':
    main()
