# Dijkstra priority queue comparison

`dijkstra.vp` uses the built-in `pq<int, int>` min-heap. The original implementation
is preserved as `dijkstra_packed.vp`; it stores distance and vertex ID in a signed
64-bit integer with a 17-bit vertex field.

Run the comparison from the repository root after building Vulp.

```sh
python3 docs/report/bench/dijkstra/compare.py --vulpc build/vulpc --runs 7 --cpu 0
```

Omit `--cpu` or specify an available CPU if CPU 0 is unavailable. The script regenerates
the fixed-seed input of 100,000 vertices and 500,000 directed edges, compiles both programs
with the same compiler and `-O2`, and checks outputs against the existing Python
implementation before timing. Execution includes process startup and graph input/output.
Runs are interleaved and measured with `time.perf_counter()`. Source size uses the same
nonblank, noncomment line and token counts as the six-task benchmark.

## Results

Measured on an Intel Core i5-12450H under Linux, pinned to CPU 0, with LLVM 18.1.8.
Seven native execution runs per implementation.

| Implementation | Lines | Tokens | Median wall time |
|---|---:|---:|---:|
| Packed manual heap | 56 | 518 | 90.73 ms |
| Built-in priority queue | 27 | 251 | 96.42 ms |

The built-in queue reduced the source by 52% of lines and 52% of tokens. Its median
runtime was 6.3% higher on this input. Both implementations retain the binary heap's
O(log n) push and pop complexity. The built-in heap stores separate 64-bit fields
and supports the full declared priority width.

Measured runs in milliseconds:

- Packed: 94.89, 90.62, 90.70, 90.66, 90.73, 111.39, 191.36.
- Built-in: 101.91, 96.42, 94.98, 95.26, 95.70, 219.65, 131.81.

The timings vary with host load. The final two rounds were slower for both variants;
the median is reported to reduce the influence of these outliers.

## Correctness

| Input | Expected output (reachable count, sum of distances) | Result |
|---|---|---|
| Deterministic large graph | `100000 270429154137` | both match Python |
| Small graph with equal priorities, stale entries, a zero-weight edge and a disconnected vertex | `6 20` | both match Python |
| Vertex ID 131072 | `2 9` | built-in matches Python |
| Distance 70368744177664 (2^46) | `2 70368744177664` | built-in matches Python |

The last two cases exceed the packed representation's vertex and nonnegative distance
limits, respectively. The comparison only runs the built-in implementation and Python
on those inputs. The shared Dijkstra algorithm assumes nonnegative weights and uses
`int` distances and a sentinel of `1 << 62`; the queue itself can represent priorities
of any supported integer width.
