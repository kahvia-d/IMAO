"""Run repeatable, sampled IMao recognition on a local video. No game window required."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
MIB = 1024 * 1024


def read_json(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def find_ffmpeg(value):
    command = value or os.environ.get('IMAO_FFMPEG') or shutil.which('ffmpeg')
    if not command:
        try:
            import imageio_ffmpeg
        except ImportError:
            raise ValueError('Specify a local FFmpeg binary with --ffmpeg') from None
        command = imageio_ffmpeg.get_ffmpeg_exe()
    return command


def probe(ffmpeg, movie):
    # FFmpeg-only installations (e.g. imageio) need no separate ffprobe.
    process = subprocess.run([ffmpeg, '-hide_banner', '-nostdin', '-noautorotate', '-i', str(movie),
                              '-map', '0:v:0', '-frames:v', '1', '-vf', 'showinfo', '-f', 'null', '-'],
                             capture_output=True, timeout=30)
    log = process.stderr.decode('utf-8', errors='replace')
    length = re.search(r'Duration: (\d+):(\d+):([\d.]+)', log)
    size = re.search(r'\[Parsed_showinfo_[^\n]*\bs:(\d+)x(\d+)', log)
    if process.returncode or not length or not size:
        raise ValueError('Cannot read video geometry or duration. ' + log[-600:])
    duration = int(length[1]) * 3600 + int(length[2]) * 60 + float(length[3])
    return int(size[1]), int(size[2]), duration


def settings(args, width, height, total):
    speed = 0 if args.speed == 'max' else float(args.speed)
    if args.speed != 'max' and not .1 <= speed <= 100:
        raise ValueError('Speed must be max or a number between 0.1 and 100')
    if not 1 <= args.fps <= 120 or args.match_every < 1:
        raise ValueError('Expected 1..120 samples per second and positive match interval')
    if not math.isfinite(args.tolerance) or args.tolerance < 0:
        raise ValueError('Invalid comparison tolerance')
    start, duration = args.start, args.duration
    if args.index:
        if args.segment is None or args.segment < 1:
            raise ValueError('Choose a 1-based --segment with --index')
        index = read_json(args.index)
        if index.get('sourceName', args.movie.name) != args.movie.name or index.get('unit') != 'seconds':
            raise ValueError('Video index does not match source file or units')
        ranges = index['ranges']
        if args.segment > len(ranges):
            raise ValueError('Unknown segment')
        item = ranges[args.segment - 1]
        start, end = float(item['start']), float(item['endExclusive'])
        duration = end - start
    elif args.segment is not None:
        raise ValueError('Specify --index for --segment')
    elif args.full:
        duration = total
    if args.start and args.duration is None:
        raise ValueError('--start requires --duration')
    if not (0 <= start < total and 0 < duration and start + duration <= total + 1e-6
            and duration * args.fps > 1e-8):
        raise ValueError(f'Range outside video ({total:g}s)')
    config = dict(width=width, height=height, fps=args.fps, speed=speed, start=start, duration=duration,
                  count=math.ceil(duration * args.fps - 1e-8), matchEvery=args.match_every, profile=args.profile)
    if getattr(args, 'viewport_slider', False) or getattr(args, 'reference_viewport_work', False):
        if args.profile != 'map':
            raise ValueError('Viewport controls require --profile map')
        config['viewportSlider'] = args.viewport_slider
        config['referenceViewportWork'] = args.reference_viewport_work
    if getattr(args, 'complete_minimap_search', False):
        if args.profile != 'mixed' or speed:
            raise ValueError('--complete-minimap-search requires --profile mixed --speed max')
        config['completeMinimapSearch'] = True
    if getattr(args, 'decoder_threads', None) is not None:
        if args.decoder_threads < 1:
            raise ValueError('--decoder-threads must be positive')
        config['decoderThreads'] = args.decoder_threads
    if args.predecode_mib is not None:
        required = width * height * 3 * config['count']
        if args.predecode_mib < 1 or required > args.predecode_mib * MIB:
            raise ValueError(f'Predecode requires {required/MIB:.2f} MiB of frame data. '
                             'Shorten the clip, lower --fps or raise --predecode-mib.')
        config['predecodeBytes'] = required
    if args.snapshot:
        if args.profile == 'ui':
            raise ValueError('UI-only probes do not load a map snapshot')
        config['resourceSnapshot'] = str(args.snapshot.resolve(strict=True))
    return config


def isolated_replay(decoder, worker, size, decode_log, worker_log, timeout):
    """Decode first into one bounded buffer. No frame data goes to disk."""
    frames = bytearray(size)

    def read(stream):
        with stream:
            if stream.readinto(frames) != size or stream.read(1):
                raise ValueError('Unexpected predecoded frame count')

    def write(stream):
        with stream:
            if stream.write(frames) != size:
                raise ValueError('Incomplete input to replay worker')

    # Keep the wait on the main thread so a hung decoder or reader cannot
    # keep a pipe operation blocked indefinitely.
    with ThreadPoolExecutor(max_workers=1) as io:
        for command, log, decode in ((decoder, decode_log, True), (worker, worker_log, False)):
            with subprocess.Popen(command, stdin=None if decode else subprocess.PIPE,
                                  stdout=subprocess.PIPE if decode else log,
                                  stderr=log, cwd=None if decode else ROOT) as child:
                try:
                    pending = io.submit(read, child.stdout) if decode else io.submit(write, child.stdin)
                    child.wait(timeout=timeout)
                    pending.result()
                    if child.returncode:
                        raise ValueError(f'Predecoded replay failed ({child.returncode}). See {log.name}')
                finally:
                    if child.poll() is None:
                        child.kill()


def pipeline(args, config, ffmpeg, output):
    """Stream by default. Short timing probes can isolate decoding from recognition."""
    settings_path = output / 'settings.json'
    settings_path.write_text(json.dumps(config, ensure_ascii=False, indent=2), encoding='utf-8')
    events = output / 'events.jsonl'
    decoder = [ffmpeg, '-nostdin', '-v', 'error', '-xerror', '-ss', str(config['start']),
               '-noautorotate', '-i', str(args.movie.resolve()), '-map', '0:v:0', '-an',
               '-vf', f"fps={config['fps']}:start_time=0:round=up",
               '-frames:v', str(config['count']), '-pix_fmt', 'bgr24', '-f', 'rawvideo', 'pipe:1']
    if 'decoderThreads' in config:
        # Scope the limit to the input codec, simple video filter chain and
        # rawvideo encoder. Never alter OpenCV or the native worker priority.
        limit = str(config['decoderThreads'])
        decoder[1:1] = ['-filter_threads', limit, '-threads', limit]
        decoder[-1:-1] = ['-threads', limit]
    worker = [str(args.native.resolve(strict=True)), '--video-replay', str(ROOT), str(settings_path), str(events)]
    started = time.monotonic()
    timeout = 90 + config['count'] * 31 + config['duration'] / (config['speed'] or 1)
    with (output / 'decoder.log').open('wb') as decode_log, (output / 'worker.log').open('wb') as worker_log:
        if 'predecodeBytes' in config:
            isolated_replay(decoder, worker, config['predecodeBytes'], decode_log, worker_log, timeout)
            return events, time.monotonic() - started
        source = subprocess.Popen(decoder, stdout=subprocess.PIPE, stderr=decode_log)
        try:
            runner = subprocess.Popen(worker, stdin=source.stdout, stdout=worker_log, stderr=subprocess.STDOUT,
                                      cwd=ROOT)
            source.stdout.close()
            try:
                # Native localization has its own 30s per-request deadline.
                runner.wait(timeout=timeout)
                source.wait(timeout=10)
            finally:
                if runner.poll() is None:
                    runner.kill()
                    runner.wait()
        finally:
            source.stdout.close()
            if source.poll() is None:
                source.kill()
                source.wait()
    if runner.returncode or source.returncode:
        raise ValueError(f'Replay failed (decoder={source.returncode}, worker={runner.returncode}). Logs in {output}')
    return events, time.monotonic() - started


def p95(values):
    return sorted(values)[math.ceil(.95 * len(values)) - 1]


def viewport_limits(baseline):
    """Record only timeout boundaries. Successful matches must still be found from scratch."""
    limits = []
    probes = 0
    for sample in baseline['samples']:
        match = sample.get('match', {})
        limit = 0
        if match.get('kind') == 'viewport':
            probes += 1
            if 'groups' not in match or 'budgetExhausted' not in match:
                raise ValueError('Missing viewport work counters in baseline')
            if match['budgetExhausted']:
                limit = match['groups']
                if type(limit) is not int or not 0 < limit <= 2**31 - 1:
                    raise ValueError('Invalid viewport group count')
        limits.append(limit)
    if not probes:
        raise ValueError('No viewport probes in baseline')
    return limits


def session_metrics(samples):
    if not samples or any('viewport' not in s for s in samples):
        raise ValueError('Missing viewport session trace')
    trace = [s['viewport'] for s in samples]
    stats = dict(sessions=sum(bool(v.get('enter')) for v in trace),
                 hintedSessions=sum(bool(v.get('prior')) for v in trace),
                 shownSessions=sum('firstMs' in v for v in trace),
                 visibleFrames=sum(v['visible'] for v in trace),
                 mapFrames=sum(v['active'] for v in trace),
                 globalRequests=sum(v.get('submit') == 'global' for v in trace),
                 localRequests=sum(v.get('submit') == 'local-512' for v in trace),
                 bridgeRejected=sum(v.get('result') == 'bridge-rejected' for v in trace),
                 openingRefreshes=sum(v.get('result') == 'refresh-opening' for v in trace),
                 committed=sum(v.get('result') == 'committed' for v in trace),
                 cancellations=sum('cancel' in v for v in trace),
                 pendingAtEnd=int(bool(trace[-1].get('pending'))),
                 completedBuilds=sum(v.get('builds', 0) for v in trace),
                 completedHits=sum(v.get('hits', 0) for v in trace),
                 completedExtractions=sum(v.get('extractions', 0) for v in trace))
    for field in ('openingTried', 'openingAccepted', 'scaleTried', 'scaleAccepted', 'viaMiddle', 'minorDeferred'):
        stats[field] = sum(bool(v.get(field)) for v in trace)
    for name in ('first', 'recover', 'latency', 'compute'):
        values = [v[name+'Ms'] for v in trace if name+'Ms' in v]
        if values:
            stats[name+'P95Ms'] = p95(values)
    return stats


METHODS = ('SURF', 'ORB', 'AKAZE')


def study_metrics(profile, matches):
    accepted = [m for m in matches if m['accepted']]
    if not accepted:
        raise ValueError('No accepted terrain samples for the requested study')
    if not all(m.get(profile) for m in accepted):
        raise ValueError('Missing native experiment results')
    if profile == 'partitions':
        rows = [m[profile] for m in accepted]
        fields = ('windowBuildMs', 'partitionBuildMs', 'windowSearchMs', 'partitionSearchMs',
                  'windowGeometryMs', 'partitionGeometryMs', 'windowAccepted', 'partitionAccepted',
                  'tiles', 'hits')
        stats = {field: sum(r[field] for r in rows) for field in fields}
        stats['partitionPeakMiB'] = max(r['cacheBytes'] for r in rows) / MIB
        for strategy in ('window', 'partition'):
            deltas = [r[strategy+'Delta'] for r in rows if r[strategy+'Accepted']]
            if deltas:
                stats[strategy+'MaxDelta'] = max(deltas)
        return stats
    stats = {}
    expected = sorted((method, factor) for method in METHODS for factor in (2/3, 1, 1.5, 2))
    for m in accepted:
        if sorted((r['method'], r['factor']) for r in m[profile]) != expected:
            raise ValueError('Incomplete feature comparison')
    for method in METHODS:
        rows = [r for m in accepted for r in m[profile] if r['method'] == method]
        stats[method+'Queries'] = len(rows)
        stats[method+'Accepted'] = sum(r['accepted'] for r in rows)
        stats[method+'Accurate'] = sum(r['accurate'] for r in rows)
        stats[method+'Negative'] = sum('crossSceneAccepted' in r for r in rows)
        stats[method+'FalseAccepts'] = sum(r.get('crossSceneAccepted', False) for r in rows)
        for key in ('extractMs', 'matchMs', 'bytes', 'referenceBytes', 'referenceMs'):
            # Each reference is repeated exactly four times, once per test scale.
            stats[method+key[0].upper()+key[1:]] = sum(r[key] for r in rows) / len(rows)
    return stats


def summarize(config, events, elapsed):
    records = [json.loads(line) for line in events.read_text(encoding='utf-8').splitlines()]
    if len(records) != config['count'] + 3 or [r['event'] for r in (records[0], *records[-2:])] != [
            'ready', 'end', 'released']:
        raise ValueError('Incomplete replay event stream')
    for option in ('viewportSlider', 'referenceViewportWork'):
        if records[0].get(option, False) != config.get(option, False):
            raise ValueError(f'Native worker did not agree to {option}')
    if records[0].get('reuseLayerMatches', False) != config.get('reuseLayerMatches', False):
        raise ValueError('Native worker did not agree to layer distance reuse')
    if records[0].get('fixedViewportWork', False) != ('viewportLimits' in config):
        raise ValueError('Native replay does not support the requested viewport budget')
    if records[0].get('completeMinimapSearch', False) != config.get('completeMinimapSearch', False):
        raise ValueError('Native replay did not agree to the minimap search budget')
    samples = records[1:-2]
    for i, row in enumerate(samples):
        if row.pop('event') != 'sample' or row.pop('index') != i:
            raise ValueError('Out-of-order replay event')
        row['second'] = round(config['start'] + i / config['fps'], 6)
    before, end = records[0]['memory'], records[-2]['memory']
    playback = records[-2]['seconds']
    cpu = end['cpuSeconds'] - before['cpuSeconds']
    allocated = (end['matAllocatedBytes'] - before['matAllocatedBytes']) / MIB
    metrics = dict(wallSeconds=elapsed, effectiveSpeed=config['duration'] / elapsed, playbackSeconds=playback,
                   cpuSeconds=cpu, cpuMsPerSample=cpu * 1000 / len(samples),
                   peakWorkingSetMiB=end['peakWsBytes'] / MIB, peakCommitMiB=end['peakCommitBytes'] / MIB,
                   matPeakMiB=end['matPeakBytes'] / MIB, matAllocatedMiB=allocated,
                   matMiBPerVideoSecond=allocated / config['duration'],
                   releasedPrivateMiB=records[-1]['memory']['privateBytes'] / MIB,
                   uiP95Ms=p95([s['uiMs'] for s in samples]),
                   recognitionP95Ms=p95([s['recognitionMs'] for s in samples]))
    if config['profile'] == 'session':
        metrics.update(session_metrics(samples))
    if config['speed']:
        metrics['lagP95Ms'] = p95([s['lagMs'] for s in samples])
        metrics['lateSamples'] = sum(s['lagMs'] > 1000 / (config['speed'] * config['fps']) for s in samples)
    for kind in ('viewport', 'minimap'):
        matches = [s['match'] for s in samples if s.get('match', {}).get('kind') == kind]
        metrics[kind + 'Probes'] = len(matches)
        metrics[kind + 'Accepted'] = sum(m['accepted'] for m in matches)
        if kind == 'viewport' and config['profile'] in ('partitions', 'features'):
            metrics.update(study_metrics(config['profile'], matches))
        if matches:
            metrics[kind + 'P95Ms'] = p95([m['ms'] for m in matches])
        if kind == 'minimap' and config.get('completeMinimapSearch'):
            if not matches:
                raise ValueError('No minimap probes in complete-page replay')
            for match in matches:
                fields = ['trackingPairs']
                if match.get('prepared') and not match.get('tracked') and 'globalMs' not in match:
                    raise ValueError('Missing global minimap work after failed tracking')
                if 'globalMs' in match:
                    fields.append('recoveryPairs')
                if match.get('searchIncomplete') or any(
                        type(match.get(k)) is not int or match[k] < 0 for k in fields):
                    raise ValueError('Missing or incomplete minimap work counters')
            metrics['trackingPairs'] = sum(m['trackingPairs'] for m in matches)
            metrics['recoveryPairs'] = sum(m.get('recoveryPairs', 0) for m in matches)
            global_matches = [m for m in matches if 'globalMs' in m]
            if global_matches:
                if all(type(m.get('recoveryCycles')) is int and m['recoveryCycles'] >= 0 for m in global_matches):
                    metrics['recoveryCycles'] = sum(m['recoveryCycles'] for m in global_matches)
                else:
                    metrics['recoveryCyclesUnavailable'] = True
        if kind == 'viewport' and matches and all('describeMs' in m for m in matches):
            for stage in ('transform', 'detect', 'describe', 'rank', 'candidates', 'build', 'search', 'geometry'):
                metrics['viewport' + stage.capitalize() + 'Ms'] = sum(m[stage + 'Ms'] for m in matches)
    for field in ('budgetExhausted', 'searchIncomplete'):
        flags = [s['match'][field] for s in samples if field in s.get('match', {})]
        if flags:
            metrics[field] = sum(flags)
    report = dict(schema=1, settings=config, snapshot=records[0]['snapshot'], threads=records[0]['threads'],
                  metrics=metrics, samples=samples, ready=before, end=end, released=records[-1]['memory'])
    if 'layerTrials' in config:
        report['trials'] = records[-2].get('layerTrials', [])
    return report


def layer_trials(config, specs):
    """Convert source-video times to exact sample indices for independent floor trials."""
    if config['profile'] != 'layers' or config['matchEvery'] != 1:
        raise ValueError('--layer-trials requires --profile layers --match-every 1')
    if not isinstance(specs, list) or not specs:
        raise ValueError('Expected a nonempty layer trial array')

    def index(t):
        if type(t) not in (float, int) or not math.isfinite(t):
            raise ValueError('Invalid trial time')
        i = (t - config['start']) * config['fps']
        if not math.isfinite(i) or abs(i-round(i)) > 1e-6 or not 0 <= round(i) < config['count']:
            raise ValueError(f'Trial time {t} is not a sampled frame')
        return round(i)

    result = []
    frames, extra = 0, 0
    for item in specs:
        first, last = index(item['start']), index(item['end'])
        cycles, floor = item['cycles'], item['floor']
        if last < first or type(cycles) is not int or cycles < 1 or not isinstance(floor, str):
            raise ValueError('Invalid layer trial range, cycles or floor')
        # Replay the actual approach first. Never seed the classifier with a label.
        lead = max(0, first - config['fps'] * 8)
        count = cycles * max(1, 2*(last-first))
        frames += last-lead+1
        extra += count
        if frames > 256 or extra > 2400:
            raise ValueError('Layer trials exceed 256 buffered minimaps or 2400 synthetic samples')
        result.append(dict(lead=lead, first=first, last=last, extra=count, floor=floor))
    return result


def trials_passed(plan, rows):
    if len(rows) != len(plan):
        raise ValueError('Missing layer trial results')
    passed = True
    for spec, row in zip(plan, rows):
        counts = [row[k] for k in ('correct', 'inactive', 'uncertain', 'wrong')]
        if (type(row['initial']) is not bool or any(type(v) is not int or v < 0 for v in counts) or
                row['first'] != spec['first'] or row['last'] != spec['last'] or
                row['samples'] != spec['extra'] or sum(counts) != spec['extra']):
            raise ValueError('Incomplete or mismatched layer trial')
        if not row['initial'] or row['correct'] != row['samples']:
            passed = False
    return passed


def layer_report(samples, labels=None):
    """Score floor display independently of location coverage, on source time."""
    probes = [(s['second'], s['match'].get('layer')) for s in samples
              if s.get('match', {}).get('kind') == 'minimap']
    fixes = [(t, layer) for t, layer in probes if layer]
    if not fixes:
        raise ValueError('No positioned minimap samples in layer replay')
    work = [v['ms'] for _, v in fixes if v['sampled']]
    transitions = []
    for t, v in fixes:
        displayed = None if v.get('uncertain') else v['floor']
        if not transitions or transitions[-1]['floor'] != displayed:
            transitions.append(dict(second=t, floor=displayed, phase=v.get('phase')))
    result = dict(probes=len(probes), positioned=len(fixes), missing=len(probes)-len(fixes),
                  ocr=sum(v['source'] == 'ocr' for _, v in fixes), transitions=transitions,
                  classifications=len(work), totalMs=sum(work), p95Ms=p95(work) if work else None)
    reuse = [s['match']['reuse'] for s in samples if 'reuse' in s.get('match', {})]
    if reuse:
        result['reuse'] = dict(frames=sum(r['savedRows'] > 0 for r in reuse),
                               savedRows=sum(r['savedRows'] for r in reuse),
                               capturedRows=sum(r['capturedRows'] for r in reuse),
                               peakBytes=max(r['bytes'] for r in reuse))
    if labels is None:
        return result
    if not labels or labels[0]['second'] > probes[0][0] or any(
            not math.isfinite(row['second']) or not isinstance(row['floor'], str) or
            (i and row['second'] <= labels[i-1]['second']) for i, row in enumerate(labels)):
        raise ValueError('Layer labels must be ordered and cover the first minimap probe')
    segments = []
    for i, row in enumerate(labels):
        start = row['second']
        end = labels[i+1]['second'] if i+1 < len(labels) else math.inf
        if end <= probes[0][0] or start > probes[-1][0]:
            continue
        span = [(t, v) for t, v in probes if start <= t < end]
        if not span:
            raise ValueError('Layer label interval has no minimap samples')
        observed = [(t, not v.get('uncertain') and v['floor'] == row['floor']) for t, v in span if v]
        first = next((t for t, ok in observed if ok), None)
        wrong = sum(not ok for _, ok in observed)
        uncertain = sum(1 for _, v in span if v and v.get('uncertain'))
        inactive = sum(1 for _, v in span if row['floor'] and v and not v.get('uncertain') and not v['floor'])
        segments.append(dict(second=start, floor=row['floor'], first=first,
                             delay=None if first is None else round(first-start, 6),
                             missing=len(span)-len(observed), positioned=len(observed),
                             correct=len(observed)-wrong, wrong=wrong, wrongActive=wrong-uncertain-inactive,
                             uncertain=uncertain, inactive=inactive,
                             regressions=sum(not ok for t, ok in observed if first is not None and t > first)))
    result['segments'] = segments
    return result


def check_plan(old, config):
    if old['settings'].get('viewportSlider', False) != config.get('viewportSlider', False):
        raise ValueError('Viewport slider inputs differ')
    if old['settings'].get('completeMinimapSearch', False) != config.get('completeMinimapSearch', False):
        raise ValueError('Minimap search budgets differ')
    if old['settings'].get('layerTrials') != config.get('layerTrials'):
        raise ValueError('Layer trial plans differ')
    keys = ('profile', 'width', 'height', 'start', 'duration', 'fps', 'count', 'matchEvery')
    if (old['schema'] != 1 or len(old['samples']) != config['count'] or
            any(old['settings'][k] != config[k] for k in keys)):
        raise ValueError('Incompatible baseline or sampling plan')


def compare(old, new, tolerance):
    slider = new['settings'].get('viewportSlider', False)
    if old['settings'].get('viewportSlider', False) != slider:
        raise ValueError('Viewport slider inputs differ')
    complete = new['settings'].get('completeMinimapSearch', False)
    if old['settings'].get('completeMinimapSearch', False) != complete:
        raise ValueError('Minimap search budgets differ')
    changes = []
    for a, b in zip(old['samples'], new['samples'], strict=True):
        if a['second'] != b['second'] or a['digest'] != b['digest']:
            raise ValueError(f"Different input pixels or timestamps at {b['second']}s")
        fields = [k for k in ('controls', 'compass', 'minimap', 'panel', 'state') if a[k] != b[k]]
        if 'viewport' in a or 'viewport' in b:
            va, vb = a['viewport'], b['viewport']
            for k in ('visible', 'submit', 'result', 'cancel', 'prior', 'enter'):
                if va.get(k) != vb.get(k):
                    fields.append(k)
            if va['visible'] and vb['visible'] and (
                va['scene'] != vb['scene'] or abs(va['span'] - vb['span']) > tolerance or
                math.hypot(va['x'] - vb['x'], va['y'] - vb['y']) > tolerance):
                fields.append('viewportPosition')
        x, y = a.get('match', {}), b.get('match', {})
        if slider and (x.get('kind') == 'viewport' or y.get('kind') == 'viewport'):
            if 'sliderY' not in x or x['sliderY'] != y.get('sliderY'):
                raise ValueError(f"Different viewport slider at {b['second']}s")
        if 'layer' in x or 'layer' in y:
            la, lb = x.get('layer', {}), y.get('layer', {})
            if any(la.get(k) != lb.get(k) for k in ('scene', 'source', 'x', 'y')):
                fields.append('layerInput')
            if la.get('floor') != lb.get('floor') or bool(la.get('uncertain')) != bool(lb.get('uncertain')):
                fields.append('floor')
        for k in ('kind', 'accepted', 'tracked', 'prepared'):
            if x.get(k) != y.get(k):
                fields.append(k)
        if x.get('kind') == y.get('kind') == 'minimap':
            # A wall-clock timeout can cut two pages at different candidates
            # even when the accepted coordinates and timeout count agree.
            for k in ('trackingPairs', 'recoveryPairs', 'attemptedAngle', 'verified', 'offset',
                      'total', 'ambiguous', 'usedCandidateHint', 'quality', 'inliers', 'searchIncomplete'):
                if x.get(k) != y.get(k):
                    fields.append(k)
        if 'features' in x or 'features' in y:
            def outcomes(match):
                return [(r['method'], r['factor'], r['accepted'], r['accurate'], r.get('crossSceneAccepted'))
                        for r in match.get('features', [])]
            if outcomes(x) != outcomes(y):
                fields.append('features')
        if 'partitions' in x or 'partitions' in y:
            ax, by = x.get('partitions', {}), y.get('partitions', {})
            if any(ax.get(k) != by.get(k) for k in ('tiles', 'hits', 'queryRows', 'windowAccepted',
                                                      'partitionAccepted', 'windowInliers', 'inliers')):
                fields.append('partitions')
        if 'viewportLimits' in new['settings'] and x.get('kind') == 'viewport':
            for k in ('groups', 'budgetExhausted', 'extractions', 'keypoints', 'queryRows',
                      'builds', 'cacheHits', 'acceptedPlan', 'inliers'):
                if x.get(k) != y.get(k):
                    fields.append(k)
        if x.get('accepted') and y.get('accepted') and x['kind'] == y['kind']:
            if x['scene'] != y['scene'] or math.hypot(x['x'] - y['x'], x['y'] - y['y']) > tolerance:
                fields.append('position')
        if fields:
            changes.append(dict(second=b['second'], fields=fields))
    same_work = all(a.get('match', {}).get('groups') == b.get('match', {}).get('groups')
                    for a, b in zip(old['samples'], new['samples'], strict=True))
    same_decoder = all(old['settings'].get(k) == new['settings'].get(k)
                       for k in ('predecodeBytes', 'decoderThreads'))
    comparable = (not changes and same_work and same_decoder and old['settings']['speed'] == new['settings']['speed'] and
                  old['threads'] == new['threads'] and old['snapshot'] == new['snapshot'])
    delta = {key: value - old['metrics'][key] for key, value in new['metrics'].items()
             if comparable and key in old['metrics'] and type(value) in (int, float)
             and type(old['metrics'][key]) in (int, float)}
    return dict(performanceComparable=comparable, delta=delta, changes=changes, positionTolerance=tolerance)


def summary(report):
    cfg, values = report['settings'], report['metrics']
    comparison = report.get('comparison', {})
    delta = comparison.get('delta', {})
    speed = '全速' if not cfg['speed'] else f"{cfg['speed']:g} 倍速"
    lines = [
        f"# IMao 离线回放 · {cfg['profile']}",
        '',
        f"从第 {cfg['start']:g} 秒开始，{cfg['duration']:g} 秒录像用时 {values['wallSeconds']:.2f} 秒，"
        f"实际 {values['effectiveSpeed']:.2f} 倍。设置为{speed}，每秒 {cfg['fps']} 张，共 {cfg['count']} 张。",
        '',
    ]
    if cfg.get('completeMinimapSearch'):
        lines.extend(['小地图按录像时间判断提示新鲜度，完整验证每次恢复请求，未套用实机 350 毫秒时限。'
                      f"跟踪与恢复分别比较 {values['trackingPairs']} 和 {values['recoveryPairs']} 对描述符。", ''])
        if 'recoveryCycles' in values:
            lines.extend([f"恢复工作线程累计 {values['recoveryCycles']:,} 个 CPU 周期，仅供同机对照。", ''])
        elif values.get('recoveryCyclesUnavailable'):
            lines.extend(['恢复工作线程周期计数不完整。', ''])
    if 'decoderThreads' in cfg:
        lines.extend([f"解码、滤镜和原始帧输出分别限制为 {cfg['decoderThreads']} 个线程。", ''])
    if 'predecodeBytes' in cfg:
        lines.extend([f"预解码占用 {cfg['predecodeBytes']/MIB:.2f} MiB 帧缓冲，计入回放脚本进程。"
                      "解码器退出后才启动识别，总用时包含预解码。", ''])
    if 'lateSamples' in values:
        lines.extend([f"有 {values['lateSamples']} 张落后超过一个采样周期。"
                      f"调度滞后 P95 为 {values['lagP95Ms']:.2f} 毫秒。", ''])
    if 'viewportLimits' in cfg:
        lines.extend(['大地图按基线记录的搜索组边界暂停。本轮用于核对相同工作量，不能评估实际超时。', ''])
    if comparison:
        changes = comparison['changes']
        lines.extend([f"与基线相比，{len(changes)} 张画面的识别结果有变化。", ''])
        for change in changes[:20]:
            lines.append(f"- 第 {change['second']:g} 秒，变化字段为 {', '.join(change['fields'])}")
        if changes:
            lines.extend(['', '完整清单见 report.json。', ''])
        if not comparison['performanceComparable']:
            lines.extend(['识别结果或运行条件不同，未计算性能差值。', ''])
    if cfg['profile'] == 'layers':
        layers = report['layers']
        lines.extend(['## 分层地图', '',
                      f"小地图采样 {layers['probes']} 次，其中定位成功 {layers['positioned']} 次"
                      f"（包含坐标补位 {layers['ocr']} 次），无位置 {layers['missing']} 次。",
                      f"按录像时钟同步判断楼层 {layers['classifications']} 次，累计 {layers['totalMs']:.1f} 毫秒。",
                      '空楼层表示没有启用楼层过滤。无位置采样单独计数。', ''])
        if 'reuse' in layers:
            r = layers['reuse']
            lines.append(f"复用定位距离的采样共 {r['frames']} 帧，采集 {r['capturedRows']} 行，"
                         f"省去 {r['savedRows']} 行的重复计算，距离矩阵峰值 {r['peakBytes']/1024:.1f} KiB。")
        for s in layers.get('segments', []):
            delay = '未确认' if s['delay'] is None else f"{s['delay']:g} 秒后首次一致"
            lines.append(f"- {s['second']:g} 秒，目标 {s['floor'] or '空楼层'}，{delay}，"
                         f"此后不一致 {s['regressions']} 帧。本段符合 {s['correct']}/{s['positioned']} 帧，"
                         f"错层 {s['wrongActive']} 帧，未启用 {s['inactive']} 帧，"
                         f"暂时放开过滤 {s['uncertain']} 帧，缺位置 {s['missing']} 帧。")
        if 'trials' in layers:
            lines.extend(['', '### 独立停留与往返测试', '',
                          '每项从原片段重新建立楼层。下列模拟采样不计入原录像的正确率。', ''])
            for spec, row in zip(cfg['layerTrials'], layers['trials']):
                at = cfg['start'] + spec['first'] / cfg['fps']
                kind = '停留' if spec['first'] == spec['last'] else '往返'
                lines.append(f"- {at:g} 秒处{kind} {spec['extra']/cfg['fps']:g} 秒，"
                             f"目标 {spec['floor'] or '地表'}，开始时{'一致' if row['initial'] else '不一致'}，"
                             f"符合 {row['correct']}/{row['samples']}，错层 {row['wrong']}，"
                             f"未启用 {row['inactive']}，暂时放开 {row['uncertain']}。")
        lines.append('')
    if cfg['profile'] == 'session':
        lines += ['## 连续大地图', '',
                  '原生异步定位，按实际时间调度。' if cfg['speed'] else
                  '按录像时间调度，以本次计算耗时模拟结果抵达。取消无法退还已经执行的计算。', '',
                  f"开图 {values['sessions']} 次，有位置提示 {values['hintedSessions']} 次，"
                  f"出现可显示位置 {values['shownSessions']} 次。"
                  f"可显示帧 {values['visibleFrames']}/{values['mapFrames']}。", '',
                  f"全局 {values['globalRequests']} 次，局部 {values['localRequests']} 次，"
                  f"提交有效位置 {values['committed']} 次，画面衔接失败 {values['bridgeRejected']} 次，"
                  f"取消 {values['cancellations']} 次，结束时未完成 {values['pendingAtEnd']} 次。", '']
        lines += [f"开图提示验证成功 {values['openingAccepted']}/{values['openingTried']} 次，"
                  f"缩放优先验证成功 {values['scaleAccepted']}/{values['scaleTried']} 次。"
                  f"开图换帧 {values['openingRefreshes']} 次。"
                  f"中间帧衔接成功 {values['viaMiddle']} 次，小幅移动推迟校准 {values['minorDeferred']} 帧。", '']
        for key, label in [('first', '首次可显示'), ('recover', '恢复可显示'), ('latency', '收到定位结果')]:
            if key+'P95Ms' in values:
                lines.extend([f"{label} P95 为 {values[key+'P95Ms']:.0f} 毫秒。", ''])
    for name, label in [('viewport', '大地图'), ('minimap', '小地图')]:
        total = values[name + 'Probes']
        if total:
            lines.extend([f"{label}定位 {total} 次，返回匹配 {values[name + 'Accepted']} 次。"
                          f"耗时 P95 为 {values[name + 'P95Ms']:.2f} 毫秒。", ''])
    if cfg['profile'] == 'partitions':
        lines += ['## 同一批候选的索引对照', '',
                  '| 方案 | 通过几何校验 | 建树 ms | 搜索 ms | 几何 ms | 最大中心偏差 |',
                  '| --- | ---: | ---: | ---: | ---: | ---: |']
        for key, label in [('window', '合并候选'), ('partition', '按瓦片')]:
            delta = f"{values[key+'MaxDelta']:.3f}" if key+'MaxDelta' in values else '无匹配'
            lines.append(f"| {label} | {values[key+'Accepted']}/{values['viewportAccepted']} | "
                         f"{values[key+'BuildMs']:.2f} | {values[key+'SearchMs']:.2f} | "
                         f"{values[key+'GeometryMs']:.2f} | {delta} |")
        lines += ['', f"耗时为累计值。瓦片索引缓存命中 {values['hits']}/{values['tiles']}，"
                  f"采样峰值 {values['partitionPeakMiB']:.2f} MiB。偏差相对原定位结果。", '']
    if cfg['profile'] == 'features':
        lines += ['## 已知几何变换的地形测试', '',
                  '| 方法 | 通过几何校验 | 达标 | 跨场景误认 | 提取 ms | 匹配 ms | 查询描述符 KiB |',
                  '| --- | ---: | ---: | ---: | ---: | ---: | ---: |']
        for key in METHODS:
            total = values[key+'Queries']
            neg = values[key+'Negative']
            wrong = f"{values[key+'FalseAccepts']}/{neg}" if neg else '无样本'
            lines.append(f"| {key} | {values[key+'Accepted']}/{total} | {values[key+'Accurate']}/{total} | "
                         f"{wrong} | {values[key+'ExtractMs']:.2f} | {values[key+'MatchMs']:.2f} | "
                         f"{values[key+'Bytes']/1024:.1f} |")
        lines += ['', '耗时和大小为单次查询均值。达标要求中心误差不超过 2 像素、宽度误差不超过 3 像素。'
                  '跨场景由原模型区分。实验只测局部匹配，未替换地图资源。', '']
    if 'viewportDescribeMs' in values:
        lines.extend(['| 大地图各阶段 | 累计耗时（毫秒） |', '| --- | ---: |'])
        for stage, label in [('Transform', '缩放和灰度转换'), ('Detect', '检测关键点'), ('Describe', '计算特征描述'),
                             ('Rank', '候选排序'), ('Candidates', '准备候选'), ('Build', '建立索引'),
                             ('Search', '匹配搜索'), ('Geometry', '验证位置')]:
            lines.append(f"| {label} | {values['viewport' + stage + 'Ms']:.2f} |")
        lines.extend(['', '各阶段统计实际经过的时间，多核并行时与 CPU 时间不同。', ''])
    stop_label = '大地图按基线暂停' if 'viewportLimits' in cfg else '大地图搜索预算耗尽'
    for field, label in [('searchIncomplete', '小地图搜索未完成'), ('budgetExhausted', stop_label)]:
        times = [s['second'] for s in report['samples'] if s.get('match', {}).get(field)]
        if times:
            listed = '、'.join(f'{t:g}' for t in times[:20])
            lines.extend([f'{label}共 {len(times)} 次，录像时间（秒）为 {listed}。最多列出 20 次。', ''])
    lines.extend(['| 识别测试进程 | 本轮 | 本轮减基线 |', '| --- | ---: | ---: |'])
    for key, label in [('cpuSeconds', 'CPU 时间（秒）'), ('uiP95Ms', '界面检测 P95（毫秒）'),
                       ('peakWorkingSetMiB', '工作集峰值（MiB）'), ('peakCommitMiB', '提交峰值（MiB）'),
                       ('matPeakMiB', '大矩阵同时持有峰值（MiB）'), ('matAllocatedMiB', '大矩阵累计申请（MiB）')]:
        difference = f'{delta[key]:+.2f}' if key in delta else '—'
        lines.append(f'| {label} | {values[key]:.2f} | {difference} |')
    lines.extend(['', '定位匹配数未经人工坐标核验。以上指标不含解码进程、实机窗口捕获和 WinUI。'
                  '矩阵占用与进程内存有重叠，不能相加。', '', '[逐帧数据](report.json)', ''])
    return '\n'.join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('movie', type=Path)
    selection = parser.add_mutually_exclusive_group(required=True)
    selection.add_argument('--duration', type=float, help='Seconds to sample, beginning at --start')
    selection.add_argument('--full', action='store_true')
    selection.add_argument('--index', type=Path, help='JSON file with ranges in seconds')
    parser.add_argument('--segment', type=int, help='1-based range in --index')
    parser.add_argument('--start', type=float, default=0)
    parser.add_argument('--speed', default='max', help='max (no waits), 1 (real time), 2, 4, ...')
    parser.add_argument('--fps', type=int, default=2, help='Sample rate on the source timeline')
    parser.add_argument('--match-every', type=int, default=4, help='Probe one of every N samples, starting at 0')
    parser.add_argument('--profile', choices=['ui', 'map', 'mixed', 'session', 'layers', 'partitions', 'features'], default='mixed')
    parser.add_argument('--snapshot', type=Path)
    parser.add_argument('--viewport-slider', action='store_true',
                        help='Use the detected zoom control for independent map probes')
    parser.add_argument('--reference-viewport-work', action='store_true',
                        help='Keep eager plans, duplicate queries and all descriptor matrices for the map control')
    parser.add_argument('--complete-minimap-search', action='store_true',
                        help='Finish each recovery page without its live time limit (mixed, max speed only)')
    parser.add_argument('--reuse-layer-matches', action='store_true',
                        help='Use tracker distances from the same frame for layers (experiment)')
    parser.add_argument('--layer-labels', type=Path, help='Ordered JSON array of {second, floor} for --profile layers')
    parser.add_argument('--layer-trials', type=Path, help='JSON array of {start, end, cycles, floor} for holds or round trips')
    parser.add_argument('--baseline', type=Path, help='Earlier report.json with identical sampled pixels')
    parser.add_argument('--match-viewport-work', action='store_true',
                        help='Replay the baseline viewport timeout boundaries instead of using elapsed time')
    parser.add_argument('--tolerance', type=float, default=0, help='Allowed distance in map units')
    parser.add_argument('--output', type=Path, help='New directory for this run')
    parser.add_argument('--ffmpeg')
    parser.add_argument('--native', type=Path, default=ROOT / 'x64/Release/IMaoVisualRegression.exe')
    parser.add_argument('--decoder-threads', type=int, metavar='N',
                        help='Limit FFmpeg input, filter and output threads separately during streamed replay')
    parser.add_argument('--predecode-mib', type=int, metavar='LIMIT',
                        help='Decode all sampled frames before recognition, using at most LIMIT MiB for pixels')
    args = parser.parse_args()
    ffmpeg = find_ffmpeg(args.ffmpeg)
    args.movie = args.movie.resolve(strict=True)
    config = settings(args, *probe(ffmpeg, args.movie))
    if args.reuse_layer_matches:
        if args.profile != 'layers':
            raise ValueError('--reuse-layer-matches requires --profile layers')
        config['reuseLayerMatches'] = True
    if args.layer_labels and args.profile != 'layers':
        raise ValueError('--layer-labels requires --profile layers')
    if args.layer_trials:
        config['layerTrials'] = layer_trials(config, read_json(args.layer_trials))
    baseline = read_json(args.baseline) if args.baseline else None
    if args.baseline:
        check_plan(baseline, config)
    if args.match_viewport_work:
        if not baseline or args.profile not in ('map', 'mixed'):
            raise ValueError('--match-viewport-work requires --baseline and map or mixed probes')
        config['viewportLimits'] = viewport_limits(baseline)
    output = (args.output or ROOT / 'out/perf-monitor/replay' / datetime.now().strftime('%Y%m%d-%H%M%S-%f')).resolve()
    output.mkdir(parents=True, exist_ok=False)
    report = summarize(config, *pipeline(args, config, ffmpeg, output))
    report['source'] = args.movie.name
    if args.profile == 'layers':
        report['layers'] = layer_report(report['samples'], read_json(args.layer_labels) if args.layer_labels else None)
        if args.layer_trials:
            trials = report.pop('trials', [])
            report['layers']['trialsPassed'] = trials_passed(config['layerTrials'], trials)
            report['layers']['trials'] = trials
    if args.baseline:
        report['comparison'] = compare(baseline, report, args.tolerance)
    path = output / 'report.json'
    (output / 'summary.md').write_text(summary(report), encoding='utf-8')
    path.write_text(json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False), encoding='utf-8')
    print(path)
    metrics = report['metrics']
    print(f"{config['duration']:g}s video, {config['count']} samples in {metrics['wallSeconds']:.2f}s "
          f"({metrics['effectiveSpeed']:.2f}x including startup and teardown)")
    if metrics.get('lateSamples'):
        print(f"Behind schedule by over one sample period: {metrics['lateSamples']} samples. No samples dropped.")
    print(json.dumps({k: round(v, 3) for k, v in report['metrics'].items()}))
    if args.layer_trials and not report['layers']['trialsPassed']:
        print('Layer trial failed. See summary.md for details.')
        return 4
    if args.baseline:
        comparison = report['comparison']
        print(f"Changed samples: {len(comparison['changes'])}. Performance comparable: {comparison['performanceComparable']}")
        if comparison['changes']:
            return 3
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as exc:
        sys.exit(f'Video replay: {exc}')
