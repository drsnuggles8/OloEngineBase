import base64
import http.client
import json
import os
import sqlite3
import ssl
import subprocess
import tempfile
import threading
import unittest
import zlib
from contextlib import closing
from pathlib import Path
from unittest.mock import Mock, patch

from fixture import fixture_certificate
from server import (
    MAX_BODY, PNG_SIGNATURE, DeadlineReader, PrivateStorage, create_server, require_private_windows_acl,
    validate_report,
)


def report(**changes):
    return {
        "version": 1, "id": "a" * 32, "category": "positive", "text": "Synthetic report",
        "build": "fixture", "content": "synthetic-fingerprint", "diagnostics": False,
        "attachments": [], **changes,
    }


def attachment(kind, data, **changes):
    return {"kind": kind, "consent": True, "data": base64.b64encode(data).decode(), **changes}


def body(document):
    return json.dumps(document).encode()


def fixture_png():
    def chunk(kind, data):
        frame = kind + data
        return len(data).to_bytes(4, "big") + frame + zlib.crc32(frame).to_bytes(4, "big")

    return b"".join((
        PNG_SIGNATURE,
        chunk(b"IHDR", b"\0\0\0\1\0\0\0\1\x08\x06\0\0\0"),
        chunk(b"IDAT", zlib.compress(b"\0\xff\0\0\xff")),
        chunk(b"IEND", b""),
    ))


class ReportValidation(unittest.TestCase):
    def test_build_context_required(self):
        self.assertEqual(validate_report(body(report())), "a" * 32)
        for invalid in (
            report(version=True), report(text=" "), report(text="ø" * 2049), report(content=""),
            report(id="../reports"), report(diagnostics=1), report(attachments={}),
        ):
            with self.subTest(invalid=invalid.keys()), self.assertRaises(ValueError):
                validate_report(body(invalid))

    def test_separate_consent_and_size(self):
        log = attachment("log", b"synthetic diagnostic")
        self.assertEqual(validate_report(body(report(diagnostics=True, attachments=[log]))), "a" * 32)
        for diagnostics, attachments in (
            (False, [log]), (True, [{**log, "consent": False}]), (True, [log, log]),
            (True, [attachment("log", b"a" * (128 * 1024 + 1))]),
        ):
            with self.subTest(diagnostics=diagnostics), self.assertRaises(ValueError):
                validate_report(body(report(diagnostics=diagnostics, attachments=attachments)))

    def test_benchmark_report_version_is_specific_to_benchmarks(self):
        for version, mode, accepted in (
            (3, "benchmark", True), (3, "session", False), (4, "benchmark", False),
            (True, "benchmark", False), (1, "session", True),
        ):
            with self.subTest(version=version, mode=mode):
                payload = attachment("performance", body({"schemaVersion": version, "mode": mode}))
                data = body(report(diagnostics=True, attachments=[payload]))
                if accepted:
                    self.assertEqual(validate_report(data), "a" * 32)
                else:
                    with self.assertRaises(ValueError):
                        validate_report(data)

    def test_attachment_envelopes(self):
        expected = [
            attachment("screenshot", fixture_png()),
            attachment("log", b"Synthetic log\n"),
            attachment("save", b"SOLO".ljust(128, b"\0")),
            attachment("trace", body({"format": "olo-game-trace", "format_version": 1,
                                      "initial": {"kind": "fixture"}, "checkpoints": [{}]})),
            attachment("performance", body({"schemaVersion": 1, "mode": "session"})),
        ]
        self.assertEqual(validate_report(body(report(diagnostics=True, attachments=expected))), "a" * 32)
        self.assertEqual(validate_report(body(report(attachments=expected[:1]))), "a" * 32)
        with self.assertRaises(ValueError):
            validate_report(body(report(attachments=[attachment("screenshot", fixture_png() + b"trailing bytes")])))


