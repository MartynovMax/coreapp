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

Once that run succeeds, edit these files in your copy:

| File | What to change |
| --- | --- |
| `adapter.cpp` | Find the TODOs. Construct your allocator and forward allocation and deallocation calls. Set the cleanup mode and reject unsupported workloads. |
| `CMakeLists.txt` | Add your allocator's headers, sources or library target. Keep the CMake target named `coreapp_allocator_adapter`. |
| `scenarios.json` | Set the request sizes, operation count and lifetime. Keep the same settings for your allocator and the `malloc` baseline. Keep `"allocator": "external"` for your own scenario. |

When your adapter uses the allocator project's checkout, pass its path:

```sh
python3 workspace/run_allocator.py --adapter "../my-allocator-adapter" --project-root "../my-project"
```

The script prints the location of `comparison.csv` and the raw JSONL files.
Follow the [full integration guide](../../benchmarks/docs/external_allocator_guide.md)
in the CoreApp checkout for complete C++ and CMake examples, reset-only
allocators and help reading the results.
