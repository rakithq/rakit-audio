#!/usr/bin/env python3
"""Compares the C API benchmarks of two builds on the same machine.

    scripts/compare-benchmarks.py BASE NEW [--rounds N] [--limit FACTOR]
                                  [--floor MS] [--no-allocation NAME]...
                                  [--summary FILE]
    scripts/compare-benchmarks.py --no-base NEW [--rounds N]
                                  [--no-allocation NAME]... [--summary FILE]

BASE and NEW are C API benchmark programs: for example the base commit
of a pull request and the pull request. The script runs them in turns, N
rounds each, so that a change in the speed of the machine hits both. The
program that runs first changes at each round. For each benchmark it takes
the median of the round medians of each program. A benchmark fails when NEW
is more than FACTOR times BASE and also more than MS milliseconds slower:
the floor keeps the noise of very short benchmarks out. A benchmark that
only NEW has is reported, not compared. A benchmark that only BASE has
fails: a removed or renamed benchmark must not go out of the comparison
silently.

With --no-base, for a base from before the benchmarks, the script only runs
NEW and reports its results.

In the two forms, NEW must have each benchmark that a --no-allocation
option names, with no allocation: for example a frame with no change.

It prints a Markdown table, and appends it to FILE when given (for example
$GITHUB_STEP_SUMMARY), so that a review can read it.

Exit status: 0 when no benchmark is slower than the limit and the
allocation target holds, 1 when not, 2 on a usage or tool error.
"""

import argparse
import json
import statistics
import subprocess
import sys


def fail_tool(message):
    print(message, file=sys.stderr)
    sys.exit(2)


def run(program):
    try:
        done = subprocess.run([program], capture_output=True, text=True, timeout=3600)
    except (OSError, subprocess.TimeoutExpired) as error:
        fail_tool(f"cannot run {program}: {error}")
    if done.returncode != 0:
        fail_tool(f"{program} failed ({done.returncode}): {done.stderr[-2000:]}")
    results = {}
    for line in done.stdout.splitlines():
        if not line.startswith("{"):
            continue
        try:
            result = json.loads(line)
        except json.JSONDecodeError:
            fail_tool(f"{program} printed a line that is not JSON: {line[:200]}")
        if not isinstance(result.get("benchmark"), str) or \
                not isinstance(result.get("median_ms"), (int, float)) or \
                not isinstance(result.get("allocations"), int):
            fail_tool(f"{program} printed a result with no benchmark, median_ms or allocations: "
                      f"{line[:200]}")
        results[result["benchmark"]] = result
    if not results:
        fail_tool(f"{program} printed no benchmark results")
    return results


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("programs", nargs="+", metavar="PROGRAM")
    parser.add_argument("--no-base", action="store_true")
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--limit", type=float, default=1.10)
    parser.add_argument("--floor", type=float, default=0.01)
    parser.add_argument("--no-allocation", action="append", default=[], metavar="NAME")
    parser.add_argument("--summary")
    options = parser.parse_args()
    if len(options.programs) != (1 if options.no_base else 2):
        parser.error("give BASE and NEW, or --no-base and NEW")
    if options.rounds < 1:
        parser.error("--rounds must be 1 or more")
    # A name given twice counts once.
    options.no_allocation = list(dict.fromkeys(options.no_allocation))
    new_program = options.programs[-1]
    base_medians = {}
    new_medians = {}
    new_allocations = {}
    runs = [(new_program, new_medians)]
    if not options.no_base:
        runs.insert(0, (options.programs[0], base_medians))
    for number in range(options.rounds):
        for program, medians in runs if number % 2 == 0 else reversed(runs):
            for name, result in run(program).items():
                medians.setdefault(name, []).append(result["median_ms"])
                if program == new_program and medians is new_medians:
                    new_allocations[name] = result["allocations"]
    # The benchmarks that must not allocate, for example a frame with no change.
    missing = [name for name in options.no_allocation if name not in new_medians]
    allocating = [name for name in options.no_allocation
                  if name in new_medians and new_allocations[name] != 0]
    failed = bool(missing or allocating)
    if options.no_base:
        lines = ["| Benchmark | ms | Allocations | Result |", "| --- | ---: | ---: | --- |"]
        for name, values in new_medians.items():
            verdict = "must be 0" if name in allocating else "ok"
            lines.append(f"| `{name}` | {statistics.median(values):.4f} | "
                         f"{new_allocations[name]} | {verdict} |")
        for name in missing:
            lines.append(f"| `{name}` | | | missing |")
    else:
        lines = ["| Benchmark | Base ms | New ms | Change | Result |",
                 "| --- | ---: | ---: | ---: | --- |"]
        for name, values in new_medians.items():
            new = statistics.median(values)
            if name not in base_medians:
                lines.append(f"| `{name}` | | {new:.4f} | | new |")
                continue
            base = statistics.median(base_medians[name])
            change = (new / base - 1.0) * 100.0 if base > 0 else 0.0
            slower = new > base * options.limit and new - base > options.floor
            failed = failed or slower
            verdict = f"slower than {options.limit:.2f}x" if slower else "ok"
            lines.append(f"| `{name}` | {base:.4f} | {new:.4f} | {change:+.1f}% | {verdict} |")
        for name, values in base_medians.items():
            if name not in new_medians:
                failed = True
                lines.append(f"| `{name}` | {statistics.median(values):.4f} | | | missing |")
        for name in missing:
            if name not in base_medians:
                lines.append(f"| `{name}` | | | | missing |")
        for name in allocating:
            lines.append(f"| `{name}` allocations | | {new_allocations[name]} | | must be 0 |")
    table = "\n".join(lines) + "\n"
    print(table)
    if options.summary:
        title = (f"### C API benchmarks (no base to compare with, {options.rounds} rounds)"
                 if options.no_base else
                 f"### C API benchmarks ({options.rounds} rounds, limit {options.limit:.2f}x)")
        try:
            with open(options.summary, "a", encoding="utf-8") as summary:
                summary.write(f"{title}\n\n{table}\n")
        except OSError as error:
            fail_tool(f"cannot write {options.summary}: {error}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
