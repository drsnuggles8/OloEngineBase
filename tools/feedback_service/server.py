"""HTTPS intake for player-initiated reports. The fixture binds IPv4 loopback."""

import argparse
import base64
import hashlib
import io
import json
import os
import re
import sqlite3
import ssl
import sys
import time
import zlib
from collections import deque
from contextlib import closing
from functools import cache
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path

MIB = 1024 * 1024
MAX_BODY = 24 * MIB
MAX_ATTACHMENTS = 16 * MIB
ATTACHMENT_LIMITS = {
    "screenshot": 4 * MIB,
    "log": 128 * 1024,
    "save": 12 * MIB,
    "trace": 12 * MIB,
    "performance": 64 * 1024,
}
FIELDS = {"version", "id", "category", "text", "build", "content", "diagnostics", "attachments"}
REPORT_ID = re.compile(r"[0-9a-f]{32}")
TOKEN = re.compile(r"[a-z0-9][a-z0-9_-]{0,31}")
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def reject_constant(_value):
    raise ValueError("JSON constants must be finite")


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("duplicate key")
        result[key] = value
    return result


def json_document(data):
    return json.loads(
        data.decode("utf-8"), object_pairs_hook=unique_object, parse_constant=reject_constant
    )


def validate_png(data):
    """Check the PNG container without inflating or interpreting image data."""
    if not data.startswith(PNG_SIGNATURE):
        raise ValueError("invalid PNG signature")
    offset = len(PNG_SIGNATURE)
    seen_data = False
    while len(data) - offset >= 12:
        size = int.from_bytes(data[offset : offset + 4], "big")
        chunk = data[offset + 4 : offset + 8]
        end = offset + 8 + size
        if end + 4 > len(data):
            break
        if zlib.crc32(memoryview(data)[offset + 4 : end]) != int.from_bytes(data[end : end + 4], "big"):
            break
        if offset == len(PNG_SIGNATURE):
            if chunk != b"IHDR" or size != 13:
                break
            width = int.from_bytes(data[offset + 8 : offset + 12], "big")
            height = int.from_bytes(data[offset + 12 : offset + 16], "big")
            if not (1 <= width <= 4096 and 1 <= height <= 4096):
                break
        elif chunk == b"IDAT":
            seen_data = True
        elif chunk == b"IEND":
            if size == 0 and seen_data and end + 4 == len(data):
                return
            break
        elif chunk == b"IHDR":
            break
        offset = end + 4
    raise ValueError("invalid PNG container")


def validate_attachment(kind, data):
    if kind == "screenshot":
        validate_png(data)
    elif kind == "save":
        if len(data) < 128 or not data.startswith(b"SOLO"):
            raise ValueError("invalid save header")
    elif kind == "log":
        if "\x00" in data.decode("utf-8"):
            raise ValueError("log must be UTF-8 text")
    else:
        document = json_document(data)
        if not isinstance(document, dict):
            raise ValueError("diagnostic must be a JSON object")
        if kind == "trace" and not (
            document.get("format") == "olo-game-trace"
            and type(document.get("format_version")) is int
            and isinstance(document.get("initial"), dict)
            and isinstance(document.get("checkpoints"), list)
            and document["checkpoints"]
        ):
            raise ValueError("invalid trace envelope")
        if kind == "performance" and not (
            type(document.get("schemaVersion")) is int
            and (document["schemaVersion"], document.get("mode")) in (
                (1, "session"), (1, "benchmark"), (3, "benchmark"),
            )
        ):
            raise ValueError("invalid performance report envelope")


def bounded_text(value, limit):
    return (
        isinstance(value, str)
        and 0 < len(value.encode("utf-8")) <= limit
        and bool(value.strip())
        and "\x00" not in value
    )


