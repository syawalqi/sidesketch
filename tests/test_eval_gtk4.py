#!/usr/bin/env python3
"""Unit tests for tests/eval_gtk4.py child-process cleanup and strict camera parity."""

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TESTS_DIR = Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

import eval_gtk4  # noqa: E402


def _make_canonical_job(case_name, zoom, variant, run_idx, started_at,
                        override_zoom=None, override_pan_x=None,
                        omit_keyframes=False, jitter_u=0.0,
                        layout_profile='auto', include_layout_profile=False):
    cfg = eval_gtk4.DEFAULT_CASES[case_name]
    ox, oy = cfg['x'], cfg['y']
    s0_w, s0_h = eval_gtk4.STAGE0_CANVAS
    resolved_profile = eval_gtk4.resolve_layout_profile(
        variant, layout_profile=layout_profile,
    )
    fs_canvas = eval_gtk4.LAYOUT_PROFILES[resolved_profile]
    stages = []
    for idx, scenario in enumerate(eval_gtk4.EXPECTED_SCENARIOS):
        cur_w, cur_h = (s0_w, s0_h) if idx == 0 else fs_canvas
        sz, spx, spy = eval_gtk4.expected_canonical_camera(
            idx, zoom, ox, oy, s0_w, s0_h, cur_w, cur_h, 0.0)
        ez, epx, epy = eval_gtk4.expected_canonical_camera(
            idx, zoom, ox, oy, s0_w, s0_h, cur_w, cur_h, 1.0)
        if override_zoom is not None and idx == 2:
            ez = override_zoom
        if override_zoom is not None and idx == 3:
            sz = override_zoom
            ez = override_zoom
        if override_pan_x is not None and idx == 1:
            epx = override_pan_x

        keyframes = []
        if not omit_keyframes:
            for cp in eval_gtk4.BENCH_CHECKPOINTS:
                au = cp if cp in (0.0, 1.0) else min(0.99, max(0.01, cp + jitter_u))
                kz, kpx, kpy = eval_gtk4.expected_canonical_camera(
                    idx, zoom, ox, oy, s0_w, s0_h, cur_w, cur_h, au)
                keyframes.append({
                    'checkpoint_u': cp,
                    'actual_u': au,
                    'zoom': kz,
                    'pan_x': kpx,
                    'pan_y': kpy,
                })

        stages.append({
            'scenario': scenario,
            'width': cur_w,
            'height': cur_h,
            'scale': eval_gtk4.EXPECTED_SCALE,
            'objects': 1000,
            'requested_initial_zoom': zoom,
            'stage_start_zoom': sz,
            'stage_end_zoom': ez,
            'stage_start_pan_x': spx,
            'stage_start_pan_y': spy,
            'stage_end_pan_x': epx,
            'stage_end_pan_y': epy,
            'camera_updates': 90,
            'idle_draws': 0 if idx == 4 else 1,
            'visible_candidates_max_sampled': 250,
            'canonical_route': True,
            'keyframes': keyframes,
        })

    if variant.startswith('gtk4_'):
        base_variant = variant.removesuffix('_before')
        requested = eval_gtk4.DEFAULT_VARIANTS[base_variant]['env']['GSK_RENDERER']
        renderer = {'vulkan': 'GskVulkanRenderer', 'gl': 'GskGLRenderer',
                    'cairo': 'GskCairoRenderer'}[requested]
        for stage in stages:
            stage.update(toolkit='gtk4', gsk_renderer=renderer,
                         draw_callback_role='cairo_recording_only')

    job = {
        'case': case_name,
        'zoom': zoom,
        'variant': variant,
        'run': run_idx,
        'started_at_epoch': started_at,
        'stages': stages,
    }
    if include_layout_profile:
        job['layout_profile'] = resolved_profile
    return job


