from __future__ import annotations

import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any


ROOT = Path(__file__).resolve().parents[1]
COMPILER = ROOT / "build/cpp/amr_map_compiler"
SOURCE_MAP = ROOT / "examples/maps/mvp-simple-map.json"
GOLDEN_DIRECTORY = ROOT / "examples/maps/compiled/mvp-simple"
ARTIFACT_NAMES = (
    "gazebo-world.sdf",
    "manifest.json",
    "rmf-nav-graph.yaml",
    "ui-map.json",
    "vda5050-map.json",
)
CONCURRENT_PROCESSES = 12
COMPILE_OPTIONS = (
    "--rmf-building-name",
    "mhs_demo",
    "--rmf-level-name",
    "mvp_simple",
    "--gazebo-world-name",
    "mvp_simple",
)


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def run_cli(
    arguments: list[str], *, timeout: int = 60
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(COMPILER), *arguments],
        cwd=ROOT,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
        check=False,
    )


def parse_json_output(output: str, step: str) -> dict[str, Any]:
    for line in output.splitlines():
        line = line.strip()
        if not line.startswith("{"):
            continue
        try:
            value = json.loads(line)
        except json.JSONDecodeError:
            continue
        if isinstance(value, dict):
            return value
    raise RuntimeError(f"{step} did not emit a JSON object: {output}")


def compile_arguments(source: Path, output_directory: str) -> list[str]:
    return [
        "compile",
        str(source),
        "--output-dir",
        output_directory,
        *COMPILE_OPTIONS,
    ]


def compile_command(source: Path, output_directory: str) -> list[str]:
    return [str(COMPILER), *compile_arguments(source, output_directory)]


def expected_artifacts() -> dict[str, bytes]:
    return {
        name: (GOLDEN_DIRECTORY / name).read_bytes() for name in ARTIFACT_NAMES
    }


def assert_exact_artifacts(
    output_directory: Path, expected: dict[str, bytes]
) -> None:
    require(output_directory.is_dir(), "compiler did not create its output directory")
    actual_names = tuple(
        sorted(path.name for path in output_directory.iterdir() if path.is_file())
    )
    require(
        actual_names == tuple(sorted(ARTIFACT_NAMES)),
        f"unexpected artifact files: {actual_names}",
    )
    for name, payload in expected.items():
        require(
            (output_directory / name).read_bytes() == payload,
            f"artifact differs from golden: {name}",
        )


def assert_comments_rejected(
    source_text: str, temporary: Path
) -> dict[str, bool]:
    variants = {
        "line": source_text.replace("{", "{\n  // JSON comments are forbidden", 1),
        "block": source_text.replace(
            "{", "{\n  /* JSON comments are forbidden */", 1
        ),
    }
    results: dict[str, bool] = {}
    for name, payload in variants.items():
        path = temporary / f"comment-{name}.json"
        path.write_text(payload, encoding="utf-8")
        completed = run_cli(["validate", str(path)])
        require(
            completed.returncode == 2,
            f"{name} comment validation exited {completed.returncode}, expected 2",
        )
        response = parse_json_output(completed.stdout, f"{name} comment validation")
        issues = response.get("issues")
        require(isinstance(issues, list), f"{name} comment response has no issues")
        require(
            any(
                isinstance(issue, dict) and issue.get("code") == "INVALID_JSON"
                for issue in issues
            ),
            f"{name} comment was not rejected as INVALID_JSON",
        )
        results[name] = True
    return results


def assert_overflowing_number_rejected(source_text: str, temporary: Path) -> None:
    marker = '"speedLimit": 1.2'
    require(marker in source_text, "source map has no numeric overflow marker")
    payload = source_text.replace(marker, '"speedLimit": 1e400', 1)
    path = temporary / "overflowing-number.json"
    path.write_text(payload, encoding="utf-8")
    completed = run_cli(["validate", str(path)])
    require(
        completed.returncode == 2,
        f"overflowing JSON number exited {completed.returncode}, expected 2",
    )
    response = parse_json_output(completed.stdout, "overflowing JSON number")
    issues = response.get("issues")
    require(isinstance(issues, list), "overflowing number response has no issues")
    require(
        any(
            isinstance(issue, dict) and issue.get("code") == "INVALID_JSON"
            for issue in issues
        ),
        "overflowing JSON number was not rejected as INVALID_JSON",
    )


