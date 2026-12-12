#!/usr/bin/env python3
"""Present bounded Codex Desk surfaces on a paired JarvisNano."""

from __future__ import annotations

import argparse
import ctypes
import getpass
import hashlib
import ipaddress
import json
import os
import re
import secrets
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import zlib
from dataclasses import dataclass
from typing import Any, Callable, Mapping, Sequence, TextIO


# Device-specific identifiers (IPs, MACs, SSIDs) must never be committed to this repo.
# Override with JARVIS_DEVICE_HOST=<ip-or-host> in the environment, or --host.
DEFAULT_DEVICE_HOST = "esp-claw.local"
DEFAULT_TIMEOUT_SECONDS = 5.0
DEFAULT_WATCH_INTERVAL_SECONDS = 0.75
KEYCHAIN_SERVICE = "com.ingeniousdigital.jarvisnano.desk"
# Windows has no Keychain: the token lives in a per-user HKCU value named by
# the host-bound account, readable only by this user (jarvisctl reads it too).
WINDOWS_STORE_KEY = r"Software\JarvisNano\Desk"
MAX_RESPONSE_BYTES = 128 * 1024
MIN_OTA_BYTES = 256 * 1024
MIN_ART_BYTES = 1024 * 1024
MAX_ART_BYTES = 0x5E0000
MAX_OTA_BYTES = 4 * 1024 * 1024
MAX_TOKEN_BYTES = 64  # JR_CFG_PAIRING_TOKEN_CAP includes the trailing NUL
MAX_CURSOR = 0x7FFFFFFF  # firmware query_int() parses a signed int

MAX_SESSION_BYTES = 32
MAX_ID_BYTES = 32
MAX_TITLE_BYTES = 24
MAX_BODY_BYTES = 48
MAX_ACTION_ID_BYTES = 16
MAX_ACTION_LABEL_BYTES = 12
MAX_ACTIONS = 3
MIN_TTL_SECONDS = 1
MAX_TTL_SECONDS = 600
SURFACE_KINDS = ("notice", "progress", "result", "choice", "consent")
EXPRESSIONS = ("hello", "curious", "thinking", "happy", "proud", "oops", "sleepy", "love",
               "listening", "scanning", "wink", "laughing", "alert", "working", "success", "party")
EXPRESSION_STYLES = ("cyber", "vintage", "clay", "nova", "ruby", "vega", "iris")

SAFE_IDENTIFIER = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._:-]*$")
SENSITIVE_FIELD_PARTS = (
    "authorization",
    "api_key",
    "mcp_key",
    "password",
    "secret",
    "token",
)


class DeskError(Exception):
    """Expected CLI failure safe to serialize without credentials."""

    def __init__(
        self,
        code: str,
        message: str,
        *,
        http_status: int | None = None,
        detail: str | None = None,
    ) -> None:
        super().__init__(message)
        self.code = code
        self.message = message
        self.http_status = http_status
        self.detail = detail

    def as_payload(self) -> dict[str, Any]:
        error: dict[str, Any] = {"code": self.code, "message": self.message}
        if self.http_status is not None:
            error["http_status"] = self.http_status
        if self.detail:
            error["detail"] = self.detail
        return {"ok": False, "error": error}


class JsonArgumentParser(argparse.ArgumentParser):
    def error(self, message: str) -> None:
        raise DeskError("usage", message)


def _utf8_len(value: str) -> int:
    return len(value.encode("utf-8"))


def bounded_text(
    value: str,
    field: str,
    max_bytes: int,
    *,
    allow_empty: bool = False,
) -> str:
    if not isinstance(value, str):
        raise DeskError("invalid_input", f"{field} must be text")
    if not allow_empty and not value:
        raise DeskError("invalid_input", f"{field} must not be empty")
    if any(ord(character) < 0x20 or ord(character) == 0x7F for character in value):
        raise DeskError("invalid_input", f"{field} must not contain control characters")
    if any(character in value for character in ('<', '>', '"', '\\')):
        raise DeskError("invalid_input", f"{field} contains a character rejected by firmware")
    lowered = value.lower()
    if "http://" in lowered or "https://" in lowered or "<script" in lowered:
        raise DeskError("invalid_input", f"{field} must not contain a URL or script markup")
    if _utf8_len(value) > max_bytes:
        raise DeskError(
            "invalid_input",
            f"{field} must be at most {max_bytes} UTF-8 bytes",
        )
    return value


def bounded_identifier(value: str, field: str, max_bytes: int) -> str:
    bounded_text(value, field, max_bytes)
    if SAFE_IDENTIFIER.fullmatch(value) is None:
        raise DeskError(
            "invalid_input",
            f"{field} may contain only letters, digits, dot, underscore, colon, and dash",
        )
    return value


def bounded_nonnegative(value: str) -> int:
    try:
        number = int(value, 10)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("must be an integer") from exc
    if number < 0 or number > MAX_CURSOR:
        raise argparse.ArgumentTypeError(f"must be between 0 and {MAX_CURSOR}")
    return number


def bounded_ttl(value: str) -> int:
    try:
        number = int(value, 10)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("must be an integer number of seconds") from exc
    if number < MIN_TTL_SECONDS or number > MAX_TTL_SECONDS:
        raise argparse.ArgumentTypeError(
            f"must be between {MIN_TTL_SECONDS} and {MAX_TTL_SECONDS} seconds"
        )
    return number


def pairing_code(value: str) -> str:
    if len(value) != 6 or not value.isascii() or not value.isdigit():
        raise argparse.ArgumentTypeError(
            "must be the six-digit code shown on JarvisNano"
        )
    return value


def bounded_level(value: str) -> int:
    try:
        number = int(value, 10)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("must be an integer") from exc
    if number < 10 or number > 100:
        raise argparse.ArgumentTypeError("must be between 10 and 100")
    return number


def bounded_timeout(value: str) -> float:
    try:
        number = float(value)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("must be a number") from exc
    if number < 0.25 or number > 30.0:
        raise argparse.ArgumentTypeError("must be between 0.25 and 30 seconds")
    return number


def bounded_interval(value: str) -> float:
    try:
        number = float(value)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("must be a number") from exc
    if number < 0.1 or number > 60.0:
        raise argparse.ArgumentTypeError("must be between 0.1 and 60 seconds")
    return number


