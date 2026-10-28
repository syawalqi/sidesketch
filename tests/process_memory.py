"""Linux process-tree RAM sampling for isolated tests, never shipped in the app."""
from pathlib import Path
import threading
import os
import time


class ProcessMemory:
    def __init__(self, pid, interval=.04):
        self.root = pid
        self.started = time.monotonic()
        self.cpu_ticks = {}
        self.interval = interval
        self.known = {}
        self.phase = 'startup'
        self.samples = 0
        self.peak = {'rss_bytes': 0}
        self.peak_pss = 0
        self.bound = 0
        self.phases = {}
        self.unreadable = set()
        self.error = None
        self.stopping = threading.Event()
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def scan(self):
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
                fields = (p/'stat').read_text().rsplit(')', 1)[1].split()
                birth = fields[19]
                if pid in self.known and self.known[pid] != birth:
                    continue
                self.known[pid] = birth
                self.cpu_ticks[(pid,birth)] = max(self.cpu_ticks.get((pid,birth),0),int(fields[11])+int(fields[12]))
                # A child may be spawned by any GLib worker thread.
                for task in (p/'task').iterdir():
                    try:
                        todo.extend(map(int, (task/'children').read_text().split()))
                    except FileNotFoundError:
                        pass
                part = {'pid': pid, 'name': (p/'comm').read_text().strip()}
                for line in (p/'smaps_rollup').read_text().splitlines():
                    key, _, value = line.partition(':')
                    if key in ('Rss', 'Pss'):
                        part[key] = int(value.split()[0]) * 1024
                for line in (p/'status').read_text().splitlines():
                    if line.startswith('VmHWM:'):
                        part['hwm'] = int(line.split()[1]) * 1024
                parts.append(part)
            except PermissionError:
                self.unreadable.add(pid)
            except (FileNotFoundError, ProcessLookupError):
                pass
        return parts

    def add(self, pid):
        """Include a separately launched native CLI client in this workload."""
        p = Path('/proc') / str(pid)
        try:
            self.known[pid] = (p/'stat').read_text().rsplit(')', 1)[1].split()[19]
        except FileNotFoundError:
            pass

    def run(self):
        try:
            self.sample_loop()
        except Exception as error:
            self.error = error

    def sample_loop(self):
        while not self.stopping.is_set():
            parts = self.scan()
            rss = sum(p.get('Rss', 0) for p in parts)
            pss = sum(p.get('Pss', 0) for p in parts)
            # Kernel RSS counters can lag smaps_rollup briefly. Never report a
            # bound below the resident memory observed in the same sample.
            self.bound = max(self.bound, sum(max(p.get('hwm', 0), p.get('Rss', 0))
                                             for p in parts))
            self.peak_pss = max(self.peak_pss, pss)
            self.phases[self.phase] = max(self.phases.get(self.phase, 0), rss)
            if rss > self.peak['rss_bytes']:
                self.peak = {'rss_bytes': rss, 'pss_bytes': pss,
                             'phase': self.phase, 'processes': parts}
            self.samples += 1
            self.stopping.wait(self.interval)

    def close(self):
        self.stopping.set()
        self.thread.join()
        if self.error:
            raise RuntimeError('Process memory sampling failed') from self.error
        seconds=sum(self.cpu_ticks.values())/os.sysconf('SC_CLK_TCK')
        wall=time.monotonic()-self.started
        return {'sampled_cpu_seconds':seconds,'wall_seconds':wall,
                'sampled_cpu_percent_one_core':100*seconds/wall,
                'cpu_note':'Sampled process CPU from birth; short-lived clients can exit between samples, so this can underestimate total CPU.',
                'peak': self.peak, 'peak_pss_bytes': self.peak_pss,
                'conservative_peak_bytes': self.bound, 'samples': self.samples,
                'phase_peak_rss_bytes': self.phases,
                'unreadable_pids': sorted(self.unreadable)}
