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

To open the configurator, double-click
[run_configurator.command](../../run_configurator.command) on macOS or
[run_configurator.bat](../../run_configurator.bat) on Windows from the
CoreApp checkout. On Linux, run [`./run_configurator.sh`](../../run_configurator.sh).
Use **Add allocator** to compare more than two entries.
You can choose a built-in allocator, the grouped example, the starter adapter
or **Custom adapter**. For a custom adapter, click **Browse…** to select its
folder containing `CMakeLists.txt`. Select the optional project checkout if
the adapter needs it. On a Linux desktop, **Browse…** uses Zenity or KDialog
when available. You can also enter either path directly. Use **Set baseline**
to choose the denominator for the report.

Choose a workload, then click **Run experiment**. Distinct adapters are built
separately and run with the same settings. **Download JSON** saves the settings
for later. To replay a trusted download with custom adapters, pass
`--config experiment.json --use-config-adapters` to `run_allocator.py`.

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

Use **Open report** or **Download CSV** after a run. The report shows the
median relative to your selected baseline and plots every repetition.
`report.html` works offline. The same results directory holds
`comparison.csv`, the saved configuration and raw JSONL files.
Follow the [full integration guide](../../benchmarks/docs/external_allocator_guide.md)
in the CoreApp checkout for complete C++ and CMake examples, reset-only
allocators and help reading the results.

## Try the grouped allocator example

[The commented example](grouped_allocator.cpp) places 32-byte objects into a
single block and releases it when the last object is freed. It uses the C++
standard library and demonstrates setup, request validation and capacity
reporting.

Select **Grouped example** in the configurator. Its workload uses 32-byte
objects and the long-lived policy. From a terminal, the same example runs with:

```sh
python3 workspace/run_allocator.py --grouped-example
```

On Windows, use `py -3` in place of `python3`.

To see when the example releases its block, choose **One survivor per group**
or **No survivors · release every request** in the configurator. Compare
live requested bytes with reserved capacity under **Memory after partial cleanup**.