def normalize_base_url(host: str) -> str:
    value = host.strip()
    if not value:
        raise DeskError("invalid_host", "device host must not be empty")
    if "://" not in value:
        value = "http://" + value
    parsed = urllib.parse.urlsplit(value)
    if parsed.scheme not in ("http", "https") or not parsed.hostname:
        raise DeskError("invalid_host", "device host must be an HTTP or HTTPS URL")
    if parsed.username is not None or parsed.password is not None:
        raise DeskError("invalid_host", "device host must not contain credentials")
    if parsed.path not in ("", "/") or parsed.query or parsed.fragment:
        raise DeskError("invalid_host", "device host must not contain a path, query, or fragment")
    try:
        port = parsed.port
    except ValueError as exc:
        raise DeskError("invalid_host", "device host contains an invalid port") from exc
    hostname = parsed.hostname
    if parsed.scheme == "http":
        trusted_cleartext = hostname in ("localhost",) or hostname.endswith((".local", ".local."))
        try:
            address = ipaddress.ip_address(hostname.rstrip("."))
            trusted_cleartext = trusted_cleartext or address.is_private or address.is_loopback or address.is_link_local
        except ValueError:
            pass
        if not trusted_cleartext:
            raise DeskError(
                "insecure_host",
                "plain HTTP is limited to private, loopback, and .local device hosts",
            )
    if ":" in hostname and not hostname.startswith("["):
        hostname = f"[{hostname}]"
    authority = hostname if port is None else f"{hostname}:{port}"
    return f"{parsed.scheme}://{authority}"


def keychain_account(base_url: str) -> str:
    return "jarvis-desk@" + urllib.parse.urlsplit(base_url).netloc


def stable_session_id(base_url: str) -> str:
    seed = f"{getpass.getuser()}|{urllib.parse.urlsplit(base_url).netloc}"
    digest = hashlib.sha256(seed.encode("utf-8")).hexdigest()[:24]
    return f"desk-{digest}"


def sanitize(value: Any, secrets: Sequence[str] = ()) -> Any:
    """Remove credentials from untrusted device responses before printing."""
    if isinstance(value, dict):
        cleaned: dict[str, Any] = {}
        for key, item in value.items():
            name = str(key)
            lowered = name.lower()
            if any(part in lowered for part in SENSITIVE_FIELD_PARTS):
                cleaned[name] = "[redacted]"
            else:
                cleaned[name] = sanitize(item, secrets)
        return cleaned
    if isinstance(value, list):
        return [sanitize(item, secrets) for item in value]
    if isinstance(value, str):
        cleaned = value
        for secret in secrets:
            if secret:
                cleaned = cleaned.replace(secret, "[redacted]")
        return cleaned
    return value


def emit_json(value: Any, stream: TextIO = sys.stdout) -> None:
    stream.write(json.dumps(value, ensure_ascii=False, separators=(",", ":"), sort_keys=True))
    stream.write("\n")
    stream.flush()


@dataclass(frozen=True)
class HttpResult:
    status: int
    payload: dict[str, Any]


class DeviceClient:
    def __init__(
        self,
        base_url: str,
        timeout: float,
        *,
        opener: Callable[..., Any] = urllib.request.urlopen,
    ) -> None:
        self.base_url = normalize_base_url(base_url)
        self.timeout = timeout
        self._opener = opener

    @staticmethod
    def _read_json(response: Any, route: str) -> dict[str, Any]:
        raw = response.read(MAX_RESPONSE_BYTES + 1)
        if len(raw) > MAX_RESPONSE_BYTES:
            raise DeskError("response_too_large", f"device response exceeded {MAX_RESPONSE_BYTES} bytes")
        try:
            payload = json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise DeskError("invalid_response", f"device returned invalid JSON for {route}") from exc
        if not isinstance(payload, dict):
            raise DeskError("invalid_response", f"device returned a non-object JSON response for {route}")
        return payload

    @staticmethod
    def _extract_http_error_detail(
        exc: urllib.error.HTTPError,
        *,
        token: str | None = None,
    ) -> str | None:
        """Preserve sanitized device reason text on 409/422/503 responses.

        Auth/pairing errors (401/403) and generic 5xx responses are drained
        without echoing so request material or proxy traces never leak.
        """
        try:
            raw = exc.read(MAX_RESPONSE_BYTES + 1)
        except Exception:
            return None
        if exc.code not in (409, 422, 503) or not raw:
            return None
        secrets = (token,) if token else ()
        text = raw[:4096].decode("utf-8", "replace").strip()
        if not text:
            return None
        try:
            parsed = json.loads(text)
        except json.JSONDecodeError:
            parsed = None
        if isinstance(parsed, dict):
            cleaned_obj = sanitize(parsed, secrets)
            candidate = (
                cleaned_obj.get("error")
                or cleaned_obj.get("reason")
                or cleaned_obj.get("message")
            )
            if isinstance(candidate, str) and candidate.strip():
                text = candidate.strip()
            else:
                text = json.dumps(cleaned_obj, separators=(",", ":"), sort_keys=True)
        else:
            text = str(sanitize(text, secrets))
        text = " ".join(text.split())
        return text[:240] or None

    def request(
        self,
        method: str,
        path: str,
        *,
        body: Mapping[str, Any] | None = None,
        token: str | None = None,
        pair_code: str | None = None,
    ) -> HttpResult:
        headers = {
            "Accept": "application/json",
            "User-Agent": "JarvisDesk/1",
        }
        if token:
            headers["X-JarvisNano-Token"] = token
        if pair_code is not None:
            headers["X-JarvisNano-Pair-Code"] = pairing_code(pair_code)
        data: bytes | None = None
        if method != "GET":
            headers["X-JarvisNano-Control"] = "1"
            headers["Content-Type"] = "application/json"
            data = json.dumps(body if body is not None else {}, separators=(",", ":")).encode("utf-8")

        request = urllib.request.Request(
            self.base_url + path,
            data=data,
            headers=headers,
            method=method,
        )
        try:
            with self._opener(request, timeout=self.timeout) as response:
                payload = self._read_json(response, path)
                return HttpResult(status=int(response.status), payload=payload)
        except urllib.error.HTTPError as exc:
            detail = self._extract_http_error_detail(exc, token=token)
            msg = f"device rejected {method} {path}" + (f": {detail}" if detail else "")
            raise DeskError(
                "http_error",
                msg,
                http_status=exc.code,
                detail=detail,
            ) from None
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            reason = "timed out" if isinstance(exc, TimeoutError) else "failed"
            raise DeskError("network_error", f"device request {reason}: {method} {path}") from None

    def get(self, path: str, *, token: str | None = None) -> dict[str, Any]:
        return self.request("GET", path, token=token).payload

    def post(
        self,
        path: str,
        body: Mapping[str, Any] | None,
        *,
        token: str | None,
        pair_code: str | None = None,
    ) -> dict[str, Any]:
        return self.request(
            "POST", path, body=body, token=token, pair_code=pair_code
        ).payload

    def post_binary(
        self,
        path: str,
        body: bytes,
        *,
        token: str,
        timeout: float = 300.0,
    ) -> dict[str, Any]:
        headers = {
            "Accept": "application/json",
            "Content-Type": "application/octet-stream",
            "User-Agent": "JarvisDesk/1",
            "X-JarvisNano-Control": "1",
        }
        if token:
            headers["X-JarvisNano-Token"] = token
        request = urllib.request.Request(
            self.base_url + path,
            data=body,
            headers=headers,
            method="POST",
        )
        try:
            with self._opener(request, timeout=timeout) as response:
                return self._read_json(response, path)
        except urllib.error.HTTPError as exc:
            detail = self._extract_http_error_detail(exc, token=token)
            msg = f"device rejected POST {path}" + (f": {detail}" if detail else "")
            raise DeskError(
                "http_error",
                msg,
                http_status=exc.code,
                detail=detail,
            ) from None
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            reason = "timed out" if isinstance(exc, TimeoutError) else "failed"
            raise DeskError(
                "network_error",
                f"device request {reason}: POST {path}",
            ) from None


    def get_text(
        self,
        path: str,
        *,
        token: str,
        max_bytes: int = 16384,
    ) -> str:
        request = urllib.request.Request(
            self.base_url + path,
            headers={
                "Accept": "text/plain",
                "User-Agent": "JarvisDesk/1",
                "X-JarvisNano-Token": token,
            },
            method="GET",
        )
        try:
            with self._opener(request, timeout=self.timeout) as response:
                raw = response.read(max_bytes + 1)
        except urllib.error.HTTPError as exc:
            detail = self._extract_http_error_detail(exc, token=token)
            msg = f"device rejected GET {path}" + (f": {detail}" if detail else "")
            raise DeskError(
                "http_error",
                msg,
                http_status=exc.code,
                detail=detail,
            ) from None
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            reason = "timed out" if isinstance(exc, TimeoutError) else "failed"
            raise DeskError(
                "network_error", f"device request {reason}: GET {path}") from None
        if len(raw) > max_bytes:
            raw = raw[-max_bytes:]
        return raw.decode("utf-8", "replace")

