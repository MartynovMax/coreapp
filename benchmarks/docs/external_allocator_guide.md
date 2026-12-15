# Benchmark an allocator from another C++ project

CoreApp can build a small adapter next to your allocator and run it against
`malloc` on the same workload. This guide takes you from a clean checkout to a
comparison CSV. It covers allocators with per-object deallocation and allocators
that release a whole group with one reset.

## 1. Run the bundled example

Install Git, a C++20 compiler, CMake 3.20 or later, and Python 3.8 or later.
On Windows, install a C++ toolchain such as Visual Studio Build Tools with the
**Desktop development with C++** workload. Make sure CMake is on your PATH.
The first configure downloads the benchmark dependencies.

```sh
git clone https://github.com/MartynovMax/coreapp.git
cd coreapp
python3 workspace/run_allocator.py
```

On Windows, use `py -3 workspace/run_allocator.py`. Run the commands in this
guide from the CoreApp checkout unless a step says otherwise.

The bundled example compares two paths to the same runtime heap. Both
scenarios should finish successfully and produce `report.html` and
`comparison.csv` in the printed results directory. This checks the build, scenario loader and exports.
Small timing differences are possible.

## 2. Copy the adapter template next to CoreApp

Copy the [starter folder](../../workspace/allocator_adapter/README.md) as a
unit. It already contains a working baseline, a scenario and TODOs that mark
where to connect your allocator.

On macOS or Linux:

```sh
cp -R workspace/allocator_adapter ../my-allocator-adapter
```

In PowerShell:

```powershell
Copy-Item -Recurse workspace/allocator_adapter ../my-allocator-adapter
```

The paths in the rest of this guide assume this layout:

```text
projects/
  coreapp/
  my-project/                  # Your allocator's source checkout
  my-allocator-adapter/
    CMakeLists.txt             # How to compile and link the adapter
    adapter.cpp                # Calls into your allocator
    scenarios.json             # Workload and baseline to run
    README.md                  # Quick checklist for the copied folder
```

Pass the directory containing `CMakeLists.txt` to `--adapter`. Its
`scenarios.json` is picked up by default. You can keep all three files outside
both source repositories.

## 3. Write `adapter.cpp`

Replace the copied `adapter.cpp` with an implementation of the
[external allocator interface](../experiments/external_allocator.hpp). CoreApp
owns the object returned by your factory. Keep your allocator and any backing
storage it depends on alive inside that object.

Here is a complete example using the standard C++ pool resource. You can paste
it into the copied file and run it before bringing in project dependencies.
Then replace `resource_`, its setup and its two calls with your own allocator.

```cpp
#include "benchmarks/experiments/external_allocator.hpp"

#include <memory_resource>
#include <new>

namespace core::bench {
namespace {

class MyAllocatorAdapter final : public ExternalAllocator {
public:
    void* Allocate(const AllocationRequest& request) noexcept override {
        const auto alignment =
            request.alignment ? request.alignment : CORE_DEFAULT_ALIGNMENT;
        try {
            return resource_.allocate(request.size, alignment);
        } catch (const std::bad_alloc&) {
            return nullptr;
        }
    }

    void Deallocate(const AllocationInfo& info) noexcept override {
        if (!info.ptr) {
            return;
        }
        const auto alignment =
            info.alignment ? info.alignment : CORE_DEFAULT_ALIGNMENT;
        resource_.deallocate(info.ptr, info.size, alignment);
    }

private:
    std::pmr::unsynchronized_pool_resource resource_;
};

} // namespace

std::unique_ptr<ExternalAllocator> CreateExternalAllocator(const AllocBenchConfig&) {
    return std::make_unique<MyAllocatorAdapter>();
}

bool ExternalAllocatorUsesReset() noexcept {
    return false;
}

const char* ValidateExternalAllocator(const AllocBenchConfig&) noexcept {
    return nullptr;
}

} // namespace core::bench
```

Implement all three free functions in `core::bench`:

| Function | What to put there |
| --- | --- |
| `CreateExternalAllocator(config)` | Construct one fresh adapter for the scenario. Use `config` when you need its size range, live-object limit or operation count to provision capacity. |
| `ExternalAllocatorUsesReset()` | Return `false` for per-object cleanup or `true` when a single `Reset()` releases all live allocations. |
| `ValidateExternalAllocator(config)` | Return `nullptr` when the workload is supported. Otherwise return a message with static lifetime. CoreApp displays it while loading the scenario. |

