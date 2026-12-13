#!/usr/bin/env python3
"""Render the release PKGBUILD template with a concrete version and source hash."""

from __future__ import annotations

import argparse
import pathlib

ROOT = pathlib.Path(__file__).resolve().parents[2]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", required=True, help="Release version without leading v")
    parser.add_argument("--pkgrel", default="1", help="Arch package release number")
    parser.add_argument("--source-sha256", required=True, help="SHA256 of the lyren release tarball")
    parser.add_argument("--template", type=pathlib.Path, default=ROOT / "packaging/arch/PKGBUILD.in")
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()

    rendered = args.template.read_text("utf-8")
    for key, value in {
        "@PKGVER@": args.version,
        "@PKGREL@": args.pkgrel,
        "@SOURCE_SHA256@": args.source_sha256,
    }.items():
        rendered = rendered.replace(key, value)
    args.output.write_text(rendered, "utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
