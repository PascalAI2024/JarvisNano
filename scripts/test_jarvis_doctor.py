"""Offline regression tests for the paired, read-only doctor command."""
from __future__ import annotations

import contextlib
import io
import json
import os
import sys
import unittest
import urllib.error
from unittest.mock import Mock, patch

from scripts import jarvis_doctor as doctor, jarvisctl


def health(verdict="ok"):
    return {
        "verdict": verdict, "voice_alive": True,
        "memory": {"largest_internal": 8192, "free_psram": 2097152},
        "ota": {"running": "ota_0", "boot": "ota_0", "state": "valid",
                "last_error": "ESP_OK", "active": False},
    }


def cockpit(t=0, fps=20):
    return {
        "uptime_ms": 10000 + 1000 * t,
        "voice": {"phase": "Listening", "privacy_paused": False, "ws_connected": True,
                  "voice_armed": True, "mood": "AWAKE", "mic_dead": False},
        "display": {"init": "ready", "space": "jarvis", "actual_fps": fps, "render_frame_us": 8000 + t,
                    "render_frames": 100 + t * 20, "flush_completions": 300 + t * 80,
                    "flush_errors": 0, "expression_active": t == 1, "expressions": True},
        "tools": {"declared": 9, "worker_ready": True, "configured": False, "show_expression": True, "tour_steps": 9},
        "power": {"percent": 82, "usb": True, "charging": True, "cpu_mhz": 240},
    }


