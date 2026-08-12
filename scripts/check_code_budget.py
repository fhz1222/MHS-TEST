#!/usr/bin/env python3
"""Report added/deleted lines and require justification at 500 additions."""

import os
import subprocess
import sys


def main() -> int:
    base = sys.argv[1] if len(sys.argv) > 1 else "HEAD"
    result = subprocess.run(
        ["git", "diff", "--numstat", base, "--"],
        check=True,
        capture_output=True,
        text=True,
    )
    added = deleted = 0
    for line in result.stdout.splitlines():
        additions, deletions, _ = line.split("\t", 2)
        if additions != "-":
            added += int(additions)
        if deletions != "-":
            deleted += int(deletions)
    print(f"code budget: +{added} -{deleted} net={added - deleted}")
    if added < 500:
        return 0
    justification = os.environ.get("CODE_BUDGET_JUSTIFICATION", "").strip()
    if len(justification) < 40:
        print(
            "500+ added lines require CODE_BUDGET_JUSTIFICATION "
            "explaining why deletion or reuse is insufficient",
            file=sys.stderr,
        )
        return 1
    print(f"code budget justification: {justification}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
