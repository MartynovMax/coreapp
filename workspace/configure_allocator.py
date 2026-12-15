"""Configure and launch allocator comparisons from a local browser form."""

import argparse
from collections import deque
from html import escape
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import sys
import tempfile
import threading
import webbrowser

ROOT = Path(__file__).resolve().parents[1]
FORM = Path(__file__).with_name("allocator_configurator.html")
RUNNER = ROOT / "workspace/run_allocator.py"
RESULTS = ROOT / "results"
ALLOCATORS = {
    "malloc": ("malloc", "malloc"),
    "pool_allocator": ("Fixed-size pool", "pool_allocator"),
    "segregated_list": ("Segregated list", "segregated_list"),
    "monotonic_arena": ("Monotonic arena", "monotonic_arena"),
    "grouped": ("Grouped example", "external"),
    "starter": ("Starter adapter", "external"),
    "custom": ("Custom adapter", "external"),
}
MAX_SCENARIOS = 256  # kMaxLoadedScenarios in the C++ loader
LIFETIMES = ("fifo", "lifo", "random", "long_lived")


def local_path(value, label, required=False):
    if not isinstance(value, str) or (required and not value.strip()):
        raise ValueError(f"Enter the {label} directory.")
    if not value.strip():
        return None
    path = (ROOT / Path(value).expanduser()).resolve()
    if not path.is_dir() and value != value.strip():
        path = (ROOT / Path(value.strip()).expanduser()).resolve()
    if not path.is_dir():
        raise ValueError(f"The {label} directory does not exist: {path}")
    return path


def adapter_directory(value, label="adapter"):
    directory = local_path(value, label, required=True)
    if not (directory / "CMakeLists.txt").is_file():
        raise ValueError(f"No CMakeLists.txt in adapter directory: {directory}")
    return directory