def validate_report(body):
    report = json_document(body)
    if not isinstance(report, dict) or report.keys() != FIELDS:
        raise ValueError("invalid report fields")
    if type(report["version"]) is not int or report["version"] != 1:
        raise ValueError("unsupported schema version")
    if not isinstance(report["id"], str) or not REPORT_ID.fullmatch(report["id"]):
        raise ValueError("invalid report ID")
    if not isinstance(report["category"], str) or not TOKEN.fullmatch(report["category"]):
        raise ValueError("invalid category")
    if not all(bounded_text(report[field], limit) for field, limit in (
        ("text", 4096), ("build", 128), ("content", 128)
    )):
        raise ValueError("invalid text or build context")
    if type(report["diagnostics"]) is not bool or not isinstance(report["attachments"], list):
        raise ValueError("invalid consent or attachment list")
    if len(report["attachments"]) > len(ATTACHMENT_LIMITS):
        raise ValueError("too many attachments")
    used = set()
    total = 0
    for attachment in report["attachments"]:
        if not isinstance(attachment, dict) or attachment.keys() != {"kind", "consent", "data"}:
            raise ValueError("invalid attachment fields")
        kind = attachment["kind"]
        if not isinstance(kind, str) or kind not in ATTACHMENT_LIMITS or kind in used:
            raise ValueError("invalid or duplicate attachment kind")
        if attachment["consent"] is not True or (kind != "screenshot" and not report["diagnostics"]):
            raise ValueError("attachment has no consent")
        encoded = attachment["data"]
        limit = ATTACHMENT_LIMITS[kind]
        if not isinstance(encoded, str) or not 0 < len(encoded) <= (limit + 2) // 3 * 4:
            raise ValueError("attachment exceeds its limit or is empty")
        data = base64.b64decode(encoded, validate=True)
        total += len(data)
        if not data or len(data) > limit or total > MAX_ATTACHMENTS:
            raise ValueError("attachment exceeds its limit or is empty")
        validate_attachment(kind, data)
        used.add(kind)
    return report["id"]


class PrivateStorage:
    def __init__(self, directory):
        if os.name == "nt" and sys.version_info < (3, 13):
            raise RuntimeError("Python 3.13 or newer is required for private Windows storage")
        directory.mkdir(mode=0o700, parents=True, exist_ok=True)
        linked = directory.is_symlink() or (os.name == "nt" and directory.is_junction())
        if linked or (os.name != "nt" and directory.stat().st_mode & 0o077):
            raise ValueError("storage directory must be private")
        self.path = directory / "reports.sqlite3"
        known_files = [self.path, *(self.path.with_name(self.path.name + suffix) for suffix in ("-journal", "-wal", "-shm"))]
        for path in (directory, *known_files):
            if path.is_symlink():
                raise ValueError("storage files must be local")
            if os.name == "nt" and path.exists():
                require_private_windows_acl(path)
        # A private directory also protects any SQLite journal files.
        with closing(sqlite3.connect(self.path, timeout=1)) as db, db:
            db.execute("CREATE TABLE IF NOT EXISTS reports (id TEXT PRIMARY KEY, digest BLOB, body BLOB)")

    def store(self, report_id, body):
        digest = hashlib.sha256(body).digest()
        with closing(sqlite3.connect(self.path, timeout=1)) as db, db:
            cursor = db.execute(
                "INSERT OR IGNORE INTO reports VALUES (?, ?, ?)", (report_id, digest, body)
            )
            if cursor.rowcount:
                return 201
            previous, = db.execute("SELECT digest FROM reports WHERE id = ?", (report_id,)).fetchone()
            return 200 if previous == digest else 409


# Owner Rights, LocalSystem and BUILTIN\Administrators may hold access besides the current user.
PRIVATE_ACL_SIDS = ("S-1-3-4", "S-1-5-18", "S-1-5-32-544")
# ACCESS_DENIED_ACE_TYPE and its object, callback and callback-object forms only take access away.
DENY_ACE_TYPES = {1, 6, 10, 12}
ACCESS_ALLOWED_ACE_TYPE = 0