class StoragePermissions(unittest.TestCase):
    def test_existing_storage_must_stay_private(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "reports"
            original = PrivateStorage(path)
            self.assertEqual(PrivateStorage(path).path, original.path)
            if os.name == "nt":
                subprocess.run(
                    ["icacls.exe", path, "/grant", "*S-1-5-32-545:(RX)"],
                    check=True, capture_output=True,
                )
            else:
                path.chmod(0o755)
            with self.assertRaisesRegex(ValueError, "must be private"):
                PrivateStorage(path)

    @unittest.skipUnless(os.name == "nt", "Windows ACL check")
    def test_windows_acl_check_runs_in_process(self):
        # CI run 49380010723: the check spawned powershell.exe with a 10 s timeout, and a cold
        # PowerShell start on a loaded runner raised TimeoutExpired. It must start no process.
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "reports"
            PrivateStorage(path)
            refuse = Mock(side_effect=AssertionError("the ACL check started a process"))
            with patch("subprocess.Popen", refuse), patch("os.system", refuse):
                self.assertEqual(PrivateStorage(path).path, path / "reports.sqlite3")
                require_private_windows_acl(path / "reports.sqlite3")
            refuse.assert_not_called()

    @unittest.skipUnless(os.name == "nt", "Windows ACL check")
    def test_windows_acl_refuses_shared_file_and_allows_deny_rules(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "reports"
            database = PrivateStorage(path).path
            # A Deny rule for another account takes access away, so the storage stays private.
            icacls(database, "/deny", "*S-1-5-7:(W)")
            require_private_windows_acl(database)
            icacls(database, "/grant", "*S-1-1-0:(R)")
            with self.assertRaisesRegex(ValueError, "must be private.*another account"):
                PrivateStorage(path)

    @unittest.skipUnless(os.name == "nt", "Windows ACL check")
    def test_windows_acl_check_fails_closed_when_unreadable(self):
        with tempfile.TemporaryDirectory() as temporary:
            with self.assertRaisesRegex(ValueError, "must be private"):
                require_private_windows_acl(Path(temporary) / "missing")


def icacls(path, *arguments):
    subprocess.run(["icacls.exe", path, *arguments], check=True, capture_output=True)


class ReadDeadline(unittest.TestCase):
    def test_deadline_is_absolute_across_reads(self):
        connection = Mock()
        connection.recv_into.return_value = 1
        with patch("server.time.monotonic", side_effect=[1.0, 2.25, 4.0]):
            reader = DeadlineReader(connection, 3)
            self.assertEqual(reader.readinto(bytearray(8)), 1)
            connection.settimeout.assert_called_once_with(1.75)
            with self.assertRaises(TimeoutError):
                reader.readinto(bytearray(8))
            connection.recv_into.assert_called_once()


class HttpsIntake(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.credentials = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.credentials.cleanup)
        cls.cert, cls.key = fixture_certificate(Path(cls.credentials.name))

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.storage = Path(directory.name) / "private"
        self.server = create_server(self.storage, self.cert, self.key, rate=5)
        self.addCleanup(self.server.server_close)
        thread = threading.Thread(target=self.server.serve_forever)
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(self.server.shutdown)

    def request(self, document=None, *, method="POST", path="/v1/reports", headers=None, trust=True):
        context = ssl.create_default_context(cafile=str(self.cert)) if trust else ssl.create_default_context()
        connection = http.client.HTTPSConnection("127.0.0.1", self.server.server_port, context=context, timeout=5)
        try:
            connection.request(method, path, body(document) if document is not None else None,
                               {"Content-Type": "application/json", **(headers or {})})
            response = connection.getresponse()
            return response.status, json.loads(response.read())
        finally:
            connection.close()

    def test_tls_private_storage_and_idempotent_ack(self):
        with self.assertRaises(ssl.SSLCertVerificationError):
            self.request(report(), trust=False)
        self.assertEqual(self.server.server_address[0], "127.0.0.1")
        self.assertEqual(self.request(report()), (201, {"id": "a" * 32}))
        self.assertEqual(self.request(report()), (200, {"id": "a" * 32}))
        self.assertEqual(self.request(report(text="Different report with the same ID"))[0], 409)
        self.assertEqual(self.request(method="GET", path="/reports.sqlite3")[0], 404)
        if os.name != "nt":
            self.assertEqual(self.storage.stat().st_mode & 0o077, 0)
        with closing(sqlite3.connect(self.storage / "reports.sqlite3")) as db:
            self.assertEqual(db.execute("SELECT id, body FROM reports").fetchall(), [("a" * 32, body(report()))])

    def test_bad_attachments_framing_body_limit_and_rate(self):
        for invalid in (
            attachment("screenshot", b"This is not a PNG"),
            attachment("save", b"File without the required save header"),
            attachment("log", b"synthetic", filename="../example"),
        ):
            self.assertEqual(self.request(report(diagnostics=True, attachments=[invalid]))[0], 400)
        self.assertEqual(self.request(headers={"Content-Length": str(MAX_BODY + 1)})[0], 413)
        self.assertEqual(self.request(headers={"Transfer-Encoding": "chunked"})[0], 415)
        self.assertEqual(self.request(report())[0], 429)
        with closing(sqlite3.connect(self.storage / "reports.sqlite3")) as db:
            self.assertEqual(db.execute("SELECT count(*) FROM reports").fetchone()[0], 0)


if __name__ == "__main__":
    unittest.main()
