# Copyable allocator adapter

Copy this whole folder. The starter implementation and the baseline both call
the C runtime allocator, so you can run it before editing anything.

From the CoreApp checkout on macOS or Linux:

```sh
cp -R workspace/allocator_adapter ../my-allocator-adapter
python3 workspace/run_allocator.py --adapter "../my-allocator-adapter"
```

From the CoreApp checkout in PowerShell:

```powershell
Copy-Item -Recurse workspace/allocator_adapter ../my-allocator-adapter
py -3 workspace/run_allocator.py --adapter "../my-allocator-adapter"
```

To set up an experiment in your browser, open the local configurator from the
CoreApp checkout:

```sh
python3 workspace/configure_allocator.py --adapter "../my-allocator-adapter"
```

Choose a workload preset, adjust the settings and click **Run experiment**.
The button builds the selected adapter and runs it against `malloc`. Use
**Download JSON** to save the settings for a later command-line run.
On Windows, use `py -3` in place of `python3`.

Once the copied starter runs successfully, edit these files in your copy:

| File | What to change |
| --- | --- |
| `adapter.cpp` | Find the TODOs. Construct your allocator and forward allocation and deallocation calls. Set the cleanup mode and reject unsupported workloads. |
| `CMakeLists.txt` | Add your allocator's headers, sources or library target. Keep the CMake target named `coreapp_allocator_adapter`. |
| `scenarios.json` | Set the request sizes, operation count and lifetime. Keep the same settings for your allocator and the `malloc` baseline. Keep `"allocator": "external"` for your own scenario. |

When your adapter uses the allocator project's checkout, pass its path:

```sh
python3 workspace/run_allocator.py --adapter "../my-allocator-adapter" --project-root "../my-project"
```

Open `report.html` in the results directory for the median versus `malloc`
and a plot of every repetition. It works offline. The same directory contains
`comparison.csv` and the raw JSONL files.
Follow the [full integration guide](../../benchmarks/docs/external_allocator_guide.md)
in the CoreApp checkout for complete C++ and CMake examples, reset-only
allocators and help reading the results.

## Try the grouped allocator example

[The commented example](grouped_allocator.cpp) places 32-byte objects into a
single block and releases it when the last object is freed. It uses the C++
standard library and demonstrates setup, request validation and capacity
reporting.

In your copied folder, change the source in `CMakeLists.txt` to
`grouped_allocator.cpp`. Keep the target name and pass the matching workload:

```sh
python3 workspace/run_allocator.py --adapter "../my-allocator-adapter" --config "../my-allocator-adapter/grouped_scenarios.json"
```

On Windows, use `py -3` in place of `python3`. The config compares the
grouped allocator with `malloc` using the same `long_lived` workload.
