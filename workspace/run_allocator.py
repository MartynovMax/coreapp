"""Build and run allocator comparisons."""
import argparse
import csv
import json
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import tempfile

from allocator_report import write_report

ROOT = Path(__file__).resolve().parents[1]


def run(*args):
    subprocess.run([str(arg) for arg in args], cwd=ROOT, check=True)


BUNDLED_ADAPTER = ROOT / "workspace/allocator_adapter"


def build_runner(build, source):
    adapter, project, grouped = source
    if adapter is not None and not (adapter / "CMakeLists.txt").is_file():
        raise ValueError(f"No CMakeLists.txt in adapter directory: {adapter}")
    run("cmake", "-S", ROOT, "-B", build, "-DBUILD_BENCHMARKS=ON",
        "-DCMAKE_BUILD_TYPE=Release", f"-DCOREAPP_ALLOCATOR_ADAPTER={adapter or ''}",
        f"-DCOREAPP_ALLOCATOR_PROJECT={project or ''}",
        f"-DCOREAPP_GROUPED_EXAMPLE={'ON' if grouped else 'OFF'}")
    run("cmake", "--build", build, "--config", "Release", "--target", "coreapp_benchmarks")
    return Path((build / "coreapp-runner-Release.txt").read_text(encoding="utf-8").strip())


def scenario_sources(scenarios, adapter_specs, fallback):
    sources = {}
    for scenario in scenarios:
        name = scenario["name"]
        if scenario["allocator"] != "external":
            continue
        spec = adapter_specs.get(name)
        if spec is not None and not isinstance(spec, dict):
            raise ValueError(f"Invalid adapter build for {name}")
        if spec is None:
            sources[name] = fallback
        elif spec.get("grouped_example") is True:
            sources[name] = (BUNDLED_ADAPTER, None, True)
        else:
            adapter = Path(spec["adapter"]).resolve()
            project = Path(spec["project_root"]).resolve() if spec.get("project_root") else None
            sources[name] = (adapter, project, False)

    # Built-in scenarios can reuse a build that already contains an adapter.
    default = next(iter(sources.values()), (None, None, False))
    return {scenario["name"]: sources.get(scenario["name"], default) for scenario in scenarios}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--adapter", type=Path, help="Use an external adapter directory")
    source.add_argument("--grouped-example", action="store_true", help="Use the bundled grouped allocator")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build/allocator-adapter")
    parser.add_argument("--config", type=Path, help="Defaults to scenarios.json in the adapter directory")
    parser.add_argument("--project-root", type=Path, help="Optional checkout path passed to the adapter")
    parser.add_argument("--use-config-adapters", action="store_true",
                        help="Build the local adapter paths in a trusted configurator JSON")
    args = parser.parse_args()
    adapter = (args.adapter or BUNDLED_ADAPTER).resolve()
    build = args.build_dir.resolve()
    default_config = "grouped_scenarios.json" if args.grouped_example else "scenarios.json"
    config = (args.config or adapter / default_config).resolve()
    if not shutil.which("cmake"):
        parser.error("CMake was not found on PATH.")
    cfg = json.loads(config.read_text(encoding="utf-8"))
    scenarios = cfg["scenarios"]
    names = [scenario["name"] for scenario in scenarios]
    if not names or len(names) != len(set(names)) or any(
        not re.fullmatch(r"[A-Za-z0-9_-]+", name) for name in names
    ):
        parser.error("Use unique scenario names with letters, digits, underscores or hyphens.")
    adapter_specs = cfg.get("adapter_builds", {})
    if not isinstance(adapter_specs, dict):
        parser.error("adapter_builds must be a JSON object.")
    if adapter_specs and not args.use_config_adapters:
        parser.error("This config selects adapter builds. To use a trusted config, pass --use-config-adapters.")
    project = args.project_root.resolve() if args.project_root else None
    sources = scenario_sources(scenarios, adapter_specs, (adapter, project, args.grouped_example))
    unique_sources = list(dict.fromkeys(sources.values()))
    runners = {}
    for i, source in enumerate(unique_sources, 1):
        build_path = build if len(unique_sources) == 1 else build / f"variant-{i}"
        runners[source] = build_runner(build_path, source)
    results = ROOT / "results"
    results.mkdir(exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix="allocator-", dir=results))
    config = Path(shutil.copyfile(config, out / "scenarios.json"))
    print(f"Results: {out}", flush=True)
    labels = cfg.get("comparison_labels", {})
    results_data = []
    for scenario in scenarios:
        name = scenario["name"]
        base = out / name
        scenario_config = config
        if len(unique_sources) > 1:
            # Validate only the scenario that this binary's adapter will run.
            scenario_config = out / f"{name}_config.json"
            scenario_config.write_text(json.dumps(dict(cfg, scenarios=[scenario]), indent=2) + "\n",
                                       encoding="utf-8")
        run(runners[sources[name]], f"--config={scenario_config}", f"--filter={name}", "--format=all",
            "--measurements=timer,counter", f"--out={base}")
        with base.with_suffix(".csv").open(newline="", encoding="utf-8") as source:
            row, = csv.DictReader(source)
        if row["status"] != "valid":
            raise ValueError(f"Invalid scenario: {name}")
        with base.with_suffix(".jsonl").open(encoding="utf-8") as source:
            steady = sorted(
                (e["repetition_id"], e["payload"])
                for e in map(json.loads, source)
                if e.get("phase_name") == "Steady" and e["payload"].get("event_type") == "PhaseComplete"
            )
        expected = int(row["measured_repetitions"])
        if [index for index, _ in steady] != list(range(expected)) or any(
            payload["replay_duration_ns"] <= 0 for _, payload in steady
        ):
            raise ValueError(f"Incomplete or invalid Steady replay samples: {name}")
        samples = [payload["replay_duration_ns"] for _, payload in steady]
        row["replay_median_ns"] = statistics.median(samples)
        groups = scenario.get("retention_groups")
        if groups:
            count = groups * scenario["survivors_per_group"]
            profile = cfg["workload_profiles"][scenario["workload"]]
            live = count * profile["size_min"]
            if any(p["retention_groups"] != groups or p["retained_live_count"] != count or
                   p["retained_live_bytes"] != live for _, p in steady):
                raise ValueError(f"Retention checkpoint counts do not match the workload: {name}")
            capacities = [p["retained_reserved_bytes"] for _, p in steady]
            row.update(retained_live_objects=count, retained_live_bytes=live,
                       retained_reserved_bytes=statistics.median(capacities)
                       if all(value is not None for value in capacities) else None)
        if labels:
            row["comparison_label"] = labels.get(name, name)
        results_data.append((row, samples))
    rows = [row for row, _ in results_data]
    columns = list(dict.fromkeys(key for row in rows for key in row))
    with (out / "comparison.csv").open("w", newline="", encoding="utf-8") as dest:
        writer = csv.DictWriter(dest, fieldnames=columns)
        writer.writeheader()
        writer.writerows(rows)
    report = out / "report.html"
    write_report(report, results_data, cfg)
    print(f"Open the report: {report}", flush=True)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        raise SystemExit(str(error))
