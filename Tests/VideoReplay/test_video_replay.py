"""End-to-end contracts for the offline replay tool. No game or private recording needed."""
import json
import copy
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / 'tools/diagnostics/video_replay.py'
NATIVE = ROOT / 'x64/Release/IMaoVisualRegression.exe'
spec = importlib.util.spec_from_file_location('video_replay', SCRIPT)
replay = importlib.util.module_from_spec(spec)
spec.loader.exec_module(replay)


class ViewportReplayTests(unittest.TestCase):
    def test_slider_requires_identical_input_but_permits_reference_work(self):
        cfg = dict(profile='map', width=256, height=256, start=0, duration=1, fps=1,
                   count=1, matchEvery=1, viewportSlider=True, referenceViewportWork=True)
        row = dict(second=0, digest=123, state='BigMap', controls=True, compass=True,
                   minimap=False, panel=False, match=dict(kind='viewport', sliderY=258))
        baseline = dict(schema=1, settings=cfg, samples=[row])
        candidate = copy.deepcopy(baseline)
        candidate['settings']['referenceViewportWork'] = False
        replay.check_plan(baseline, candidate['settings'])
        candidate['samples'][0]['match']['sliderY'] = 256
        with self.assertRaisesRegex(ValueError, 'Different viewport slider'):
            replay.compare(baseline, candidate, 0)
        candidate['settings']['viewportSlider'] = False
        with self.assertRaisesRegex(ValueError, 'Viewport slider inputs'):
            replay.check_plan(baseline, candidate['settings'])


class LayerReplayTests(unittest.TestCase):
    def test_layer_trials_use_absolute_times_and_bounded_windows(self):
        cfg = dict(profile='layers', start=160, fps=4, count=80, matchEvery=1)
        stay = dict(start=171.25, end=171.25, cycles=96, floor='-4/15')
        walk = dict(start=171.25, end=173.75, cycles=5, floor='-4/15')
        a, b = replay.layer_trials(cfg, [stay, walk])
        self.assertEqual((a['first'], a['last'], a['extra']), (45,45,96))
        self.assertEqual((b['first'], b['last'], b['extra']), (45,55,100))
        for bad in [dict(start=170.1),dict(end=170),dict(end=180),dict(cycles=0),
                    dict(cycles=True),dict(cycles=100000),dict(floor=None),dict(start=159)]:
            with self.assertRaises(ValueError):
                replay.layer_trials(cfg, [dict(stay, **bad)])
        with self.assertRaises(ValueError):
            replay.layer_trials(dict(cfg, matchEvery=2), [stay])
        with self.assertRaises(ValueError):
            replay.layer_trials(cfg, [])

    def test_layer_trials_require_complete_results_and_count_uncertainty(self):
        plan = [dict(first=45, last=45, extra=3, floor='-4/15')]
        row = dict(first=45, last=45, initial=True, samples=3, correct=2,
                   uncertain=1, inactive=0, wrong=0)
        self.assertFalse(replay.trials_passed(plan, [row]))
        self.assertFalse(replay.trials_passed(plan, [dict(row, correct=3, uncertain=0, initial=False)]))
        self.assertTrue(replay.trials_passed(plan, [dict(row, correct=3, uncertain=0)]))
        for invalid in [[], [dict(row, first=44)], [dict(row, samples=2)], [dict(row, correct=3)]]:
            with self.assertRaises(ValueError):
                replay.trials_passed(plan, invalid)

    def test_invalid_trial_counts_cannot_cancel_out(self):
        plan = [dict(first=1, last=1, extra=4, floor='-4/15')]
        row = dict(first=1, last=1, initial=True, samples=4, correct=4,
                   uncertain=0, inactive=0, wrong=0)
        for bad in [dict(uncertain=-1, wrong=1), dict(wrong=False), dict(initial='false')]:
            with self.assertRaises(ValueError):
                replay.trials_passed(plan, [dict(row, **bad)])

    def test_reuse_counts_all_costs_even_when_a_position_is_missing(self):
        first = dict(kind='minimap', reuse=dict(savedRows=6, capturedRows=10, bytes=800),
                     layer=dict(source='visual', sampled=True, ms=2, phase='inside', floor='-1/15'))
        second = dict(kind='minimap', reuse=dict(savedRows=0, capturedRows=30, bytes=1200))
        stats = replay.layer_report([dict(second=0, match=first), dict(second=1, match=second)])
        self.assertEqual(stats['reuse'], dict(frames=1, savedRows=6, capturedRows=40, peakBytes=1200))

    def test_active_wrong_floor_is_separate_from_released_filters(self):
        def sample(t, floor=None, uncertain=False):
            match = dict(kind='minimap')
            if floor is not None:
                match['layer'] = dict(floor=floor, uncertain=uncertain, sampled=True, ms=1, source='visual')
            return dict(second=t, match=match)
        frames = [sample(0, '-2/15'), sample(.25, '-1/15', True), sample(.5, ''),
                  sample(.75), sample(1, '-1/15'), sample(1.25, '-2/15')]
        segment, = replay.layer_report(frames, [dict(second=0, floor='-1/15')])['segments']
        self.assertEqual(segment['correct'], 1)
        self.assertEqual(segment['wrongActive'], 2)
        self.assertEqual(segment['uncertain'], 1)
        self.assertEqual(segment['inactive'], 1)
        self.assertEqual(segment['missing'], 1)
        self.assertEqual(segment['wrong'], 4)

    def test_missing_position_and_uncertainty_never_count_as_correct(self):
        def sample(t, floor=None, uncertain=False):
            match = dict(kind='minimap')
            if floor is not None:
                match['layer'] = dict(floor=floor, uncertain=uncertain, sampled=True, ms=2, source='ocr')
            return dict(second=t, match=match)
        samples = [sample(0), sample(.25, '', True), sample(.5, ''), sample(.75, '-1/3'), sample(1, '-1/3')]
        report = replay.layer_report(samples, [dict(second=0, floor=''), dict(second=1, floor='-1/3')])
        self.assertEqual(report['missing'], 1)
        self.assertEqual(report['segments'][0]['delay'], .5)
        self.assertEqual(report['segments'][0]['regressions'], 1)
        self.assertEqual(report['segments'][1]['wrong'], 0)
        with self.assertRaises(ValueError):
            replay.layer_report([sample(0)])
        with self.assertRaises(ValueError):
            replay.layer_report(samples, [dict(second=1, floor='')])