class MacOSKeychain:
    _ERR_ITEM_NOT_FOUND = -25300

    def __init__(
        self,
        service: str = KEYCHAIN_SERVICE,
        *,
        runner: Callable[..., Any] | None = None,
    ) -> None:
        self.service = service
        self._runner = runner

    @staticmethod
    def _native_libraries() -> tuple[Any, Any]:
        try:
            security = ctypes.CDLL(
                "/System/Library/Frameworks/Security.framework/Security"
            )
            core = ctypes.CDLL(
                "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation"
            )
        except OSError:
            raise DeskError("keychain_error",
                            "macOS Keychain is unavailable") from None

        security.SecKeychainFindGenericPassword.restype = ctypes.c_int32
        security.SecKeychainAddGenericPassword.restype = ctypes.c_int32
        security.SecKeychainItemModifyAttributesAndData.restype = ctypes.c_int32
        security.SecKeychainItemFreeContent.restype = ctypes.c_int32
        core.CFRelease.argtypes = [ctypes.c_void_p]
        return security, core

    def _native_load(self, account: str) -> str | None:
        security, _ = self._native_libraries()
        service = self.service.encode("utf-8")
        account_bytes = account.encode("utf-8")
        length = ctypes.c_uint32()
        data = ctypes.c_void_p()
        status = security.SecKeychainFindGenericPassword(
            None,
            len(service), service,
            len(account_bytes), account_bytes,
            ctypes.byref(length), ctypes.byref(data), None,
        )
        if status == self._ERR_ITEM_NOT_FOUND:
            return None
        if status != 0:
            raise DeskError("keychain_error",
                            "macOS Keychain credential lookup failed")
        try:
            raw = ctypes.string_at(data, length.value)
        finally:
            security.SecKeychainItemFreeContent(None, data)
        value = raw.decode("utf-8")
        return value or None

    def load(self, account: str) -> str | None:
        # Platforms without a native store fall through to the host-bound
        # environment token in resolve_token().
        if self._runner is None:
            if sys.platform == "win32":
                return windows_store_load(account)
            if sys.platform != "darwin":
                return None
            return self._native_load(account)
        try:
            result = self._runner(
                [
                    "security", "find-generic-password",
                    "-a", account, "-s", self.service, "-w",
                ],
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                text=True,
                timeout=5,
                check=False,
            )
        except FileNotFoundError:
            return None
        except (subprocess.TimeoutExpired, OSError):
            raise DeskError("keychain_error",
                            "macOS Keychain is unavailable") from None
        if result.returncode == 44:
            return None
        if result.returncode != 0:
            raise DeskError("keychain_error",
                            "macOS Keychain credential lookup failed")
        value = result.stdout.rstrip("\r\n")
        return value or None

    def _native_store(self, account: str, token: str) -> None:
        security, core = self._native_libraries()
        service = self.service.encode("utf-8")
        account_bytes = account.encode("utf-8")
        secret = token.encode("utf-8")
        item = ctypes.c_void_p()
        status = security.SecKeychainFindGenericPassword(
            None,
            len(service), service,
            len(account_bytes), account_bytes,
            None, None, ctypes.byref(item),
        )
        if status == 0:
            try:
                status = security.SecKeychainItemModifyAttributesAndData(
                    item, None, len(secret), secret
                )
            finally:
                core.CFRelease(item)
        elif status == self._ERR_ITEM_NOT_FOUND:
            status = security.SecKeychainAddGenericPassword(
                None,
                len(service), service,
                len(account_bytes), account_bytes,
                len(secret), secret, None,
            )
        if status != 0:
            raise DeskError("keychain_error",
                            "macOS Keychain rejected the credential update")

    def store(self, account: str, token: str) -> None:
        # pair claims with rotate=1, so the device has already revoked the old
        # token by the time this runs: a store that cannot persist on this
        # platform loses the only valid credential. Windows used to do that.
        if self._runner is None and sys.platform == "win32":
            windows_store_save(account, token)
        elif self._runner is None:
            self._native_store(account, token)
        else:
            # Test/fallback path keeps the secret out of argv.
            try:
                result = self._runner(
                    [
                        "security", "add-generic-password", "-U",
                        "-a", account, "-s", self.service,
                    ],
                    input=token + "\n",
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    text=True,
                    timeout=10,
                    check=False,
                )
            except (FileNotFoundError, subprocess.TimeoutExpired, OSError):
                raise DeskError("keychain_error",
                                "macOS Keychain is unavailable") from None
            if result.returncode != 0:
                raise DeskError("keychain_error",
                                "macOS Keychain rejected the credential update")
        if self.load(account) != token:
            raise DeskError("keychain_error",
                            "credential store did not persist the credential")


def windows_store_load(account: str) -> str | None:
    import winreg

    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, WINDOWS_STORE_KEY) as key:
            value, kind = winreg.QueryValueEx(key, account)
    except FileNotFoundError:
        return None
    except OSError:
        raise DeskError("keychain_error",
                        "Windows credential lookup failed") from None
    return value if kind == winreg.REG_SZ and value else None


def windows_store_save(account: str, token: str) -> None:
    import winreg

    try:
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, WINDOWS_STORE_KEY) as key:
            winreg.SetValueEx(key, account, 0, winreg.REG_SZ, token)
    except OSError:
        raise DeskError("keychain_error",
                        "Windows credential store rejected the update") from None


