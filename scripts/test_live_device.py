"""Offline Gemini diagnostics. No pairing lookup or network access."""
import contextlib
import importlib.util
import io
from pathlib import Path
import sys
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location("live_device", Path(__file__).with_name("live-device.py"))
live = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = live
spec.loader.exec_module(live)


def status(phase="LISTENING", chunks=44, **fields):
    return 200, "", dict(phase=phase, audio_chunks=chunks, privacy_paused=False) | fields


class GeminiCycleTest(unittest.TestCase):
    def cycle(self, *reads, text="Hello", wait="0"):
        self.output = io.StringIO()
        args = live.build_parser().parse_args([
            "gemini-cycle", "--host", "device.invalid", "--text", text,
            "--start-timeout", wait, "--turn-wait", wait, "--stop-timeout", wait,
        ])
        with patch.object(live, "Device") as device, \
                patch.object(live, "collect_snapshot", return_value={}), \
                patch.object(live.time, "sleep"), \
                contextlib.redirect_stdout(self.output):
            device.return_value.get.side_effect = reads
            device.return_value.post.return_value = (200, "", {"ok": True})
            result = live.command_gemini_cycle(args)
            self.posts = [c.args[0] for c in device.return_value.post.call_args_list]
        return result

    def test_private_blocked_malformed_and_busy_never_write(self):
        self.assertEqual(1, self.cycle(status("IDLE", privacy_paused=True)))
        self.assertIn("centre of the glass for one second", self.output.getvalue())
        self.assertEqual([], self.posts)
        for read in [(403, "", {}), (200, "", {"phase": "IDLE"}), status("SPEAKING"),
                     status(playback_pending=True), status(ws_connected=False), status(chunks=None)]:
            self.assertEqual(1, self.cycle(read))
            self.assertEqual([], self.posts)

    def test_live_session_reused_without_disarming(self):
        self.assertEqual(0, self.cycle(status(), status(chunks=45)))
        self.assertEqual(["/api/debug/say?text=Hello"], self.posts)
        self.assertEqual(0, self.cycle(status(), text=""))
        self.assertEqual([], self.posts)

    def test_waits_for_prior_turn_before_baseline_and_drain_after_reply(self):
        self.assertEqual(0, self.cycle(
            status("SPEAKING"), status(chunks=50), status("THINKING", chunks=50),
            status("SPEAKING", chunks=51), status(chunks=52, playback_pending=True),
            status(chunks=52), wait="5"))
        self.assertIn("new_chunks=1", self.output.getvalue())
        self.assertEqual(["/api/debug/say?text=Hello"], self.posts)

    def test_stale_reset_privacy_change_and_unfinished_turn_fail(self):
        for read in [status(), status(chunks=1), status(chunks=45, privacy_paused=True),
                     status("SPEAKING", chunks=45), (403, "", {})]:
            self.assertEqual(1, self.cycle(status(), read))
            self.assertEqual(["/api/debug/say?text=Hello"], self.posts)

    def test_idle_resume_requires_new_listening_snapshot(self):
        self.assertEqual(1, self.cycle(status("IDLE"), status("CONNECTING")))
        self.assertEqual(["/api/voice/control?armed=1"], self.posts)
        self.assertEqual(0, self.cycle(status("IDLE"), status(chunks=47), status(chunks=48)))
        self.assertEqual(["/api/voice/control?armed=1", "/api/debug/say?text=Hello"], self.posts)


if __name__ == "__main__":
    unittest.main()
