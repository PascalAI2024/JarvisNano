"""Offline checks for voice commands. An HTTP acceptance is not a state change."""
import io
import json
import unittest
from contextlib import redirect_stderr, redirect_stdout
from urllib.parse import parse_qs, urlsplit
from unittest.mock import patch

from scripts import jarvisctl as ctl


LIVE = dict(phase="Listening", privacy_paused=False, voice_armed=True, ws_connected=True,
            voice_task_alive=True, capturing=True, playback_pending=False, terminal_pending=False, activity_open=False,
            audio_chunks=22, turn_complete=4, generation_complete=4, last_said="private reply")
IDLE = dict(LIVE, phase="Idle", voice_armed=False, ws_connected=False, capturing=False)
MUTED = dict(IDLE, privacy_paused=True)
CONTROL = "/api/voice/control"
SAY = "/api/debug/say"
TEXT = "Hello & welcome?"


class VoiceTests(unittest.TestCase):
    def invoke(self, command, initial, *after_post):
        states = iter(after_post)
        state = initial
        self.posts = []
        output = io.StringIO()

        def respond(request, **kwargs):
            nonlocal state
            url = urlsplit(request.full_url)
            if request.get_method() == "GET":
                self.assertEqual(url.path, "/api/gemini/live")
                if self.posts:
                    state = next(states, state)
                status, payload = 200, state
            else:
                self.assertEqual(request.get_method(), "POST")
                self.assertIn(url.path, (CONTROL, SAY))
                self.posts.append((url.path, parse_qs(url.query)))
                if url.path == CONTROL:
                    status, payload = 202, {"ok": True, "queued": True}
                else:
                    status, payload = 200, {"ok": True}
            response = io.BytesIO(json.dumps(payload).encode())
            response.status, response.headers = status, {}
            return response

        with (patch.object(ctl, "host", return_value="nano.invalid"),
              patch.object(ctl, "pairing_token", return_value="t" * 32),
              patch.object(ctl.urllib.request, "urlopen", side_effect=respond),
              patch.object(ctl.subprocess, "run", side_effect=AssertionError("unexpected subprocess")),
              patch.object(ctl, "time") as clock, redirect_stdout(output), redirect_stderr(output)):
            clock.monotonic.side_effect = iter(range(500))
            result = command(TEXT) if command is ctl.cmd_say else command()
        self.assertNotIn(TEXT, output.getvalue())
        self.assertNotIn(LIVE["last_said"], output.getvalue())
        return result, output.getvalue()

    def test_accepted_resume_blocked_by_physical_privacy(self):
        code, text = self.invoke(ctl.cmd_listen, IDLE, MUTED)
        self.assertEqual(code, 1)
        self.assertRegex(text.lower(), "privacy|muted|unmute")
        self.assertEqual(self.posts, [(CONTROL, {"resume": ["1"]})])

    def test_say_never_queues_on_idle_muted_or_busy_session(self):
        for state in (IDLE, MUTED, dict(LIVE, privacy_paused=True), dict(LIVE, activity_open=True),
                      dict(LIVE, playback_pending=True), dict(LIVE, terminal_pending=True)):
            with self.subTest(state=state):
                code, _ = self.invoke(ctl.cmd_say, state)
                self.assertEqual(code, 1)
                self.assertEqual(self.posts, [])

    def test_listen_waits_for_capture(self):
        code, _ = self.invoke(ctl.cmd_listen, IDLE, dict(LIVE, capturing=False))
        self.assertEqual(code, 1)
        code, _ = self.invoke(ctl.cmd_listen, IDLE, IDLE, LIVE)
        self.assertEqual(code, 0)
        self.assertEqual(self.posts, [(CONTROL, {"resume": ["1"]})])

    def test_privacy_already_on_or_unknown_never_attempts_resume(self):
        for state in (MUTED, dict(LIVE, privacy_paused=None)):
            code, _ = self.invoke(ctl.cmd_listen, state)
            self.assertEqual(code, 1)
            self.assertEqual(self.posts, [])

    def test_say_requires_a_reliable_audio_baseline(self):
        for chunks in (None, True, -1):
            code, _ = self.invoke(ctl.cmd_say, dict(LIVE, audio_chunks=chunks))
            self.assertEqual(code, 1)
            self.assertEqual(self.posts, [])

    def test_mute_requires_confirmed_privacy(self):
        code, _ = self.invoke(ctl.cmd_mute, LIVE, dict(MUTED, capturing=True))
        self.assertEqual(code, 1)
        self.assertEqual(self.posts, [(CONTROL, {"armed": ["0"]})])
        code, _ = self.invoke(ctl.cmd_mute, LIVE, LIVE, MUTED)
        self.assertEqual(code, 0)
        self.assertEqual(self.posts, [(CONTROL, {"armed": ["0"]})])

    def test_listen_does_not_restart_open_session(self):
        code, _ = self.invoke(ctl.cmd_listen, LIVE)
        self.assertEqual(code, 0)
        self.assertEqual(self.posts, [])

    def test_previous_turn_is_not_a_reply(self):
        code, text = self.invoke(ctl.cmd_say, LIVE, dict(LIVE, turn_complete=5))
        self.assertEqual(code, 1)
        self.assertNotIn("turn complete", text.lower())
        self.assertEqual(self.posts, [(SAY, {"text": [TEXT]})])

    def test_new_turn_without_rearming_or_muting(self):
        reply = dict(LIVE, audio_chunks=24, turn_complete=5, generation_complete=5)
        code, _ = self.invoke(ctl.cmd_say, LIVE, LIVE, reply)
        self.assertEqual(code, 0)
        self.assertEqual(self.posts, [(SAY, {"text": [TEXT]})])


if __name__ == "__main__":
    unittest.main()
