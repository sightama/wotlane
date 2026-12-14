#!/usr/bin/env python3
# ABOUTME: Unit tests for tools/copy_vm.sh using a real local HTTP server for the GCE metadata and Compute Engine REST APIs.
# ABOUTME: Covers auth headers, start/stop/status transitions, monthly hours budget, month rollovers, GCE error parsing and fallback VMs.
import http.server
import json
import os
import shutil
import signal
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
SCRIPT = REPO / "tools" / "copy_vm.sh"
SERVER = REPO / "native" / "net" / "build" / ("wotm_server.exe" if sys.platform == "win32" else "wotm_server")


class FakeGceState:
    def __init__(self):
        self.token = "ya29.test-access-token-123"
        self.metadata_status = 200
        self.metadata_body = None
        self.instances = {
            ("proj1", "us-east1-b", "copy-vm"): {"status": "TERMINATED"},
        }
        self.start_errors = {}   # (project, zone, name) -> list of (http_code, body_dict) or single tuple
        self.stop_errors = {}
        self.get_errors = {}
        self.requests = []
        self.get_delay_s = 0.0
        self.instance_get_received = threading.Event()  # set when an instance GET arrives, before get_delay_s

    def pop_error(self, table, key):
        val = table.get(key)
        if val is None:
            return None
        if isinstance(val, list):
            return val.pop(0) if val else None
        return val


class FakeGceServer:
    def __init__(self):
        self.state = FakeGceState()
        state = self.state

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt, *args):
                pass

            def send_json(self, code, payload):
                raw = payload if isinstance(payload, bytes) else json.dumps(payload).encode("utf-8")
                self.send_response(code)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)

            def do_GET(self):
                state.requests.append(("GET", self.path, dict(self.headers)))
                if self.path == "/metadata/token":
                    if self.headers.get("Metadata-Flavor") != "Google":
                        self.send_json(403, {"error": "missing Metadata-Flavor"})
                        return
                    if state.metadata_body is not None:
                        self.send_json(state.metadata_status, state.metadata_body)
                        return
                    if state.metadata_status != 200:
                        self.send_json(state.metadata_status, {"error": "metadata error"})
                        return
                    self.send_json(200, {"access_token": state.token, "expires_in": 3599, "token_type": "Bearer"})
                    return

                if self.headers.get("Authorization") != f"Bearer {state.token}":
                    self.send_json(401, {"error": {"code": 401, "errors": [{"reason": "UNAUTHENTICATED"}]}})
                    return

                parts = self.path.strip("/").split("/")
                # compute/v1/projects/<p>/zones/<z>/instances/<i>
                if len(parts) == 8 and parts[:3] == ["compute", "v1", "projects"] and parts[4] == "zones" and parts[6] == "instances":
                    state.instance_get_received.set()
                    if state.get_delay_s > 0:
                        time.sleep(state.get_delay_s)
                    key = (parts[3], parts[5], parts[7])
                    err = state.pop_error(state.get_errors, key)
                    if err:
                        self.send_json(err[0], err[1])
                        return
                    inst = state.instances.get(key)
                    if not inst:
                        self.send_json(404, {"error": {"code": 404, "errors": [{"reason": "notFound"}]}})
                        return
                    self.send_json(200, inst)
                    return
                self.send_json(404, {"error": "unknown path"})

            def do_POST(self):
                state.requests.append(("POST", self.path, dict(self.headers)))
                if self.headers.get("Authorization") != f"Bearer {state.token}":
                    self.send_json(401, {"error": {"code": 401, "errors": [{"reason": "UNAUTHENTICATED"}]}})
                    return
                parts = self.path.strip("/").split("/")
                # compute/v1/projects/<p>/zones/<z>/instances/<i>/start|stop
                if len(parts) == 9 and parts[:3] == ["compute", "v1", "projects"] and parts[4] == "zones" and parts[6] == "instances":
                    key = (parts[3], parts[5], parts[7])
                    action = parts[8]
                    if action == "start":
                        err = state.pop_error(state.start_errors, key)
                        if err:
                            self.send_json(err[0], err[1])
                            return
                        inst = state.instances.get(key)
                        if not inst:
                            self.send_json(404, {"error": {"code": 404, "errors": [{"reason": "notFound"}]}})
                            return
                        inst["status"] = "RUNNING"
                        self.send_json(200, {"name": "op-start", "status": "RUNNING"})
                        return
                    if action == "stop":
                        err = state.pop_error(state.stop_errors, key)
                        if err:
                            self.send_json(err[0], err[1])
                            return
                        inst = state.instances.get(key)
                        if not inst:
                            self.send_json(404, {"error": {"code": 404, "errors": [{"reason": "notFound"}]}})
                            return
                        inst["status"] = "TERMINATED"
                        self.send_json(200, {"name": "op-stop", "status": "RUNNING"})
                        return
                self.send_json(404, {"error": "unknown path"})

        class ReuseTCPServer(socketserver.TCPServer):
            allow_reuse_address = True

        self.httpd = ReuseTCPServer(("127.0.0.1", 0), Handler)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, kwargs={"poll_interval": 0.02}, daemon=True)
        self.thread.start()

    @property
    def metadata_url(self):
        return f"http://127.0.0.1:{self.port}/metadata/token"

    @property
    def compute_url(self):
        return f"http://127.0.0.1:{self.port}/compute/v1"

    def close(self):
        self.httpd.shutdown()
        self.httpd.server_close()


class CopyVmTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.state_dir = Path(self.tmp.name) / "state"
        self.gce = FakeGceServer()

    def tearDown(self):
        self.gce.close()
        self.tmp.cleanup()

    def script_env(self, env_extra=None, clear_defaults=False):
        env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin")}
        if not clear_defaults:
            env.update({
                "COPY_VM_PROJECT": "proj1",
                "COPY_VM_ZONE": "us-east1-b",
                "COPY_VM_INSTANCE": "copy-vm",
                "COPY_VM_BUDGET_HOURS": "2",
                "COPY_VM_STATE_DIR": str(self.state_dir),
                "COPY_VM_METADATA_URL": self.gce.metadata_url,
                "COPY_VM_COMPUTE_URL": self.gce.compute_url,
                "COPY_VM_CONFIG": "/nonexistent/copy-vm.conf",
            })
        if env_extra:
            env.update(env_extra)
        return env

    def run_script(self, *args, env_extra=None, clear_defaults=False):
        return subprocess.run(
            ["/bin/sh", str(SCRIPT), *args],
            env=self.script_env(env_extra, clear_defaults),
            capture_output=True,
            text=True,
            timeout=15,
        )

    def test_help_and_bad_usage(self):
        r = self.run_script("--help", clear_defaults=True)
        self.assertEqual(r.returncode, 0)
        self.assertIn("usage:", r.stdout)

        r = self.run_script("bogus")
        self.assertEqual(r.returncode, 2)

        r = self.run_script("start", clear_defaults=True, env_extra={"COPY_VM_CONFIG": "/nonexistent"})
        self.assertEqual(r.returncode, 2)

        r = self.run_script("start", env_extra={"COPY_VM_INSTANCE": "../other"})
        self.assertEqual(r.returncode, 2)

        r = self.run_script("start", env_extra={"COPY_VM_BUDGET_HOURS": "-5"})
        self.assertEqual(r.returncode, 2)

    def test_config_file_loading_and_no_shell_eval(self):
        pwn = Path(self.tmp.name) / "pwned"
        conf = Path(self.tmp.name) / "copy-vm.conf"
        conf.write_text(
            "# comment line\n"
            "\n"
            "COPY_VM_PROJECT=proj1\n"
            'COPY_VM_ZONE="us-east1-b"\n'
            "COPY_VM_INSTANCE='copy-vm'\n"
            f"COPY_VM_STATE_DIR={self.state_dir}\n"
            f"COPY_VM_METADATA_URL={self.gce.metadata_url}\n"
            f"COPY_VM_COMPUTE_URL={self.gce.compute_url}\n"
            "COPY_VM_BUDGET_HOURS=5\n",
            encoding="utf-8",
        )
        r = self.run_script("--config", str(conf), "status", clear_defaults=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("TERMINATED", r.stdout)

        # Environment variable overrides config file
        r = self.run_script("--config", str(conf), "budget", clear_defaults=True, env_extra={"COPY_VM_BUDGET_HOURS": "9"})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("9", r.stdout)

        # Shell substitution in config value must never execute
        bad_conf = Path(self.tmp.name) / "bad.conf"
        bad_conf.write_text(
            f"COPY_VM_PROJECT=$(touch {pwn})\n"
            "COPY_VM_ZONE=us-east1-b\n"
            "COPY_VM_INSTANCE=copy-vm\n",
            encoding="utf-8",
        )
        r = self.run_script("--config", str(bad_conf), "status", clear_defaults=True)
        self.assertEqual(r.returncode, 2)
        self.assertFalse(pwn.exists())

    def test_start_stop_status_and_headers(self):
        t0 = 1796601600  # 2026-12-07 00:00:00Z
        r = self.run_script("status", env_extra={"COPY_VM_NOW": str(t0)})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("TERMINATED", r.stdout)

        # Verify Metadata-Flavor and Authorization headers were sent
        self.assertEqual(self.gce.state.requests[0][0], "GET")
        self.assertEqual(self.gce.state.requests[0][1], "/metadata/token")
        self.assertEqual(self.gce.state.requests[0][2].get("Metadata-Flavor"), "Google")
        self.assertEqual(self.gce.state.requests[1][2].get("Authorization"), f"Bearer {self.gce.state.token}")

        # Start transitions TERMINATED -> RUNNING
        r = self.run_script("start", env_extra={"COPY_VM_NOW": str(t0)})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")]["status"], "RUNNING")
        post_starts = [req for req in self.gce.state.requests if req[0] == "POST" and req[1].endswith("/start")]
        self.assertEqual(len(post_starts), 1)

        # Starting again while already RUNNING does not POST /start again
        r = self.run_script("start", env_extra={"COPY_VM_NOW": str(t0 + 60)})
        self.assertEqual(r.returncode, 0, r.stderr)
        post_starts = [req for req in self.gce.state.requests if req[0] == "POST" and req[1].endswith("/start")]
        self.assertEqual(len(post_starts), 1)

        # Stop transitions RUNNING -> TERMINATED
        r = self.run_script("stop", env_extra={"COPY_VM_NOW": str(t0 + 1800)})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")]["status"], "TERMINATED")
        post_stops = [req for req in self.gce.state.requests if req[0] == "POST" and req[1].endswith("/stop")]
        self.assertEqual(len(post_stops), 1)

        # Stopping again while TERMINATED is a no-op (no POST /stop)
        r = self.run_script("stop", env_extra={"COPY_VM_NOW": str(t0 + 1900)})
        self.assertEqual(r.returncode, 0, r.stderr)
        post_stops = [req for req in self.gce.state.requests if req[0] == "POST" and req[1].endswith("/stop")]
        self.assertEqual(len(post_stops), 1)

    def test_start_while_stopping_returns_error(self):
        self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")]["status"] = "STOPPING"
        r = self.run_script("start", env_extra={"COPY_VM_NOW": "1796601600"})
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("instance-stopping", r.stderr)

    def test_monthly_budget_blocks_start_and_resets_next_month(self):
        # 2026-12-31 20:00:00Z = 1798747200
        dec31_20 = 1798747200
        # Run 2 hours (equals budget of 2 hours)
        self.assertEqual(self.run_script("start", env_extra={"COPY_VM_NOW": str(dec31_20)}).returncode, 0)
        self.assertEqual(self.run_script("stop", env_extra={"COPY_VM_NOW": str(dec31_20 + 7200)}).returncode, 0)

        # Next start in December must be refused without calling POST /start
        before_posts = len([req for req in self.gce.state.requests if req[0] == "POST" and req[1].endswith("/start")])
        r = self.run_script("start", env_extra={"COPY_VM_NOW": str(dec31_20 + 7300)})
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("budget-exhausted", r.stderr)
        after_posts = len([req for req in self.gce.state.requests if req[0] == "POST" and req[1].endswith("/start")])
        self.assertEqual(before_posts, after_posts)

        # On 2027-01-01 00:05:00Z (1798761900), budget resets for the new month
        jan01_0005 = 1798761900
        r = self.run_script("start", env_extra={"COPY_VM_NOW": str(jan01_0005)})
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_cross_month_interval_only_charges_current_month_slice(self):
        # Start 2026-12-31 23:00:00Z (1798758000), stop 2027-01-01 01:00:00Z (1798765200) -> 1h in Jan
        dec31_23 = 1798758000
        jan01_01 = 1798765200
        self.assertEqual(self.run_script("start", env_extra={"COPY_VM_NOW": str(dec31_23)}).returncode, 0)
        self.assertEqual(self.run_script("stop", env_extra={"COPY_VM_NOW": str(jan01_01)}).returncode, 0)

        # Budget is 2h: Jan only has 1h used, so another 1h run is allowed
        r = self.run_script("start", env_extra={"COPY_VM_NOW": str(jan01_01 + 600)})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.run_script("stop", env_extra={"COPY_VM_NOW": str(jan01_01 + 4200)}).returncode, 0)

        # Now Jan has 2h used: next start must be refused
        r = self.run_script("start", env_extra={"COPY_VM_NOW": str(jan01_01 + 4300)})
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("budget-exhausted", r.stderr)

    def test_watchdog_poweroff_uses_last_stop_timestamp_with_tz_offset(self):
        # Start at 2026-12-07 10:00:00Z (1796637600)
        t_start = 1796637600
        self.assertEqual(self.run_script("start", env_extra={"COPY_VM_NOW": str(t_start)}).returncode, 0)

        # Watchdog powers off VM 25 minutes later (10:25:00Z = 02:25:00-08:00), no copy_vm.sh stop called
        self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")] = {
            "status": "TERMINATED",
            "lastStopTimestamp": "2026-12-07T02:25:00.123-08:00",
        }
        # 3 hours later (13:00:00Z): if lastStopTimestamp wasn't used, 3h > 2h budget would refuse.
        # With lastStopTimestamp, only 25m was used so start succeeds!
        r = self.run_script("start", env_extra={"COPY_VM_NOW": str(t_start + 10800)})
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_watchdog_poweroff_without_timestamp_counts_conservatively(self):
        t_start = 1796637600
        self.assertEqual(self.run_script("start", env_extra={"COPY_VM_NOW": str(t_start)}).returncode, 0)
        self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")] = {"status": "TERMINATED"}
        # 3 hours later with no lastStopTimestamp: conservatively counts 3h >= 2h budget -> refused
        r = self.run_script("start", env_extra={"COPY_VM_NOW": str(t_start + 10800)})
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("budget-exhausted", r.stderr)

    def test_async_start_stale_terminated_does_not_close_ledger_early(self):
        # GCE POST /start is asynchronous: a GET a few seconds later can still show TERMINATED with the prior run's lastStopTimestamp
        t_start = 1796637600  # 2026-12-07 10:00:00Z
        self.assertEqual(self.run_script("start", env_extra={"COPY_VM_NOW": str(t_start)}).returncode, 0)
        # Simulate stale TERMINATED 2 seconds after start with an older lastStopTimestamp
        self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")] = {
            "status": "TERMINATED",
            "lastStopTimestamp": "2026-12-07T09:00:00.000Z",
        }
        r = self.run_script("status", env_extra={"COPY_VM_NOW": str(t_start + 2)})
        self.assertEqual(r.returncode, 0, r.stderr)
        # VM finishes booting and runs for 30 minutes
        self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")] = {"status": "RUNNING"}
        r = self.run_script("budget", env_extra={"COPY_VM_NOW": str(t_start + 1800)})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("(1800s)", r.stdout)

    def test_gce_error_parsing_and_metadata_error(self):
        key = ("proj1", "us-east1-b", "copy-vm")
        self.gce.state.start_errors[key] = (
            503,
            {"error": {"code": 503, "message": "zone out of capacity", "errors": [{"reason": "ZONE_RESOURCE_POOL_EXHAUSTED"}]}},
        )
        r = self.run_script("start", env_extra={"COPY_VM_NOW": "1796601600"})
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("ZONE_RESOURCE_POOL_EXHAUSTED", r.stderr)

        # Metadata server 500
        self.gce.state.metadata_status = 500
        r = self.run_script("status")
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("metadata", r.stderr)

        # Malicious token with quotes/newline must be rejected
        self.gce.state.metadata_status = 200
        self.gce.state.metadata_body = b'{"access_token":"bad\\"token"}'
        r = self.run_script("status")
        self.assertNotEqual(r.returncode, 0)

    def test_fallback_vm_after_two_primary_failures(self):
        primary = ("proj1", "us-east1-b", "copy-vm")
        spare = ("proj1", "us-east1-c", "copy-spare")
        self.gce.state.instances[spare] = {"status": "TERMINATED"}
        self.gce.state.start_errors[primary] = [
            (503, {"error": {"code": 503, "errors": [{"reason": "ZONE_RESOURCE_POOL_EXHAUSTED"}]}}),
            (503, {"error": {"code": 503, "errors": [{"reason": "ZONE_RESOURCE_POOL_EXHAUSTED"}]}}),
        ]
        extra = {"COPY_VM_FALLBACK": "us-east1-c/copy-spare", "COPY_VM_NOW": "1796601600"}

        # First failure: does not try fallback yet
        r = self.run_script("start", env_extra=extra)
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(self.gce.state.instances[spare]["status"], "TERMINATED")

        # Second consecutive failure: falls back to spare VM and succeeds
        r = self.run_script("start", env_extra={**extra, "COPY_VM_NOW": "1796601660"})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.gce.state.instances[spare]["status"], "RUNNING")

        # Calling start again while fallback is still running must NOT also start primary
        r = self.run_script("start", env_extra={**extra, "COPY_VM_NOW": "1796601720"})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.gce.state.instances[primary]["status"], "TERMINATED")
        self.assertEqual(self.gce.state.instances[spare]["status"], "RUNNING")

        # Stop shuts down the running fallback VM too
        r = self.run_script("stop", env_extra={**extra, "COPY_VM_NOW": "1796605260"})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.gce.state.instances[spare]["status"], "TERMINATED")

        # Next primary start succeeds and resets failure count
        r = self.run_script("start", env_extra={**extra, "COPY_VM_NOW": "1796605320"})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.gce.state.instances[primary]["status"], "RUNNING")

    def test_budget_exhaustion_does_not_trigger_fallback_and_stale_lock_recovers(self):
        spare = ("proj1", "us-east1-c", "copy-spare")
        self.gce.state.instances[spare] = {"status": "TERMINATED"}
        t0 = 1709247600  # 2024-02-29 23:00:00Z (leap day!)
        self.assertEqual(self.run_script("start", env_extra={"COPY_VM_NOW": str(t0), "COPY_VM_BUDGET_HOURS": "1"}).returncode, 0)
        # Positive timezone offset (+05:30) on leap day rollover -> 2024-02-29 23:55:00Z = 2024-03-01T05:25:00+05:30
        self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")] = {
            "status": "TERMINATED",
            "lastStopTimestamp": "2024-03-01T05:25:00+05:30",
        }
        # Stale lock left behind by a dead PID should be cleared automatically
        lock_dir = self.state_dir / ".lock"
        lock_dir.mkdir(parents=True, exist_ok=True)
        (lock_dir / "pid").write_text("999999\n", encoding="utf-8")

        # At 2024-02-29 23:56:00Z only 55 min used (< 1 h) -> allowed!
        r = self.run_script("start", env_extra={"COPY_VM_NOW": str(t0 + 3360), "COPY_VM_BUDGET_HOURS": "1"})
        self.assertEqual(r.returncode, 0, r.stderr)
        # Stop 10 min later (2024-03-01 00:06:00Z): 4 min in Feb (total 59m), 6 min in Mar
        self.assertEqual(self.run_script("stop", env_extra={"COPY_VM_NOW": str(t0 + 3960), "COPY_VM_BUDGET_HOURS": "1"}).returncode, 0)

        # Exhaust budget with budget=0 and fallback configured: fallback must NOT start
        r = self.run_script(
            "start",
            env_extra={
                "COPY_VM_NOW": str(t0 + 4000),
                "COPY_VM_BUDGET_HOURS": "0",
                "COPY_VM_FALLBACK": "us-east1-c/copy-spare",
                "COPY_VM_FALLBACK_AFTER": "1",
            },
        )
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("budget-exhausted", r.stderr)
        self.assertEqual(self.gce.state.instances[spare]["status"], "TERMINATED")

    def test_enforce_stops_running_vm_once_budget_exhausted(self):
        t0 = 1796637600  # 2026-12-07 10:00:00Z
        # Start VM with 2h budget
        self.assertEqual(self.run_script("start", env_extra={"COPY_VM_NOW": str(t0)}).returncode, 0)
        # After 1h (under 2h budget): enforce exits 0 and leaves VM RUNNING
        r = self.run_script("enforce", env_extra={"COPY_VM_NOW": str(t0 + 3600)})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")]["status"], "RUNNING")

        # After 2h (at/over budget): enforce stops the running VM and exits non-zero with budget-exhausted
        r = self.run_script("enforce", env_extra={"COPY_VM_NOW": str(t0 + 7200)})
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("budget-exhausted", r.stderr)
        self.assertEqual(self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")]["status"], "TERMINATED")
        post_stops = [req for req in self.gce.state.requests if req[0] == "POST" and req[1].endswith("/stop")]
        self.assertEqual(len(post_stops), 1)

    def test_unrecorded_running_and_stopped_sessions_counted_from_timestamps(self):
        # Case 1: VM was started outside the script (or killed before writing start) 90m ago, now RUNNING
        t_now = 1796643000  # 2026-12-07 11:30:00Z
        self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")] = {
            "status": "RUNNING",
            "lastStartTimestamp": "2026-12-07T10:00:00.000Z",  # 1796637600 (5400s earlier)
        }
        r = self.run_script("status", env_extra={"COPY_VM_NOW": str(t_now)})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("(5400s)", r.stdout)

        # Stopping now closes that session cleanly
        r = self.run_script("stop", env_extra={"COPY_VM_NOW": str(t_now + 600)})
        self.assertEqual(r.returncode, 0, r.stderr)
        r = self.run_script("budget", env_extra={"COPY_VM_NOW": str(t_now + 600)})
        self.assertIn("(6000s)", r.stdout)

        # Case 2: Another session started & stopped completely outside the script (e.g. console + watchdog)
        self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")] = {
            "status": "TERMINATED",
            "lastStartTimestamp": "2026-12-07T12:00:00.000Z",  # 1796644800
            "lastStopTimestamp": "2026-12-07T12:20:00.000Z",   # 1796646000 (+1200s -> total 7200s = 2h!)
        }
        r = self.run_script("status", env_extra={"COPY_VM_NOW": str(t_now + 7200)})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("(7200s)", r.stdout)
        # Second status call must NOT double-count that same terminated session
        r = self.run_script("status", env_extra={"COPY_VM_NOW": str(t_now + 7260)})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("(7200s)", r.stdout)

    def test_since_floor_keeps_an_adopted_vms_earlier_hours_out(self):
        # A VM that ran as something else before it became the copy VM (GCE's lastStartTimestamp is days earlier): with
        # COPY_VM_SINCE only the time from the adoption counts, in status, budget and enforce alike
        t_now = 1796643000  # 2026-12-07 11:30:00Z
        self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")] = {
            "status": "RUNNING",
            "lastStartTimestamp": "2026-12-01T00:00:00.000Z",  # 6.5 days earlier: far past the 2 h budget
        }
        since = {"COPY_VM_SINCE": "2026-12-07T11:00:00Z"}   # 1796641200: 1800 s before t_now
        r = self.run_script("status", env_extra={"COPY_VM_NOW": str(t_now), **since})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("(1800s)", r.stdout)
        r = self.run_script("enforce", env_extra={"COPY_VM_NOW": str(t_now + 60), **since})
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn("(1860s)", r.stdout)
        self.assertNotIn("budget-exhausted", r.stdout + r.stderr)
        self.assertEqual(self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")]["status"], "RUNNING")
        # without the floor the same ledger counts the whole run, and enforce stops the VM
        r = self.run_script("budget", env_extra={"COPY_VM_NOW": str(t_now + 60)})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("(559860s)", r.stdout)
        r = self.run_script("enforce", env_extra={"COPY_VM_NOW": str(t_now + 120)})
        self.assertIn("budget-exhausted", r.stdout + r.stderr)
        self.assertNotEqual(self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")]["status"], "RUNNING")

    def test_since_floor_from_the_config_file_and_bad_values(self):
        conf = Path(self.tmp.name) / "copy-vm.conf"
        conf.write_text("COPY_VM_SINCE=2026-12-07T11:00:00Z\n", encoding="utf-8")
        t_now = 1796643000
        self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")] = {
            "status": "RUNNING",
            "lastStartTimestamp": "2026-12-01T00:00:00.000Z",
        }
        r = self.run_script("--config", str(conf), "status", env_extra={"COPY_VM_NOW": str(t_now)})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("(1800s)", r.stdout)
        # one wrong field per value, so each range check is exercised on its own; calendar days follow the month and leap years
        for bad in ("yesterday", "2026-12-07", "1796641200", "2026-00-01T00:00:00Z", "2026-13-01T00:00:00Z",
                    "2026-12-00T00:00:00Z", "2026-12-32T00:00:00Z", "2026-02-29T00:00:00Z", "2100-02-29T00:00:00Z",
                    "2026-04-31T00:00:00Z", "2026-12-07T24:00:00Z", "2026-12-07T00:60:00Z", "2026-12-07T00:00:60Z",
                    "2026-12-07T11:00:00Z\ngarbage", "2026-12-07T11:00:00+00:00"):
            r = self.run_script("budget", env_extra={"COPY_VM_SINCE": bad})
            self.assertEqual(r.returncode, 2, f"COPY_VM_SINCE={bad!r}: {r.stdout}{r.stderr}")
            self.assertIn("COPY_VM_SINCE", r.stderr)
        for good in ("2028-02-29T23:59:59Z", "2000-02-29T00:00:00Z", "2026-04-30T00:00:00Z", "2026-12-31T00:00:00Z"):
            r = self.run_script("budget", env_extra={"COPY_VM_SINCE": good})
            self.assertEqual(r.returncode, 0, f"COPY_VM_SINCE={good!r}: {r.stdout}{r.stderr}")

    def sigterm_start_when(self, ready, env_extra=None, after_term=None, to_group=False):
        """Run `start`, send SIGTERM (to its whole process group if to_group) once ready() is true, then call after_term(proc).

        Checks it stopped cleanly and returns seconds from SIGTERM to exit."""
        proc = subprocess.Popen(
            ["/bin/sh", str(SCRIPT), "start"],
            env=self.script_env(env_extra),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            start_new_session=True,
        )
        try:
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline and not ready() and proc.poll() is None:
                time.sleep(0.02)
            self.assertTrue(ready(), "copy_vm.sh never reached the point to interrupt")
            self.assertTrue((self.state_dir / ".lock").exists(), "lock directory was not acquired")
            t_term = time.monotonic()
            if to_group:
                os.killpg(proc.pid, signal.SIGTERM)
            else:
                proc.terminate()
            if after_term:
                after_term(proc)
            rc = proc.wait(timeout=2.0)
            elapsed = time.monotonic() - t_term
            self.assertEqual(rc, 143)
            self.assertFalse((self.state_dir / ".lock").exists(), "lock directory must be cleaned up on SIGTERM")
            # Must NOT have continued past SIGTERM to append a ledger entry or POST /start
            self.assertFalse((self.state_dir / "ledger.log").exists())
            post_starts = [req for req in self.gce.state.requests if req[0] == "POST" and req[1].endswith("/start")]
            self.assertEqual(len(post_starts), 0)
            return elapsed
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
            if proc.stdout:
                proc.stdout.close()
            if proc.stderr:
                proc.stderr.close()

    def stand_in(self, tool, args_pattern, real_first):
        """Put a stand-in `tool` first on PATH. For arguments matching the sh case pattern args_pattern it runs the real tool
        (before blocking if real_first, after otherwise), creates a marker file and blocks until the release file exists.

        Returns (env_extra, marker, release)."""
        fake_bin = Path(self.tmp.name) / "bin"
        fake_bin.mkdir(exist_ok=True)
        marker = Path(self.tmp.name) / f"{tool}_blocked"
        release = Path(self.tmp.name) / f"{tool}_release"
        real = f"/bin/{tool}"
        run_real = f'    {real} "$@" || exit\n' if real_first else ""
        fake = fake_bin / tool
        # Waits at most ~10 s for the release file, so a test that never sends it leaves no process behind
        fake.write_text(
            "#!/bin/sh\n"
            'case "$*" in\n'
            f"    {args_pattern})\n"
            f"    {run_real}"
            f'        : >"{marker}"\n'
            "        n=0\n"
            f'        while [ ! -e "{release}" ] && [ "$n" -lt 200 ]; do sleep 0.05; n=$((n + 1)); done\n'
            f"        {'exit 0' if real_first else ':'} ;;\n"
            "esac\n"
            f'exec {real} "$@"\n',
            encoding="utf-8",
        )
        fake.chmod(0o755)
        env_extra = {"PATH": f"{fake_bin}{os.pathsep}{os.environ.get('PATH', '/usr/bin:/bin')}"}
        return env_extra, marker, release

    def test_sigterm_exits_promptly_and_cleans_lock(self):
        # SIGTERM while the instance GET is in flight (held 3 s by the fake GCE) must not wait for curl
        self.gce.state.get_delay_s = 3.0
        elapsed = self.sigterm_start_when(self.gce.state.instance_get_received.is_set)
        self.assertLess(elapsed, 1.5)

    def test_sigterm_while_taking_the_lock_cleans_lock(self):
        # A stand-in rm holds the script inside acquire_lock (after mkdir, at the curl.cfg/curl.out cleanup) until SIGTERM is sent
        env_extra, marker, release = self.stand_in("rm", '"-f "*/.lock/curl.cfg*/.lock/curl.out', real_first=False)
        self.sigterm_start_when(marker.exists, env_extra=env_extra, after_term=lambda proc: release.touch())

    def test_group_sigterm_as_mkdir_takes_the_lock_cleans_lock(self):
        # A SIGTERM to the whole process group (Ctrl-C, systemd stop) after mkdir made the lock but before it exited must not
        # kill mkdir into reporting failure: the run would not know the lock is its own
        env_extra, marker, release = self.stand_in("mkdir", "*/.lock", real_first=True)
        self.sigterm_start_when(marker.exists, env_extra=env_extra, after_term=lambda proc: release.touch(), to_group=True)

    def test_group_sigterm_during_cleanup_still_removes_lock(self):
        # A second process-group SIGTERM while cleanup's rm -rf of the lock runs must not cut the cleanup short
        self.gce.state.get_delay_s = 3.0
        env_extra, marker, release = self.stand_in("rm", '"-rf "*/.lock', real_first=False)

        def second_sigterm(proc):
            deadline = time.monotonic() + 10.0
            while not marker.exists() and time.monotonic() < deadline:
                time.sleep(0.02)
            self.assertTrue(marker.exists(), "cleanup never reached rm -rf of the lock")
            os.killpg(proc.pid, signal.SIGTERM)
            release.touch()

        self.sigterm_start_when(self.gce.state.instance_get_received.is_set, env_extra=env_extra, after_term=second_sigterm)

    def test_sigterm_the_moment_the_lock_appears_never_leaves_it_behind(self):
        # TERM sent as soon as .lock exists lands while the shell still waits for its mkdir: the lock it just made must still go
        env = {
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
            "COPY_VM_PROJECT": "proj1",
            "COPY_VM_ZONE": "us-east1-b",
            "COPY_VM_INSTANCE": "copy-vm",
            "COPY_VM_CONFIG": "/nonexistent/copy-vm.conf",
        }
        left = 0
        for i in range(20):
            state_dir = Path(self.tmp.name) / f"race{i}"
            lock_dir = state_dir / ".lock"
            proc = subprocess.Popen(["/bin/sh", str(SCRIPT), "budget"], env={**env, "COPY_VM_STATE_DIR": str(state_dir)},
                                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            deadline = time.monotonic() + 10.0
            while not lock_dir.exists() and proc.poll() is None and time.monotonic() < deadline:
                pass
            if proc.poll() is None:
                proc.terminate()
            proc.wait(timeout=10)
            left += lock_dir.exists()
        self.assertEqual(left, 0, f"{left} of 20 runs left the lock behind")

    def test_ledger_prunes_old_months_without_losing_current_month(self):
        self.state_dir.mkdir(parents=True, exist_ok=True)
        ledger = self.state_dir / "ledger.log"
        # Seed 250 closed intervals from 2025 plus 1 closed interval (1800s) in Dec 2026
        old_lines = []
        base_2025 = 1735689600  # 2025-01-01 00:00:00Z
        for i in range(125):
            old_lines.append(f"{base_2025 + i * 7200} start us-east1-b/copy-vm\n")
            old_lines.append(f"{base_2025 + i * 7200 + 3600} stop us-east1-b/copy-vm\n")
        dec_t0 = 1796601600  # 2026-12-07 00:00:00Z
        old_lines.append(f"{dec_t0} start us-east1-b/copy-vm\n")
        old_lines.append(f"{dec_t0 + 1800} stop us-east1-b/copy-vm\n")
        ledger.write_text("".join(old_lines), encoding="utf-8")

        # Running start + stop triggers pruning of old closed entries while keeping Dec 2026 usage exact
        self.assertEqual(self.run_script("start", env_extra={"COPY_VM_NOW": str(dec_t0 + 3600)}).returncode, 0)
        self.assertEqual(self.run_script("stop", env_extra={"COPY_VM_NOW": str(dec_t0 + 4200)}).returncode, 0)
        kept = ledger.read_text(encoding="utf-8").strip().splitlines()
        self.assertLess(len(kept), 20)
        r = self.run_script("budget", env_extra={"COPY_VM_NOW": str(dec_t0 + 4200)})
        self.assertIn("(2400s)", r.stdout)

    def test_start_on_running_vm_over_budget_stops_it(self):
        t0 = 1796637600  # 2026-12-07 10:00:00Z
        # Start primary VM, then 2h later (at budget=2h) VM is still RUNNING and start is called again (e.g. crash-looping copy host)
        self.assertEqual(self.run_script("start", env_extra={"COPY_VM_NOW": str(t0)}).returncode, 0)
        r = self.run_script("start", env_extra={"COPY_VM_NOW": str(t0 + 7200)})
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("budget-exhausted", r.stderr)
        self.assertEqual(self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")]["status"], "TERMINATED")

        # Same for a running fallback VM over budget
        spare = ("proj1", "us-east1-c", "copy-spare")
        self.gce.state.instances[spare] = {"status": "RUNNING"}
        self.state_dir.mkdir(parents=True, exist_ok=True)
        with (self.state_dir / "ledger.log").open("a", encoding="utf-8") as f:
            f.write(f"{t0 + 7300} start us-east1-c/copy-spare\n")
        r = self.run_script(
            "start",
            env_extra={"COPY_VM_NOW": str(t0 + 7400), "COPY_VM_FALLBACK": "us-east1-c/copy-spare"},
        )
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("budget-exhausted", r.stderr)
        self.assertEqual(self.gce.state.instances[spare]["status"], "TERMINATED")

    def lock_pid_reader(self, block_when):
        """Put a stand-in cat first on PATH that logs each read of .lock/pid (one line per read) and blocks one of them until the release
        file exists: with block_when "first", the first read, after printing the pid; with "missing", the first read of a missing pid.

        Returns (env_extra, reads, blocked, release)."""
        fake_bin = Path(self.tmp.name) / "bin"
        fake_bin.mkdir(exist_ok=True)
        reads = Path(self.tmp.name) / "pid_reads"
        blocked = Path(self.tmp.name) / "pid_read_blocked"
        release = Path(self.tmp.name) / "pid_read_release"
        condition = '[ ! -e "$blocked" ]' if block_when == "first" else '[ ! -e "$blocked" ] && [ ! -e "$1" ]'
        fake = fake_bin / "cat"
        # Waits at most ~10 s for the release file, so a test that never sends it leaves no process behind
        fake.write_text(
            "#!/bin/sh\n"
            f'blocked="{blocked}"\n'
            'case "$*" in\n'
            "    */.lock/pid)\n"
            f'        echo read >>"{reads}"\n'
            f"        if {condition}; then\n"
            '            /bin/cat "$@"; rc=$?\n'
            '            : >"$blocked"\n'
            "            n=0\n"
            f'            while [ ! -e "{release}" ] && [ "$n" -lt 200 ]; do sleep 0.05; n=$((n + 1)); done\n'
            "            exit $rc\n"
            "        fi ;;\n"
            "esac\n"
            'exec /bin/cat "$@"\n',
            encoding="utf-8",
        )
        fake.chmod(0o755)
        env_extra = {"PATH": f"{fake_bin}{os.pathsep}{os.environ.get('PATH', '/usr/bin:/bin')}"}
        return env_extra, reads, blocked, release

    def reads_of(self, reads):
        return len(reads.read_text(encoding="utf-8").splitlines()) if reads.exists() else 0

    def wait_until(self, cond, timeout=10.0):
        deadline = time.monotonic() + timeout
        while not cond() and time.monotonic() < deadline:
            time.sleep(0.02)
        return cond()

    def take_lock_as(self, pid):
        """Stand in for another run that takes the state lock: a fresh .lock directory, with `pid` in it unless None. With None and a lock
        there, its pid goes in place (the directory changes as a fresh one would, with no moment without a lock for copy_vm.sh to take)."""
        lock = self.state_dir / ".lock"
        if pid is None and lock.exists():
            (lock / "pid").unlink(missing_ok=True)
            return
        if lock.exists():
            shutil.rmtree(lock)
        lock.mkdir(parents=True)
        if pid is not None:
            (lock / "pid").write_text(f"{pid}\n", encoding="utf-8")

    def test_a_run_that_judged_a_lock_stale_never_removes_a_fresh_one(self):
        # This run reads a dead holder's pid; before it acts, another run reaps that lock and takes its own. It must leave that one alone
        self.take_lock_as(999999)
        env_extra, reads, blocked, release = self.lock_pid_reader("first")
        holder = subprocess.Popen(["sleep", "60"])
        proc = subprocess.Popen(["/bin/sh", str(SCRIPT), "start"], env=self.script_env(env_extra),
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            self.assertTrue(self.wait_until(blocked.exists), "copy_vm.sh never read the lock's pid")
            self.take_lock_as(holder.pid)
            release.touch()
            seen = self.reads_of(reads)
            self.wait_until(lambda: self.reads_of(reads) >= seen + 2 or proc.poll() is not None)   # it looked at the lock again
            pid_file = self.state_dir / ".lock" / "pid"
            self.assertTrue(pid_file.exists(), "the fresh lock was removed")
            self.assertEqual(pid_file.read_text(encoding="utf-8").strip(), str(holder.pid))
            shutil.rmtree(self.state_dir / ".lock")   # the other run is done
            self.assertEqual(proc.wait(timeout=15), 0)
        finally:
            for p in (proc, holder):
                if p.poll() is None:
                    p.kill()
                    p.wait(timeout=5)

    def test_a_lock_without_its_pid_yet_is_not_stale_after_waiting_on_another(self):
        # This run waits on a live holder for a few looks; that holder is done and another run takes the lock, which has no pid for the
        # moment between its mkdir and its pid. The looks spent on the first holder must not make the fresh lock look abandoned
        holder = subprocess.Popen(["sleep", "60"])
        self.take_lock_as(holder.pid)
        env_extra, reads, blocked, release = self.lock_pid_reader("missing")
        other = subprocess.Popen(["sleep", "60"])
        proc = subprocess.Popen(["/bin/sh", str(SCRIPT), "start"], env=self.script_env(env_extra),
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            self.assertTrue(self.wait_until(lambda: self.reads_of(reads) >= 3), "copy_vm.sh never waited on the holder")
            self.take_lock_as(None)
            self.wait_until(lambda: blocked.exists() or proc.poll() is not None or not (self.state_dir / ".lock").exists())
            if (self.state_dir / ".lock").exists() and not (self.state_dir / ".lock" / "pid").exists():
                (self.state_dir / ".lock" / "pid").write_text(f"{other.pid}\n", encoding="utf-8")
            release.touch()
            seen = self.reads_of(reads)
            self.wait_until(lambda: self.reads_of(reads) >= seen + 1 or proc.poll() is not None)   # it looked at the lock again
            pid_file = self.state_dir / ".lock" / "pid"
            self.assertTrue(pid_file.exists(), "the fresh lock was removed")
            self.assertEqual(pid_file.read_text(encoding="utf-8").strip(), str(other.pid))
            shutil.rmtree(self.state_dir / ".lock")   # the other run is done
            self.assertEqual(proc.wait(timeout=15), 0)
        finally:
            for p in (proc, holder, other):
                if p.poll() is None:
                    p.kill()
                    p.wait(timeout=5)

    def test_lock_without_pid_left_by_sigkill_is_cleared(self):
        # a run killed with SIGKILL between its mkdir and its pid leaves a lock with no pid that never changes: the next run clears it
        self.take_lock_as(None)
        old = time.time() - 60
        os.utime(self.state_dir / ".lock", (old, old))
        r = self.run_script("budget")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertFalse((self.state_dir / ".lock").exists())

    def test_reap_lock_left_by_sigkill_does_not_block_recovery(self):
        # a reaper killed with SIGKILL while it held the reap lock leaves it behind with its pid: the next run clears it, then the stale lock
        self.take_lock_as(999999)
        reap = self.state_dir / ".lock.reap"
        reap.mkdir()
        (reap / "pid").write_text("999998\n", encoding="utf-8")
        r = self.run_script("budget")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertFalse((self.state_dir / ".lock").exists())
        self.assertFalse(reap.exists())

    def test_stale_curl_cfg_removed_on_next_run(self):
        lock_dir = self.state_dir / ".lock"
        lock_dir.mkdir(parents=True, exist_ok=True)
        (lock_dir / "pid").write_text("999999\n", encoding="utf-8")
        cfg_file = lock_dir / "curl.cfg"
        cfg_file.write_text('header = "Authorization: Bearer stale-secret"\n', encoding="utf-8")

        r = self.run_script("budget")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertFalse(cfg_file.exists())
        self.assertFalse(lock_dir.exists())

    def test_systemd_budget_timer_units_exist_and_run_enforce(self):
        unit_dir = REPO / "docs" / "investigacoes" / "2026-12-07" / "on-demand-copy"
        service = (unit_dir / "wotm-copy-budget.service").read_text(encoding="utf-8")
        timer = (unit_dir / "wotm-copy-budget.timer").read_text(encoding="utf-8")
        self.assertIn("copy_vm.sh enforce", service)
        self.assertIn("10min", timer)


def _free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


@unittest.skipIf(sys.platform == "win32" or not SERVER.is_file(), "needs POSIX wotm_server binary")
class WotmServerCopyWakeIntegrationTest(unittest.TestCase):
    """End-to-end check: real wotm_server --copy-wake invoking real tools/copy_vm.sh against a real local HTTP GCE server."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.gce = FakeGceServer()
        self.secret_file = Path(self.tmp.name) / "copy.secret"
        self.secret_file.write_text("0123456789abcdef0123456789abcdef\n", encoding="utf-8")
        self.state_dir = Path(self.tmp.name) / "state"
        self.diag_dir = Path(self.tmp.name) / "diag"
        self.diag_dir.mkdir()

    def tearDown(self):
        self.gce.close()
        self.tmp.cleanup()

    def test_cli_validation_rejects_bad_flag_combinations(self):
        # --copy-wake without --world
        r = subprocess.run(
            [str(SERVER), "--copy-secret-file", str(self.secret_file), "--copy-listen", "127.0.0.1:7779", "--copy-wake", str(SCRIPT)],
            capture_output=True, text=True, timeout=5,
        )
        self.assertEqual(r.returncode, 2)
        self.assertIn("--copy-wake", r.stderr)

        # --copy-wake-idle without --copy-wake
        r = subprocess.run(
            [str(SERVER), "--world", "--copy-secret-file", str(self.secret_file), "--copy-listen", "127.0.0.1:7779", "--copy-wake-idle", "5"],
            capture_output=True, text=True, timeout=5,
        )
        self.assertEqual(r.returncode, 2)
        self.assertIn("--copy-wake-idle", r.stderr)

    def test_server_never_wakes_copy_vm_on_join_and_stops_it_with_an_idle_member_in(self):
        # A VM left running (out of band) with an idle member in the world: the join wakes nothing, and the real copy_vm.sh stop
        # reaches GCE after --copy-wake-idle 1 minute anyway. Only real input in a fight wakes the VM (wotm_net_test copy_wake).
        self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")]["status"] = "RUNNING"
        port = _free_port()
        copy_port = _free_port()
        env = {
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
            "COPY_VM_PROJECT": "proj1",
            "COPY_VM_ZONE": "us-east1-b",
            "COPY_VM_INSTANCE": "copy-vm",
            "COPY_VM_BUDGET_HOURS": "75",
            "COPY_VM_STATE_DIR": str(self.state_dir),
            "COPY_VM_METADATA_URL": self.gce.metadata_url,
            "COPY_VM_COMPUTE_URL": self.gce.compute_url,
            "COPY_VM_CONFIG": "/nonexistent/copy-vm.conf",
        }
        proc = subprocess.Popen(
            [
                str(SERVER),
                "--port", str(port),
                "--world",
                "--world-wait", "300",
                "--diag-dir", str(self.diag_dir),
                "--copy-secret-file", str(self.secret_file),
                "--copy-listen", f"127.0.0.1:{copy_port}",
                "--copy-wake", str(SCRIPT),
                "--copy-wake-idle", "1",
            ],
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
        try:
            # Wait for server to listen
            deadline = time.monotonic() + 5.0
            sock = None
            while time.monotonic() < deadline:
                try:
                    sock = socket.create_connection(("127.0.0.1", port), timeout=1.0)
                    break
                except OSError:
                    time.sleep(0.05)
            self.assertIsNotNone(sock, "wotm_server did not start listening")
            with sock:
                sock.settimeout(2.0)
                f = sock.makefile("rwb", buffering=0)
                f.write(b"HELLO 5 testbuild wire=7\nLIST\n")
                hello_resp = f.readline().decode()
                self.assertTrue(hello_resp.startswith("WELCOME"), hello_resp)
                list_lines = []
                while True:
                    line = f.readline().decode().strip()
                    list_lines.append(line)
                    if line == "END":
                        break
                self.assertTrue(any(l.startswith("LOBBY WRLD") for l in list_lines), list_lines)
                # Passive LIST and a JOIN WRLD that never plays must not touch GCE
                f.write(b"JOIN WRLD Ana 3\n")
                joined = f.readline().decode()
                self.assertEqual(joined.strip(), "JOINED WRLD")
                time.sleep(1.0)
                self.assertEqual(self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")]["status"], "RUNNING")
                self.assertEqual(len(self.gce.state.requests), 0)

                # Ana stays in the world, idle: a minute after startup the real copy_vm.sh stop reaches GCE (POST /stop)
                deadline = time.monotonic() + 80.0
                while time.monotonic() < deadline:
                    if self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")]["status"] == "TERMINATED":
                        break
                    time.sleep(0.25)
                self.assertEqual(self.gce.state.instances[("proj1", "us-east1-b", "copy-vm")]["status"], "TERMINATED")
                posts = [req[1] for req in self.gce.state.requests if req[0] == "POST"]
                self.assertTrue(any(p.endswith("/stop") for p in posts), posts)
                self.assertFalse(any(p.endswith("/start") for p in posts), posts)
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
            if proc.stdout:
                proc.stdout.close()


if __name__ == "__main__":
    unittest.main()
