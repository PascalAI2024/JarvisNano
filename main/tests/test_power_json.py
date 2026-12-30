#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compile the production power JSON: null when the chip is unavailable, and
byte-for-byte what it was before when it answers.

--http / --tools run other copies of the two sources; --print shows the output.
"""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from test_companion_main import function

# The power parts exactly as the handlers printed them before the unavailable state.
BEFORE = {
    0: (
        '"battery":{"available":true,"present":true,"charging":true,"usb_present":true,"p'
        'ercent":74,"millivolts":4020,"sample_seq":9,"age_ms":120},"pmic_die_c":41,"vbus_'
        'mv":5010,"vsys_mv":4400,"pmic_i2c_err":3,"imu_i2c_err":0,"power_care":{"enabled"'
        ':true,"holding":true,"thermal_throttle":true,"thermal_pause":false,"cv_mv":4000,'
        '"icc_ma":400},"battery_analytics":{"rate_valid":true,"rate_pct_hr":-12.5,"mv_per'
        '_hr":-40,"eta_empty_min":-1,"eta_full_min":33,"sag_mv":12,"chip_c_max":50,"pmic_'
        'c_max":42,"time_on_bat_s":70,"time_on_usb_s":4000000000}}',
        '"power":{"percent":74,"mv":4020,"charging":true,"usb":true,"chip_c":52,"cpu_mhz"'
        ':240},"power_care":{"enabled":true,"holding":true,"eta_min":33,"rate_pct_hr":-12'
        '.5,"pmic_die_c":41,"thermal_throttle":true,"thermal_pause":false}',
        '{"battery_pct":74,"charging":true,"usb":true,"care_enabled":true,"care_holding":'
        'true,"pmic_die_c":41,"eta_min":33,"rate_pct_hr":-12.5',
    ),
    1: (
        '"battery":{"available":false,"present":false,"charging":false,"usb_present":fals'
        'e,"percent":-1,"millivolts":0,"sample_seq":0,"age_ms":0},"pmic_die_c":null,"vbus'
        '_mv":0,"vsys_mv":0,"pmic_i2c_err":3,"imu_i2c_err":0,"power_care":{"enabled":true'
        ',"holding":false,"thermal_throttle":false,"thermal_pause":false,"cv_mv":4000,"ic'
        'c_ma":400},"battery_analytics":{"rate_valid":false,"rate_pct_hr":0.0,"mv_per_hr"'
        ':0,"eta_empty_min":-1,"eta_full_min":-1,"sag_mv":0,"chip_c_max":-128,"pmic_c_max'
        '":-128,"time_on_bat_s":0,"time_on_usb_s":0}}',
        '"power":{"percent":-1,"mv":0,"charging":false,"usb":false,"chip_c":52,"cpu_mhz":'
        '240},"power_care":{"enabled":true,"holding":false,"eta_min":-1,"rate_pct_hr":0.0'
        ',"pmic_die_c":-128,"thermal_throttle":false,"thermal_pause":false}',
        '{"battery_pct":-1,"charging":false,"usb":false,"care_enabled":true,"care_holding'
        '":false,"pmic_die_c":null,"eta_min":-1,"rate_pct_hr":0.0',
    ),
}
NULLS = {
    "sensors": {
        "battery": ("present", "charging", "usb_present", "millivolts"),
        "": ("vbus_mv", "vsys_mv", "pmic_die_c"),
        "power_care": ("enabled", "holding", "thermal_throttle", "thermal_pause",
                       "cv_mv", "icc_ma"),
        "battery_analytics": ("rate_pct_hr", "mv_per_hr", "sag_mv", "time_on_bat_s",
                              "time_on_usb_s"),
    },
    "cockpit": {
        "power": ("mv", "charging", "usb"),
        "power_care": ("enabled", "holding", "rate_pct_hr", "thermal_throttle",
                       "thermal_pause"),
    },
    "device_status": {
        "": ("charging", "usb", "care_enabled", "care_holding", "rate_pct_hr",
             "pmic_die_c"),
    },
}


def between(source, start, end, keep_end):
    a = source.index(start)
    b = source.index(end, a)
    return source[a:b + (len(end) if keep_end else 0)]


def build(root, out, http, tools):
    http = http.read_text(encoding="utf-8")
    tools = tools.read_text(encoding="utf-8")
    sensors = function(http, "static esp_err_t sensors_handler(")
    if "static const char *power_num(" in http:
        sensors = "\n".join([function(http, "static const char *power_bool("),
                             function(http, "static const char *power_num("), sensors])
    cockpit = between(http, "            uint8_t spec[16] = {0};\n", "(unsigned)spec[15]);", True)
    status = between(tools, "        jr_power_t bat = {0};\n"
                            "        const bool have_bat = jr_power_read(&bat) == ESP_OK "
                            "&& bat.present;\n        jr_net_status_t net",
                     "\n    } else if (start_focus)", False)
    text = (root / "main/tests/test_power_json.c.in").read_text()
    for key, value in (("__SENSORS__", sensors), ("__COCKPIT__", cockpit),
                       ("__DEVICE_STATUS__", status)):
        text = text.replace(key, value)
    source, binary = out / "power_json.c", out / "power_json"
    source.write_text(text)
    command = [shutil.which("cc") or shutil.which("gcc"), "-std=c11", "-Wall", "-Wextra",
               "-Werror", "-Wno-unused-function", str(source), "-lm"]
    for include in ("components/jr_power/include", "components/jr_probe/include",
                    "components/jr_imu/include", "components/jr_display/tests/probe/stubs"):
        command += ["-I", str(root / include)]
    subprocess.run(command + ["-o", str(binary)], check=True)
    return binary


def main():
    root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--http", type=Path, default=root / "main/http_routes.c")
    parser.add_argument("--tools", type=Path, default=root / "main/device_tools.c")
    parser.add_argument("--print", action="store_true")
    args = parser.parse_args()
    checks = failures = 0

    def check(ok, what):
        nonlocal checks, failures
        checks += 1
        if not ok:
            failures += 1
            print("FAIL " + what)

    with tempfile.TemporaryDirectory(prefix="jr-power-json-") as scratch:
        binary = build(root, Path(scratch), args.http, args.tools)
        docs = {}
        for mode in (0, 1, 2):
            raw = subprocess.run([str(binary), str(mode)], check=True,
                                 capture_output=True).stdout
            if args.print:
                print(f"mode {mode}\n{raw.decode()}")
            for name, line, part in zip(NULLS, raw.decode().splitlines(), BEFORE.get(mode, ())):
                check(part in line, f"mode {mode}: {name} differs from before")
            docs[mode] = dict(zip(NULLS, map(json.loads, raw.decode().splitlines())))
    for name, groups in NULLS.items():
        for group, keys in groups.items():
            for key in keys:
                path = f"{name}.{group + '.' if group else ''}{key}"
                gone = docs[2][name][group] if group else docs[2][name]
                there = docs[0][name][group] if group else docs[0][name]
                check(gone[key] is None, path + " is null when unavailable")
                check(there[key] is not None, path + " has a value when present")
    sensors, cockpit, status = (docs[2][k] for k in NULLS)
    check(sensors["battery"]["percent"] == -1 and sensors["battery"]["available"] is False,
          "sensors percent -1, unavailable")
    check(sensors["battery_analytics"]["eta_empty_min"] == -1, "sensors eta -1")
    check(cockpit["power"]["percent"] == -1, "cockpit percent -1")
    check(cockpit["power_care"]["eta_min"] == -1 and
          cockpit["power_care"]["pmic_die_c"] == -128, "cockpit sentinels")
    check(status["battery_pct"] == -1 and status["eta_min"] == -1, "device_status sentinels")
    if failures:
        print(f"{failures} failure(s) of {checks} checks")
        return 1
    print(f"power JSON passed ({checks} checks)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
