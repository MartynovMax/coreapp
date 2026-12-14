"""Run the 39 article scenarios individually, verify their raw events and write reports."""
import argparse
import csv
import json
import math
from pathlib import Path
from statistics import mean, median
import subprocess

from analysis.assemble import assemble_run_from_files
from analysis.report import report_run


REPETITIONS = 30


def check(condition, message):
    if not condition:
        raise ValueError(message)


def verify(base, scenario, profile):
    run = assemble_run_from_files(str(base), require_summary=True, require_timeseries=True)
    row, = run.summary
    check(row.metadata.schema_version == "summary.v6" and row.status == "valid", "invalid summary")
    check(row.metadata.experiment_name == scenario["name"] and row.metadata.seed == 42, "scenario/seed")
    manifest = json.loads(Path(str(base) + "_manifest.json").read_text())
    check(manifest["run_id"] == row.metadata.run_id and
          manifest["run_timestamp_utc"] == row.metadata.run_timestamp_utc and
          int(row.metadata.run_timestamp_utc) > 0, "inconsistent run metadata")
    events = [e for e in run.timeseries if e.payload.get("event_type") == "PhaseComplete"]
    check([e.phase_name for e in events] == ["Warmup"] * 3 + ["RampUp", "Steady", "BulkReclaim"] * REPETITIONS,
          "unexpected phase order")
    measured = [e.payload for e in events[3:]]
    steady = measured[1::3]
    check(row.warmup_iterations == 3 and row.measured_repetitions == REPETITIONS, "repetition metadata")
    check(row.failed_alloc_count == 0 and all(e.payload["failed_alloc_count"] == 0 for e in events),
          "allocation failure")
    check(row.alloc_ops_total == row.free_ops_total == sum(p["alloc_count"] for p in measured)
          == sum(p["total_free_count"] for p in measured), "object counts")
    check(row.bytes_allocated_total == row.bytes_freed_total == sum(p["bytes_allocated"] for p in measured)
          == sum(p["total_bytes_freed"] for p in measured), "byte counts")
    check(row.final_live_count == row.final_live_bytes == 0, "live set after reclaim")
    check(all(p["issued_op_count"] == profile["operation_count"] for p in steady), "workload length")
    durations = sorted(p["duration_ns"] for p in steady)
    check(row.repetition_median_ns == int(median(durations)), "median")
    rank = math.ceil(0.95 * REPETITIONS) - 1
    check(row.repetition_p95_ns == durations[rank], "p95")
    replay = sorted(p["replay_duration_ns"] for p in steady)
    check(replay[0] > 0 and all(p["replay_failures"] == 0 for p in steady), "replay")
    keys = ("alloc_count", "free_count", "bytes_allocated", "bytes_freed", "forced_free_count")
    totals = {tuple(p[k] for k in keys) for p in steady}
    check(len(totals) == 1, "workload changed between repetitions")
    if scenario["lifetime"] == "long_lived":
        check(all(p["free_count"] == 0 and p["alloc_count"] == profile["operation_count"]
                  for p in steady), "retained-object workload")
    if scenario["workload"] == "ideal_fit_32":
        check(row.reserved_bytes == 32 * 2048 and row.fallback_count == 0, "single size class")
    for value, key in [(row.ops_per_sec_mean, "issued_op_count"),
                       (row.throughput_bytes_per_sec_mean, "bytes_allocated")]:
        expected = mean(p[key] * 1e9 / p["duration_ns"] for p in steady)
        check(math.isclose(value, expected, abs_tol=1e-6), key + " rate")
    probability = 1.0 if scenario["lifetime"] == "long_lived" else profile["alloc_free_ratio"]
    check(row.steady_alloc_probability == probability, "allocation probability")
    fraction = sum(p["alloc_count"] for p in steady) / sum(p["issued_op_count"] for p in steady)
    check(abs(row.steady_alloc_fraction - fraction) <= 0.00000051, "realized mix")
    check(row.steady_forced_free_count == sum(p["forced_free_count"] for p in steady), "forced frees")
    if scenario["allocator"] == "segregated_list":
        check(row.fallback_count == sum(p["fallback_count"] for p in steady), "fallback scope")
    if row.reserved_bytes is not None:
        check(row.reserved_bytes == max(p["reserved_bytes"] for p in steady) >= row.peak_live_bytes,
              "footprint below peak live bytes")
        check(math.isclose(row.overhead_ratio, row.reserved_bytes / row.peak_live_bytes, abs_tol=1e-6),
              "footprint ratio")
    base.with_suffix(".md").write_text(report_run(run), encoding="utf-8")
    with base.with_suffix(".csv").open(newline="", encoding="utf-8") as stream:
        result, = csv.DictReader(stream)
    workload = "fixed_small" if scenario["workload"] == "ideal_fit_32" else scenario["workload"]
    group = scenario["lifetime"] + "/" + workload
    rss = [p["process_rss_after_bytes"] for p in steady if "process_rss_after_bytes" in p]
    result.update(comparison_group=group, replay_median_ns=median(replay),
                  replay_p95_ns=replay[rank],
                  replay_ops_per_sec_mean=mean(profile["operation_count"] * 1e9 / t for t in replay),
                  process_rss_after_median_bytes=median(rss) if len(rss) == REPETITIONS else "")
    return result, totals.pop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runner", type=Path)
    parser.add_argument("output", type=Path, help="New output directory")
    args = parser.parse_args()
    source = Path(__file__).resolve().parent / "config/article1_matrix.json"
    cfg = json.loads(source.read_text())
    check(len({s["name"] for s in cfg["scenarios"]}) == len(cfg["scenarios"]) == 39, "matrix size")
    args.output.mkdir(parents=True, exist_ok=False)
    config = args.output / source.name
    config.write_bytes(source.read_bytes())
    check(cfg["default_repetitions"] == REPETITIONS, "matrix defaults")
    rows = []
    groups = {}
    for scenario in cfg["scenarios"]:
        name = scenario["name"]
        print(name, flush=True)
        base = args.output / name.replace("/", "__")
        with base.with_suffix(".log").open("w") as log:
            subprocess.run([str(args.runner.resolve()), f"--config={config}", f"--filter={name}",
                            "--seed=42", "--warmup=3", "--measurements=timer,counter",
                            "--format=all", f"--out={base}"], stdout=log, stderr=subprocess.STDOUT, check=True)
        row, totals = verify(base, scenario, cfg["workload_profiles"][scenario["workload"]])
        check(groups.setdefault(row["comparison_group"], totals) == totals, "unmatched workload")
        rows.append(row)
    with (args.output / "summary.csv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    print(f"Verified {len(rows)} scenarios")


if __name__ == "__main__":
    main()
