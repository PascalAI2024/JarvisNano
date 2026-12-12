"""Read-only paired diagnostics for jarvisctl. Never print raw device replies."""
from __future__ import annotations

import argparse
import http.client
import json
import time
import urllib.error
import urllib.parse
import urllib.request

OTA_MIN_BATTERY = 30


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None  # Keep the pairing token on its original host.


def _reader(base, token):
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), _NoRedirect())

    def read(path):
        req = urllib.request.Request(base + path, headers={
            "X-JarvisNano-Token": token, "Accept": "application/json",
        }, method="GET")
        with opener.open(req, timeout=4) as response:
            raw = response.read(65537)
        if len(raw) > 65536:
            raise ValueError
        data = json.loads(raw)
        if not isinstance(data, dict):
            raise ValueError
        return data

    return read


def _number(value):
    return value if type(value) is int and 0 <= value <= 0xFFFFFFFF else None


def _enum(value, choices):
    return value if value in choices.split() else "unknown"


def _fields(source, numbers="", flags=""):
    # Project only named counters and flags. The surrounding cockpit includes
    # network addresses, messages, tool targets, and other private material.
    if not isinstance(source, dict):
        raise ValueError
    result = {k: _number(source.get(k)) for k in numbers.split()}
    for key in flags.split():
        result[key] = source.get(key) if type(source.get(key)) is bool else None
    return result


def _display(cockpit):
    raw = cockpit["display"]
    data = _fields(raw, "actual_fps render_fps_x10 render_frame_us render_frames flush_completions "
                   "flush_errors te_waits te_timeouts motion_intervals motion_slow",
                   "expressions expression_active aquarium_visible te_sync")
    data["init"] = _enum(raw.get("init"), "starting ready failed stopped")
    data["space"] = _enum(raw.get("space"), "jarvis watch weather status desk activity")
    data["view"] = _enum(raw.get("view", data["space"]),
                         "jarvis watch weather status desk activity apps apps2 apps3 reef controls details")
    if data["actual_fps"] is None or data["flush_errors"] is None:
        raise ValueError
    tenths = data["render_fps_x10"]
    data["fps_source"] = "render" if tenths is not None else "engine"
    data["fps"] = tenths / 10 if tenths is not None else data["actual_fps"]
    return data


def _tools(cockpit):
    raw = cockpit["tools"]
    tools = _fields(raw, "declared failed tour_steps expression_calls", "worker_ready configured show_expression")
    result = raw.get("last_expression")
    tools["last_expression"] = (None if result is None else
                                _enum(result, "none accepted invalid busy unavailable stale"))
    return tools


def _snapshot(health, cockpit):
    ota = _fields(health["ota"], "received total", "active")
    ota["state"] = _enum(health["ota"].get("state"), "new pending-verify valid invalid aborted undefined")
    for key in ("running", "boot"):
        ota[key] = _enum(health["ota"].get(key), "ota_0 ota_1 factory")
    ota["last_failed"] = health["ota"].get("last_error") not in (None, "ESP_OK")
    voice = _fields(cockpit["voice"], flags="privacy_paused voice_armed ws_connected mic_dead")
    voice.update(_fields(health, flags="voice_alive flip_muted operator"))
    voice["phase"] = _enum(cockpit["voice"].get("phase"), "Idle Connecting Handshaking Listening "
                           "Thinking Speaking Asking Draining Reconnecting Backoff Fatal")
    power = _fields(cockpit["power"], "percent mv chip_c cpu_mhz", "charging usb")
    power.update(_fields(cockpit.get("power_care", {}), flags="holding thermal_pause thermal_throttle"))
    power["mood"] = _enum(cockpit["voice"].get("mood"), "AWAKE AMBIENT WHISPER DREAM")
    memory = _fields(health["memory"], "largest_internal free_psram")
    if None in memory.values():
        raise ValueError
    return {
        "command": "doctor", "uptime_ms": _number(cockpit.get("uptime_ms")),
        "health": _enum(health["verdict"], "ok privacy-muted operator-active session-dead "
                        "uplink-dropping memory-critical display-fault audio-fault tool-fault"),
        "ota": ota, "display": _display(cockpit), "memory": memory, "voice": voice,
        "tools": _tools(cockpit),
        "playback": _fields(health.get("playback", {}),
                            "replies underruns max_gap_ms refill_holds refill_hold_total_ms "
                            "refill_hold_max_ms feeder_stall_max_ms dac_failures"),
        "rx": _fields(health.get("rx", {}), "drops queue_wait_max_ms"),
        "power": power,
    }


