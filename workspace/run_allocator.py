"""Build an external allocator adapter and benchmark it against malloc."""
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adapter", type=Path, default=ROOT / "workspace/allocator_adapter")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build/allocator-adapter")
    parser.add_argument("--config", type=Path, help="Defaults to scenarios.json in the adapter directory")
    parser.add_argument("--project-root", type=Path, help="Optional checkout path passed to the adapter")
    args = parser.parse_args()
    adapter = args.adapter.resolve()
    build = args.build_dir.resolve()
    config = (args.config or adapter / "scenarios.json").resolve()
    if not shutil.which("cmake"):
        parser.error("CMake was not found on PATH.")
    if not (adapter / "CMakeLists.txt").is_file():
        parser.error(f"No CMakeLists.txt in adapter directory: {adapter}")
    cfg = json.loads(config.read_text(encoding="utf-8"))
    scenarios = cfg["scenarios"]
    names = [scenario["name"] for scenario in scenarios]
    if not names or len(names) != len(set(names)) or any(
        not re.fullmatch(r"[A-Za-z0-9_-]+", name) for name in names
    ):
        parser.error("Use unique scenario names with letters, digits, underscores or hyphens.")
    project_root = args.project_root.resolve() if args.project_root else ""
    run("cmake", "-S", ROOT, "-B", build, "-DBUILD_BENCHMARKS=ON",
        "-DCMAKE_BUILD_TYPE=Release", f"-DCOREAPP_ALLOCATOR_ADAPTER={adapter}",
        f"-DCOREAPP_ALLOCATOR_PROJECT={project_root}")
    run("cmake", "--build", build, "--config", "Release", "--target", "coreapp_benchmarks")
    runner = Path((build / "coreapp-runner-Release.txt").read_text(encoding="utf-8").strip())
    results = ROOT / "results"
    results.mkdir(exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix="allocator-", dir=results))
    config = Path(shutil.copyfile(config, out / "scenarios.json"))
    print(f"Results: {out}", flush=True)
    results_data = []
    for name in names:
        base = out / name
        run(runner, f"--config={config}", f"--filter={name}", "--format=all",
            "--measurements=timer,counter", f"--out={base}")
        with base.with_suffix(".csv").open(newline="", encoding="utf-8") as source:
            row, = csv.DictReader(source)
        if row["status"] != "valid":
            raise ValueError(f"Invalid scenario: {name}")
        with base.with_suffix(".jsonl").open(encoding="utf-8") as source:
            replay = sorted(
                (e["repetition_id"], e["payload"]["replay_duration_ns"])
                for e in map(json.loads, source)
                if e.get("phase_name") == "Steady" and e["payload"].get("event_type") == "PhaseComplete"
            )
        expected = int(row["measured_repetitions"])
        if [index for index, _ in replay] != list(range(expected)) or any(ns <= 0 for _, ns in replay):
            raise ValueError(f"Incomplete or invalid Steady replay samples: {name}")
        samples = [ns for _, ns in replay]
        row["replay_median_ns"] = statistics.median(samples)
        results_data.append((row, samples))
    rows = [row for row, _ in results_data]
    with (out / "comparison.csv").open("w", newline="", encoding="utf-8") as dest:
        writer = csv.DictWriter(dest, fieldnames=list(rows[0]))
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
