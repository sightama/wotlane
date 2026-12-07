#!/usr/bin/env python3
# ABOUTME: Unit tests for tools/copy_vm.sh using a real local HTTP server for the GCE metadata and Compute Engine REST APIs.
# ABOUTME: Covers auth headers, start/stop/status transitions, monthly hours budget, month rollovers, GCE error parsing and fallback VMs.
import http.server
import json
import os
import socketserver
import subprocess
import tempfile
import threading
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
SCRIPT = REPO / "tools" / "copy_vm.sh"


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

    def run_script(self, *args, env_extra=None, clear_defaults=False):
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
        return subprocess.run(
            ["/bin/sh", str(SCRIPT), *args],
            env=env,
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


if __name__ == "__main__":
    unittest.main()