@cache
def _windows_security_api():
    """Bind the advapi32 calls the ACL check uses, in-process (no child process, no timeout)."""
    import ctypes
    from ctypes import wintypes

    advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    void_p = ctypes.c_void_p
    signatures = {
        (advapi32, "GetNamedSecurityInfoW"): (wintypes.DWORD, [
            wintypes.LPCWSTR, ctypes.c_int, wintypes.DWORD, ctypes.POINTER(void_p),
            ctypes.POINTER(void_p), ctypes.POINTER(void_p), ctypes.POINTER(void_p),
            ctypes.POINTER(void_p),
        ]),
        (advapi32, "GetAce"): (wintypes.BOOL, [void_p, wintypes.DWORD, ctypes.POINTER(void_p)]),
        (advapi32, "IsValidSid"): (wintypes.BOOL, [void_p]),
        (advapi32, "ConvertSidToStringSidW"): (wintypes.BOOL, [void_p, ctypes.POINTER(wintypes.LPWSTR)]),
        (advapi32, "OpenProcessToken"): (wintypes.BOOL, [wintypes.HANDLE, wintypes.DWORD, ctypes.POINTER(wintypes.HANDLE)]),
        (advapi32, "GetTokenInformation"): (wintypes.BOOL, [
            wintypes.HANDLE, ctypes.c_int, void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
        ]),
        (kernel32, "GetCurrentProcess"): (wintypes.HANDLE, []),
        (kernel32, "CloseHandle"): (wintypes.BOOL, [wintypes.HANDLE]),
        (kernel32, "LocalFree"): (void_p, [void_p]),
    }
    for (library, name), (restype, argtypes) in signatures.items():
        function = getattr(library, name)
        function.restype, function.argtypes = restype, argtypes
    return ctypes, wintypes, advapi32, kernel32


def _sid_string(ctypes, wintypes, advapi32, kernel32, sid):
    if not sid or not advapi32.IsValidSid(sid):
        raise ValueError("storage ACL holds an invalid SID")
    text = wintypes.LPWSTR()
    if not advapi32.ConvertSidToStringSidW(sid, ctypes.byref(text)):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        return text.value
    finally:
        kernel32.LocalFree(text)


def _current_user_sid(ctypes, wintypes, advapi32, kernel32):
    token = wintypes.HANDLE()
    if not advapi32.OpenProcessToken(kernel32.GetCurrentProcess(), 0x0008, ctypes.byref(token)):  # TOKEN_QUERY
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        size = wintypes.DWORD()
        advapi32.GetTokenInformation(token, 1, None, 0, ctypes.byref(size))  # TokenUser
        buffer = ctypes.create_string_buffer(size.value)
        if not advapi32.GetTokenInformation(token, 1, buffer, size, ctypes.byref(size)):
            raise ctypes.WinError(ctypes.get_last_error())
        # TOKEN_USER starts with SID_AND_ATTRIBUTES, whose first field is the PSID.
        sid = ctypes.cast(buffer, ctypes.POINTER(ctypes.c_void_p)).contents.value
        return _sid_string(ctypes, wintypes, advapi32, kernel32, sid)
    finally:
        kernel32.CloseHandle(token)


def require_private_windows_acl(path):
    """Refuse an existing Windows path shared with another account.

    Fails closed: a missing DACL, an owner or Allow ACE for any other account, an ACE type it cannot
    read, or any API failure raises ValueError.
    """
    try:
        api = _windows_security_api()
        ctypes, wintypes, advapi32, kernel32 = api
        allowed = {_current_user_sid(*api), *PRIVATE_ACL_SIDS}
        owner, dacl, descriptor = ctypes.c_void_p(), ctypes.c_void_p(), ctypes.c_void_p()
        # SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION
        error = advapi32.GetNamedSecurityInfoW(
            str(path.resolve()), 1, 0x1 | 0x4, ctypes.byref(owner), None, ctypes.byref(dacl), None,
            ctypes.byref(descriptor),
        )
        if error:
            raise ctypes.WinError(error)
        try:
            if not dacl.value:
                raise ValueError("storage has no DACL, so every account may access it")
            if _sid_string(*api, owner.value) not in allowed:
                raise ValueError("storage is owned by another account")
            # ACL header: BYTE AclRevision, BYTE Sbz1, WORD AclSize, WORD AceCount, WORD Sbz2.
            ace_count = ctypes.cast(dacl, ctypes.POINTER(ctypes.c_uint16))[2]
            for index in range(ace_count):
                ace = ctypes.c_void_p()
                if not advapi32.GetAce(dacl, index, ctypes.byref(ace)):
                    raise ctypes.WinError(ctypes.get_last_error())
                ace_type = ctypes.cast(ace, ctypes.POINTER(ctypes.c_ubyte))[0]
                if ace_type in DENY_ACE_TYPES:
                    continue
                if ace_type != ACCESS_ALLOWED_ACE_TYPE:
                    raise ValueError(f"storage ACL holds an unsupported ACE type {ace_type}")
                # ACCESS_ALLOWED_ACE: 4-byte ACE_HEADER, 4-byte mask, then the SID.
                if _sid_string(*api, ace.value + 8) not in allowed:
                    raise ValueError("storage grants access to another account")
        finally:
            kernel32.LocalFree(descriptor)
    except (OSError, ValueError) as error:
        raise ValueError(f"storage directory and files must be private: {path}: {error}") from error