def assert_polluted_directory_is_immutable(
    source: Path, output_directory: Path
) -> None:
    extra = output_directory / "unexpected-extra.txt"
    extra.write_bytes(b"must remain untouched\n")
    paths = [output_directory / name for name in ARTIFACT_NAMES] + [extra]
    before = {
        path.name: (path.read_bytes(), path.stat().st_mtime_ns) for path in paths
    }

    completed = run_cli(compile_arguments(source, str(output_directory)))
    require(
        completed.returncode != 0,
        "compile accepted an output directory containing an extra file",
    )
    after_names = tuple(
        sorted(path.name for path in output_directory.iterdir() if path.is_file())
    )
    require(
        after_names == tuple(sorted((*ARTIFACT_NAMES, extra.name))),
        "failed polluted-directory compile changed the file set",
    )
    for path in paths:
        payload, modified_ns = before[path.name]
        require(path.read_bytes() == payload, f"failed compile changed {path.name}")
        require(
            path.stat().st_mtime_ns == modified_ns,
            f"failed compile rewrote {path.name}",
        )


def assert_runtime_bundle_validation(
    output_directory: Path, temporary: Path
) -> dict[str, Any]:
    manifest = output_directory / "manifest.json"
    validated = run_cli(
        ["runtime-validate", str(manifest), "--generation", "7"]
    )
    require(
        validated.returncode == 0,
        f"runtime bundle validation failed: {validated.stdout}",
    )
    response = parse_json_output(validated.stdout, "runtime bundle validation")
    require(response.get("success") is True, "runtime validation did not succeed")
    require(
        response.get("activationGeneration") == 7,
        "runtime validation lost the requested activation generation",
    )
    require(
        response.get("siteCode") == "SITE_DEMO"
        and response.get("mapVersion") == "0.1.0",
        "runtime validation returned the wrong map identity",
    )
    require(
        response.get("waypoints") == 6
        and response.get("directedLanes") == 10
        and response.get("locations") == 3,
        "runtime validation returned the wrong bundle counts",
    )

    invalid_generation = run_cli(
        ["runtime-validate", str(manifest), "--generation", "0"]
    )
    require(
        invalid_generation.returncode != 0,
        "runtime validation accepted activation generation zero",
    )

    tampered_directory = temporary / "tampered-runtime-bundle"
    shutil.copytree(output_directory, tampered_directory)
    mapping = tampered_directory / "vda5050-map.json"
    mapping.write_bytes(mapping.read_bytes() + b"\n")
    tampered = run_cli(
        ["runtime-validate", str(tampered_directory / "manifest.json")]
    )
    require(
        tampered.returncode != 0,
        "runtime validation accepted an artifact with a mismatched digest",
    )
    require(
        "SHA-256" in tampered.stdout,
        "tampered runtime bundle failed for an unexpected reason",
    )

    polluted_directory = temporary / "polluted-runtime-bundle"
    shutil.copytree(output_directory, polluted_directory)
    (polluted_directory / "unexpected.txt").write_text(
        "strict bundles reject undeclared files\n", encoding="utf-8"
    )
    polluted = run_cli(
        ["runtime-validate", str(polluted_directory / "manifest.json")]
    )
    require(
        polluted.returncode != 0,
        "runtime validation accepted an undeclared bundle file",
    )
    require(
        "extra file" in polluted.stdout,
        "polluted runtime bundle failed for an unexpected reason",
    )
    return {
        "activationGeneration": 7,
        "artifactDigestFenced": True,
        "exactFileSetFenced": True,
        "identity": f"{response['siteCode']}/{response['mapVersion']}",
        "invalidGenerationFenced": True,
    }


