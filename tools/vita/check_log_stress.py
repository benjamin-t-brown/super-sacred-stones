#!/usr/bin/env python3
"""Hardware stress check for the Vita background log writer.

Stages test/logstress.txt, launches the FE8_VITA_TEST build (four threads log
numbered lines with concurrent Port_VitaLogFlush calls at startup), pulls the
log and verifies that every `stress t=T n=NNNN` line appears exactly once, in
order per thread, unbroken and never interleaved with another line.

    python tools/vita/check_log_stress.py --vpk build-vita-test-eu/fe8.vpk
"""
from __future__ import annotations

import argparse
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import deploy  # noqa: E402

THREADS = 4
LINES = 300
LINE = re.compile(r"^stress t=(\d) n=(\d{4})$")


def verify(text: str) -> list[str]:
    """Problems found in the lines between the last begin/end markers."""
    lines = text.splitlines()
    begins = [i for i, line in enumerate(lines) if line.startswith("log stress begin")]
    if not begins:
        return ["no 'log stress begin' line in the log"]
    lines = lines[begins[-1]:]
    ends = [i for i, line in enumerate(lines) if line == "log stress end"]
    if not ends:
        return ["no 'log stress end' line after the begin line"]
    lines = lines[:ends[0]]
    problems = []
    seen: dict[int, list[int]] = {t: [] for t in range(THREADS)}
    for line in lines[1:]:
        match = LINE.match(line)
        if match:
            seen[int(match.group(1))].append(int(match.group(2)))
        elif "stress" in line or line.startswith("log: "):
            problems.append(f"garbled or dropped output: {line!r}")
    for thread, numbers in seen.items():
        if numbers != list(range(LINES)):
            missing = sorted(set(range(LINES)) - set(numbers))
            problems.append(f"thread {thread}: {len(numbers)} lines, missing {missing[:5]}, "
                            f"in order={numbers == sorted(numbers)}, duplicates={len(numbers) - len(set(numbers))}")
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ip", default=deploy.DEFAULT_IP)
    parser.add_argument("--vpk", type=Path, default=deploy.DEFAULT_VPK)
    parser.add_argument("--log-file", type=Path, help="verify a pulled log instead of running on the Vita")
    args = parser.parse_args()
    if args.log_file:
        problems = verify(args.log_file.read_text(encoding="utf-8", errors="replace"))
    else:
        vita = deploy.Vita(args.ip)
        try:
            vita.connect()
            vita.quit_app()
            vita.ensure_dir(deploy.TEST_DIR)
            vita.upload_bytes(b"1\n", deploy.TEST_DIR + "/logstress.txt")
            vita.remove(deploy.TEST_DIR + "/scenario.json")
            vita.deploy_vpk(args.vpk)
            log_name = deploy.ROM_NAME.replace(".gba", ".log")
            text = ""
            for _ in range(30):
                time.sleep(2)
                data = vita.download_bytes(f"{deploy.DATA_DIR}/{log_name}")
                text = (data or b"").decode("utf-8", errors="replace")
                if "log stress begin" in text and "log stress end" in text.rsplit("log stress begin", 1)[-1]:
                    break
            vita.quit_app()
            problems = verify(text)
        finally:
            try:
                vita.remove(deploy.TEST_DIR + "/logstress.txt")
                vita.quit_app()
            finally:
                vita.close()
    for problem in problems:
        print("FAIL", problem)
    if not problems:
        print(f"PASS log stress: {THREADS} threads x {LINES} lines, none lost, duplicated or interleaved")
    return 1 if problems else 0


if __name__ == "__main__":
    raise SystemExit(main())
