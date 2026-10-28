"""Pure fixture checks; no display or native application required."""
import copy
import unittest
from stress import make_fixture, summarize, validate


class FixtureTests(unittest.TestCase):
    def setUp(self):
        self.base = {'version': 2, 'objects': [
            {'id': 'a', 'type': 'rounded', 'parent': 'page', 'x': 0, 'y': 0, 'w': 10, 'h': 10},
            {'id': 'b', 'type': 'text', 'parent': 'page', 'x': 20, 'y': 0, 'w': 10, 'h': 10, 'label': '☃ "text"'},
            {'id': 'c', 'type': 'arrow', 'from': 'a', 'to': 'b', 'x': 10, 'y': 5, 'w': 10, 'h': 0},
            {'id': 'd', 'type': 'pen', 'x': 0, 'y': 20, 'w': 5, 'h': 5, 'points': [[0, 20], [5, 25]]},
        ]}

    def test_counts_references_and_source(self):
        before = copy.deepcopy(self.base)
        for layout in ('overlap', 'distributed'):
            for count in (1, 3, 4, 5, 6, 9):
                result = make_fixture(self.base, count, layout)
                self.assertEqual(len(result['objects']), count)
                validate(result['objects'])
                self.assertEqual(self.base, before)
                self.assertEqual(result, make_fixture(self.base, count, layout))

    def test_geometry_styles_groups(self):
        result = make_fixture(self.base, 8, 'distributed')['objects']
        for original, cloned in zip(result[:4], result[4:]):
            delta = cloned['x'] - original['x']
            self.assertGreater(delta, 100)
            self.assertEqual(cloned['y'], original['y'])
            self.assertEqual(cloned.get('label'), original.get('label'))
            self.assertEqual(cloned['points'], [[x + delta, y] for x, y in original['points']])
        self.assertEqual(result[6]['from'], 's1/a')
        self.assertEqual(result[6]['to'], 's1/b')
        self.assertEqual(result[4]['parent'], 's1/page')
        overlap = make_fixture(self.base, 8, 'overlap')['objects']
        self.assertEqual(overlap[0]['x'], overlap[4]['x'])


class SummaryTests(unittest.TestCase):
    def test_presentation_regression_is_not_hidden_by_frame_clock(self):
        report = {'config': {'runs': 3}, 'cases': [{'name': 'real'}, {'name': 'dense'}], 'jobs': []}
        for case in ('real', 'dense'):
            for zoom in (.1, 1):
                for run in range(3):
                    stages = [{'frame_interval_p95_ms': 16.7, 'frame_interval_max_ms': 20,
                               'presentation_interval_p95_ms': 18 if case == 'real' else 25,
                               'presentation_samples': 100, 'visible_candidates_min_sampled': 20,
                               'visible_candidates_max_sampled': 40, 'cpu_percent_one_core': 50}
                              for _ in range(7)]
                    report['jobs'].append({'case': case, 'kind': 'navigation', 'zoom': zoom,
                                           'status': 'complete', 'data': stages})
        rows = summarize(report)
        self.assertTrue(all(v['within_10percent_control'] for v in rows[0]['navigation'].values()))
        for value in rows[1]['navigation'].values():
            self.assertTrue(value['frame_within_10percent_control'])
            self.assertFalse(value['presentation_within_10percent_control'])
            self.assertFalse(value['within_10percent_control'])


if __name__ == '__main__':
    unittest.main()