class ViewportSessionTests(unittest.TestCase):
    def test_studies_cannot_compare_speed_when_geometry_verdicts_differ(self):
        row = dict(second=0, digest=1, controls=True, compass=True, minimap=False, panel=False, state='map')
        for key, old, new in [
                ('features', [dict(method='SURF', factor=2, accepted=True, accurate=True)],
                             [dict(method='SURF', factor=2, accepted=True, accurate=False)]),
                ('partitions', dict(partitionAccepted=True), dict(partitionAccepted=False))]:
            a = dict(settings=dict(speed=0), snapshot='map', metrics={}, threads=1,
                     samples=[dict(row, match={key: old})])
            b = copy.deepcopy(a)
            b['samples'][0]['match'][key] = new
            comparison = replay.compare(a, b, 0)
            self.assertFalse(comparison['performanceComparable'])
            self.assertIn(key, comparison['changes'][0]['fields'])

    def test_fast_paths_do_not_count_as_confirmed_positions(self):
        trace = [dict(active=True, visible=False, openingTried=True, openingAccepted=True,
                      result='bridge-rejected'),
                 dict(active=True, visible=True, scaleTried=True, scaleAccepted=True,
                      result='committed', viaMiddle=True),
                 dict(active=True, visible=True, minorDeferred=True)]
        metrics = replay.session_metrics([dict(viewport=t) for t in trace])
        self.assertEqual([metrics[key] for key in ('openingAccepted', 'scaleAccepted', 'viaMiddle',
                                                   'minorDeferred', 'committed')], [1]*5)

    def test_incomplete_experiments_are_not_reported_as_successes(self):
        for name in ('partitions', 'features'):
            for matches in ([], [dict(accepted=False)], [dict(accepted=True)]):
                with self.assertRaises(ValueError):
                    replay.study_metrics(name, matches)
        rows = [dict(method=method, factor=factor, accepted=True, accurate=factor != 2,
                     extractMs=2, matchMs=1, bytes=32, referenceBytes=48, referenceMs=3)
                for method in replay.METHODS for factor in (2/3, 1, 1.5, 2)]
        rows[0]['crossSceneAccepted'] = True
        matches = [dict(accepted=True, features=rows)]
        stats = replay.study_metrics('features', matches)
        self.assertEqual((stats['SURFAccurate'], stats['SURFQueries'], stats['SURFFalseAccepts']), (3, 4, 1))
        self.assertEqual((stats['ORBExtractMs'], stats['AKAZENegative']), (2, 0))
        rows[-1] = rows[0]
        with self.assertRaises(ValueError):
            replay.study_metrics('features', matches)

    def test_partition_miss_has_no_position_error(self):
        row = dict(windowBuildMs=1, partitionBuildMs=2, windowSearchMs=1, partitionSearchMs=3,
                   windowGeometryMs=1, partitionGeometryMs=1, windowAccepted=True,
                   partitionAccepted=False, windowDelta=.1, partitionDelta=-1, tiles=2,
                   hits=1, cacheBytes=replay.MIB)
        stats = replay.study_metrics('partitions', [dict(accepted=True, partitions=row)]*2)
        self.assertEqual((stats['windowMaxDelta'], stats['partitionPeakMiB'], stats['tiles']), (.1, 1, 4))
        self.assertNotIn('partitionMaxDelta', stats)

    def test_misses_and_unfinished_sessions_count_as_waiting(self):
        events = [
            dict(enter=True, active=True, visible=False, prior=True, submit='global', pending=1),
            dict(active=True, visible=False, result='bridge-rejected', submit='global', pending=2),
            dict(active=True, visible=True, result='committed', firstMs=400, pending=0),
            dict(active=True, visible=False, submit='local-512', pending=4),
            dict(active=True, visible=True, result='committed', recoverMs=200, pending=0),
            dict(active=False, visible=False),
            dict(enter=True, active=True, visible=False, submit='global', pending=7)]
        m = replay.session_metrics([dict(viewport=v) for v in events])
        self.assertEqual((m['sessions'], m['shownSessions'], m['pendingAtEnd']), (2, 1, 1))
        self.assertEqual((m['globalRequests'], m['localRequests'], m['bridgeRejected']), (3, 1, 1))
        self.assertEqual((m['firstP95Ms'], m['recoverP95Ms'], m['visibleFrames']), (400, 200, 2))
        with self.assertRaises(ValueError):
            replay.session_metrics([{}])

    def test_comparison_includes_visible_pose_and_scale(self):
        a = dict(settings=dict(speed=0), snapshot='map', metrics={}, threads=1,
                 samples=[dict(second=0, digest=1, controls=True, compass=True, minimap=False, panel=False,
                               state='BigMap', viewport=dict(visible=True, scene=1, x=0, y=0, span=500))])
        b = copy.deepcopy(a)
        b['samples'][0]['viewport']['span'] = 505
        self.assertIn('viewportPosition', replay.compare(a, b, 0)['changes'][0]['fields'])
        b['samples'][0]['viewport'] = dict(visible=False)
        self.assertIn('visible', replay.compare(a, b, 0)['changes'][0]['fields'])


