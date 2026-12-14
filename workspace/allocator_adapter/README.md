# Benchmark an allocator from your own project

Install a C++20 toolchain, CMake 3.20 or later and Python 3.8 or later.
The first CMake configure downloads the benchmark dependencies. On Windows,
use `py -3` in place of `python3`.

Run the example from the CoreApp checkout:

```bash
python3 workspace/run_allocator.py
```

The example routes both scenarios to the same runtime heap. Use it to check
the build and outputs before connecting your allocator.

1. Copy this directory into a location of your choice.
2. In `adapter.cpp`, replace the two calls in `ExampleAdapter` with calls to
   your allocator. Forward the size and alignment it needs. Return
   `nullptr` for a failed allocation. Add the project's headers, sources
   or library targets in the copied `CMakeLists.txt`. Pass `--project-root`
   if the adapter reads the checkout path from `COREAPP_ALLOCATOR_PROJECT`.
3. Update `scenarios.json` and run both allocators under the same settings.

```bash
python3 workspace/run_allocator.py --adapter "../my-allocator-adapter"
```

The run writes `comparison.csv`, individual CSV summaries and raw JSONL
under the printed `results/allocator-…` path. Compare
`replay_median_ns` for the precomputed Steady sequence and
`repetition_median_ns` for the instrumented Steady phase.

## Match the workload to your allocator

Keep the same workload, lifetime, seed, warmup and repetitions in the two
scenarios. Use `fifo`, `lifo` or `random` if individual frees can recycle
storage. Use `long_lived` for an allocator that holds storage until the
group is reclaimed. With `long_lived`, the allocator must accommodate
`max_live_objects + operation_count` objects before reclaim.

If your allocator releases memory only by resetting, return `true` from
`ExternalAllocatorUsesReset()`, make `Deallocate` a no-op and implement
`Reset()`. Use `ValidateExternalAllocator` to reject unsupported scenario
sizes or capacity. You can override `ReservedBytes()` if your allocator
reports reserved capacity.

A project that already has a compatible CMake library target can link that
target to `coreapp_allocator_adapter`. The adapter is built alongside
CoreApp. Its sources and configuration can live outside either repository.