### Honor the allocation contract

- Honor the requested size and alignment. The runner accesses the memory after a
  successful allocation. Treat zero alignment as `CORE_DEFAULT_ALIGNMENT`.
- Return `nullptr` on allocation failure. The runner records the failure and
  rejects the scenario. If your underlying allocator throws on failure, handle
  that exception inside the `noexcept` adapter function.
- In `Deallocate`, forward the pointer and any size, alignment or tag that
  your allocator needs. Use the original requested size and alignment if your
  allocator API expects those. Adapt any allocator-specific metadata inside
  the adapter.
- The bundled scenario uses ordinary allocations. If you reuse the adapter for
  callers that pass allocation flags, check that your translation preserves the
  behavior those callers expect.
- Optionally override `ReservedBytes() const noexcept` if your allocator
  exposes reserved capacity. Return zero when the value is unavailable.

A fixed-size allocator can reject mismatched workloads up front. For example,
replace the validation function with:

```cpp
const char* ValidateExternalAllocator(const AllocBenchConfig& config) noexcept {
    if (config.sizeMin != 32 || config.sizeMax != 32) {
        return "This allocator requires 32-byte requests";
    }
    return nullptr;
}
```

Use the same check for any allocator-specific live-set, lifetime or capacity
limit. A fixed-slot allocator must also provide the alignment required by the
requests.

### Adapt an allocator that frees by reset

Return `true` from `ExternalAllocatorUsesReset()`, implement
`void Reset() noexcept override`, and make `Deallocate` a no-op. Set
`"lifetime": "long_lived"` for both the allocator and the baseline. CoreApp
rejects individual-free workloads for reset-only adapters.

If your allocator requires a `Deallocate` call for each object and releases
its backing storage on the final call, return `false` and forward each call.
Use `long_lived` when individual frees cannot make space available for reuse
during Steady.

In the `long_lived` profile, plan for `max_live_objects + operation_count`
objects to coexist. Check capacity in bytes with alignment and allocator
metadata in mind.

The template folder also contains a [commented grouped allocator](../../workspace/allocator_adapter/grouped_allocator.cpp)
and its [comparison config](../../workspace/allocator_adapter/grouped_scenarios.json).
Select **Grouped example** in the configurator or run
`python3 workspace/run_allocator.py --grouped-example`.

## 4. Connect your build dependencies

The standard C++ example works with this entire `CMakeLists.txt`:

```cmake
add_library(coreapp_allocator_adapter STATIC adapter.cpp)
```

Keep the target name `coreapp_allocator_adapter`. The runner makes the
CoreApp headers available to it and links it into the benchmark executable.

For an allocator in another checkout, add only the include directories and
implementation sources the adapter needs. This example assumes a project with
an `include/` directory and a source file at `src/allocator.cpp`. Adjust those
paths to match your project.

```cmake
add_library(coreapp_allocator_adapter STATIC adapter.cpp)

if(NOT EXISTS "${COREAPP_ALLOCATOR_PROJECT}/src/allocator.cpp")
    message(FATAL_ERROR "Pass --project-root pointing to the allocator checkout.")
endif()

target_include_directories(coreapp_allocator_adapter PRIVATE
    "${COREAPP_ALLOCATOR_PROJECT}/include"
)
target_sources(coreapp_allocator_adapter PRIVATE
    "${COREAPP_ALLOCATOR_PROJECT}/src/allocator.cpp"
)
```

If your project already exposes a CMake library target and supports being
added as a subdirectory, replace the source-based example with the following.
Replace `your_allocator_target` with the actual target name.

```cmake
add_subdirectory("${COREAPP_ALLOCATOR_PROJECT}"
                 "${CMAKE_CURRENT_BINARY_DIR}/allocator-project")
add_library(coreapp_allocator_adapter STATIC adapter.cpp)
target_link_libraries(coreapp_allocator_adapter PRIVATE your_allocator_target)
```

