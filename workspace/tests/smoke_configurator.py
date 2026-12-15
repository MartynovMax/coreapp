"""Exercise the Linux launcher, configurator API and generated reports in CI."""

import argparse
import csv
import io
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import time
from urllib.request import Request, urlopen

ROOT = Path(__file__).resolve().parents[2]


def read(url, data=None, headers=None):
    request = Request(url, data, headers or {})
    with urlopen(request, timeout=15) as response:
        return response.read().decode("utf-8")


def verify(base):
    page = read(base)
    token, = re.findall(r'<meta name="coreapp-token" content="([^"]+)">', page)
    assert "One survivor per group" in page
    form = {
        "mode": "retention", "allocators": [{"kind": "malloc"}, {"kind": "grouped"}],
        "lifetime": "long_lived", "size_min": 32, "size_max": 32,
        "operation_count": 128, "max_live_objects": 1, "alloc_free_ratio": 1,
        "retention_groups": 4, "survivors_per_group": 1,
        "warmup": 1, "repetitions": 5, "seed": 42,
    }
    headers = {
        "Origin": base.rstrip("/"), "X-CoreApp-Token": token,
        "Content-Type": "application/json",
    }
    submitted = json.dumps(form).encode()
    config = json.loads(read(base + "api/config", submitted, headers))
    assert config["adapter_builds"]["allocator_2"]["grouped_example"] is True
    assert json.loads(read(base + "api/run", submitted, headers))["status"] == "running"

    deadline = time.monotonic() + 300
    while True:
        status = json.loads(read(base + "api/status"))
        if status["status"] == "complete":
            break
        if status["status"] == "failed" or time.monotonic() > deadline:
            raise RuntimeError(f"Configurator did not complete:\n{status['log']}")
        time.sleep(0.5)

    baseline, grouped = list(csv.DictReader(io.StringIO(read(base + "comparison.csv"))))
    for row in (baseline, grouped):
        assert row["status"] == "valid" and row["failed_alloc_count"] == "0"
        assert row["measured_repetitions"] == "5"
        assert row["retained_live_objects"] == "4" and row["retained_live_bytes"] == "128"
    assert baseline["retained_reserved_bytes"] == ""
    assert float(grouped["retained_reserved_bytes"]) == 4 * 128 * 32

    report = read(base + "report")
    assert "Memory after partial cleanup" in report and "16,384" in report
    assert "Unavailable" in report and report.count("<circle ") == 10
    latest = json.loads(read(base + "api/latest"))["run"]
    assert read(base + f"results/{latest}/report.html") == report
    print("Configurator smoke passed, with two scenarios and five verified repetitions each.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    args = parser.parse_args()
    with subprocess.Popen(
        [str(ROOT / "run_configurator.sh"), "--no-browser", "--build-dir", str(args.build_dir.resolve())],
        cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True,
    ) as server:
        try:
            for line in server.stdout:
                match = re.match(r"Open (http://127\.0\.0\.1:\d+/)", line)
                if match:
                    verify(match.group(1))
                    break
                print(line, end="")
            else:
                raise RuntimeError("Configurator did not publish a loopback URL.")
        finally:
            if server.poll() is None:
                os.killpg(server.pid, signal.SIGTERM)


if __name__ == "__main__":
    main()