class TestRunJobCleanup(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.drawing = Path(self._tmp.name) / 'dummy.ldv.json'
        self.drawing.write_text('{}')
        self.case_cfg = {'path': str(self.drawing), 'x': 100.0, 'y': 200.0}
        self.variant_cfg = {
            'binary': '/bin/false',
            'env': {'SIDESKETCH_BENCH_CANONICAL': '1'},
            'scope': 'minimal_viewer_gtk4',
        }

    def tearDown(self):
        self._tmp.cleanup()

    def test_sizing_failure_kills_and_reaps_child_and_closes_sampler(self):
        fake_proc = mock.MagicMock()
        fake_proc.pid = 42424
        fake_proc.poll.return_value = None
        fake_proc.communicate.return_value = ('', '')

        fake_sampler = mock.MagicMock()
        fake_sampler.close.return_value = {'memory': {}, 'gpu': {}, 'synchronized': {}}

        with mock.patch.object(eval_gtk4.subprocess, 'Popen', return_value=fake_proc), \
             mock.patch.object(eval_gtk4, 'SynchronizedSampler', return_value=fake_sampler), \
             mock.patch.object(eval_gtk4, 'float_and_size_window', return_value=False):
            with self.assertRaisesRegex(RuntimeError, 'Timed out waiting to size Hyprland window'):
                eval_gtk4.run_job(
                    'real-ui-design', self.case_cfg, 1.0,
                    'gtk4_vulkan', self.variant_cfg, 1, 10, False,
                )

        fake_proc.kill.assert_called_once_with()
        fake_proc.communicate.assert_called_once_with(timeout=5)
        fake_sampler.close.assert_called_once_with()

    def test_sizing_exception_still_cleans_up_child_and_preserves_error(self):
        fake_proc = mock.MagicMock()
        fake_proc.pid = 52525
        fake_proc.poll.return_value = None
        fake_proc.communicate.side_effect = [
            subprocess.TimeoutExpired(cmd='x', timeout=5),
            ('', ''),
        ]

        fake_sampler = mock.MagicMock()

        with mock.patch.object(eval_gtk4.subprocess, 'Popen', return_value=fake_proc), \
             mock.patch.object(eval_gtk4, 'SynchronizedSampler', return_value=fake_sampler), \
             mock.patch.object(eval_gtk4, 'float_and_size_window', side_effect=OSError('hyprctl gone')):
            with self.assertRaisesRegex(OSError, 'hyprctl gone'):
                eval_gtk4.run_job(
                    'real-ui-design', self.case_cfg, 1.0,
                    'gtk4_vulkan', self.variant_cfg, 1, 10, False,
                )

        self.assertEqual(fake_proc.kill.call_count, 2)
        self.assertEqual(fake_proc.communicate.call_count, 2)
        fake_sampler.close.assert_called_once_with()

    def test_sampler_init_failure_kills_and_reaps_child(self):
        fake_proc = mock.MagicMock()
        fake_proc.pid = 62626
        fake_proc.poll.return_value = None
        fake_proc.communicate.return_value = ('', '')

        with mock.patch.object(eval_gtk4.subprocess, 'Popen', return_value=fake_proc), \
             mock.patch.object(eval_gtk4, 'SynchronizedSampler', side_effect=RuntimeError('procfs failed')):
            with self.assertRaisesRegex(RuntimeError, 'procfs failed'):
                eval_gtk4.run_job(
                    'real-ui-design', self.case_cfg, 1.0,
                    'gtk4_vulkan', self.variant_cfg, 1, 10, False,
                )

        fake_proc.kill.assert_called_once_with()
        fake_proc.communicate.assert_called_once_with(timeout=5)


class TestCanonicalCohortValidation(unittest.TestCase):
    def _build_alternating_jobs(self, **var_overrides):
        jobs = []
        for r in (1, 2, 3):
            b_start = float(r * 100 + (0 if r % 2 == 1 else 20))
            v_start = float(r * 100 + (20 if r % 2 == 1 else 0))
            jobs.append(_make_canonical_job('real-ui-design', 1.0, 'gtk3_canonical', r, b_start))
            kw = var_overrides if r == 2 else {}
            jobs.append(_make_canonical_job('real-ui-design', 1.0, 'gtk4_vulkan', r, v_start, **kw))
        return jobs

    def test_accepts_exact_canonical_with_minor_frame_jitter(self):
        jobs = []
        for r in (1, 2, 3):
            b_start = float(r * 100 + (0 if r % 2 == 1 else 20))
            v_start = float(r * 100 + (20 if r % 2 == 1 else 0))
            jobs.append(_make_canonical_job('real-ui-design', 1.0, 'gtk3_canonical', r, b_start, jitter_u=0.01))
            jobs.append(_make_canonical_job('real-ui-design', 1.0, 'gtk4_vulkan', r, v_start, jitter_u=-0.02))
        summary = eval_gtk4.validate_paired_cohorts(jobs, min_runs=3, baseline_variant='gtk3_canonical')
        self.assertEqual(len(summary), 1)
        self.assertIn('3 paired runs OK', summary[0])

    def test_rejects_unconfirmed_backend_metadata(self):
        for key in ('toolkit', 'gsk_renderer', 'draw_callback_role'):
            with self.subTest(key=key):
                jobs = self._build_alternating_jobs()
                del jobs[1]['stages'][0][key]
                with self.assertRaises(AssertionError):
                    eval_gtk4.validate_paired_cohorts(jobs)

    def test_rejects_backend_fallback_even_with_legacy_permission(self):
        job = self._build_alternating_jobs()[1]
        job['stages'][0]['gsk_renderer'] = 'GskCairoRenderer'
        for legacy in (False, True):
            with self.subTest(legacy=legacy):
                with self.assertRaisesRegex(AssertionError, 'Backend unavailable or fallback'):
                    eval_gtk4.validate_single_run(job, allow_legacy_metadata=legacy)

    def test_legacy_permission_only_accepts_completely_absent_metadata(self):
        jobs = self._build_alternating_jobs()
        for job in jobs:
            for stage in job['stages']:
                for key in ('toolkit', 'gsk_renderer', 'draw_callback_role'):
                    stage.pop(key, None)
        with self.assertRaises(AssertionError):
            eval_gtk4.validate_paired_cohorts(jobs)
        self.assertEqual(len(eval_gtk4.validate_paired_cohorts(
            jobs, allow_legacy_metadata=True)), 1)
        jobs[1]['stages'][0]['toolkit'] = 'gtk4'
        with self.assertRaises(AssertionError):
            eval_gtk4.validate_paired_cohorts(jobs, allow_legacy_metadata=True)

    def test_rejects_zoom_drift_3556_vs_3018(self):
        jobs = self._build_alternating_jobs(override_zoom=3.556)
        with self.assertRaisesRegex(AssertionError, 'stage_end_zoom=3.556 != expected='):
            eval_gtk4.validate_paired_cohorts(jobs, min_runs=3, baseline_variant='gtk3_canonical')

    def test_rejects_pan_mismatch(self):
        jobs = self._build_alternating_jobs(override_pan_x=999.0)
        with self.assertRaisesRegex(AssertionError, 'stage_end_pan_x=999.0 != expected='):
            eval_gtk4.validate_paired_cohorts(jobs, min_runs=3, baseline_variant='gtk3_canonical')

    def test_rejects_missing_keyframes(self):
        jobs = self._build_alternating_jobs(omit_keyframes=True)
        with self.assertRaisesRegex(AssertionError, 'unexpected keyframe checkpoints'):
            eval_gtk4.validate_paired_cohorts(jobs, min_runs=3, baseline_variant='gtk3_canonical')


class TestPerformanceGateEvaluation(unittest.TestCase):
    @staticmethod
    def _with_metrics(job, settle_ms=120.0, active_cpu_pct=10.0, proc_cpu_s=6.0,
                      peak_bytes=160_000_000, raster_mib=12.0, idle_draws=0,
                      idle_cpu_pct=0.0, frame_p95=16.6, pres_p95=16.6):
        job['memory'] = {
            'conservative_peak_bytes': peak_bytes,
            'sampled_cpu_seconds': proc_cpu_s,
        }
        for idx, st in enumerate(job['stages']):
            st['settle_ms'] = settle_ms
            st['cpu_percent_one_core'] = active_cpu_pct
            st['frame_interval_p95_ms'] = frame_p95
            st['presentation_interval_p95_ms'] = pres_p95
            st['raster_MiB'] = raster_mib
            st['settled_raster_MiB'] = raster_mib
            st['idle_draws'] = idle_draws
            st['idle_cpu_percent_one_core'] = idle_cpu_pct
            st['process_cpu_seconds'] = proc_cpu_s if idx == len(job['stages']) - 1 else proc_cpu_s * 0.5
        return job

    def _build_perf_cohort(self, layout_profile='historical', **gtk4_overrides):
        jobs = []
        t = 100.0
        for run_idx in range(1, 4):
            order = ('gtk3_canonical', 'gtk4_editor_vulkan') if run_idx % 2 == 1 else ('gtk4_editor_vulkan', 'gtk3_canonical')
            for variant in order:
                job = _make_canonical_job(
                    'fixture-10000', 0.5, variant, run_idx, t,
                    layout_profile=layout_profile,
                )
                t += 30.0
                if variant == 'gtk3_canonical':
                    self._with_metrics(job)
                else:
                    self._with_metrics(job, **gtk4_overrides)
                jobs.append(job)
        return jobs

    def test_passes_when_all_gates_satisfied(self):
        jobs = self._build_perf_cohort(settle_ms=180.0, active_cpu_pct=9.0, proc_cpu_s=5.9)
        reports = eval_gtk4.evaluate_performance_gates(
            jobs, baseline_variant='gtk3_canonical', min_runs=3,
            layout_profile='historical',
        )
        self.assertEqual(len(reports), 1)
        self.assertEqual(reports[0]['variant'], 'gtk4_editor_vulkan')
        before = [self._with_metrics(_make_canonical_job('fixture-10000', 0.5, 'gtk4_editor_vulkan', i, 10.0 * i, include_layout_profile=True))
                  for i in range(1, 4)]
        after = [self._with_metrics(_make_canonical_job('fixture-10000', 0.5, 'gtk4_editor_vulkan', i, 10.0 * i + 5.0, include_layout_profile=True))
                 for i in range(1, 4)]
        ba_reports = eval_gtk4.evaluate_before_after_reports(before, after, min_runs=3)
        self.assertEqual(len(ba_reports), 1)

    def test_rejects_settle_regression_over_500ms(self):
        jobs = self._build_perf_cohort(settle_ms=650.0)
        with self.assertRaisesRegex(AssertionError, 'settle_ms'):
            eval_gtk4.evaluate_performance_gates(
                jobs, baseline_variant='gtk3_canonical', min_runs=3,
                layout_profile='historical',
            )

    def test_rejects_whole_process_cpu_regression_when_active_cpu_passes(self):
        jobs = self._build_perf_cohort(active_cpu_pct=9.5, proc_cpu_s=6.8)
        with self.assertRaisesRegex(AssertionError, 'whole_process_cpu'):
            eval_gtk4.evaluate_performance_gates(
                jobs, baseline_variant='gtk3_canonical', min_runs=3,
                layout_profile='historical',
            )

    def test_rejects_memory_raster_and_idle_regressions(self):
        for field_kwargs in (
            {'peak_bytes': 260_000_000},
            {'raster_mib': 33.5},
            {'idle_draws': 2},
        ):
            with self.subTest(**field_kwargs):
                jobs = self._build_perf_cohort(**field_kwargs)
                with self.assertRaises(AssertionError):
                    eval_gtk4.evaluate_performance_gates(
                        jobs, baseline_variant='gtk3_canonical', min_runs=3,
                        layout_profile='historical',
                    )

    def test_rejects_missing_or_nonfinite_telemetry(self):
        cases = (
            ('missing_settle', lambda j: j['stages'][0].pop('settle_ms'), r'missing measurement settle_ms'),
            ('missing_frame_p95', lambda j: j['stages'][0].pop('frame_interval_p95_ms'), r'missing measurement frame_interval_p95_ms'),
            ('missing_pres_p95', lambda j: j['stages'][0].pop('presentation_interval_p95_ms'), r'missing measurement presentation_interval_p95_ms'),
            ('missing_raster', lambda j: j['stages'][0].pop('raster_MiB'), r'missing measurement raster_MiB'),
            ('missing_settled_raster', lambda j: j['stages'][-1].pop('settled_raster_MiB'), r'missing measurement settled_raster_MiB'),
            ('missing_idle_cpu', lambda j: j['stages'][-1].pop('idle_cpu_percent_one_core'), r'missing measurement idle_cpu_percent_one_core'),
            ('nan_settle', lambda j: j['stages'][0].__setitem__('settle_ms', float('nan')), r'non-finite measurement settle_ms'),
            ('inf_p95', lambda j: j['stages'][0].__setitem__('presentation_interval_p95_ms', float('inf')), r'non-finite measurement'),
            ('bool_peak_bytes', lambda j: j['memory'].__setitem__('conservative_peak_bytes', True),
             r'invalid measurement conservative_peak_bytes'),
            ('no_cpu_ms_fallback', lambda j: (
                j['stages'][-1].pop('process_cpu_seconds'),
                j['memory'].pop('sampled_cpu_seconds'),
                j['stages'][0].__setitem__('cpu_ms', 100.0),
            ), r'missing whole-process CPU measurement'),
        )
        for label, mutate, pattern in cases:
            with self.subTest(label=label):
                jobs = self._build_perf_cohort()
                target = next(j for j in jobs if j['variant'] == 'gtk4_editor_vulkan')
                mutate(target)
                with self.assertRaisesRegex(AssertionError, pattern):
                    eval_gtk4.evaluate_performance_gates(
                        jobs, baseline_variant='gtk3_canonical', min_runs=3,
                        layout_profile='historical',
                    )
        jobs = self._build_perf_cohort()
        base = next(j for j in jobs if j['variant'] == 'gtk3_canonical')
        base['stages'][0].pop('settle_ms')
        with self.assertRaisesRegex(AssertionError, r'missing measurement settle_ms'):
            eval_gtk4.evaluate_performance_gates(
                jobs, baseline_variant='gtk3_canonical', min_runs=3,
                layout_profile='historical',
            )

    def test_before_after_rejects_workload_object_count_mismatch(self):
        before = [self._with_metrics(_make_canonical_job('fixture-10000', 0.5, 'gtk4_editor_vulkan', i, 10.0 * i))
                  for i in range(1, 4)]
        after = [self._with_metrics(_make_canonical_job('fixture-10000', 0.5, 'gtk4_editor_vulkan', i, 10.0 * i + 5.0))
                 for i in range(1, 4)]
        for st in after[0]['stages']:
            st['objects'] = 1
        with self.assertRaisesRegex(AssertionError, 'Object count mismatch'):
            eval_gtk4.evaluate_before_after_reports(before, after, min_runs=3)

    def test_fullscreen_canvas_dimensions_match_editor_header(self):
        editor_job = self._with_metrics(
            _make_canonical_job('fixture-10000', 0.5, 'gtk4_editor_vulkan', 1, 10.0))
        eval_gtk4.validate_single_run(editor_job, enforce_strict=True)
        self.assertEqual(editor_job['stages'][1]['width'], 1536)
        self.assertEqual(editor_job['stages'][1]['height'], 766)

        stale_editor = self._with_metrics(
            _make_canonical_job('fixture-10000', 0.5, 'gtk4_editor_vulkan', 1, 10.0))
        stale_editor['stages'][1]['height'] = 827
        with self.assertRaisesRegex(AssertionError, r'expected canvas 1536x766.*got 1536x827'):
            eval_gtk4.validate_single_run(stale_editor, enforce_strict=True)

        viewer_job = self._with_metrics(
            _make_canonical_job('fixture-10000', 0.5, 'gtk4_vulkan', 1, 20.0))
        eval_gtk4.validate_single_run(viewer_job, enforce_strict=True)
        self.assertEqual(viewer_job['stages'][1]['height'], 827)

    def test_rejects_unequal_viewports_and_labels_diagnostics(self):
        unequal_jobs = []
        t = 100.0
        for run_idx in range(1, 4):
            order = ('gtk3_canonical', 'gtk4_editor_vulkan') if run_idx % 2 == 1 else ('gtk4_editor_vulkan', 'gtk3_canonical')
            for variant in order:
                job = self._with_metrics(
                    _make_canonical_job(
                        'fixture-10000', 0.5, variant, run_idx, t,
                        layout_profile='current', include_layout_profile=True,
                    )
                )
                t += 20.0
                unequal_jobs.append(job)

        with self.assertRaisesRegex(AssertionError, r'Viewport mismatch.*1536x827 vs var=1536x766'):
            eval_gtk4.validate_paired_cohorts(unequal_jobs, min_runs=3, baseline_variant='gtk3_canonical')
        with self.assertRaisesRegex(AssertionError, r'Viewport mismatch.*1536x827 vs var=1536x766'):
            eval_gtk4.evaluate_performance_gates(unequal_jobs, min_runs=3, baseline_variant='gtk3_canonical')

        before_hist = [self._with_metrics(_make_canonical_job(
            'fixture-10000', 0.5, 'gtk4_editor_vulkan', i, 10.0 * i,
            layout_profile='historical', include_layout_profile=True,
        )) for i in range(1, 4)]
        after_curr = [self._with_metrics(_make_canonical_job(
            'fixture-10000', 0.5, 'gtk4_editor_vulkan', i, 10.0 * i + 5.0,
            layout_profile='current', include_layout_profile=True,
        )) for i in range(1, 4)]
        with self.assertRaisesRegex(AssertionError, r'Viewport mismatch.*1536x827 vs var=1536x766'):
            eval_gtk4.evaluate_before_after_reports(before_hist, after_curr, min_runs=3)

        diags = eval_gtk4.diagnose_unequal_viewport_runs(unequal_jobs, baseline_variant='gtk3_canonical', min_runs=3)
        self.assertEqual(len(diags), 1)
        self.assertEqual(diags[0]['status'], 'diagnostic_unequal_viewports')
        self.assertFalse(diags[0]['matched_benchmark'])
        self.assertFalse(diags[0]['accepted'])
        self.assertEqual(diags[0]['base_fullscreen_canvas'], (1536, 827))
        self.assertEqual(diags[0]['var_fullscreen_canvas'], (1536, 766))

    def test_explicit_layout_profiles_for_historical_and_before_runs(self):
        # Historical report without layout_profile passes under explicit 'historical' profile
        # and keeps before-build binaries selectable independently from current builds.
        hist_jobs = self._build_perf_cohort(layout_profile='historical')
        self.assertIsNone(hist_jobs[0].get('layout_profile'))
        reports = eval_gtk4.evaluate_performance_gates(
            hist_jobs, baseline_variant='gtk3_canonical', min_runs=3,
            layout_profile='historical',
        )
        self.assertEqual(len(reports), 1)

        with self.assertRaisesRegex(AssertionError, r'expected canvas 1536x766.*1536x827'):
            eval_gtk4.evaluate_performance_gates(
                hist_jobs, baseline_variant='gtk3_canonical', min_runs=3,
                layout_profile='current',
            )

        before_old = self._with_metrics(_make_canonical_job(
            'fixture-10000', 0.5, 'gtk4_editor_vulkan_before', 1, 10.0,
            layout_profile='historical',
        ))
        eval_gtk4.validate_single_run(before_old, enforce_strict=True, before_layout_profile='historical')
        with self.assertRaisesRegex(AssertionError, r'expected canvas 1536x766.*1536x827'):
            eval_gtk4.validate_single_run(before_old, enforce_strict=True, before_layout_profile='current')

        before_new = self._with_metrics(_make_canonical_job(
            'fixture-10000', 0.5, 'gtk4_editor_vulkan_before', 1, 10.0,
            layout_profile='current',
        ))
        eval_gtk4.validate_single_run(before_new, enforce_strict=True, before_layout_profile='current')
        with self.assertRaisesRegex(AssertionError, r'expected canvas 1536x827.*1536x766'):
            eval_gtk4.validate_single_run(before_new, enforce_strict=True, before_layout_profile='historical')


if __name__ == '__main__':
    unittest.main(verbosity=2)