def validate_token(token: str) -> str:
    if (
        not token
        or _utf8_len(token) > MAX_TOKEN_BYTES
        or any(character.isspace() or ord(character) < 0x21 or ord(character) == 0x7F
               for character in token)
    ):
        raise DeskError("invalid_token", "stored Desk token is invalid")
    return token


def resolve_token(
    keychain: MacOSKeychain,
    account: str,
    env: Mapping[str, str],
    base_url: str,
) -> str:
    token = keychain.load(account)
    if token is None:
        # JARVIS_PAIRING_TOKEN is the name jarvisctl reads; JARVIS_DESK_TOKEN
        # is this tool's older spelling. One secret, either name.
        env_token = env.get("JARVIS_PAIRING_TOKEN") or env.get("JARVIS_DESK_TOKEN", "")
        configured_base = normalize_base_url(
            env.get("JARVIS_DEVICE_HOST") or DEFAULT_DEVICE_HOST
        )
        if env_token and base_url != configured_base:
            raise DeskError(
                "token_host_mismatch",
                "environment Desk token is bound to JARVIS_DEVICE_HOST or the default host",
            )
        token = env_token
    if not token:
        raise DeskError(
            "not_paired",
            "no Desk token found; open pairing on JarvisNano and run pair --code NNNNNN",
        )
    return validate_token(token)


def parse_action(value: str) -> dict[str, str]:
    if "=" not in value:
        raise argparse.ArgumentTypeError("action must use id=label")
    action_id, label = value.split("=", 1)
    try:
        bounded_identifier(action_id, "action id", MAX_ACTION_ID_BYTES)
        bounded_text(label, "action label", MAX_ACTION_LABEL_BYTES)
    except DeskError as exc:
        raise argparse.ArgumentTypeError(exc.message) from exc
    return {"id": action_id, "label": label}


def outbox_path(after: int) -> str:
    return "/api/brain/outbox?" + urllib.parse.urlencode({"after": after})


def validate_outbox(
    payload: Any,
    *,
    require_inbox_seq: bool,
    requested_after: int | None = None,
    detect_gap: bool = False,
) -> dict[str, Any]:
    if not isinstance(payload, dict) or not isinstance(payload.get("events"), list):
        raise DeskError("invalid_response", "brain outbox response is missing events")
    next_after = payload.get("next_after")
    if isinstance(next_after, bool) or not isinstance(next_after, int):
        raise DeskError("invalid_response", "brain outbox response is missing next_after")
    if next_after < 0 or next_after > MAX_CURSOR:
        raise DeskError("invalid_response", "brain outbox next_after is out of range")
    next_inbox_seq = payload.get("next_inbox_seq")
    if require_inbox_seq:
        if isinstance(next_inbox_seq, bool) or not isinstance(next_inbox_seq, int):
            raise DeskError("invalid_response", "brain outbox response is missing next_inbox_seq")
        if next_inbox_seq < 1 or next_inbox_seq > MAX_CURSOR:
            raise DeskError("invalid_response", "brain outbox next_inbox_seq is out of range")
    event_sequences: list[int] = []
    for event in payload["events"]:
        if not isinstance(event, dict) or event.get("v") != 1 or event.get("type") != "surface.action":
            raise DeskError("invalid_response", "brain outbox contains an invalid event envelope")
        event_seq = event.get("seq")
        event_payload = event.get("payload")
        if (
            isinstance(event_seq, bool)
            or not isinstance(event_seq, int)
            or event_seq < 1
            or event_seq > MAX_CURSOR
            or not isinstance(event.get("session"), str)
            or not isinstance(event.get("id"), str)
            or not isinstance(event_payload, dict)
            or not isinstance(event_payload.get("action_id"), str)
            or isinstance(event_payload.get("ts_ms"), bool)
            or not isinstance(event_payload.get("ts_ms"), int)
        ):
            raise DeskError("invalid_response", "brain outbox contains an invalid action event")
        try:
            bounded_identifier(event["session"], "event session", MAX_SESSION_BYTES)
            bounded_identifier(event["id"], "event id", MAX_ID_BYTES)
            bounded_identifier(event_payload["action_id"], "event action id", MAX_ACTION_ID_BYTES)
        except DeskError as exc:
            raise DeskError("invalid_response", exc.message) from None
        if event_sequences and event_seq <= event_sequences[-1]:
            raise DeskError("invalid_response", "brain outbox event sequence is not strictly increasing")
        event_sequences.append(event_seq)
    if event_sequences and event_sequences[-1] != next_after:
        raise DeskError("invalid_response", "brain outbox checkpoint does not match its last event")
    if detect_gap and requested_after is not None:
        missing = (
            bool(event_sequences) and event_sequences[0] > requested_after + 1
        ) or (
            not event_sequences and next_after > requested_after
        )
        if missing:
            raise DeskError(
                "event_gap",
                "brain outbox history overran; one or more physical actions were dropped",
            )
    return payload


def current_brain_state(client: DeviceClient, token: str) -> dict[str, Any]:
    return validate_outbox(
        client.get(outbox_path(0), token=token),
        require_inbox_seq=True,
    )


def next_inbox_sequence(client: DeviceClient, token: str) -> int:
    return int(current_brain_state(client, token)["next_inbox_seq"])


def command_pair(
    client: DeviceClient,
    keychain: MacOSKeychain,
    account: str,
    code: str,
) -> dict[str, Any]:
    try:
        response = client.post(
            "/api/pairing/claim?rotate=1", {}, token=None, pair_code=code
        )
    except DeskError as exc:
        if exc.code == "http_error" and exc.http_status == 403:
            raise DeskError(
                "physical_pairing_required",
                "hold BOOT for 1.5 seconds, then retry with the six-digit displayed code within 60 seconds",
                http_status=403,
            ) from None
        raise
    token = response.get("token")
    if not isinstance(token, str):
        raise DeskError("invalid_response", "pairing response did not contain a token")
    validate_token(token)
    keychain.store(account, token)
    return {
        "ok": True,
        "command": "pair",
        "paired": True,
        "storage": ("windows-user-registry" if sys.platform == "win32"
                    else "macos-keychain"),
    }


def command_status(
    client: DeviceClient,
    keychain: MacOSKeychain,
    account: str,
    env: Mapping[str, str],
) -> dict[str, Any]:
    token = resolve_token(keychain, account, env, client.base_url)
    outbox = validate_outbox(
        client.get(outbox_path(0), token=token),
        require_inbox_seq=False,
    )
    cockpit: Any
    try:
        cockpit = client.get("/api/cockpit", token=token)
    except DeskError as exc:
        if exc.code == "http_error" and exc.http_status in (404, 405, 410, 501):
            cockpit = {"available": False, "http_status": exc.http_status}
        else:
            raise
    return {
        "ok": True,
        "command": "status",
        "brain": sanitize(outbox, (token,)),
        "cockpit": sanitize(cockpit, (token,)),
    }


