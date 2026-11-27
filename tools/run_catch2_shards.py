"""Runs the Catch2 suite as parallel shards of one binary instead of through ctest.

ctest starts the binary once per test case (1635 of them, 2026-11-27); under AddressSanitizer each start costs enough
that unit-tests-sanitized spent 67-82 s running tests a single process gets through in ~20 s. Shards on 8 cores took
the same suite from 44 s under ctest to 7 s, measured on an ASan build.

Every shard gets the same --rng-seed: Catch2 v3 shuffles by default and each shard shuffles on its own, so unseeded
shards overlap and miss test cases (checked by listing the shards' tests against the full list). The seed is random
per run and printed, so the order still varies between runs and a failure can be replayed with it. A shard's whole
output is printed when it fails; passing shards print their one-line summary only.

usage: run_catch2_shards.py <test binary> [--shards N] [--seed S] [--timeout SECONDS]
"""

import argparse
import contextlib
import os
import random
import subprocess
import sys
import tempfile
import time


def shard_command(binary, shards, index, seed):
    return [binary, "--shard-count", str(shards), "--shard-index", str(index), "--rng-seed", str(seed)]


def summary_line(output):
    """Catch2's closing line ("All tests passed (...)" or "test cases: ..."), or the last non-empty line."""
    lines = [ln for ln in output.splitlines() if ln.strip()]
    for ln in reversed(lines):
        if ln.startswith("All tests passed") or ln.startswith("test cases:"):
            return ln
    return lines[-1] if lines else "(no output)"


def run(binary, shards, seed, timeout, out=None):
    """Runs every shard at once and returns 0 only when each one exited 0."""
    out = out or sys.stdout
    print(f"{shards} shards of {binary}, --rng-seed {seed}", file=out)
    with contextlib.ExitStack() as stack:
        procs = []
        for i in range(shards):
            log = stack.enter_context(tempfile.TemporaryFile("w+"))
            cmd = shard_command(binary, shards, i, seed)
            procs.append((i, log, subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT)))
        failed = 0
        deadline = time.monotonic() + timeout  # one deadline for the run: the shards run side by side
        for i, log, proc in procs:
            try:
                rc = proc.wait(timeout=max(0.0, deadline - time.monotonic()))
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
                rc = None
            log.seek(0)
            text = log.read()
            if rc == 0:
                print(f"shard {i}: {summary_line(text)}", file=out)
                continue
            failed += 1
            why = f"killed after {timeout} s" if rc is None else f"exit {rc}"
            print(f"::group::shard {i} failed ({why})", file=out)
            print(text, file=out)
            print("::endgroup::", file=out)
    if failed:
        print(
            f"{failed} of {shards} shards failed; replay one with: {' '.join(shard_command(binary, shards, 0, seed))}"
            f" (index 0..{shards - 1})",
            file=out,
        )
        return 1
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("binary")
    parser.add_argument("--shards", type=int, default=os.cpu_count() or 4)
    parser.add_argument("--seed", type=int, default=None)
    parser.add_argument("--timeout", type=int, default=600)
    args = parser.parse_args(argv)
    if args.shards < 1:
        parser.error("--shards must be at least 1")
    seed = args.seed if args.seed is not None else random.randint(1, 2**31 - 1)
    return run(args.binary, args.shards, seed, args.timeout)


if __name__ == "__main__":
    sys.exit(main())
