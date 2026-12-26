#!/usr/bin/env python3
"""Compare list sort in matched CPython builds in fresh process pairs.

Example:
    taskset -c 7 ./python Tools/scripts/bench_list_merge_budget.py pair \
        ./python-stock ./python --output results.jsonl

Use the sample command with an instrumented interpreter to collect merge sizes
and pointer writes independently of the timing measurements.
"""

import argparse
import json
import math
import os
from pathlib import Path
import random
import resource
import statistics
import subprocess
import sys
import time


CASES = {
    'interleaved-1m': ('interleaved', 1_000_000),
    'interleaved-10m': ('interleaved', 10_000_000),
    'keyed-1m': ('keyed', 1_000_000),
    'keyed-10m': ('keyed', 10_000_000),
    'sorted-10m': ('sorted', 10_000_000),
    'skewed-10m': ('skewed', 10_000_000),
    'reversed-1m': ('reversed', 1_000_000),
    'duplicate-1m': ('duplicate', 1_000_000),
    'random-1m': ('random', 1_000_000),
    'random-small': ('random', 4096),
    'startup': ('startup', 0),
}


def make_values(layout, n, seed):
    if layout in ('interleaved', 'keyed'):
        values = list(range(0, n, 2))
        values.extend(range(1, n, 2))
    elif layout == 'skewed':
        short_run = n // 1024
        values = list(range(0, 2 * (n - short_run), 2))
        values.extend(range(1, 2 * short_run, 2))
    elif layout == 'reversed':
        values = list(range(n - 1, -1, -1))
    elif layout == 'duplicate':
        values = [i % 7 for i in range(n)]
    else:
        values = list(range(n))
        if layout == 'random':
            random.Random(seed).shuffle(values)
    return values


def sample(case, seed):
    layout, n = CASES[case]
    values = make_values(layout, n, seed)
    key = (lambda item: item) if layout == 'keyed' else None
    rss_before = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    usage_before = resource.getrusage(resource.RUSAGE_SELF)
    cpu_before = time.process_time_ns()
    wall_before = time.perf_counter_ns()
    values.sort(key=key)
    wall_ns = time.perf_counter_ns() - wall_before
    cpu_ns = time.process_time_ns() - cpu_before
    usage_after = resource.getrusage(resource.RUSAGE_SELF)
    if len(values) != n or values[0] != 0:
        raise ValueError('unexpected sort result')
    expected_last = n - 1
    if layout == 'duplicate':
        expected_last = 6
    elif layout == 'skewed':
        expected_last = 2 * (n - n // 1024 - 1)
    if values[-1] != expected_last:
        raise ValueError('unexpected sort result')
    print(json.dumps({
        'wall_ns': wall_ns,
        'cpu_ns': cpu_ns,
        'user_ns': round((usage_after.ru_utime - usage_before.ru_utime) * 1e9),
        'system_ns': round((usage_after.ru_stime - usage_before.ru_stime) * 1e9),
        'peak_rss': usage_after.ru_maxrss,
        'peak_rss_before': rss_before,
    }))


def run_sample(executable, case, seed):
    args = [executable, str(Path(__file__).resolve()), 'sample', case, str(seed)]
    env = dict(os.environ, PYTHONHASHSEED='0')
    result = subprocess.run(args, env=env, check=True, capture_output=True, text=True)
    measured = json.loads(result.stdout)
    if result.stderr:
        raise ValueError(result.stderr)
    return measured


def run_startup(executable, case, seed):
    before = time.perf_counter_ns()
    child = subprocess.Popen([executable, '-c', 'pass'])
    _, status, usage = os.wait4(child.pid, 0)
    child.returncode = os.waitstatus_to_exitcode(status)
    if child.returncode:
        raise subprocess.CalledProcessError(child.returncode, child.args)
    return {
        'wall_ns': time.perf_counter_ns() - before,
        'cpu_ns': round((usage.ru_utime + usage.ru_stime) * 1e9),
        'user_ns': round(usage.ru_utime * 1e9),
        'system_ns': round(usage.ru_stime * 1e9),
        'peak_rss': usage.ru_maxrss,
    }


def pair(args):
    executable = {
        'stock': str(Path(args.stock).resolve()),
        'patch': str(Path(args.patch).resolve()),
    }
    rng = random.Random(args.seed)
    with open(args.output, 'w', encoding='utf-8') as output:
        for case in args.cases:
            print(f'Running {case}', file=sys.stderr, flush=True)
            measure = run_startup if case == 'startup' else run_sample
            for number in range(-args.warmups, args.pairs):
                seed = rng.randrange(2**32)
                order = rng.sample(list(executable), k=2)
                values = {build: measure(executable[build], case, seed)
                          for build in order}
                if number >= 0:
                    print(json.dumps({'case': case, 'pair': number, 'seed': seed,
                                      'order': order, **values}),
                          file=output, flush=True)


def summary(args):
    groups = {case: [] for case in CASES}
    for line in args.input.read_text(encoding='utf-8').splitlines():
        result = json.loads(line)
        groups[result['case']].append(result)
    rng = random.Random(2026)
    metrics = ('cpu_ns', 'wall_ns', 'user_ns', 'system_ns', 'peak_rss')
    print('Percent changes are paired medians (patch - stock), with 95% bootstrap CIs.')
    print('RSS is KiB on Linux and bytes on macOS. Times are ns.')
    for case, pairs in groups.items():
        if not pairs:
            continue
        count = len(pairs)
        print(f'\n{case} ({count} pairs)')
        resamples = [rng.choices(range(count), k=count) for _ in range(10_000)]
        for metric in metrics:
            stock = [row['stock'][metric] for row in pairs]
            patch = [row['patch'][metric] for row in pairs]
            differences = [p - s for s, p in zip(stock, patch)]
            bootstrap = sorted(statistics.median(differences[i] for i in indices)
                               for indices in resamples)
            median = statistics.median(stock)
            change = [statistics.median(differences), bootstrap[250], bootstrap[9749]]
            unit = '%' if median else ' absolute'
            if median:
                change = [x / median * 100 for x in change]
            print(f'{metric:<10} {median:12,.0f} -> {statistics.median(patch):12,.0f}'
                  f'  {change[0]:+6.2f} [{change[1]:+6.2f}, {change[2]:+6.2f}]{unit}')
        p99 = math.ceil(count * .99) - 1
        print('p99 wall   ' + ' -> '.join(
            f'{sorted(row[build]["wall_ns"] for row in pairs)[p99]:,}'
            for build in ('stock', 'patch')))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(required=True)
    sample_parser = modes.add_parser('sample')
    sample_parser.add_argument('case', choices=[case for case in CASES if case != 'startup'])
    sample_parser.add_argument('seed', type=int, nargs='?', default=0)
    sample_parser.set_defaults(run=lambda args: sample(args.case, args.seed))
    pair_parser = modes.add_parser('pair')
    pair_parser.add_argument('stock')
    pair_parser.add_argument('patch')
    pair_parser.add_argument('--cases', nargs='+', choices=CASES, default=list(CASES))
    pair_parser.add_argument('--pairs', type=int, default=20)
    pair_parser.add_argument('--warmups', type=int, default=2)
    pair_parser.add_argument('--seed', type=int, default=329351)
    pair_parser.add_argument('--output', type=Path, required=True)
    pair_parser.set_defaults(run=pair)
    summary_parser = modes.add_parser('summary')
    summary_parser.add_argument('input', type=Path)
    summary_parser.set_defaults(run=summary)
    args = parser.parse_args()
    args.run(args)


if __name__ == '__main__':
    main()