def post_surface(
    client: DeviceClient,
    token: str,
    envelope: dict[str, Any],
    *,
    retry_guard: Callable[[dict[str, Any]], None] | None = None,
) -> tuple[dict[str, Any], int]:
    for attempt in range(2):
        try:
            response = client.post("/api/brain/inbox", envelope, token=token)
            return sanitize(response, (token,)), int(envelope["seq"])
        except DeskError as exc:
            if attempt != 0 or exc.code != "http_error" or exc.http_status != 409:
                raise
            state = current_brain_state(client, token)
            if retry_guard is not None:
                retry_guard(state)
            envelope["seq"] = int(state["next_inbox_seq"])
    raise DeskError("sequence_conflict", "brain inbox sequence conflict")


def require_matching_surface(
    state: dict[str, Any],
    session: str,
    surface_id: str,
) -> None:
    surface = state.get("surface")
    if not isinstance(surface, dict) or surface.get("active") is not True:
        raise DeskError("surface_not_active", "there is no active Desk surface to dismiss")
    if surface.get("session") != session or surface.get("id") != surface_id:
        raise DeskError(
            "stale_dismissal",
            "active Desk surface does not match this session and id",
        )


def command_present(
    args: argparse.Namespace,
    client: DeviceClient,
    keychain: MacOSKeychain,
    account: str,
    env: Mapping[str, str],
    session: str,
) -> dict[str, Any]:
    surface_id = bounded_identifier(args.id, "id", MAX_ID_BYTES)
    title = bounded_text(args.title, "title", MAX_TITLE_BYTES)
    body = bounded_text(args.body, "body", MAX_BODY_BYTES)
    if len(args.action) > MAX_ACTIONS:
        raise DeskError("invalid_input", f"at most {MAX_ACTIONS} actions are allowed")
    action_ids = [action["id"] for action in args.action]
    if len(action_ids) != len(set(action_ids)):
        raise DeskError("invalid_input", "action ids must be unique")
    token = resolve_token(keychain, account, env, client.base_url)
    seq = next_inbox_sequence(client, token)
    envelope = {
        "v": 1,
        "type": "surface.present",
        "seq": seq,
        "session": session,
        "id": surface_id,
        "ttl_ms": args.ttl * 1000,
        "payload": {
            "kind": args.kind,
            "title": title,
            "body": body,
            "actions": args.action,
        },
    }
    response, accepted_seq = post_surface(client, token, envelope)
    return {
        "ok": True,
        "command": "present",
        "id": surface_id,
        "seq": accepted_seq,
        "session": session,
        "response": response,
    }


def command_dismiss(
    args: argparse.Namespace,
    client: DeviceClient,
    keychain: MacOSKeychain,
    account: str,
    env: Mapping[str, str],
    session: str,
) -> dict[str, Any]:
    surface_id = bounded_identifier(args.id, "id", MAX_ID_BYTES)
    token = resolve_token(keychain, account, env, client.base_url)
    state = current_brain_state(client, token)
    require_matching_surface(state, session, surface_id)
    seq = int(state["next_inbox_seq"])
    envelope = {
        "v": 1,
        "type": "surface.dismiss",
        "seq": seq,
        "session": session,
        "id": surface_id,
        # ttl_ms is ignored for dismissals, but the envelope keeps the same
        # bounded schema as a presentation and therefore uses its legal floor.
        "ttl_ms": MIN_TTL_SECONDS * 1000,
        "payload": {},
    }
    response, accepted_seq = post_surface(
        client,
        token,
        envelope,
        retry_guard=lambda refreshed: require_matching_surface(
            refreshed, session, surface_id
        ),
    )
    return {
        "ok": True,
        "command": "dismiss",
        "id": surface_id,
        "seq": accepted_seq,
        "session": session,
        "response": response,
    }


def command_events(
    args: argparse.Namespace,
    client: DeviceClient,
    keychain: MacOSKeychain,
    account: str,
    env: Mapping[str, str],
) -> dict[str, Any]:
    token = resolve_token(keychain, account, env, client.base_url)
    outbox = validate_outbox(
        client.get(outbox_path(args.after), token=token),
        require_inbox_seq=False,
        requested_after=args.after,
        detect_gap=True,
    )
    return {
        **sanitize(outbox, (token,)),
        "ok": True,
        "command": "events",
        "after": args.after,
    }


def watch_events(
    args: argparse.Namespace,
    client: DeviceClient,
    *,
    token: str,
    stream: TextIO = sys.stdout,
    sleeper: Callable[[float], None] = time.sleep,
    max_polls: int | None = None,
) -> int:
    cursor = args.after
    polls = 0
    emit_json(
        {"ok": True, "command": "watch", "state": "started", "after": cursor},
        stream,
    )
    try:
        while max_polls is None or polls < max_polls:
            outbox = validate_outbox(
                client.get(outbox_path(cursor), token=token),
                require_inbox_seq=False,
                requested_after=cursor,
                detect_gap=True,
            )
            next_after = int(outbox["next_after"])
            for event in outbox["events"]:
                emit_json(
                    {
                        "ok": True,
                        "command": "watch",
                        "event": sanitize(event, (token,)),
                        "next_after": event["seq"],
                    },
                    stream,
                )
            cursor = next_after
            emit_json(
                {
                    "ok": True,
                    "command": "watch",
                    "state": "caught_up",
                    "next_after": cursor,
                },
                stream,
            )
            polls += 1
            if max_polls is None or polls < max_polls:
                sleeper(args.interval)
    except KeyboardInterrupt:
        emit_json(
            {"ok": True, "command": "watch", "state": "stopped", "next_after": cursor},
            stream,
        )
    return 0


def triage_logs(text: str) -> list[dict[str, Any]]:
    signatures = (
        ("websocket", ("transport_poll_write", "ws-client",
                       "Websocket client is not connected")),
        ("session", ("phase:", "Reconnecting", "StaleDeadline")),
        ("ota", ("ota:", "rollback", "OTA")),
        ("memory", ("NO_MEM", "allocate", "heap", "memory")),
        ("display", ("flush", "display", "co5300")),
        ("audio", ("audio", "feeder", "clipped", "dac")),
        ("input", ("jr_hal_touch", "gesture:", "operator:")),
        ("tools", ("jr_tools", "tool=", "JarvisMCP")),
    )
    grouped: dict[str, dict[str, Any]] = {}
    for line in text.splitlines():
        category = next(
            (name for name, needles in signatures
             if any(needle in line for needle in needles)),
            None,
        )
        if category is None:
            continue
        item = grouped.setdefault(
            category, {"category": category, "count": 0, "last": []})
        item["count"] += 1
        item["last"].append(line[-180:])
        item["last"] = item["last"][-3:]
    return sorted(grouped.values(),
                  key=lambda item: item["count"], reverse=True)