class IntakeServer(HTTPServer):
    # This fixture is deliberately single-threaded, with bounded requests and no
    # remote listener. A production deployment is a separate hosting decision.
    def __init__(self, storage, tls, port=0, rate=8):
        self.storage = storage
        self.tls = tls
        self.arrivals = deque()
        self.rate = rate
        super().__init__(("127.0.0.1", port), IntakeHandler)

    def get_request(self):
        connection, address = super().get_request()
        connection.settimeout(3)
        try:
            return self.tls.wrap_socket(connection, server_side=True), address
        except OSError:
            connection.close()
            raise

    def admit(self):
        now = time.monotonic()
        while self.arrivals and self.arrivals[0] <= now - 60:
            self.arrivals.popleft()
        if len(self.arrivals) >= self.rate:
            return False
        self.arrivals.append(now)
        return True

    def handle_error(self, _request, _address):
        # Disconnects and malformed requests can contain raw tester data.
        pass


class DeadlineReader(io.RawIOBase):
    def __init__(self, connection, seconds):
        super().__init__()
        self.connection = connection
        self.set_deadline(seconds)

    def set_deadline(self, seconds):
        self.deadline = time.monotonic() + seconds

    def readable(self):
        return True

    def readinto(self, buffer):
        remaining = self.deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("request read deadline")
        self.connection.settimeout(min(remaining, 3))
        return self.connection.recv_into(buffer)


class IntakeHandler(BaseHTTPRequestHandler):
    def setup(self):
        super().setup()
        self.rfile.close()
        self.reader = DeadlineReader(self.connection, 3)
        self.rfile = io.BufferedReader(self.reader)

    def log_message(self, *_args):
        pass

    def respond(self, status, **fields):
        body = json.dumps(fields).encode("ascii")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        if status == 429:
            self.send_header("Retry-After", "60")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        self.respond(404, error="unknown route")

    def do_POST(self):
        if self.path != "/v1/reports":
            self.respond(404, error="unknown route")
            return
        if not self.server.admit():
            self.respond(429, error="rate limit")
            return
        if self.headers.get("Transfer-Encoding") is not None or self.headers.get_content_type() != "application/json":
            self.respond(415, error="expected JSON with a content length")
            return
        lengths = self.headers.get_all("Content-Length", [])
        if len(lengths) != 1 or not re.fullmatch(r"[1-9][0-9]{0,8}", lengths[0]):
            self.respond(411, error="invalid content length")
            return
        size = int(lengths[0])
        if size > MAX_BODY:
            self.respond(413, error="report too large")
            return
        try:
            body = self.read_body(size)
            report_id = validate_report(body)
        except (ValueError, RecursionError):
            self.respond(400, error="invalid report or attachment")
            return
        except TimeoutError:
            self.respond(408, error="request timed out")
            return
        try:
            status = self.server.storage.store(report_id, body)
        except sqlite3.Error:
            self.respond(503, error="storage unavailable")
            return
        if status == 409:
            self.respond(status, error="report ID already used")
        else:
            self.respond(status, id=report_id)

    def read_body(self, size):
        self.reader.set_deadline(10)
        body = bytearray()
        while len(body) < size:
            chunk = self.rfile.read1(min(size - len(body), 64 * 1024))
            if not chunk:
                raise ValueError("truncated request")
            body.extend(chunk)
        return bytes(body)


def create_server(directory, cert, key, *, port=0, rate=8):
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.minimum_version = ssl.TLSVersion.TLSv1_2
    tls.load_cert_chain(cert, key)
    return IntakeServer(PrivateStorage(directory), tls, port, rate)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--storage", type=Path, required=True)
    parser.add_argument("--cert", type=Path, required=True)
    parser.add_argument("--key", type=Path, required=True)
    parser.add_argument("--port", type=int, default=0)
    args = parser.parse_args()
    with create_server(args.storage, args.cert, args.key, port=args.port) as server:
        print(f"https://127.0.0.1:{server.server_port}", flush=True)
        server.serve_forever()


if __name__ == "__main__":
    main()