def _watch(read, first, seconds, started):
    # Space request starts at least one second apart, even after a slow response.
    last = started
    samples = [first["display"]]
    calls = [first["tools"]["expression_calls"]]
    times = [first["uptime_ms"]]
    for _ in range(seconds):
        time.sleep(max(0, 1 - (time.monotonic() - last)))
        last = time.monotonic()
        cockpit = read("/api/cockpit")
        samples.append(_display(cockpit))
        # The most recent voice result outlives the visible animation. Include
        # calls made while the operator was watching, even between samples.
        first["tools"] = _tools(cockpit)
        calls.append(first["tools"]["expression_calls"])
        times.append(_number(cockpit.get("uptime_ms")))
        if last - started >= seconds:
            break

    def delta(values):
        if reset or None in values or any(b < a for a, b in zip(values, values[1:])):
            return None
        return values[-1] - values[0]

    reset = None not in times and any(b < a for a, b in zip(times, times[1:]))
    elapsed = (times[-1] - times[0]) if None not in times and not reset else None
    frames = delta([s["render_frames"] for s in samples])
    # Do not mix engine calls with frame starts, even across a reboot.
    measured = all(s["render_fps_x10"] is not None for s in samples)
    fps = [s["fps" if measured else "actual_fps"] for s in samples]
    intervals = delta([s["motion_intervals"] for s in samples])
    slow = delta([s["motion_slow"] for s in samples])
    # The two device counters can be sampled on opposite sides of a frame.
    if intervals is None or slow is None or slow > intervals:
        intervals = slow = None
    return {
        "samples": len(samples), "elapsed_ms": elapsed, "uptime_reset": reset,
        "fps_source": "render" if measured else "engine",
        "fps_min": min(fps), "fps_max": max(fps), "fps_mean": round(sum(fps) / len(fps), 2),
        "render_us_max_sampled": max((s["render_frame_us"] for s in samples
                                      if s["render_frame_us"] is not None), default=None),
        "frames": frames, "render_fps": round(1000 * frames / elapsed, 2)
        if frames is not None and elapsed else None,
        "flushes": delta([s["flush_completions"] for s in samples]),
        "flush_errors": delta([s["flush_errors"] for s in samples]),
        "te_waits": delta([s["te_waits"] for s in samples]),
        "te_timeouts": delta([s["te_timeouts"] for s in samples]),
        "motion_intervals": intervals, "motion_slow": slow,
        "expression_calls_delta": delta(calls),
        "expression_seen": any(s["expression_active"] for s in samples)
        if any(s["expression_active"] is not None for s in samples) else None,
    }


def _assess(report):
    findings = []

    def add(code, action, level="error"):
        findings.append({"level": level, "code": code, "action": action})

    health, memory, ota = report["health"], report["memory"], report["ota"]
    voice, tools, power = report["voice"], report["tools"], report["power"]
    display, watch = report["display"], report.get("watch", {})
    if health == "privacy-muted" or voice["privacy_paused"] or voice["flip_muted"]:
        add("privacy", "Voice is paused. Leave privacy on unless you want to listen.", "info")
    if health == "operator-active" or voice["operator"]:
        add("operator", "An operator owns this session. Check voice again after release.", "info")
    if health == "session-dead" or voice["voice_alive"] is False:
        add("session", "Check Wi-Fi and Gemini setup, then recheck the voice session.")
    if health == "uplink-dropping":
        add("uplink", "Voice packets are dropping. Check Wi-Fi signal and congestion.")
    if health == "audio-fault" or voice["mic_dead"]:
        add("audio", "Check microphone and speaker diagnostics before retrying voice.")
    if health == "tool-fault":
        add("tool", "The last tool failed. Check its configuration and permissions.")
    if health == "unknown":
        add("health", "Unrecognised health verdict. Check firmware and CLI versions.")
    if tools["worker_ready"] is False:
        add("worker", "Tool worker offline. Recheck after startup before testing voice tools.", "info")
    if tools["configured"] is False:
        add("gateway", "Gateway unavailable. Local tools are reported separately.", "info")
    if tools["show_expression"] is not True:
        add("expression", "Voice expression tool absent or unreported. Check firmware and session setup.", "info")
    if health == "memory-critical" or memory["largest_internal"] < 8192 or memory["free_psram"] < 2097152:
        add("memory", "Low contiguous internal RAM or PSRAM. Check tasks before starting another session.")
    if ota["active"] or ota["state"] in ("pending-verify", "new"):
        add("updating", "Keep power connected until the update and boot checks finish.", "info")
    elif ota["state"] in ("invalid", "aborted") or ota["last_failed"]:
        add("ota", "Check the failed update and firmware image before retrying.")
    if power["thermal_pause"] or power["thermal_throttle"]:
        add("thermal", "Let the device cool before charging or running a demanding demo.")
    if power["percent"] is not None and 0 <= power["percent"] < OTA_MIN_BATTERY and power["usb"] is False:
        add("battery", f"Connect USB power or charge to {OTA_MIN_BATTERY}% before updating.", "info")
    if (health == "display-fault" or display["init"] == "failed"
            or display["flush_errors"] or watch.get("flush_errors")):
        add("display", "Check panel flush errors and repeat the watch on an awake, moving screen.")
    if ((watch.get("te_waits") or 0) >= 3 and watch["te_timeouts"] == watch["te_waits"]
            and display["te_sync"]):
        add("sync", "Every panel sync wait timed out. Repeat during motion with the screen lit.", "info")
    if watch.get("uptime_reset"):
        add("reset", "Uptime went backwards. Repeat after startup for clean motion counters.")
    elif watch.get("frames") == 0 or watch.get("flushes") == 0:
        add("still", "No frame or flush progress. Wake the screen and repeat during motion.", "info")
    report["findings"] = findings
    report["ok"] = not any(item["level"] == "error" for item in findings)
    report["verdict"] = "ok" if report["ok"] else "attention"


