# CoreApp

CoreApp is a C++20 low-level library and allocator benchmarking project. It explores how allocation strategy and object lifetime affect latency, throughput, and memory use under controlled workloads.

## What to explore

| Area | What it does |
| --- | --- |
| [Memory library](core/memory) | Implements bump arenas, fixed-size pools, and segregated free lists alongside a C runtime heap baseline. |
| [Containers](core/containers) | Implements a growable array and a priority queue that take their memory from a Core allocator. |
| [Benchmark scenarios](benchmarks/experiments/static_matrix_registry.cpp) | Defines 39 scenarios that vary allocation sizes, object lifetimes, and churn. The [runner configuration](benchmarks/config/article1_matrix.json) contains the same matrix. |
| [Workload engine](benchmarks/workload) | Generates operation streams, tracks live allocations, and executes benchmark phases. |
| [Analysis](benchmarks/analysis/README.md) | Validates benchmark outputs and produces reports, comparisons, and plots. |

The benchmark runner accepts a fixed seed, warmup count, and repetition count. It can export summary metrics as CSV and event traces as JSONL for offline analysis.

## Methodology and publications

For like-for-like comparisons, keep the workload, lifetime policy, seed, and environment fixed. See the [timing protocol](benchmarks/docs/timing_noise_control_protocol.md) for warmups, repetitions, and timing aggregation.

- **Experimental methodology.** [Methodology for the Experimental Evaluation of Memory Allocation Strategies and Object Lifetime Models in C++ Systems](https://doi.org/10.70315/uloap.ulete.2026.0302011) describes how to generate reproducible workloads, model object lifetimes, and compare allocators across execution phases.
- **Published results.** [Object Lifetime Models and Their Effect on Performance and Memory Fragmentation in Specialized C++ Allocators](https://www.ejsit-journal.com/index.php/ejsit/article/view/783) reports measurements for the four allocator strategies across the 39-scenario matrix.
- **Related work.** [Formalization of Experimental Methods for Evaluating Memory Allocators](https://ijcjournal.org/InternationalJournalOfComputer/article/view/2552) covers lifecycle-aware experiment design. [Architectural Patterns of Specialized Memory Allocators in C++](https://doi.org/10.70315/uloap.ulete.2026.0302013) examines the trade-offs between latency and fragmentation.

### Interpreting historical results

The archived April 2026 Windows runs under `runs/article1` used the label
`malloc` for a backend that called `VirtualAlloc` for each request. On macOS
and Linux the same revision used `mmap`. Treat those numbers as direct
virtual memory measurements. The current `malloc` scenarios use the C runtime
heap for ordinary alignment. Allocators that use the default heap for backing
storage or fallback can also change performance. Rerun the full matrix on the
same hardware and OS before comparing strategies across revisions.

## Run a benchmark

Use a C++20 compiler and CMake 3.20 or newer. The following commands use a single-config generator on macOS or Linux.

```bash
cmake -S . -B build -DBUILD_BENCHMARKS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build --target coreapp_benchmarks
./build/benchmarks/coreapp_benchmarks --config=benchmarks/config/article1_matrix.json --list

mkdir -p results
./build/benchmarks/coreapp_benchmarks \
  --config=benchmarks/config/article1_matrix.json \
  --filter='article1/*/random/fixed_small' \
  --seed=42 --warmup=3 --repetitions=30 \
  --measurements=timer,counter --format=all --out=results/fixed-small
```

This example compares the C runtime heap baseline, a fixed-size pool, and segregated free lists on the same workload of 32-byte allocations with randomized deallocation order. It writes `results/fixed-small.csv` and `results/fixed-small.jsonl`.

For the full CLI, see the [benchmark guide](benchmarks/README.md). For report generation and plotting, see the [analysis guide](benchmarks/analysis/README.md).

## Benchmark your allocator

Open the experiment configurator by double-clicking
[run_configurator.command](run_configurator.command) on macOS or
[run_configurator.bat](run_configurator.bat) on Windows. On Linux, run
[`./run_configurator.sh`](run_configurator.sh) from the checkout. The launchers use Python 3.8 or
later and open the form in your default browser.

Use the [copyable adapter template](workspace/allocator_adapter/README.md) to
connect an allocator from a neighboring project. The
[full integration guide](benchmarks/docs/external_allocator_guide.md) covers
selecting multiple allocators, choosing a baseline, using presets and reading
the timing and memory reports.