def command_doctor(
    client: DeviceClient,
    keychain: MacOSKeychain,
    account: str,
    env: Mapping[str, str],
    *,
    repair: bool,
) -> dict[str, Any]:
    token = resolve_token(keychain, account, env, client.base_url)
    health = client.get("/api/device/health", token=token)
    tasks = client.get("/api/diag/tasks")
    audio = client.get("/api/audio/taps", token=token)
    sensors = client.get("/api/sensors")
    logs = client.get_text("/api/logs?tail=16384", token=token)
    incidents = triage_logs(logs)
    verdict = str(health.get("verdict", "unknown"))
    repaired = False
    repair_action = "none"
    if repair and health.get("repairable") is True:
        if (health.get("privacy") is not True and
                health.get("flip_muted") is not True and
                health.get("operator") is not True and
                verdict in ("session-dead", "audio-fault")):
            client.post("/api/voice/control?resume=1", {}, token=token)
            repaired = True
            repair_action = "safe-resume"
    healthy = verdict in ("ok", "privacy-muted", "operator-active")
    return {
        "ok": healthy,
        "command": "doctor",
        "verdict": verdict,
        "health": health,
        "tasks": tasks,
        "audio": audio,
        "sensors": sensors,
        "incidents": incidents,
        "repair_requested": repair,
        "repaired": repaired,
        "repair_action": repair_action,
    }

class _NoDemoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        raise DeskError("redirect", "the paired device redirected the request")


def _codex_ttl(value: str) -> int:
    number = bounded_nonnegative(value)
    if not 2 <= number <= 30:
        raise argparse.ArgumentTypeError("display lifetime must be 2-30 seconds")
    return number


def _demo_snapshot(client: DeviceClient, token: str) -> tuple[int, int]:
    health = client.get("/api/device/health", token=token)
    ota = health.get("ota")
    if (health.get("operator") is not False or not isinstance(ota, dict)
            or ota.get("active") is not False or ota.get("state") not in ("valid", "undefined")
            or health.get("phase") not in ("Idle", "Listening")):
        raise DeskError("busy", "wait for voice, operator or update activity to finish")
    if client.get("/api/agent/link", token=token).get("active") is not False:
        raise DeskError("busy", "an agent task already owns Desk")
    display, memory = health.get("display"), health.get("memory")
    fps = display.get("fps") if isinstance(display, dict) else None
    free = memory.get("free_psram") if isinstance(memory, dict) else None
    if (type(fps) is not int or not 0 <= fps <= 999
            or type(free) is not int or not 0 <= free <= 2**31):
        raise DeskError("invalid_response", "missing or invalid display and PSRAM readings")
    return fps, free // 1024


def _demo_state(client: DeviceClient, token: str) -> dict[str, Any]:
    # Only request the current surface, without reading previous actions.
    return validate_outbox(client.get(outbox_path(MAX_CURSOR), token=token),
                           require_inbox_seq=True)


def _codex_display(client: DeviceClient, token: str) -> dict[str, Any]:
    cockpit = client.get("/api/cockpit", token=token)
    display = cockpit.get("display")
    if not isinstance(display, dict) or type(display.get("canvas_active")) is not bool:
        raise DeskError("unsupported", "firmware does not report canvas ownership")
    touch = cockpit.get("touch")
    if (display.get("init", "ready") != "ready" or display.get("choices_active") or display.get("gist_active")
            or (isinstance(touch, dict) and touch.get("shade_open"))):
        raise DeskError("busy", "wait for the current interaction to finish")
    return display


def _codex_idle(client: DeviceClient, token: str, *, legacy: bool = False) -> dict[str, Any]:
    state = _demo_state(client, token)
    surface = state.get("surface")
    if not isinstance(surface, dict) or surface.get("active") is not False:
        raise DeskError("busy", "a card is already on screen or its owner is unknown")
    if state.get("expressions") is True:
        display = _codex_display(client, token)
        if display["canvas_active"] or display.get("canvas_ttl_ms") != 0:
            raise DeskError("busy", "an image is already on screen")
    elif not legacy:
        raise DeskError("unsupported", "update the firmware for Codex reactions and images")
    return state


def _codex_present(client: DeviceClient, token: str, session: str, seq: int,
                   frame: dict[str, str], ttl_ms: int, *, surface_id: str, update: bool = False) -> None:
    # Never retry a stale sequence or use an unconditional dismissal. Either
    # may overwrite another client's work after a lost acknowledgement.
    envelope = {
        "v": 1, "session": session, "id": surface_id,
        "seq": seq, "type": "surface.update" if update else "surface.present",
        "ttl_ms": ttl_ms, "payload": {**frame, "actions": []},
    }
    reply = client.post("/api/brain/inbox", envelope, token=token)
    if (reply.get("ok") is not True or reply.get("accepted") is not True
            or reply.get("next_inbox_seq") != seq + 1):
        raise DeskError("unconfirmed", "the device did not acknowledge this card")
    state = _demo_state(client, token)
    card = state.get("surface")
    if (state["next_inbox_seq"] != seq + 1 or not isinstance(card, dict)
            or card.get("active") is not True or card.get("session") != session
            or card.get("id") != envelope["id"]
            or any(card.get(key) != value for key, value in frame.items())):
        raise DeskError("unconfirmed", "Desk card changed or was dismissed")


def _expression_title(style: str, mood: str) -> str:
    """Cyber keeps the original bare mood key on the wire."""
    return mood if style == "cyber" else f"{style}.{mood}"


def command_codex_demo(args: argparse.Namespace, client: DeviceClient,
                       keychain: MacOSKeychain, env: Mapping[str, str]) -> dict[str, Any]:
    """Use one disposable Desk card. Never acquire or release an operator lease."""
    if args.preview:
        fps, free = 18, 4096
        expressions = True
    else:
        token = resolve_token(keychain, keychain_account(client.base_url), env, client.base_url)
        fps, free = _demo_snapshot(client, token)
        session = "codex-" + secrets.token_hex(8)
        state = _codex_idle(client, token, legacy=args.style == "cyber")
        expressions = state.get("expressions") is True
        seq = state["next_inbox_seq"]

    shown = []
    for index in range(4):
        if index and not args.preview:
            time.sleep(1.8)
            fps, free = _demo_snapshot(client, token)
        stages = (
            ("expression", "hello", "Oh, hello Codex!"),
            ("expression", "curious", "Can you see me?"),
            ("expression", "thinking", f"{free} KiB free to think..."),
            ("expression", "proud", "Linked! What shall we build?"),
        ) if expressions else (
            ("progress", "Codex link", "25%  Access verified"),
            ("progress", "Codex link", f"50%  Display {fps} FPS"),
            ("progress", "Codex link", f"75%  {free} KiB free"),
            ("result", "Codex connected", f"{fps} FPS / {free} KiB PSRAM free"),
        )
        kind, title, body = stages[index]
        if expressions:
            title = _expression_title(args.style, title)
        frame = {"kind": kind, "title": title, "body": body}
        if not args.preview:
            _codex_present(client, token, session, seq, frame,
                           10000 if index == 3 else 8000, surface_id="link-check", update=index > 0)
            seq += 1
        shown.append(frame)
        if not args.json:
            prefix = "Offline preview" if args.preview else "Confirmed"
            print(f"{prefix}  {title}  |  {body}", flush=True)
    return {"ok": True, "command": "codex demo", "preview": args.preview,
            "verified": not args.preview, "frames": shown,
            # The renderer averages 100 frames, which can include idle time.
            "readings": {"fps_100_frames": fps, "free_psram_kib": free}}


