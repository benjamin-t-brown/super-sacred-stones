#!/usr/bin/env python3
"""Build and run the offline check of the Vita save writer core.

Covers coalescing during an in-flight write, failed writes that are retained
and retried, and the synchronous fallback (tools/port/save_writer_test.c).
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def main() -> int:
    compiler = shutil.which("clang") or shutil.which("cc") or shutil.which("gcc")
    if not compiler:
        print("no C compiler found", file=sys.stderr)
        return 2
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / ("save_writer_test.exe" if sys.platform == "win32" else "save_writer_test")
        subprocess.run([compiler, "-Wall", "-Wextra", "-Werror", "-DSAVE_WRITER_COUNT=1", "-DSAVE_WRITER_MALLOC=TestMalloc", "-I", str(ROOT / "port/src"),
                        str(ROOT / "tools/port/save_writer_test.c"), str(ROOT / "port/src/save_writer.c"),
                        "-o", str(exe)], check=True, timeout=120)
        return subprocess.run([str(exe)], timeout=60).returncode


if __name__ == "__main__":
    sys.exit(main())