def run_concurrent_compiles(
    source: Path, output_directory: Path, expected: dict[str, bytes]
) -> dict[str, int]:
    require(not output_directory.exists(), "concurrent output already exists")
    command = compile_command(source, str(output_directory))
    processes: list[subprocess.Popen[str]] = []
    results: list[tuple[int, str]] = []
    try:
        for _ in range(CONCURRENT_PROCESSES):
            processes.append(
                subprocess.Popen(
                    command,
                    cwd=ROOT,
                    text=True,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                )
            )
        deadline_seconds = 90
        for process in processes:
            output, _ = process.communicate(timeout=deadline_seconds)
            results.append((int(process.returncode), output))
    except BaseException:
        for process in processes:
            if process.poll() is None:
                process.kill()
        for process in processes:
            if process.poll() is None:
                process.wait(timeout=5)
        raise

    failures = [
        {"index": index, "exitCode": code, "output": output}
        for index, (code, output) in enumerate(results)
        if code != 0
    ]
    require(not failures, f"concurrent compiles failed: {failures}")

    responses = [
        parse_json_output(output, f"concurrent compile {index}")
        for index, (_, output) in enumerate(results)
    ]
    require(
        all(response.get("success") is True for response in responses),
        "a concurrent compiler did not report success",
    )
    assert_exact_artifacts(output_directory, expected)

    temporary_prefix = "." + output_directory.name + ".tmp-"
    leftovers = sorted(
        path.name
        for path in output_directory.parent.iterdir()
        if path.name.startswith(temporary_prefix)
    )
    require(not leftovers, f"concurrent compile left temporary paths: {leftovers}")

    replayed = sum(
        response.get("idempotentReplay") is True for response in responses
    )
    created = sum(
        response.get("idempotentReplay") is False for response in responses
    )
    require(created == 1, f"expected one concurrent creator, got {created}")
    require(
        replayed == CONCURRENT_PROCESSES - 1,
        f"expected {CONCURRENT_PROCESSES - 1} replays, got {replayed}",
    )
    return {"processes": len(results), "created": created, "replayed": replayed}


def main() -> int:
    if not COMPILER.is_file():
        print(
            "missing build/cpp/amr_map_compiler; run `make cpp-build` first",
            file=sys.stderr,
        )
        return 2
    if not SOURCE_MAP.is_file():
        print("missing examples/maps/mvp-simple-map.json", file=sys.stderr)
        return 2
    missing_golden = [
        str((GOLDEN_DIRECTORY / name).relative_to(ROOT))
        for name in ARTIFACT_NAMES
        if not (GOLDEN_DIRECTORY / name).is_file()
    ]
    if missing_golden:
        print("missing golden artifacts: " + ", ".join(missing_golden), file=sys.stderr)
        return 2

    expected = expected_artifacts()
    source_text = SOURCE_MAP.read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="mhs-map-cli-") as directory:
        temporary = Path(directory)
        comment_results = assert_comments_rejected(source_text, temporary)
        assert_overflowing_number_rejected(source_text, temporary)

        trailing_output = temporary / "trailing-slash-output"
        trailing_argument = str(trailing_output) + "/"
        first = run_cli(compile_arguments(SOURCE_MAP, trailing_argument))
        require(first.returncode == 0, f"trailing-slash compile failed: {first.stdout}")
        first_response = parse_json_output(first.stdout, "trailing-slash compile")
        require(first_response.get("success") is True, "compile did not report success")
        require(
            first_response.get("idempotentReplay") is False,
            "first compile was incorrectly reported as a replay",
        )
        assert_exact_artifacts(trailing_output, expected)

        replay = run_cli(compile_arguments(SOURCE_MAP, trailing_argument))
        require(replay.returncode == 0, f"exact replay failed: {replay.stdout}")
        replay_response = parse_json_output(replay.stdout, "exact compile replay")
        require(
            replay_response.get("idempotentReplay") is True,
            "exact compile replay was not identified",
        )

        runtime_validation = assert_runtime_bundle_validation(
            trailing_output, temporary
        )

        assert_polluted_directory_is_immutable(SOURCE_MAP, trailing_output)

        concurrent_output = temporary / "concurrent-output"
        concurrency = run_concurrent_compiles(
            SOURCE_MAP, concurrent_output, expected
        )

        summary = {
            "success": True,
            "commentValidation": comment_results,
            "overflowingNumberRejected": True,
            "trailingSlashOutput": True,
            "goldenByteEquality": True,
            "exactReplay": True,
            "runtimeValidation": runtime_validation,
            "pollutedDirectoryFenced": True,
            "concurrency": concurrency,
            "temporaryPathsCleaned": True,
            "artifacts": list(ARTIFACT_NAMES),
        }

    print(json.dumps(summary, ensure_ascii=False, sort_keys=True))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except subprocess.TimeoutExpired as error:
        print(f"command timed out after {error.timeout}s", file=sys.stderr)
        raise SystemExit(124)
    except (OSError, RuntimeError, ValueError) as error:
        print(str(error), file=sys.stderr)
        raise SystemExit(1)