def command_codex_express(args: argparse.Namespace, client: DeviceClient,
                          keychain: MacOSKeychain, env: Mapping[str, str]) -> dict[str, Any]:
    caption = bounded_text(args.caption, "caption", 32, allow_empty=True)
    if not re.fullmatch(r"[-A-Za-z0-9_.:/?!+,'()&% ]*", caption):
        raise DeskError("invalid_input", "caption contains characters the panel cannot draw")
    title = _expression_title(args.style, args.mood)
    frame = {"kind": "expression", "title": title, "body": caption}
    ttl_ms = args.ttl * 1000
    if not args.preview:
        token = resolve_token(keychain, keychain_account(client.base_url), env, client.base_url)
        _demo_snapshot(client, token)
        state = _codex_idle(client, token)
        _codex_present(client, token, "codex-" + secrets.token_hex(8), state["next_inbox_seq"],
                       frame, ttl_ms, surface_id="reaction")
    if not args.json:
        label = "Offline preview" if args.preview else "Confirmed"
        print(f"{label}  {title}  {caption}  ({args.ttl}s)")
    return {"ok": True, "command": "codex express", "preview": args.preview,
            "verified": not args.preview, "ttl_ms": ttl_ms, **frame}


def command_codex_image(args: argparse.Namespace, client: DeviceClient,
                        keychain: MacOSKeychain, env: Mapping[str, str]) -> dict[str, Any]:
    import jarvis_image

    if args.save_preview is not None and not args.preview:
        raise DeskError("usage", "add --preview to save a local PNG without sending")
    try:
        frame = jarvis_image.load_photo(args.image)
        if args.save_preview is not None:
            jarvis_image.save_preview(args.save_preview, frame)
    except ImportError:
        raise DeskError("missing_dependency", "install Pillow with python -m pip install pillow") from None
    except FileExistsError:
        raise DeskError("invalid_input", "preview file already exists, choose a new path") from None
    except (OSError, ValueError) as exc:
        message = str(exc) if isinstance(exc, ValueError) else "cannot read image or write preview"
        raise DeskError("invalid_input", message) from None

    ttl_ms = args.ttl * 1000
    crc = f"{zlib.crc32(frame):08x}"
    if not args.preview:
        token = resolve_token(keychain, keychain_account(client.base_url), env, client.base_url)
        _demo_snapshot(client, token)
        state = _codex_idle(client, token)
        reply = client.post_binary(f"/api/display/canvas?ttl={ttl_ms}&idle=1",
                                   frame, token=token, timeout=30)
        ttl = reply.get("ttl_ms")
        if (reply.get("ok") is not True or reply.get("crc32") != crc
                or type(ttl) is not int or not 0 < ttl <= ttl_ms):
            raise DeskError("unconfirmed", "device did not confirm the image checksum and lifetime")
        display = _codex_display(client, token)
        remaining = display.get("canvas_ttl_ms")
        after = _demo_state(client, token)
        surface = after.get("surface")
        if (not display["canvas_active"] or type(remaining) is not int or not 0 < remaining <= ttl
                or after["next_inbox_seq"] != state["next_inbox_seq"]
                or not isinstance(surface, dict) or surface.get("active") is not False):
            raise DeskError("unconfirmed", "image expired or another interaction took the screen")
    if not args.json:
        label = "Offline preview" if args.preview else "Confirmed"
        print(f"{label}  466 x 466 RGB565  CRC32 {crc}  ({args.ttl}s)")
        if args.save_preview:
            print(f"Saved {args.save_preview}")
    return {"ok": True, "command": "codex image", "preview": args.preview,
            "verified": not args.preview, "ttl_ms": ttl_ms, "bytes": len(frame), "crc32": crc}


def build_parser(env: Mapping[str, str] | None = None) -> JsonArgumentParser:
    environment = os.environ if env is None else env
    parser = JsonArgumentParser(description=__doc__)
    parser.add_argument(
        "--host",
        default=environment.get("JARVIS_DEVICE_HOST") or DEFAULT_DEVICE_HOST,
        help="device host or base URL",
    )
    parser.add_argument(
        "--timeout",
        type=bounded_timeout,
        default=DEFAULT_TIMEOUT_SECONDS,
        help="HTTP timeout in seconds (0.25-30)",
    )
    subparsers = parser.add_subparsers(dest="command", required=True)

    codex = subparsers.add_parser("codex", help="paired reactions, images and link check",
                                  description="Show temporary artwork on a free Desk.")
    actions = codex.add_subparsers(dest="action", required=True)
    demo = actions.add_parser("demo", help="animate a four-stage live display and memory check")
    express = actions.add_parser("express", help="animate a reaction with an optional caption")
    express.add_argument("mood", choices=EXPRESSIONS)
    express.add_argument("caption", nargs="?", default="", help="up to 32 displayable ASCII characters")
    photo = actions.add_parser("image", help="send a local photo to the round screen")
    photo.add_argument("image", metavar="path", help="still PNG, JPEG or WebP (requires Pillow)")
    photo.add_argument("--save-preview", metavar="FILE.png", help="with --preview, create a round PNG")
    for action in (demo, express):
        action.add_argument("--style", choices=EXPRESSION_STYLES, default="cyber",
                            help="expression artwork (default %(default)s)")
    for action in (demo, express, photo):
        action.add_argument("--preview", action="store_true", help="offline, no device or credentials")
        action.add_argument("--json", action="store_true", help="return one JSON object")
    for action, default in ((express, 6), (photo, 10)):
        action.add_argument("--ttl", type=_codex_ttl, default=default, metavar="SECONDS",
                            help="display for 2-30 seconds (default %(default)s)")

    pair = subparsers.add_parser(
        "pair", help="claim a displayed physical pairing code and store in Keychain"
    )
    pair.add_argument("--code", required=True, type=pairing_code)
    subparsers.add_parser("status", help="read Desk outbox and device cockpit status")
    takeover = subparsers.add_parser(
        "takeover", help="claim bounded Codex glass ownership")
    takeover.add_argument("--ttl", type=bounded_ttl, default=300)
    subparsers.add_parser("normal", help="release Codex mode")
    subparsers.add_parser("mode", help="read current glass owner")
    ota = subparsers.add_parser("ota", help="upload a paired firmware image")
    ota.add_argument("--image", required=True)
    ota.add_argument("--assets", action="store_true",
                     help="the art image (emote_assets.bin) via /api/ota/assets")
    doctor = subparsers.add_parser(
        "doctor", help="diagnose device state and bounded incidents")
    doctor.add_argument("--repair", action="store_true")
    levels = subparsers.add_parser(
        "levels", help="set paired persistent volume/brightness")
    levels.add_argument("--volume", type=bounded_level)
    levels.add_argument("--brightness", type=bounded_level)
    input_cmd = subparsers.add_parser(
        "input", help="inject paired non-physical input for UI QA")
    input_cmd.add_argument(
        "kind", choices=("tap", "double", "long", "swipe"))
    input_cmd.add_argument(
        "direction", nargs="?",
        choices=("left", "right", "up", "down"))
    input_cmd.add_argument("--edge", action="store_true")

    present = subparsers.add_parser("present", help="present a bounded surface")
    present.add_argument("--id", required=True)
    present.add_argument("--kind", required=True, choices=SURFACE_KINDS)
    present.add_argument("--title", required=True)
    present.add_argument("--body", required=True)
    present.add_argument("--action", action="append", default=[], type=parse_action, metavar="ID=LABEL")
    present.add_argument("--ttl", type=bounded_ttl, default=300, help="lifetime in seconds (1-600)")

    dismiss = subparsers.add_parser("dismiss", help="dismiss one surface")
    dismiss.add_argument("--id", required=True)

    events = subparsers.add_parser("events", help="read action events once")
    events.add_argument("--after", type=bounded_nonnegative, default=0)

    watch = subparsers.add_parser("watch", help="stream action events as JSON Lines")
    watch.add_argument("--after", type=bounded_nonnegative, default=0)
    watch.add_argument("--interval", type=bounded_interval, default=DEFAULT_WATCH_INTERVAL_SECONDS)
    return parser


