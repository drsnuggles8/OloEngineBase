"""Generate ephemeral TLS credentials for a synthetic loopback run."""

import os
import shutil
import subprocess
from pathlib import Path


def fixture_certificate(directory):
    executable = shutil.which("openssl")
    if not executable and os.name == "nt":
        git_openssl = Path(os.environ["ProgramFiles"]) / "Git" / "usr" / "bin" / "openssl.exe"
        if git_openssl.is_file():
            executable = git_openssl
    if not executable:
        raise RuntimeError("OpenSSL command-line tools are required for fixture certificates")
    cert, key = directory / "fixture.pem", directory / "fixture-key.pem"
    subprocess.run(
        [
            executable, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
            "-subj", "/CN=Olo Feedback Fixture", "-addext", "subjectAltName=IP:127.0.0.1",
            "-keyout", key, "-out", cert,
        ],
        check=True, capture_output=True,
    )
    return cert, key