For a prebuilt library, link a binary that matches the benchmark's platform,
architecture, compiler ABI, and runtime. On Windows, ensure that any required
DLLs are on the executable's search path and that the two sides use compatible
C runtime settings.

The launcher passes `--project-root` to CMake as
`COREAPP_ALLOCATOR_PROJECT`. Header-only allocators usually need just
`target_include_directories`. Keep project-specific defines and dependencies on
the adapter target.

## 5. Configure the workload

Double-click [run_configurator.command](../../run_configurator.command)
on macOS or [run_configurator.bat](../../run_configurator.bat) on Windows.
For Linux, see [Launch from Linux](#launch-from-linux) below. The launcher
opens a local browser page. CMake runs when you click **Run experiment**.
Use **Add allocator** to compare built-in allocators, bundled examples and
custom adapters in one run. For a custom adapter, choose the folder containing
its `CMakeLists.txt`. If it uses the project's checkout, choose that folder
under **Project checkout**.

If the project checkout is required, place a `coreapp-adapter.json` file
beside the adapter's `CMakeLists.txt` with this content:

```json
{
  "requires_project_root": true
}
```

The configurator marks **Project checkout** as required for that adapter and
checks it before starting CMake. Adapters without this declaration can still
accept a checkout path. To declare a fixed request size or lifetime as well,
add a `required_workload` object. For example, use
`"required_workload": {"size_bytes": 32, "lifetime": "long_lived"}`.
The form applies these requirements to the shared workload.

Choose the comparison reference with **Set baseline**, then set a workload
that all the selected allocators support and select **Run experiment**.
The configurator builds distinct adapters separately and gives each one the
same workload. An optional label helps distinguish them in the report.
The first allocator starts as the baseline. You can compare two or more
custom adapters without including `malloc`. Use **Open report** or
**Download CSV** in the run status.
**Latest completed run** at the top also links to the most recent finished
result after you reopen the configurator.

**Download JSON** saves settings and local adapter paths. To replay a trusted
configuration with custom adapter paths, use:

```sh
python3 workspace/run_allocator.py --config "experiment.json" --use-config-adapters
```

Use `py -3` in place of `python3` on Windows. Keep downloaded configurations
with local checkout paths private when appropriate. Press Ctrl+C in the
terminal to stop the local configurator.

### Launch from Linux

On a Linux desktop, run this from the CoreApp checkout:

```sh
./run_configurator.sh
```

If the browser does not open automatically, open the loopback URL printed
in the terminal on the same machine. **Browse…** opens a folder picker when
Zenity or KDialog is installed. You can also paste a path into either field.
To open the form with your copied adapter already selected, run:

```sh
./run_configurator.sh --adapter "../my-allocator-adapter"
```

Add `--project-root "../my-project"` when the adapter needs the source
checkout. Use quotation marks around paths that contain spaces.

On a server without a graphical session, run the bundled grouped example
directly:

```sh
python3 workspace/run_allocator.py --grouped-example
```

For your own adapter, pass `--adapter "../my-allocator-adapter"` instead of
`--grouped-example`. You can also pass `--config` to select a workload file.
The launcher prints the results directory. Copy `report.html` to a machine
with a browser to view it offline. The `comparison.csv` and raw JSONL files
are in that same directory.

### Choose a preset and repetition count

The ordinary presets provide starting values for synthetic workloads:

| Preset | Request size | Lifetime | Steady operations | RampUp objects or live-set cap |
| --- | --- | --- | --- | --- |
| Small objects · random reuse | 32 bytes | Random release | 100,000 | 1,000 |
| Mixed sizes · random reuse | 16–512 bytes | Random release | 100,000 | 1,000 |
| Queue buffers · FIFO | 64–256 bytes | Oldest live object first | 150,000 | 500 |
| Temporary allocations · LIFO | 32–256 bytes | Newest live object first | 100,000 | 500 |
| Objects freed as a group | 32 bytes | Retain until cleanup | 100,000 | 1,000 |

The form starts with three warmups, 30 measured repetitions and seed 42.
Warmups are excluded from reported timing statistics. Measured repetitions
range from 5 to 1024. The runner requires at least five for a valid result
under its default settings, and its timer stores at most 1024 per scenario.
Use the same count and seed for all allocators in a comparison.

### Measure memory retained by request groups

These presets model request-local allocations that are mostly freed while a
small response or deferred-work object remains live. All use 32-byte objects
by default. Object size, group count and survivor count are editable.

| Preset | Groups per repetition | Objects per group | Survivors per group |
| --- | ---: | ---: | ---: |
| One survivor per group | 24 | 512 | 1 |
| No survivors · release every request | 24 | 512 | 0 |
| Several survivors · deferred cleanup | 24 | 512 | 16 |
| Burst of small groups · one survivor each | 96 | 128 | 1 |
| Few large groups · one survivor each | 8 | 4,096 | 1 |

These are synthetic single-threaded workloads. Group count controls how many
groups coexist in the harness. The burst preset uses more simultaneous live
groups within that same single thread.

Use `malloc`, the bundled grouped example, or an adapter that can create
independent instances and release objects individually. Each group gets a
fresh adapter instance. The runner allocates all groups, frees all except
the configured survivors, samples live requested bytes and reserved capacity,
then frees the survivors. Construction of the adapter and measurement
bookkeeping are outside the timed allocation pass.

The report and `comparison.csv` show the checkpoint separately. Reserved
capacity is reported only when the adapter exposes it through
`ReservedBytes()`. A blank CSV cell or **Unavailable** in HTML means the
capacity is unknown. In particular, the C runtime baseline does not expose
how much memory its heap holds at this point. A reported zero after all
objects are freed means zero reported reserved bytes. This measurement
describes allocator-reported capacity at a checkpoint, with no inserted wait.
It gives neither a process resident-memory measurement nor the time a
production request would retain the block.

To define the same mode in JSON, set `retention_groups` and
`survivors_per_group` on each scenario. Use fixed request sizes and set the
lifetime to `long_lived`. In this mode the workload's `operation_count` is
the number of objects **per group**. Keep a positive value for
`max_live_objects` to satisfy the config schema. The retention mode starts
each group empty and does not use that field as a live-set cap.

### Configure a workload by hand

Start with this configuration for an allocator that supports per-object
deallocation:

```json
{
  "run_prefix": "adapter",
  "default_seed": 42,
  "default_warmup": 3,
  "default_repetitions": 30,
  "workload_profiles": {
    "fixed_small": {
      "size_min": 32,
      "size_max": 32,
      "operation_count": 100000,
      "max_live_objects": 1000,
      "alloc_free_ratio": 0.5
    }
  },
  "scenarios": [
    {"name": "malloc_reference", "allocator": "malloc", "lifetime": "random", "workload": "fixed_small"},
    {"name": "my_allocator", "allocator": "external", "lifetime": "random", "workload": "fixed_small"}
  ]
}
```

- Use `"allocator": "external"` to select the adapter. Each scenario name must
  be unique and contain only letters, digits, hyphens or underscores.
- Edit the numbers under a recognized workload key such as `fixed_small`,
  `variable_size` or `churn`. The current loader recognizes a fixed set of
  profile names, so keep the key when tuning its parameters.
- Use `fifo`, `lifo` or `random` to control which live object is freed. Use
  `long_lived` for retention to the end of the group. During `long_lived`
  Steady, the runner issues allocations only. Pick a matching lifetime
  for the baseline.
- `max_live_objects` sets the RampUp size and caps the live set in the
  individual-free profiles. `alloc_free_ratio` is the probability of an
  allocation before live-set constraints. Inspect `steady_alloc_fraction`
  for the realized fraction.
- Keep the workload, lifetime, seed, warmups and repetitions equal across the
  baseline and the external scenario. Change one workload setting at a time
  when comparing results.

## 6. Build and run your adapter

For the standalone standard C++ example:

```sh
python3 workspace/run_allocator.py --adapter "../my-allocator-adapter"
```

When the adapter depends on your project's checkout:

```sh
python3 workspace/run_allocator.py \
  --adapter "../my-allocator-adapter" \
  --project-root "../my-project"
```

In PowerShell, the second command can be entered on one line:

```powershell
py -3 workspace/run_allocator.py --adapter "../my-allocator-adapter" --project-root "../my-project"
```

The launcher configures and builds the Release runner, then starts a separate
process for each scenario. It uses `build/allocator-adapter` by default.
Use `--build-dir` for a separate CMake build, such as when testing a different
compiler or adapter. To try a different workload file, pass `--config` with
its path. Run `python3 workspace/run_allocator.py --help` to list the options.

## 7. Read the results

Open the directory printed after `Results:`. Start with `report.html`. It
opens offline and shows the median Steady replay time relative to the
selected baseline, or to `malloc` when the configuration leaves it unset.
A result of 0.80× took 80% of the baseline
time. The repetition plot shows every measured replay. Comparisons are grouped
by workload, lifetime, seed, warmup count and repetition count.

The directory contains:

| File | What it contains |
| --- | --- |
| `report.html` | Standalone charts and exact replay samples |
| `comparison.csv` | One row per scenario, including the replay median |
| `<scenario>.csv` | Counts, phase timing summaries and capacity estimates |
| `<scenario>.jsonl` | Individual phase records, including replay duration and failures |
| `<scenario>_manifest.json` | Git SHA, build, environment and invocation |
| `scenarios.json` | Copy of the scenario configuration used for the run |

First check `status=valid`, `failed_alloc_count=0` and the expected number of
measured repetitions for all rows. Confirm that object counts and requested
byte totals match across comparable scenarios. A ratio of 0.73× corresponds
to 27% less time. The line plot places the repetitions in order, so isolated
spikes and changes over the run are visible. Open **All replay samples in
nanoseconds** for exact values when the points are crowded.

| Metric | How to use it |
| --- | --- |
| `replay_median_ns` | Median duration of the precomputed Steady operations. The measured loop calls the allocator, touches one byte on success and tracks pointers in preallocated slots. |
| `repetition_median_ns` | Median duration of Steady. The ordinary instrumented phase includes workload generation and tracking. In retention mode this is the timed allocation pass. |
| `repetition_p95_ns` | 95th percentile of Steady repetition durations. This statistic describes the sampled phase, rather than individual allocation calls. |
| `reserved_bytes` | Peak reported allocator capacity when available. |
| `retained_live_objects` and `retained_live_bytes` | Survivors and their requested bytes at the retention checkpoint. |
| `retained_reserved_bytes` | Median reported reserved bytes at that checkpoint. The HTML also shows reserved bytes divided by requested live bytes when both are available and live bytes are positive. |
| `process_rss_before_bytes` and `process_rss_after_bytes` | Process-wide resident memory snapshots in the raw replay records, when available. |

For an allocator with bulk release, also compare the `BulkReclaim`
`PhaseComplete` events. Add RampUp, Steady and BulkReclaim durations within
each repetition to measure the total of those phases. Retention mode has no
RampUp phase. Its BulkReclaim duration sums the two cleanup passes and excludes the memory
checkpoint.
Steady timing excludes setup and reclaim in both modes. See the
[output format reference](../output/README.md) for the underlying fields.

## Troubleshooting

| Symptom | What to check |
| --- | --- |
| CMake or the compiler cannot be found | Check your PATH and install a C++20 toolchain. On Windows, try a Visual Studio Developer PowerShell. |
| Double-click opens no browser | Keep the terminal window open. If it prints a loopback URL, open that URL manually. Otherwise check that Python 3.8 or later is available. |
| CMake cannot find the adapter | In **Adapter directory**, choose the folder containing the copied `CMakeLists.txt`. Verify the target name `coreapp_allocator_adapter`. |
| The adapter needs a project checkout | Fill **Project checkout** with the source repository root. The adapter can declare this field required in `coreapp-adapter.json`. |
| A request exceeds 1024 measured repetitions | Use 1024 or fewer. Larger CLI runs can exceed the current timer's sample storage. |
| A project header cannot be found or linking reports unresolved symbols | Check `--project-root`, project include directories, required defines, and the sources or libraries on the adapter target. |
| The runner rejects a scenario at startup | Check the workload key and the message returned by `ValidateExternalAllocator`. Reset-only adapters require `long_lived`. |
| The run reports allocation failures | Check size, alignment and capacity. For a long-lived workload, include both RampUp and Steady objects in your capacity calculation. |
| You changed toolchains and the build still uses the old compiler | Pass a fresh directory with `--build-dir` so CMake can select the new toolchain. |
