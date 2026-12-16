"""Run a read-only stage B command with its inherited streams. Only a clean exit publishes success."""
from pathlib import Path
import subprocess
import sys


if __name__ == "__main__":
    code = subprocess.run(sys.argv[2:]).returncode
    if code == 0:
        Path(sys.argv[1]).touch(exist_ok=False)
    sys.exit(code)