def adapter_requirements(adapter):
    metadata = adapter / "coreapp-adapter.json"
    data = json.loads(metadata.read_text(encoding="utf-8")) if metadata.is_file() else {}
    if not isinstance(data, dict) or type(data.get("requires_project_root", False)) is not bool:
        raise ValueError(f"Expected a boolean requires_project_root in {metadata}")
    workload = data.get("required_workload", {})
    if not isinstance(workload, dict) or set(workload) - {"size_bytes", "lifetime"}:
        raise ValueError(f"Invalid required_workload in {metadata}")
    if "size_bytes" in workload and (type(workload["size_bytes"]) is not int or
                                     not 1 <= workload["size_bytes"] <= 2**32 - 1):
        raise ValueError(f"Expected a positive request size in {metadata}")
    if "lifetime" in workload and workload["lifetime"] not in LIFETIMES:
        raise ValueError(f"Invalid required workload lifetime in {metadata}")
    return {"requires_project_root": data.get("requires_project_root", False),
            "required_workload": workload}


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
    if lifetime not in LIFETIMES:
        raise ValueError("Select a supported lifetime.")
    ratio = form.get("alloc_free_ratio")
    if type(ratio) not in (float, int) or not 0 <= ratio <= 1:
        raise ValueError("Allocation probability must be between 0 and 1.")
    mode = form.get("mode", "steady")
    if mode not in ("steady", "retention"):
        raise ValueError("Select a workload mode.")
    retention = {}
    if mode == "retention":
        groups, survivors = form.get("retention_groups"), form.get("survivors_per_group")
        if type(groups) is not int or not 1 <= groups <= 2**32 - 1:
            raise ValueError("Group count must be a positive integer in the 32-bit range.")
        if (type(survivors) is not int or not 0 <= survivors <= 2**32 - 1 or
                survivors >= form["operation_count"]):
            raise ValueError("Survivors must be fewer than objects per group.")
        if lifetime != "long_lived" or form["size_min"] != form["size_max"]:
            raise ValueError("Group retention needs long-lived, equally sized requests.")
        if groups * form["operation_count"] * form["size_max"] > 2**64 - 1:
            raise ValueError("This retention workload exceeds the supported byte count.")
        retention = {"retention_groups": groups, "survivors_per_group": survivors}
    selections = form.get("allocators")
    if not isinstance(selections, list) or not 2 <= len(selections) <= MAX_SCENARIOS:
        raise ValueError(f"Choose between 2 and {MAX_SCENARIOS} allocators.")
    low, high = form["size_min"], form["size_max"]
    workload = "fixed_small" if low == high else "variable_size"
    profile = {key: form[key] for key in
               ("size_min", "size_max", "operation_count", "max_live_objects")}
    profile["alloc_free_ratio"] = 1.0 if lifetime == "long_lived" else ratio
    if retention:
        profile["max_live_objects"] = 1  # Schema placeholder. Retention starts with empty groups.
    scenarios, labels, adapter_builds = [], {}, {}
    for index, item in enumerate(selections, 1):
        selection = item.get("kind") if isinstance(item, dict) else None
        if not isinstance(selection, str) or selection not in ALLOCATORS:
            raise ValueError(f"Select allocator {index}.")
        if selection == "pool_allocator" and low != high:
            raise ValueError("The fixed-size pool requires equal minimum and maximum sizes.")
        if selection == "monotonic_arena" and lifetime != "long_lived":
            raise ValueError("The monotonic arena requires a long-lived workload.")
        if selection == "grouped" and (low != 32 or high != 32 or lifetime != "long_lived"):
            raise ValueError("The grouped example requires 32-byte requests and a long-lived workload.")

        default_label, allocator = ALLOCATORS[selection]
        if retention and allocator not in ("malloc", "external"):
            raise ValueError("Group retention uses malloc or per-object adapter instances. "
                             "Choose malloc, a grouped example, or a custom adapter.")
        name = f"allocator_{index}"
        label = item.get("label", "")
        if not isinstance(label, str) or len(label) > 80:
            raise ValueError(f"The label for allocator {index} must be at most 80 characters.")
        if selection == "grouped":
            adapter_builds[name] = {"grouped_example": True}
        elif selection == "custom":
            adapter = adapter_directory(item.get("adapter_path", ""), f"allocator {index} adapter")
            requirements = adapter_requirements(adapter)
            project = local_path(item.get("project_root", ""), f"allocator {index} project checkout",
                                 required=requirements["requires_project_root"])
            required = requirements["required_workload"]
            if "size_bytes" in required and not low == high == required["size_bytes"]:
                raise ValueError(f"{adapter.name} requires {required['size_bytes']}-byte requests.")
            if "lifetime" in required and lifetime != required["lifetime"]:
                raise ValueError(f"{adapter.name} requires the {required['lifetime']} lifetime.")
            adapter_builds[name] = {"adapter": str(adapter)}
            if project:
                adapter_builds[name]["project_root"] = str(project)
            default_label = adapter.name
        labels[name] = label.strip() or default_label
        scenarios.append({"name": name, "allocator": allocator, "lifetime": lifetime,
                          "workload": workload, **retention})

    return {
        "run_prefix": "allocator",
        "default_seed": form["seed"],
        "default_warmup": form["warmup"],
        "default_repetitions": form["repetitions"],
        "comparison_baseline": scenarios[0]["name"],
        "comparison_labels": labels,
        "adapter_builds": adapter_builds,
        "workload_profiles": {workload: profile},
        "scenarios": scenarios,
    }


RESULT_FILES = {"report.html": "text/html; charset=utf-8",
                "comparison.csv": "text/csv; charset=utf-8"}


def completed_report(name):
    if not re.fullmatch(r"allocator-[A-Za-z0-9_-]+", name):
        return None
    directory = RESULTS.resolve() / name
    try:
        if directory.resolve() != directory:
            return None
        for filename in RESULT_FILES:
            path = directory / filename
            if path.resolve() != path or not path.is_file():
                return None
    except (OSError, RuntimeError):
        return None
    return directory / "report.html"


