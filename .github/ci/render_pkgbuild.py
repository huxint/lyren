#!/usr/bin/env python3
"""Render Arch PKGBUILD from packaging/arch/PKGBUILD.in and cmake/Deps.cmake."""

from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]


def parse_deps(path: pathlib.Path) -> list[tuple[str, str, str]]:
    text = path.read_text("utf-8")
    deps: list[tuple[str, str, str]] = []
    for block in re.findall(r"FetchContent_Declare\s*\(([^)]+)\)", text, re.DOTALL):
        tokens = block.split()
        if not tokens:
            continue
        name = tokens[0]
        url = ""
        sha256 = ""
        for idx, tok in enumerate(tokens):
            if tok == "URL" and idx + 1 < len(tokens):
                url = tokens[idx + 1]
            elif tok.startswith("SHA256="):
                sha256 = tok.split("=", 1)[1]
        if not url or not sha256:
            raise ValueError(f"Incomplete FetchContent_Declare entry: {name}")
        deps.append((name, url, sha256))
    if not deps:
        raise ValueError(f"No FetchContent_Declare entries found in {path}")
    return deps


def dep_archive_name(name: str, url: str, sha256: str) -> str:
    ext = ".tar.xz" if url.endswith(".tar.xz") else ".tar.gz"
    return f"lyren-dep-{name}-{sha256[:8]}{ext}"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", required=True, help="Release version without leading v")
    parser.add_argument("--pkgrel", default="1", help="Arch package release number")
    parser.add_argument("--source-sha256", required=True, help="SHA256 of the lyren release tarball")
    parser.add_argument("--template", type=pathlib.Path, default=ROOT / "packaging/arch/PKGBUILD.in")
    parser.add_argument("--deps-cmake", type=pathlib.Path, default=ROOT / "cmake/Deps.cmake")
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()

    deps = parse_deps(args.deps_cmake)
    dep_sources: list[str] = []
    dep_noextract: list[str] = []
    dep_sha256s: list[str] = []
    dep_extracts: list[str] = []
    dep_cmake_args: list[str] = []

    for name, url, sha256 in deps:
        archive = dep_archive_name(name, url, sha256)
        dep_sources.append(f'  "{archive}::{url}"')
        dep_noextract.append(f'  "{archive}"')
        dep_sha256s.append(f"  '{sha256}'")
        dep_extracts.append(f'  mkdir -p "$srcdir/deps/{name}"')
        dep_extracts.append(f'  bsdtar -xf "$srcdir/{archive}" --strip-components=1 -C "$srcdir/deps/{name}"')
        dep_cmake_args.append(f'    -DFETCHCONTENT_SOURCE_DIR_{name.upper()}="$srcdir/deps/{name}" \\')

    rendered = args.template.read_text("utf-8")
    replacements = {
        "@PKGVER@": args.version,
        "@PKGREL@": args.pkgrel,
        "@SOURCE_SHA256@": args.source_sha256,
        "@DEP_SOURCES@": "\n".join(dep_sources),
        "@DEP_NOEXTRACT@": "\n".join(dep_noextract),
        "@DEP_SHA256SUMS@": "\n".join(dep_sha256s),
        "@DEP_EXTRACTS@": "\n".join(dep_extracts),
        "@DEP_CMAKE_ARGS@": "\n".join(dep_cmake_args),
    }
    for key, value in replacements.items():
        rendered = rendered.replace(key, value)

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(rendered, "utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
