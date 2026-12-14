"""Configure and launch allocator comparisons from a local browser form."""

import argparse
from collections import deque
from html import escape
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
import threading
import webbrowser

ROOT = Path(__file__).resolve().parents[1]
FORM = Path(__file__).with_name("allocator_configurator.html")
RUNNER = ROOT / "workspace/run_allocator.py"
RESULTS = ROOT / "results"


def make_config(form):
    limits = {
        "size_min": (1, 2**32 - 1),
        "size_max": (1, 2**32 - 1),
        "operation_count": (1, 2**53 - 1),
        "max_live_objects": (1, 2**31 - 1),
        "seed": (1, 2**53 - 1),
        "warmup": (1, 2**32 - 1),
        "repetitions": (5, 1024),
    }
    for key, (low, high) in limits.items():
        value = form.get(key)
        if type(value) is not int or not low <= value <= high:
            raise ValueError(f"{key.replace('_', ' ').capitalize()} must be an integer from {low} to {high}.")
    if form["size_max"] < form["size_min"]:
        raise ValueError("Maximum request size must be at least the minimum.")
    lifetime = form.get("lifetime")
    if lifetime not in ("fifo", "lifo", "random", "long_lived"):
        raise ValueError("Select a supported lifetime.")
    ratio = form.get("alloc_free_ratio")
    if type(ratio) not in (float, int) or not 0 <= ratio <= 1:
        raise ValueError("Allocation probability must be between 0 and 1.")
    workload = "fixed_small" if form["size_min"] == form["size_max"] else "variable_size"
    profile = {key: form[key] for key in
               ("size_min", "size_max", "operation_count", "max_live_objects")}
    profile["alloc_free_ratio"] = 1.0 if lifetime == "long_lived" else ratio
    return {
        "run_prefix": "allocator",
        "default_seed": form["seed"],
        "default_warmup": form["warmup"],
        "default_repetitions": form["repetitions"],
        "workload_profiles": {workload: profile},
        "scenarios": [
            {"name": name, "allocator": allocator, "lifetime": lifetime, "workload": workload}
            for name, allocator in (("malloc_reference", "malloc"), ("external_allocator", "external"))
        ],
    }


class RunState:
    def __init__(self, command):
        self.command = command
        self.lock = threading.Lock()
        self.status = "idle"
        self.log = deque(maxlen=250)
        self.report = None

    def start(self, config):
        with self.lock:
            if self.status == "running":
                return False
            self.status = "running"
            self.log.clear()
            self.report = None
        threading.Thread(target=self.run, args=(config,), daemon=True).start()
        return True

    def run(self, config):
        report = None
        outcome = "failed"
        try:
            with tempfile.TemporaryDirectory(prefix="coreapp-config-") as scratch:
                path = Path(scratch) / "experiment.json"
                path.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")
                with subprocess.Popen(
                    [*self.command, "--config", str(path)], cwd=ROOT, stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT, encoding="utf-8", errors="replace",
                ) as process:
                    for line in process.stdout:
                        with self.lock:
                            self.log.append(line)
                        if line.startswith("Open the report: "):
                            candidate = Path(line[len("Open the report: "):].strip()).resolve()
                            if candidate.name == "report.html" and RESULTS.resolve() in candidate.parents:
                                report = candidate
                    if process.wait() == 0 and report is not None and report.is_file():
                        outcome = "complete"
        except OSError as error:
            with self.lock:
                self.log.append(f"{error}\n")
        finally:
            with self.lock:
                self.report = report if outcome == "complete" else None
                self.status = outcome

    def snapshot(self):
        with self.lock:
            return {
                "status": self.status,
                "log": "".join(self.log),
                "report": self.report is not None,
            }


def make_handler(state, token, adapter):
    class Handler(BaseHTTPRequestHandler):
        def allowed_host(self):
            return self.headers.get("Host") == f"127.0.0.1:{self.server.server_port}"

        def send_data(self, status, body, content_type):
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.send_header("Content-Security-Policy", "default-src 'none'; "
                             "style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
                             "connect-src 'self'; frame-ancestors 'none'; base-uri 'none'")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def send_json(self, status, data):
            self.send_data(status, json.dumps(data).encode(), "application/json")

        def do_GET(self):
            if not self.allowed_host():
                self.send_error(403)
                return
            if self.path == "/":
                page = FORM.read_text(encoding="utf-8").replace("__RUN_TOKEN__", token)
                page = page.replace("__ADAPTER_PATH__", escape(str(adapter)))
                self.send_data(200, page.encode(), "text/html; charset=utf-8")
            elif self.path == "/api/status":
                self.send_json(200, state.snapshot())
            elif self.path == "/report":
                with state.lock:
                    path = state.report
                try:
                    if path is None:
                        raise FileNotFoundError()
                    contents = path.read_bytes()
                except OSError:
                    self.send_error(404, "No completed report")
                    return
                self.send_data(200, contents, "text/html; charset=utf-8")
            else:
                self.send_error(404)

        def do_POST(self):
            if (not self.allowed_host() or
                    self.headers.get("Origin") != f"http://127.0.0.1:{self.server.server_port}" or
                    not secrets.compare_digest(self.headers.get("X-CoreApp-Token", "").encode(), token.encode())):
                self.send_error(403)
                return
            if self.path not in ("/api/config", "/api/run"):
                self.send_error(404)
                return
            try:
                size = int(self.headers.get("Content-Length", "0"))
                if not 0 < size <= 8192:
                    raise ValueError("Invalid configuration request size.")
                form = json.loads(self.rfile.read(size))
                if not isinstance(form, dict):
                    raise ValueError("Invalid configuration.")
                config = make_config(form)
            except (ValueError, UnicodeError) as error:
                self.send_json(400, {"error": str(error)})
                return
            if self.path == "/api/config":
                self.send_json(200, config)
            elif state.start(config):
                self.send_json(202, {"status": "running"})
            else:
                self.send_json(409, {"error": "An experiment is already running."})

        def log_message(self, *_):
            # The browser shows the launcher log. Suppress status polling noise.
            pass

    return Handler


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--adapter", type=Path, default=ROOT / "workspace/allocator_adapter")
    parser.add_argument("--project-root", type=Path)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--no-browser", action="store_true")
    args = parser.parse_args()
    adapter = args.adapter.resolve()
    if not (adapter / "CMakeLists.txt").is_file():
        parser.error(f"No CMakeLists.txt in {adapter}")
    command = [sys.executable, "-u", str(RUNNER), "--adapter", str(adapter)]
    for flag, path in (("--project-root", args.project_root), ("--build-dir", args.build_dir)):
        if path is not None:
            command.extend([flag, str(path.resolve())])
    handler = make_handler(RunState(command), secrets.token_urlsafe(32), adapter)
    with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
        url = f"http://127.0.0.1:{server.server_port}/"
        print(f"Open {url} · Press Ctrl+C to stop.", flush=True)
        if not args.no_browser:
            webbrowser.open(url)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