def latest_report():
    candidates = []
    for directory in RESULTS.glob("allocator-*"):
        report = completed_report(directory.name)
        if report is None:
            continue
        try:
            candidates.append((report.stat().st_mtime_ns, report))
        except OSError:
            continue
    return max(candidates, default=(0, None))[1]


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
                    [*self.command, "--use-config-adapters", "--config", str(path)], cwd=ROOT, stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT, encoding="utf-8", errors="replace",
                ) as process:
                    for line in process.stdout:
                        with self.lock:
                            self.log.append(line)
                        if line.startswith("Open the report: "):
                            candidate = Path(line[len("Open the report: "):].strip()).resolve()
                            if candidate == completed_report(candidate.parent.name):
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



def linux_picker(prompt):
    if not (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")):
        raise RuntimeError("No graphical session is available. Enter the path manually.")
    zenity = shutil.which("zenity")
    kdialog = shutil.which("kdialog")
    if kdialog and "kde" in os.environ.get("XDG_CURRENT_DESKTOP", "").lower():
        return [kdialog, "--title", prompt, "--getexistingdirectory", str(ROOT)]
    if zenity:
        return [zenity, "--file-selection", "--directory", "--title", prompt,
                "--filename", str(ROOT) + "/"]
    if kdialog:
        return [kdialog, "--title", prompt, "--getexistingdirectory", str(ROOT)]
    raise RuntimeError("Install Zenity or KDialog to browse folders, or enter the path manually.")


def choose_directory(kind):
    """Open the OS folder picker. Empty output represents cancellation."""
    prompts = {
        "adapter": "Select the adapter folder containing CMakeLists.txt",
        "project": "Select the allocator project's checkout folder",
    }
    if not isinstance(kind, str) or kind not in prompts:
        raise ValueError("Unknown folder picker.")
    prompt = prompts[kind]
    options = {}
    cancel_code = None
    if sys.platform == "darwin":
        # Prompts are fixed above. Escape quotes before embedding this text in AppleScript.
        title = json.dumps(prompt)
        script = f"""try
    activate
    set selectedFolder to choose folder with prompt {title}
    return POSIX path of selectedFolder
on error number -128
    return ""
end try"""
        command = ["/usr/bin/osascript", "-e", script]
    elif sys.platform == "win32":
        title = prompt.replace("'", "''")
        script = f"""
[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
Add-Type -AssemblyName System.Windows.Forms
$dialog = New-Object System.Windows.Forms.FolderBrowserDialog
$dialog.Description = '{title}'
$dialog.ShowNewFolderButton = $false
$owner = New-Object System.Windows.Forms.Form
$owner.TopMost = $true
$owner.ShowInTaskbar = $false
$owner.Opacity = 0
try {{
    $owner.Show()
    if ($dialog.ShowDialog($owner) -eq [System.Windows.Forms.DialogResult]::OK) {{
        [Console]::WriteLine($dialog.SelectedPath)
    }}
}} finally {{
    $dialog.Dispose()
    $owner.Dispose()
}}
"""
        command = ["powershell.exe", "-NoProfile", "-NonInteractive", "-STA", "-Command", script]
        options["creationflags"] = subprocess.CREATE_NO_WINDOW
    elif sys.platform.startswith("linux"):
        command = linux_picker(prompt)
        cancel_code = 1
    else:
        raise RuntimeError("No system folder picker is available. Enter the path manually.")

    result = subprocess.run(command, capture_output=True, encoding="utf-8", errors="replace", **options)
    if result.returncode:
        if result.returncode == cancel_code and not result.stdout.strip():
            return None
        raise RuntimeError("The system could not open the folder picker. Enter the path manually.")
    selected = result.stdout.rstrip("\r\n")
    if not selected:
        return None
    directory = local_path(selected, kind, required=True)
    if kind == "adapter" and not (directory / "CMakeLists.txt").is_file():
        raise ValueError("Choose an adapter folder that contains CMakeLists.txt.")
    return str(directory)

def make_handler(state, token, adapter=None, project=None):
    picker_lock = threading.Lock()

    class Handler(BaseHTTPRequestHandler):
        def allowed_host(self):
            return self.headers.get("Host") == f"127.0.0.1:{self.server.server_port}"

        def send_data(self, status, body, content_type, attachment=None):
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            if attachment:
                self.send_header("Content-Disposition", f'attachment; filename="{attachment}"')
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
                page = (page.replace("__ADAPTER_PATH__", escape(str(adapter) if adapter else ""))
                            .replace("__PROJECT_PATH__", escape(str(project) if project else "")))
                self.send_data(200, page.encode(), "text/html; charset=utf-8")
            elif self.path == "/api/status":
                self.send_json(200, state.snapshot())
            elif self.path == "/api/latest":
                report = latest_report()
                self.send_json(200, {"run": report.parent.name if report else None})
            elif self.path in ("/report", "/comparison.csv"):
                with state.lock:
                    report = state.report
                filename = "report.html" if self.path == "/report" else "comparison.csv"
                self.serve_result(completed_report(report.parent.name) if report else None, filename)
            elif self.path.startswith("/results/"):
                parts = self.path.split("/")
                if len(parts) == 4 and parts[3] in RESULT_FILES:
                    self.serve_result(completed_report(parts[2]), parts[3])
                else:
                    self.send_error(404)
            else:
                self.send_error(404)

        def serve_result(self, report, filename):
            if report is None:
                self.send_error(404, "No completed report")
                return
            try:
                contents = report.with_name(filename).read_bytes()
            except OSError:
                self.send_error(404, "Result is unavailable")
                return
            self.send_data(200, contents, RESULT_FILES[filename],
                           attachment=filename if filename == "comparison.csv" else None)

        def do_POST(self):
            if (not self.allowed_host() or
                    self.headers.get("Origin") != f"http://127.0.0.1:{self.server.server_port}" or
                    not secrets.compare_digest(self.headers.get("X-CoreApp-Token", "").encode(), token.encode())):
                self.send_error(403)
                return
            if self.path not in ("/api/config", "/api/run", "/api/pick-directory", "/api/adapter-info"):
                self.send_error(404)
                return
            try:
                size = int(self.headers.get("Content-Length", "0"))
                if not 0 < size <= 256 * 1024:
                    raise ValueError("Invalid configuration request size.")
                form = json.loads(self.rfile.read(size))
                if not isinstance(form, dict):
                    raise ValueError("Invalid configuration.")
                if self.path == "/api/pick-directory":
                    if not picker_lock.acquire(blocking=False):
                        self.send_json(409, {"error": "A folder picker is already open."})
                        return
                    try:
                        selected = choose_directory(form.get("kind"))
                    finally:
                        picker_lock.release()
                    self.send_json(200, {"path": selected})
                    return
                if self.path == "/api/adapter-info":
                    adapter = adapter_directory(form.get("path", ""))
                    self.send_json(200, adapter_requirements(adapter))
                    return
                config = make_config(form)
            except (ValueError, OSError, RuntimeError) as error:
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
    parser.add_argument("--adapter", type=Path, help="Prefill the custom adapter directory")
    parser.add_argument("--project-root", type=Path)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--no-browser", action="store_true")
    args = parser.parse_args()
    adapter = args.adapter.resolve() if args.adapter else None
    project = args.project_root.resolve() if args.project_root else None
    command = [sys.executable, "-u", str(RUNNER)]
    if args.build_dir:
        command.extend(["--build-dir", str(args.build_dir.resolve())])
    handler = make_handler(RunState(command), secrets.token_urlsafe(32), adapter, project)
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
