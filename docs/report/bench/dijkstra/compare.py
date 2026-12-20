#!/usr/bin/env python3
"""Compare native Vulp heaps on the deterministic Dijkstra benchmark and an edge-case graph."""
import argparse
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
BENCH = HERE.parent
sys.path.insert(0, str(BENCH))
from gen_inputs import dijkstra
from run_bench import code_size


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vulpc", type=Path, required=True)
    parser.add_argument("--runs", type=int, default=7)
    parser.add_argument("--cpu", type=int)
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")

    dijkstra()
    graph = (BENCH / "inputs/dijkstra.in").read_bytes()
    # Equal distances, zero-weight edge, stale queue entry and disconnected vertex.
    small = b"7 8\n1 2 10\n1 3 2\n3 2 1\n1 4 2\n3 4 0\n2 5 3\n4 5 4\n5 6 1\n"
    # Vertex 131072 exceeds the packed heap's 17-bit vertex field.
    large_id = b"131072 1\n1 131072 9\n"
    # The packed heap cannot encode this valid distance in its signed 64-bit key.
    large_distance = b"2 1\n1 2 70368744177664\n"
    variants = {"packed": HERE / "dijkstra_packed.vp", "builtin": HERE / "dijkstra.vp"}
    with tempfile.TemporaryDirectory(prefix="vulp-dijkstra-") as temp:
        programs = {}
        for name, src in variants.items():
            exe = Path(temp) / name
            subprocess.run([str(args.vulpc.resolve()), "-O2", str(src), "-o", str(exe)], check=True)
            programs[name] = [str(exe)]
            if args.cpu is not None:
                programs[name] = ["taskset", "-c", str(args.cpu), str(exe)]

        def run(cmd, data):
            return subprocess.run(cmd, input=data, stdout=subprocess.PIPE, check=True, timeout=120).stdout

        reference = [sys.executable, str(HERE / "dijkstra.py")]
        for data in (small, graph):
            expected = run(reference, data)
            for cmd in programs.values():
                assert run(cmd, data) == expected
            print("Matched reference:", expected.decode().strip())
        for data in (large_id, large_distance):
            expected = run(reference, data)
            assert run(programs["builtin"], data) == expected
            print("Built-in heap large-key case:", expected.decode().strip())

        timings = {name: [] for name in variants}
        for _ in range(args.runs):
            for name, cmd in programs.items():
                start = time.perf_counter()
                run(cmd, graph)
                timings[name].append(time.perf_counter() - start)
        for name, src in variants.items():
            lines, tokens = code_size(src, "vulp")
            print(f"{name:7} {lines} lines, {tokens} tokens, median {statistics.median(timings[name])*1000:.2f} ms")
            print("  runs (ms):", ", ".join(f"{t * 1000:.2f}" for t in timings[name]))
        print(f"Runtime ratio built-in/packed: {statistics.median(timings['builtin']) / statistics.median(timings['packed']):.3f}")


if __name__ == "__main__":
    main()
