#!/usr/bin/env python3
"""WASM Brotli size gate for MoonLite CI.

Scans a build directory for .wasm artifacts, computes Brotli (quality 11) sizes and
fails if any artifact grows by more than the allowed per-commit delta over the
checked-in baseline (default +30 KB), or if the core runtime exceeds 1.8 MB Brotli.
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

MAX_CORE_BROTLI_BYTES = int(1.8 * 1024 * 1024)
MAX_STUDIO_BROTLI_BYTES = int(1.5 * 1024 * 1024)
DEFAULT_THRESHOLD = 30 * 1024


def brotli_size(data: bytes) -> int:
    try:
        import brotli  # type: ignore

        return len(brotli.compress(data, quality=11))
    except ImportError:
        pass
    try:
        out = subprocess.run(
            ["brotli", "-q", "11", "-c"],
            input=data,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=True,
        )
        return len(out.stdout)
    except (FileNotFoundError, subprocess.CalledProcessError):
        pass
    node_script = (
        "const z=require('zlib');const chunks=[];"
        "process.stdin.on('data',c=>chunks.push(c));"
        "process.stdin.on('end',()=>{const d=Buffer.concat(chunks);"
        "console.log(z.brotliCompressSync(d,"
        "{params:{[z.constants.BROTLI_PARAM_QUALITY]:11}}).length);});"
    )
    try:
        out = subprocess.run(
            ["node", "-e", node_script],
            input=data,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=True,
        )
        return int(out.stdout.decode().strip())
    except (FileNotFoundError, subprocess.CalledProcessError, ValueError) as exc:
        raise SystemExit(f"brotli unavailable (pip install brotli or provide node): {exc}")


def find_wasm(build_dir: Path) -> dict[str, Path]:
    found: dict[str, Path] = {}
    for path in sorted(build_dir.rglob("*.wasm")):
        rel = path.relative_to(build_dir)
        if "_deps" in rel.parts or "CMakeFiles" in rel.parts:
            continue
        found[rel.stem] = path
    return found


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", default="build-wasm")
    parser.add_argument("--baseline", default="tools/ci/wasm_size_baseline.json")
    parser.add_argument("--threshold", type=int, default=DEFAULT_THRESHOLD)
    parser.add_argument("--update-baseline", action="store_true")
    args = parser.parse_args()

    build_dir = Path(args.build_dir)
    baseline_path = Path(args.baseline)
    artifacts = find_wasm(build_dir)
    if not artifacts:
        print(f"ERROR: no .wasm artifacts found under {build_dir}", file=sys.stderr)
        return 1

    sizes: dict[str, dict[str, int]] = {}
    print(f"{'artifact':32s} {'raw':>12s} {'brotli':>12s}")
    for name, path in artifacts.items():
        raw = path.read_bytes()
        br = brotli_size(raw)
        sizes[name] = {"raw": len(raw), "brotli": br}
        print(f"{name:32s} {len(raw)/1024:10.1f}KB {br/1024:10.1f}KB")

    baseline: dict[str, int] = {}
    if baseline_path.exists():
        baseline = json.loads(baseline_path.read_text(encoding="utf-8")).get("artifacts", {})

    failures: list[str] = []
    if baseline and not args.update_baseline:
        for name, info in sizes.items():
            prev = baseline.get(name)
            if prev is None:
                print(f"NEW artifact {name}: {info['brotli']} bytes (baseline has no entry)")
                continue
            delta = info["brotli"] - int(prev)
            if delta > args.threshold:
                failures.append(
                    f"{name} grew by {delta} bytes Brotli (> +{args.threshold} budget)"
                )
            else:
                print(f"{name}: delta {delta:+d} bytes Brotli (budget +{args.threshold})")

    core = sizes.get("moonlite_vertical_slice")
    if core and core["brotli"] > MAX_CORE_BROTLI_BYTES:
        failures.append(
            f"moonlite_vertical_slice Brotli {core['brotli']} > core budget {MAX_CORE_BROTLI_BYTES}"
        )
    studio = sizes.get("moonlite_studio")
    if studio and studio["brotli"] > MAX_STUDIO_BROTLI_BYTES:
        failures.append(
            f"moonlite_studio Brotli {studio['brotli']} > studio budget {MAX_STUDIO_BROTLI_BYTES}"
        )

    if args.update_baseline:
        payload = {
            "artifacts": {k: v["brotli"] for k, v in sorted(sizes.items())},
            "threshold_bytes": args.threshold,
            "core_max_brotli_bytes": MAX_CORE_BROTLI_BYTES,
            "studio_max_brotli_bytes": MAX_STUDIO_BROTLI_BYTES,
        }
        baseline_path.parent.mkdir(parents=True, exist_ok=True)
        baseline_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
        print(f"Updated {baseline_path}")

    if failures:
        for failure in failures:
            print(f"FAIL: {failure}", file=sys.stderr)
        return 1
    print("WASM Brotli size gate: OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