def _print(report):
    def show(value):
        return "?" if value is None else "yes" if value is True else "no" if value is False else value

    def line(label, key, template):
        print(f"{label:9}" + template.format(**{k: show(v) for k, v in report[key].items()}))

    print(f"Nano     {report['verdict'].upper()}  /  {report['health']}")
    line("OTA", "ota", "{running}  {state}  active {active}  next boot {boot}")
    line("Display", "display", "{view}  {fps} {fps_source} fps  {render_frame_us} us/frame  "
         "{flush_completions} flushes  {flush_errors} errors  expression active {expression_active}")
    line("Memory", "memory", "{largest_internal} B largest internal block  {free_psram} B PSRAM free")
    line("Voice", "voice", "{phase}  armed {voice_armed}  privacy {privacy_paused}  connected {ws_connected}")
    line("Playback", "playback", "{underruns} underruns  {max_gap_ms} ms max gap  "
         "{refill_holds} refill waits ({refill_hold_total_ms} ms total)  {dac_failures} DAC errors")
    line("Receive", "rx", "{drops} drops  {queue_wait_max_ms} ms max queue wait")
    line("Tools", "tools", "{declared} declared  worker {worker_ready}  gateway {configured}  "
         "show_expression {show_expression}  tour steps {tour_steps}")
    line("Voice FX", "tools", "{expression_calls} expression calls  last voice request {last_expression}")
    line("Power", "power", "{percent}%  USB {usb}  charging {charging}  {cpu_mhz} MHz  {mood}")
    if "watch" in report:
        line("Motion", "watch", "{samples} samples  {fps_min}-{fps_max} {fps_source} fps (mean {fps_mean})  "
             "{frames} frames ({render_fps} fps)  {render_us_max_sampled} us max sampled average  "
             "{flushes} flushes  {flush_errors} new errors  expression seen {expression_seen}  "
             "new voice expression calls {expression_calls_delta}")
        if report["watch"]["motion_intervals"] and report["watch"]["motion_slow"] is not None:
            line("Pacing", "watch", "{motion_slow} of {motion_intervals} active frame intervals took 200 ms or more")
        if report["watch"]["te_waits"] is not None:
            line("Sync", "watch", "{te_waits} panel waits  {te_timeouts} timeouts during watch")
    for item in report["findings"]:
        print(f"  {item['level'].upper()}  {item['action']}")


def run(argv, base, load_token):
    parser = argparse.ArgumentParser(prog="jarvisctl doctor", allow_abbrev=False,
                                     description="Read paired health and cockpit counters without changes.")
    parser.add_argument("--watch", metavar="SECONDS", help="sample motion at most once/s, 1-60")
    parser.add_argument("--json", action="store_true", help="print one privacy-filtered JSON report")
    args = parser.parse_args(argv)

    def fail(status, message):
        print(json.dumps({"command": "doctor", "ok": False, "verdict": "error",
                          "error": message}) if args.json else message)
        return status

    if args.watch is not None:
        if not (args.watch.isdecimal() and len(args.watch) <= 2 and 1 <= int(args.watch) <= 60):
            return fail(2, "Use --watch with 1 to 60 seconds.")
        args.watch = int(args.watch)
    try:
        url = urllib.parse.urlsplit(base)
        if (url.scheme not in ("http", "https") or not url.hostname or url.port == 0
                or url.username is not None or url.path or url.query or url.fragment
                or any(c.isspace() or c in "\\?#" for c in base)):
            raise ValueError
    except ValueError:
        return fail(2, "Set --host or JARVIS_DEVICE_HOST to the Nano address on trusted Wi-Fi.")
    pairing = "Pair this host with the Nano using jarvis-desk.py pair before running doctor."
    try:
        token = load_token(base)
        if not token:
            return fail(3, pairing)
        read = _reader(base, token)
        health = read("/api/device/health")
        started = time.monotonic()
        report = _snapshot(health, read("/api/cockpit"))
        if args.watch:
            report["watch"] = _watch(read, report, args.watch, started)
        _assess(report)
    except urllib.error.HTTPError as exc:
        exc.close()
        if exc.code in (401, 403):
            return fail(3, pairing)
        return fail(1, f"HTTP {exc.code}. Check the Nano address and firmware version.")
    except (OSError, http.client.HTTPException):
        return fail(1, "Nano unavailable. Check Wi-Fi, power and the host address.")
    except (KeyError, ValueError, TypeError, RecursionError):
        return fail(1, "Incomplete diagnostics. Check firmware compatibility and retry.")
    if args.json:
        print(json.dumps(report))
    else:
        _print(report)
    return 0 if report["ok"] else 1