class ViewportBudgetTests(unittest.TestCase):
    def setUp(self):
        self.report = dict(settings=dict(speed=0), threads=1, snapshot='map', metrics={'cpuSeconds': 2},
                           samples=[])
        for i in range(3):
            row = dict(second=i, digest=str(i), controls=True, compass=True, minimap=False, panel=False, state='map')
            if i:
                row['match'] = dict(kind='viewport', groups=3 + i, budgetExhausted=i == 2,
                                    accepted=i == 1, scene=1, x=2, y=3, keypoints=91)
            self.report['samples'].append(row)

    def test_minimap_work_is_compared_per_frame(self):
        a = self.report
        a['settings']['completeMinimapSearch'] = True
        for sample in a['samples']:
            sample['match'] = dict(kind='minimap', accepted=False, tracked=False, prepared=True,
                                   trackingPairs=71, recoveryPairs=105, verified=4, attemptedAngle=0)
        b = copy.deepcopy(a)
        self.assertTrue(replay.compare(a, b, 0)['performanceComparable'])
        b['samples'][0]['match']['recoveryPairs'] -= 1
        b['samples'][1]['match']['recoveryPairs'] += 1
        result = replay.compare(a, b, 0)
        self.assertFalse(result['performanceComparable'])
        self.assertEqual(len(result['changes']), 2)
        self.assertFalse(result['delta'])
        del b['settings']['completeMinimapSearch']
        with self.assertRaisesRegex(ValueError, 'Minimap search budgets'):
            replay.check_plan(a, b['settings'])
        with self.assertRaisesRegex(ValueError, 'Minimap search budgets'):
            replay.compare(a, b, 0)

    def test_live_pages_with_different_cutoffs_are_not_comparable(self):
        a = self.report
        for sample in a['samples']:
            sample['match'] = dict(kind='minimap', accepted=False, prepared=True, tracked=False,
                                   verified=7, searchIncomplete=True)
        b = copy.deepcopy(a)
        b['samples'][0]['match']['verified'] = 6
        result = replay.compare(a, b, 0)
        self.assertFalse(result['performanceComparable'])
        self.assertEqual(result['changes'][0]['fields'], ['verified'])
        self.assertFalse(result['delta'])

    def test_complete_pages_require_native_ack_and_valid_measurements(self):
        cfg = dict(completeMinimapSearch=True, profile='mixed', count=1, speed=0, fps=1, start=0, duration=1)
        memory = dict(cpuSeconds=1, matAllocatedBytes=0, peakWsBytes=1, peakCommitBytes=1, matPeakBytes=1,
                      privateBytes=1)
        match = dict(kind='minimap', accepted=True, globalMs=1, ms=2, trackingPairs=3, recoveryPairs=4)
        events = [dict(event='ready', threads=1, snapshot='map', memory=memory),
                  dict(event='sample', index=0, uiMs=1, recognitionMs=2, match=match),
                  dict(event='end', memory=memory, seconds=1), dict(event='released', memory=memory)]
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'events.jsonl'

            def run():
                path.write_text(''.join(json.dumps(event) + '\n' for event in events), encoding='utf-8')
                return replay.summarize(cfg, path, 1)['metrics']

            with self.assertRaisesRegex(ValueError, 'minimap search budget'):
                run()
            events[0]['completeMinimapSearch'] = True
            self.assertTrue(run()['recoveryCyclesUnavailable'])
            match['recoveryCycles'] = 123
            self.assertEqual(run()['recoveryCycles'], 123)
            self.assertEqual(run()['trackingPairs'], 3)
            self.assertEqual(run()['recoveryPairs'], 4)
            match['searchIncomplete'] = True
            with self.assertRaisesRegex(ValueError, 'minimap work'):
                run()
            match['searchIncomplete'] = False
            del match['recoveryPairs']
            with self.assertRaisesRegex(ValueError, 'minimap work'):
                run()
            del match['globalMs']
            match.update(prepared=True, tracked=False)
            with self.assertRaisesRegex(ValueError, 'global minimap work'):
                run()

    def test_only_record_timeouts_never_supply_positions(self):
        self.assertEqual(replay.viewport_limits(self.report), [0, 0, 5])
        for bad in (0, -1, 1.5, True, 2**31):
            self.report['samples'][2]['match']['groups'] = bad
            with self.assertRaises(ValueError):
                replay.viewport_limits(self.report)
        del self.report['samples'][2]['match']['groups']
        with self.assertRaises(ValueError):
            replay.viewport_limits(self.report)
        with self.assertRaises(ValueError):
            replay.viewport_limits(dict(samples=[]))

    def test_changed_work_cannot_look_like_a_speedup(self):
        other = copy.deepcopy(self.report)
        other['metrics']['cpuSeconds'] = 1
        other['samples'][2]['match']['groups'] -= 1
        self.assertFalse(replay.compare(self.report, other, 0)['performanceComparable'])
        other['settings']['viewportLimits'] = replay.viewport_limits(self.report)
        self.assertEqual(replay.compare(self.report, other, 0)['changes'], [dict(second=2, fields=['groups'])])
        other['samples'][2]['match']['groups'] += 1
        self.assertEqual(replay.compare(self.report, other, 0)['delta'], dict(cpuSeconds=-1))
        other['samples'][1]['match']['keypoints'] -= 1
        self.assertEqual(replay.compare(self.report, other, 0)['changes'], [dict(second=1, fields=['keypoints'])])


class VideoReplayTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.ffmpeg = os.environ.get('IMAO_FFMPEG') or shutil.which('ffmpeg')
        if not cls.ffmpeg:
            import imageio_ffmpeg
            cls.ffmpeg = imageio_ffmpeg.get_ffmpeg_exe()
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.base = Path(cls.temp.name) / '回放 例子'
        cls.base.mkdir()
        cls.movie = cls.base / 'clip.mp4'
        subprocess.run([cls.ffmpeg, '-v', 'error', '-f', 'lavfi', '-i',
                        'testsrc2=size=960x540:rate=10:duration=3', str(cls.movie)], check=True)
        cls.index = cls.base / 'index.json'
        cls.index.write_text(json.dumps({'sourceName': cls.movie.name, 'unit': 'seconds',
            'ranges': [{'start': 1, 'endExclusive': 3, 'label': 'range'}]}), encoding='utf-8')

    def invoke(self, folder, *args, code=0):
        target = self.base / folder
        process = subprocess.run([sys.executable, str(SCRIPT), str(self.movie), '--profile', 'ui',
            '--fps', '4', '--output', str(target), '--ffmpeg', self.ffmpeg, *map(str, args)],
            capture_output=True, timeout=25)
        self.assertEqual(process.returncode, code, process.stderr.decode(errors='replace'))
        report = target / 'report.json'
        if code == 0 or code == 3:
            self.assertIn('工作集峰值', (target / 'summary.md').read_text(encoding='utf-8'))
            return json.loads(report.read_text(encoding='utf-8'))
        self.assertFalse(report.exists())

    def test_fast_and_paced_preserve_samples_and_compare(self):
        fast = self.invoke('fast', '--index', self.index, '--segment', 1)
        self.assertEqual([s['second'] for s in fast['samples']], [1 + i/4 for i in range(8)])
        self.assertEqual(len(set(s['digest'] for s in fast['samples'])), 8)
        paced = self.invoke('paced', '--start', 1, '--duration', 2, '--speed', 2,
                            '--baseline', self.base / 'fast/report.json')
        self.assertGreaterEqual(paced['metrics']['playbackSeconds'], .99)
        self.assertEqual(paced['comparison']['changes'], [])
        self.assertFalse(paced['comparison']['performanceComparable'])
        self.assertGreater(paced['metrics']['peakWorkingSetMiB'], 0)
        self.assertGreater(paced['metrics']['matAllocatedMiB'], 0)

    def test_detects_changed_results_and_refuses_mismatched_pixels(self):
        original = self.invoke('original', '--full')
        self.assertEqual(len(original['samples']), 12)
        original['samples'][0]['controls'] = not original['samples'][0]['controls']
        baseline = self.base / 'modified.json'
        baseline.write_text(json.dumps(original), encoding='utf-8')
        result = self.invoke('changed', '--full', '--baseline', baseline, code=3)
        self.assertEqual(result['comparison']['changes'][0]['second'], 0)
        original['samples'][0]['digest'] = 'changed'
        baseline.write_text(json.dumps(original), encoding='utf-8')
        self.invoke('wrong-input', '--full', '--baseline', baseline, code=1)

    def test_invalid_ranges_and_speeds_fail(self):
        self.invoke('overrun', '--start', 2, '--duration', 2, code=1)
        self.invoke('bad-speed', '--full', '--speed', 'nan', code=1)
        self.invoke('missing-range', '--index', self.index, '--segment', 2, code=1)

    def test_complete_minimap_requires_full_speed_mixed(self):
        self.invoke('wrong-mode', '--full', '--complete-minimap-search', code=1)
        self.invoke('paced-minimap', '--full', '--profile', 'mixed', '--speed', 1,
                    '--complete-minimap-search', code=1)

    def test_viewport_controls_require_map_profile(self):
        self.invoke('slider-mixed', '--full', '--profile', 'mixed', '--viewport-slider', code=1)
        self.invoke('ref-session', '--full', '--profile', 'session', '--reference-viewport-work', code=1)

    def test_partial_interval_and_incompatible_baseline(self):
        result = self.invoke('partial', '--start', .5, '--duration', .6, '--speed', 1)
        self.assertEqual([s['second'] for s in result['samples']], [.5, .75, 1])
        self.assertGreaterEqual(result['metrics']['playbackSeconds'], .59)
        self.invoke('different', '--duration', 1, '--baseline', self.base / 'partial/report.json', code=1)
        self.assertFalse((self.base / 'different').exists())

    def test_identical_plan_reports_performance_delta(self):
        self.invoke('first', '--full')
        result = self.invoke('second', '--full', '--baseline', self.base / 'first/report.json')
        self.assertTrue(result['comparison']['performanceComparable'])
        self.assertIn('peakWorkingSetMiB', result['comparison']['delta'])

    def test_decoder_threads_keep_pixels_and_separate_timings(self):
        self.invoke('invalid-limit', '--full', '--decoder-threads', 0, code=1)
        self.invoke('auto-threads', '--full')
        single = self.invoke('single-thread', '--full', '--decoder-threads', 1,
                             '--baseline', self.base / 'auto-threads/report.json')
        self.assertEqual(single['settings']['decoderThreads'], 1)
        self.assertEqual(single['comparison']['changes'], [])
        self.assertFalse(single['comparison']['performanceComparable'])
        repeat = self.invoke('single-again', '--full', '--decoder-threads', 1,
                             '--baseline', self.base / 'single-thread/report.json')
        self.assertTrue(repeat['comparison']['performanceComparable'])

    def test_predecode_bounds_frame_memory_and_separates_timings(self):
        # 960x540 BGR x 12 frames just fits in 18 MiB.
        self.invoke('over-budget', '--full', '--predecode-mib', 17, code=1)
        self.assertFalse((self.base / 'over-budget').exists())
        self.invoke('streamed', '--full')
        pre = self.invoke('isolated', '--full', '--predecode-mib', 18,
                          '--baseline', self.base / 'streamed/report.json')
        self.assertEqual(pre['settings']['predecodeBytes'], 960*540*3*12)
        self.assertEqual(pre['comparison']['changes'], [])
        self.assertFalse(pre['comparison']['performanceComparable'])
        repeat = self.invoke('repeat', '--full', '--predecode-mib', 24,
                             '--baseline', self.base / 'isolated/report.json')
        self.assertTrue(repeat['comparison']['performanceComparable'])
        self.assertIn('预解码', (self.base / 'repeat/summary.md').read_text(encoding='utf-8'))

    def test_native_rejects_truncated_pipe(self):
        config = self.base / 'truncated.json'
        config.write_text(json.dumps(dict(width=960, height=540, fps=2, count=1, speed=0,
                                          profile='ui', matchEvery=1)), encoding='utf-8')
        process = subprocess.run([str(NATIVE), '--video-replay', str(ROOT), str(config),
                                  str(self.base / 'truncated.jsonl')], input=b'partial',
                                 capture_output=True, timeout=10)
        self.assertNotEqual(process.returncode, 0)
        self.assertIn(b'incomplete frame', process.stderr)


if __name__ == '__main__':
    unittest.main()
