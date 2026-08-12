from __future__ import annotations

import importlib.util
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def load_module(path: Path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Cannot load {path}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[path.stem] = module
    spec.loader.exec_module(module)
    return module


def main() -> None:
    test_files = sorted((ROOT / "tests").glob("test_*.py"))
    total = 0
    for path in test_files:
        module = load_module(path)
        for name in sorted(dir(module)):
            if name.startswith("test_"):
                getattr(module, name)()
                total += 1
                print(f"ok {path.name}::{name}")
    print(f"{total} tests passed")


if __name__ == "__main__":
    main()
