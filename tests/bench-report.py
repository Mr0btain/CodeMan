#!/usr/bin/env python3
"""Compares a run of codeman --bench (its --bench-json file) with an earlier one and with budgets (Phase 9, part 4).

    tests/bench-report.py <run.json> [--baseline <earlier run.json>] [--budgets <budgets.json>] [--summary <out.md>]

Prints a Markdown table of what CI watches: this run, the baseline and the change. A metric more than 50% (and
3 ms) slower than the baseline is a warning: CI runners vary, so it's for a person to look at. A metric over its
budget fails (exit 1): budgets are far enough above normal that only a real regression gets there. The budgets
file maps a platform ("linux") to { "metric": max ms }; the platform is --platform, default this one's.
Standard library only.
"""

import argparse
import json
import platform
import sys

# What's watched, in the order shown: a path in the JSON, and what it's called
METRICS = [
    ("startup.firstFrameMs", "Startup, to the first frame"),
    ("openProjectMs", "Open a project"),
    ("openFileMs", "Open a 2,000-line file"),
    ("typing.medianMs", "Typing: keystroke to frame, median"),
    ("typing.p95Ms", "Typing: keystroke to frame, 95th"),
    ("typingHighlighted.medianMs", "Typing: keystroke to highlighted, median"),
    ("typingBigFile.medianMs", "Typing in the big file, median"),
    ("scroll.medianMs", "Scrolling the big file, median frame"),
    ("scroll.p95Ms", "Scrolling the big file, 95th"),
]
SLOWER = 0.50  # a warning past this much slower than the baseline...
SLOWER_MS = 3.0  # ...and this many milliseconds (the same build varies by 2x between runs on a laptop)


def lookup(data, path):
    for key in path.split("."):
        if not isinstance(data, dict) or key not in data:
            return None
        data = data[key]
    return data if isinstance(data, (int, float)) and not isinstance(data, bool) else None


def load(path):
    try:
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError) as e:
        print(f"bench-report: can't read {path}: {e}", file=sys.stderr)
        return None


def default_platform():
    system = platform.system().lower()
    return {"darwin": "macos"}.get(system, system)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("run")
    parser.add_argument("--baseline")
    parser.add_argument("--budgets")
    parser.add_argument("--platform", default=default_platform())
    parser.add_argument("--summary", help="also append the table here (GitHub's $GITHUB_STEP_SUMMARY)")
    args = parser.parse_args()

    run = load(args.run)
    if run is None:
        return 2
    baseline = load(args.baseline) if args.baseline else None
    budgets = {}
    if args.budgets:
        all_budgets = load(args.budgets)
        if all_budgets is None:
            return 2
        budgets = all_budgets.get(args.platform, {})

    lines = [
        f"### Benchmark ({args.platform}, {run.get('renderer', '?')}, CodeMan {run.get('version', '?')})",
        "",
        "| | This run | Baseline | Change | Budget |",
        "|---|---:|---:|---:|---:|",
    ]
    failures, warnings = [], []
    for path, label in METRICS:
        value = lookup(run, path)
        if value is None:
            failures.append(f"{label}: missing from the run")
            lines.append(f"| {label} | missing | | | |")
            continue
        base = lookup(baseline, path) if baseline else None
        change = ""
        mark = ""
        if base:
            ratio = (value - base) / base
            change = f"{ratio:+.0%}"
            if ratio > SLOWER and value - base > SLOWER_MS:
                warnings.append(f"{label}: {value:.1f} ms, {ratio:.0%} slower than {base:.1f} ms")
                mark = " ⚠️"
        budget = budgets.get(path)
        if budget is not None and value > budget:
            failures.append(f"{label}: {value:.1f} ms, over its budget of {budget:g} ms")
            mark = " ❌"
        lines.append(
            f"| {label}{mark} | {value:.1f} ms | {f'{base:.1f} ms' if base else '—'} | {change or '—'} | "
            f"{f'{budget:g} ms' if budget is not None else '—'} |"
        )
    if not baseline:
        lines += ["", "No baseline: this is the first run to compare with."]
    big = run.get("bigFile", {})
    if big:
        lines += ["", f"The big file: {big.get('lines', '?'):,} lines, highlighted: {'yes' if big.get('highlighted') else 'no'}."]

    table = "\n".join(lines) + "\n"
    print(table)
    if args.summary:
        with open(args.summary, "a", encoding="utf-8") as f:
            f.write(table)
    # GitHub turns these into annotations on the run
    for warning in warnings:
        print(f"::warning title=Slower than the baseline::{warning}")
    for failure in failures:
        print(f"::error title=Over budget::{failure}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