def execute_command(
    args: argparse.Namespace,
    client: DeviceClient,
    keychain: MacOSKeychain,
    env: Mapping[str, str],
) -> dict[str, Any]:
    account = keychain_account(client.base_url)
    session = bounded_identifier(stable_session_id(client.base_url), "session", MAX_SESSION_BYTES)
    if args.command == "pair":
        return command_pair(client, keychain, account, args.code)
    if args.command == "status":
        return command_status(client, keychain, account, env)
    if args.command == "doctor":
        return command_doctor(
            client, keychain, account, env, repair=args.repair)
    if args.command == "levels":
        if args.volume is None and args.brightness is None:
            raise DeskError(
                "invalid_input", "levels requires --volume or --brightness")
        token = resolve_token(keychain, account, env, client.base_url)
        query = urllib.parse.urlencode({
            key: value for key, value in (
                ("volume", args.volume),
                ("brightness", args.brightness),
            ) if value is not None
        })
        response = client.post(
            f"/api/device/levels?{query}", {}, token=token)
        return {"ok": True, "command": "levels", "response": response}
    if args.command == "input":
        if args.kind == "swipe" and args.direction is None:
            raise DeskError("invalid_input", "swipe requires a direction")
        token = resolve_token(keychain, account, env, client.base_url)
        query = {"kind": args.kind}
        if args.direction is not None:
            query["dir"] = args.direction
        if args.edge:
            query["edge"] = "1"
        response = client.post(
            "/api/debug/input?" + urllib.parse.urlencode(query),
            {}, token=token)
        return {"ok": True, "command": "input", "response": response}
    if args.command == "takeover":
        token = resolve_token(keychain, account, env, client.base_url)
        response = client.post(
            f"/api/operator/lease?ttl={args.ttl}", {}, token=token)
        return {"ok": True, "command": "takeover", "response": response}
    if args.command == "normal":
        token = resolve_token(keychain, account, env, client.base_url)
        response = client.post(
            "/api/operator/lease?release=1", {}, token=token)
        return {"ok": True, "command": "normal", "response": response}
    if args.command == "mode":
        response = client.get("/api/operator/lease")
        return {"ok": True, "command": "mode", "response": response}
    if args.command == "ota":
        token = resolve_token(keychain, account, env, client.base_url)
        try:
            with open(args.image, "rb") as image_file:
                image = image_file.read(
                    (MAX_ART_BYTES if args.assets else MAX_OTA_BYTES) + 1)
        except FileNotFoundError:
            raise DeskError("missing_image",
                            f"OTA image not found: {args.image}") from None
        if args.assets:
            if len(image) < MIN_ART_BYTES or len(image) > MAX_ART_BYTES:
                raise DeskError("invalid_image",
                                "art image must be between 1 MiB and 6 MiB")
        elif len(image) < MIN_OTA_BYTES or len(image) > MAX_OTA_BYTES:
            raise DeskError("invalid_image",
                            "OTA image must be between 256 KiB and 4 MiB")
        response = client.post_binary(
            "/api/ota/assets" if args.assets else "/api/ota/upload",
            image, token=token)
        return {"ok": True, "command": "ota",
                "bytes": len(image), "response": response}
    if args.command == "present":
        return command_present(args, client, keychain, account, env, session)
    if args.command == "dismiss":
        return command_dismiss(args, client, keychain, account, env, session)
    if args.command == "events":
        return command_events(args, client, keychain, account, env)
    raise DeskError("usage", f"unsupported command: {args.command}")


def main(argv: Sequence[str] | None = None) -> int:
    env = os.environ
    try:
        args = build_parser(env).parse_args(argv)
        if args.command == "codex":
            # Do not forward the device credential through redirects or a system proxy.
            opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), _NoDemoRedirect())
            client = DeviceClient(DEFAULT_DEVICE_HOST if args.preview else args.host,
                                  args.timeout, opener=opener.open)
            try:
                command = {"demo": command_codex_demo, "express": command_codex_express,
                           "image": command_codex_image}[args.action]
                result = command(args, client, MacOSKeychain(), env)
            except KeyboardInterrupt:
                print("Stopped. Any temporary image or card will expire automatically.", file=sys.stderr)
                return 130
            if args.json:
                emit_json(result, sys.stdout)
            elif not args.preview and args.action == "demo":
                print("Tap the result to dismiss it, or wait 10 seconds.")
            return 0
        base_url = normalize_base_url(args.host)
        client = DeviceClient(base_url, args.timeout)
        keychain = MacOSKeychain()
        if args.command == "watch":
            account = keychain_account(client.base_url)
            token = resolve_token(keychain, account, env, client.base_url)
            return watch_events(args, client, token=token)
        result = execute_command(args, client, keychain, env)
        emit_json(sanitize(result))
        return 0 if result.get("ok", True) else 1
    except DeskError as exc:
        emit_json(exc.as_payload(), sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
