"""Exercise the native KESTREL report queue, fixture TLS, and the received trace."""

import argparse
import base64
import json
import os
import sqlite3
import subprocess
import sys
import tempfile
import threading
from contextlib import closing
from pathlib import Path

from fixture import fixture_certificate
from server import create_server

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "OloEditor" / "KestrelProject" / "Fixtures"))
from run_headless import replay_trace, require


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tests", type=Path, required=True)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory() as temporary:
        private = Path(temporary)
        cert, key = fixture_certificate(private)
        with create_server(private / "storage", cert, key) as fixture:
            worker = threading.Thread(target=fixture.serve_forever)
            worker.start()
            try:
                subprocess.run(
                    [args.tests.resolve(), "--gtest_filter=KestrelFeedback.*",
                     f"--gtest_output=xml:{output / 'native-feedback.xml'}"],
                    cwd=ROOT, timeout=90, check=True,
                    env={
                        **os.environ,
                        "OLO_FEEDBACK_TEST_ORIGIN": f"https://127.0.0.1:{fixture.server_port}",
                        "OLO_FEEDBACK_TEST_CA": str(cert),
                        "OLO_LOG_FILE": str(output / "native-feedback.log"),
                    },
                )
            finally:
                fixture.shutdown()
                worker.join()
            with closing(sqlite3.connect(fixture.storage.path)) as db:
                reports = db.execute("SELECT body FROM reports").fetchall()
        require(len(reports) == 1, "the native fixture must send exactly one report")
        report = json.loads(reports[0][0])
        require(report["text"] == "Synthetic feedback fixture", "unexpected submission")
        require([item["kind"] for item in report["attachments"]] == ["trace"], "unexpected attachment")
        trace = private / "received-trace.json"
        trace.write_bytes(base64.b64decode(report["attachments"][0]["data"], validate=True))
        checkpoint_count = len(json.loads(trace.read_bytes())["checkpoints"])
        replay = replay_trace(args.server.resolve(), trace, output / "received-trace-replay.json", checkpoint_count)
        evidence = {"reports": len(reports), "attachments": ["trace"], "checkpoints": checkpoint_count,
                    "commands_injected": replay["commands_injected"], "matched": replay["matched"]}
        (output / "feedback-evidence.json").write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")
        print(json.dumps(evidence))


if __name__ == "__main__":
    main()