class DoctorTests(unittest.TestCase):
    def invoke(self, *responses, args=("--json",), host="nano.invalid", token="t" * 32):
        self.opener = Mock()
        self.opener.open.side_effect = [
            io.BytesIO(json.dumps(value).encode()) if isinstance(value, dict) else value
            for value in responses
        ]
        argv = ["jarvisctl", "doctor", *args] + (["--host", host] if host else [])
        output = io.StringIO()
        with (patch.object(sys, "argv", argv), patch.dict(os.environ, {}, clear=True),
              patch.object(jarvisctl, "load_pairing_token", return_value=token) as load,
              patch.object(doctor.urllib.request, "build_opener", return_value=self.opener) as build,
              patch.object(doctor.time, "sleep") as sleep, contextlib.redirect_stdout(output)):
            status = jarvisctl.main()
        self.load, self.build, self.sleep = load, build, sleep
        text = output.getvalue()
        self.assertNotIn("nano.invalid", text)
        self.assertNotIn("private-data", text)
        self.assertNotIn("t" * 32, text)
        return status, json.loads(text) if "--json" in args else text

    def test_routes_are_paired_gets_only(self):
        status, report = self.invoke(health(), cockpit())
        self.assertEqual(status, 0)
        self.assertTrue(report["tools"]["show_expression"])
        self.assertEqual(report["tools"]["tour_steps"], 9)
        self.assertFalse(report["tools"]["configured"])
        self.assertEqual(report["verdict"], "ok")
        self.load.assert_called_once_with("http://nano.invalid")
        proxy, redirects = self.build.call_args.args
        self.assertEqual(proxy.proxies, {})
        self.assertIsNone(redirects.redirect_request())
        requests = [call.args[0] for call in self.opener.open.call_args_list]
        self.assertEqual([req.selector for req in requests], ["/api/device/health", "/api/cockpit"])
        for req in requests:
            self.assertEqual(req.get_method(), "GET")
            self.assertIsNone(req.data)
            self.assertEqual(req.get_header("X-jarvisnano-token"), "t" * 32)
            self.assertFalse(req.has_header("X-jarvisnano-control"))

    def test_render_cadence_uses_tenths_including_a_stationary_screen(self):
        first, last = cockpit(0, 2), cockpit(1, 2)
        first["display"]["render_fps_x10"] = 64
        last["display"]["render_fps_x10"] = 0
        status, report = self.invoke(health(), first, last, args=("--json", "--watch", "1"))
        self.assertEqual(status, 0)
        watch = report["watch"]
        self.assertEqual((watch["fps_source"], watch["fps_min"], watch["fps_max"]), ("render", 0, 6.4))
        self.assertEqual(report["display"]["actual_fps"], 2)
        self.assertEqual(doctor._display(cockpit())["fps_source"], "engine")
        first["display"]["render_fps_x10"] = "private-data"
        self.assertEqual(doctor._display(first)["fps"], 2)

    def test_privacy_and_probation_are_observations(self):
        h, c = health("privacy-muted"), cockpit(fps=2)
        h["ota"]["state"] = "pending-verify"
        c["voice"].update(privacy_paused=True, phase="Idle", mood="WHISPER", voice_armed=False)
        status, report = self.invoke(h, c)
        self.assertEqual(status, 0)
        self.assertEqual({f["code"] for f in report["findings"]}, {"privacy", "gateway", "updating"})
        self.assertEqual(report["voice"]["phase"], "Idle")

    def test_hardware_faults_still_surface_while_paused(self):
        h, c = health("privacy-muted"), cockpit()
        h["memory"]["largest_internal"] -= 1
        h["ota"]["last_error"] = "private-data"
        c["display"]["flush_errors"] = 2
        c["power_care"] = {"thermal_pause": True}
        status, report = self.invoke(h, c)
        self.assertEqual(status, 1)
        self.assertFalse(report["ok"])
        self.assertEqual({f["code"] for f in report["findings"] if f["level"] == "error"},
                         {"display", "memory", "ota", "thermal"})

    def test_human_and_json_never_copy_arbitrary_response_fields(self):
        h, c = health(), cockpit()
        h["ota"]["boot"] = "private-data"
        c.update(network={"ip": "private-data"}, brain={"surface_title": "private-data"})
        c["tools"].update(last_target="private-data", declared="private-data",
                          last_expression="private-data", expression_calls=True)
        c["voice"].update(phase="private-data", mic_rms="private-data")
        c["display"].update(expression_active="private-data")
        report = self.invoke(h, c)[1]
        self.assertEqual(report["voice"]["phase"], "unknown")
        self.assertEqual(report["tools"]["last_expression"], "unknown")
        self.assertIsNone(report["tools"]["expression_calls"])
        status, text = self.invoke(h, c, args=())
        self.assertEqual(status, 0)
        self.assertIn("show_expression yes", text)
        self.assertIn("8000 us/frame", text)

    def test_old_firmware_does_not_imply_voice_support(self):
        c = cockpit()
        del c["tools"]["show_expression"], c["display"]["expression_active"], c["display"]["render_frames"]
        status, report = self.invoke(health(), c, c, args=("--watch", "1", "--json"))
        self.assertEqual(status, 0)
        self.assertIsNone(report["tools"]["show_expression"])
        self.assertIsNone(report["tools"]["last_expression"])
        self.assertIsNone(report["tools"]["expression_calls"])
        self.assertIsNone(report["watch"]["expression_calls_delta"])
        self.assertIsNone(report["watch"]["frames"])
        self.assertIsNone(report["watch"]["expression_seen"])

    def test_audio_diagnostics_are_numeric_and_do_not_guess_on_old_firmware(self):
        h = health()
        self.assertIsNone(self.invoke(h, cockpit())[1]["playback"]["underruns"])
        h["playback"] = {"underruns": 8, "refill_hold_total_ms": 9754,
                         "dac_failures": "private-data", "max_gap_ms": -1}
        h["rx"] = {"drops": 0, "queue_wait_max_ms": 179, "payload": "private-data"}
        status, report = self.invoke(h, cockpit())
        self.assertEqual(status, 0)
        self.assertIsNone(report["playback"]["max_gap_ms"])
        self.assertEqual(report["rx"], {"drops": 0, "queue_wait_max_ms": 179})
        text = self.invoke(h, cockpit(), args=())[1]
        self.assertIn("8 underruns", text)
        self.assertIn("9754 ms total", text)

    def test_voice_result_is_independent_of_current_expression(self):
        for result in ("none", "accepted", "invalid", "busy", "unavailable", "stale"):
            with self.subTest(result=result):
                c = cockpit()
                c["tools"].update(last_expression=result, expression_calls=0 if result == "none" else 4)
                c["display"]["expression_active"] = result != "accepted"
                status, report = self.invoke(health(), c)
                self.assertEqual(status, 0)
                self.assertEqual(report["tools"]["last_expression"], result)
                self.assertEqual(report["tools"]["expression_calls"], c["tools"]["expression_calls"])
                self.assertEqual(report["display"]["expression_active"], result != "accepted")
                self.assertIn("last voice request " + result, self.invoke(health(), c, args=())[1])

    def test_watch_reports_latest_voice_request_even_if_animation_was_missed(self):
        first, last = cockpit(), cockpit(2)
        first["tools"].update(last_expression="busy", expression_calls=3)
        last["tools"].update(last_expression="accepted", expression_calls=4)
        status, report = self.invoke(health(), first, last, args=("--json", "--watch", "1"))
        self.assertEqual(status, 0)
        self.assertEqual(report["tools"]["last_expression"], "accepted")
        self.assertEqual(report["tools"]["expression_calls"], 4)
        self.assertEqual(report["watch"]["expression_calls_delta"], 1)
        self.assertFalse(report["watch"]["expression_seen"])

    def test_motion_uses_counter_deltas_and_monotonic_cadence(self):
        with patch.object(doctor.time, "monotonic", side_effect=[0, .25, 1, 1.5, 2]):
            status, report = self.invoke(health(), cockpit(), cockpit(1, 15), cockpit(2, 25),
                                         args=("--json", "--watch", "2"))
        self.assertEqual(status, 0)
        self.assertEqual([call.args[0] for call in self.sleep.call_args_list], [.75, .5])
        self.assertEqual([c.args[0].selector for c in self.opener.open.call_args_list],
                         ["/api/device/health"] + ["/api/cockpit"] * 3)
        motion = report["watch"]
        self.assertEqual((motion["fps_min"], motion["fps_max"], motion["fps_mean"]), (15, 25, 20))
        self.assertEqual((motion["frames"], motion["render_fps"], motion["flushes"]), (40, 20, 160))
        self.assertTrue(motion["expression_seen"])
        self.assertEqual(motion["render_us_max_sampled"], 8002)

    def test_watch_counts_active_gaps_and_handles_old_firmware_or_reset(self):
        first, last = cockpit(), cockpit(1)
        first["display"].update(motion_intervals=50, motion_slow=8)
        last["display"].update(motion_intervals=59, motion_slow=9)
        status, out = self.invoke(health(), first, last, args=("--watch", "1"))
        self.assertEqual(status, 0)
        self.assertIn("1 of 9 active frame intervals took 200 ms or more", out)
        torn = cockpit(1)
        torn["display"].update(motion_intervals=51, motion_slow=10)
        for sample in (cockpit(1), cockpit(-1), torn):
            if sample["uptime_ms"] < first["uptime_ms"]:
                sample["display"].update(last["display"])
            _, out = self.invoke(health(), first, sample, args=("--json", "--watch", "1"))
            self.assertIsNone(out["watch"]["motion_intervals"])
            self.assertIsNone(out["watch"]["motion_slow"])

    def test_update_power_notice_matches_ship_threshold(self):
        for percent, usb, warn in [(29, False, True), (30, False, False), (17, True, False)]:
            c = cockpit()
            c["power"].update(percent=percent, usb=usb)
            status, report = self.invoke(health(), c)
            self.assertEqual(status, 0)
            self.assertEqual(any(f["code"] == "battery" for f in report["findings"]), warn)

    def test_sync_reports_new_misses_only_during_watch(self):
        for waits, misses, warn in ((0, 0, False), (3, 3, True), (20, 1, False)):
            first, last = cockpit(), cockpit(2)
            first["display"].update(te_waits=8, te_timeouts=8, te_sync=True)
            last["display"].update(te_waits=8 + waits, te_timeouts=8 + misses, te_sync=True)
            status, report = self.invoke(health(), first, last, args=("--json", "--watch", "1"))
            self.assertEqual(status, 0)
            self.assertEqual(report["watch"]["te_waits"], waits)
            self.assertEqual(report["watch"]["te_timeouts"], misses)
            self.assertEqual(any(f["code"] == "sync" for f in report["findings"]), warn)

    def test_no_invented_progress_after_reboot(self):
        first, last = cockpit(2), cockpit()
        first["tools"].update(last_expression="accepted", expression_calls=1)
        last["tools"].update(last_expression="none", expression_calls=0)
        status, report = self.invoke(health(), first, last, args=("--json", "--watch", "1"))
        self.assertEqual(status, 1)
        self.assertTrue(report["watch"]["uptime_reset"])
        self.assertIsNone(report["watch"]["frames"])
        self.assertIsNone(report["watch"]["expression_calls_delta"])

    def test_new_panel_errors_change_exit_code(self):
        second = cockpit(1)
        second["display"]["flush_errors"] = 1
        status, report = self.invoke(health(), cockpit(), second, args=("--json", "--watch", "1"))
        self.assertEqual(status, 1)
        self.assertEqual(report["watch"]["flush_errors"], 1)

    def test_invalid_target_and_range_never_load_a_token(self):
        for host in ("", "private-data@nano.invalid", "nano.invalid/path", "ftp://nano.invalid"):
            self.assertEqual(self.invoke(host=host)[0], 2)
            self.load.assert_not_called()
        for seconds in ("0", "61", "-1", "private-data"):
            self.assertEqual(self.invoke(args=("--watch", seconds, "--json"))[0], 2)
            self.load.assert_not_called()

    def test_no_unauthenticated_probe_or_repair(self):
        self.assertEqual(self.invoke(token=None)[0], 3)
        self.opener.open.assert_not_called()
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            self.invoke(args=("--repair",))
        self.opener.open.assert_not_called()

    def test_errors_are_sanitized(self):
        for code in (401, 403, 302, 500):
            error = urllib.error.HTTPError("private-data", code, "private-data", {}, None)
            self.assertEqual(self.invoke(error)[0], 3 if code in (401, 403) else 1)
        for value in (OSError("private-data"), io.BytesIO(b"private-data"), {}, {"ota": []}):
            status, report = self.invoke(value, cockpit())
            self.assertEqual(status, 1)
            self.assertEqual(report["verdict"], "error")


if __name__ == "__main__":
    unittest.main()
