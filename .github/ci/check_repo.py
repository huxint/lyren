#!/usr/bin/env python3
"""Lightweight repository hygiene checks aligned with AGENTS.md."""

from __future__ import annotations

import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
FORBIDDEN_PUNCT = re.compile(r"[（），：？、「」『』]")


def check_zh_json() -> list[str]:
    path = ROOT / "assets/i18n/zh.json"
    errors: list[str] = []
    seen: set[str] = set()

    def hook(pairs: list[tuple[str, object]]) -> dict[str, object]:
        out: dict[str, object] = {}
        for k, v in pairs:
            if k in seen:
                errors.append(f"{path.relative_to(ROOT)}: duplicate key {k!r}")
            seen.add(k)
            out[k] = v
        return out

    try:
        data = json.loads(path.read_text("utf-8"), object_pairs_hook=hook)
    except Exception as exc:
        return [f"{path.relative_to(ROOT)}: invalid JSON: {exc}"]

    if not isinstance(data, dict):
        return [f"{path.relative_to(ROOT)}: root must be a JSON object"]

    for key, val in data.items():
        if not isinstance(val, str):
            errors.append(f"{path.relative_to(ROOT)}: non-string value for {key!r}")
            continue
        if FORBIDDEN_PUNCT.search(val):
            errors.append(f"{path.relative_to(ROOT)}: forbidden punctuation in {key!r} -> {val!r}")
    return errors


def check_deps_cmake() -> list[str]:
    path = ROOT / "cmake/Deps.cmake"
    text = path.read_text("utf-8")
    errors: list[str] = []
    blocks = re.findall(r"FetchContent_Declare\s*\(([^)]+)\)", text, re.DOTALL)
    if not blocks:
        return [f"{path.relative_to(ROOT)}: no FetchContent_Declare entries found"]
    for block in blocks:
        tokens = block.split()
        name = tokens[0] if tokens else "<unknown>"
        if "URL" not in tokens or not any(t.startswith("SHA256=") for t in tokens):
            errors.append(f"{path.relative_to(ROOT)}: {name} must pin URL and SHA256")
    return errors


def check_desktop_file() -> list[str]:
    path = ROOT / "assets/lyren.desktop"
    if not path.is_file():
        return [f"missing {path.relative_to(ROOT)}"]
    text = path.read_text("utf-8")
    errors: list[str] = []
    for required in ("Name=Lyren", "Exec=lyren", "Icon=lyren", "StartupWMClass=lyren"):
        if required not in text:
            errors.append(f"{path.relative_to(ROOT)}: missing {required!r}")
    return errors


def main() -> int:
    errors = [
        *check_zh_json(),
        *check_deps_cmake(),
        *check_desktop_file(),
    ]
    if errors:
        for err in errors:
            print(f"error: {err}", file=sys.stderr)
        return 1
    print("repo checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
