#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Batch-transcode CRI Sofdec (.sfd) cutscenes to PS Vita SceAvPlayer-compatible H.264/AAC .mp4 files."""
import argparse
import shutil
import subprocess
import sys
from pathlib import Path


def transcode_one(ffmpeg: str, src: Path, dst: Path, max_w: int, max_h: int, crf: int) -> bool:
    dst.parent.mkdir(parents=True, exist_ok=True)
    vf = f"scale='min({max_w},iw)':'min({max_h},ih)':force_original_aspect_ratio=decrease,scale=trunc(iw/2)*2:trunc(ih/2)*2"
    cmd = [
        ffmpeg, "-y", "-hide_banner", "-loglevel", "error",
        "-i", str(src),
        "-vf", vf,
        "-c:v", "libx264", "-profile:v", "main", "-level:v", "3.1",
        "-pix_fmt", "yuv420p", "-crf", str(crf), "-preset", "medium",
        "-c:a", "aac", "-ar", "48000", "-ac", "2", "-b:a", "128k",
        "-movflags", "+faststart",
        str(dst),
    ]
    r = subprocess.run(cmd)
    return r.returncode == 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Transcode CRI .sfd cutscenes to Vita SceAvPlayer .mp4.")
    ap.add_argument("input", help="Input .sfd file or directory containing .sfd files")
    ap.add_argument("output", help="Output .mp4 file or destination directory")
    ap.add_argument("--max-width", type=int, default=960)
    ap.add_argument("--max-height", type=int, default=544)
    ap.add_argument("--crf", type=int, default=20)
    args = ap.parse_args()

    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        print("ERROR: ffmpeg not found on PATH", file=sys.stderr)
        return 1

    inp = Path(args.input)
    out = Path(args.output)
    if not inp.exists():
        print(f"ERROR: input path does not exist: {inp}", file=sys.stderr)
        return 1
    if inp.is_file():
        dst = out if out.suffix.lower() == ".mp4" else (out / (inp.stem + ".mp4"))
        ok = transcode_one(ffmpeg, inp, dst, args.max_width, args.max_height, args.crf)
        print(f"{'OK' if ok else 'FAIL'}: {inp.name} -> {dst}")
        return 0 if ok else 1

    seen = set()
    sfds = []
    for p in sorted(inp.rglob("*.sfd")) + sorted(inp.rglob("*.SFD")):
        if not p.is_file():
            continue
        rp = p.resolve()
        if rp not in seen:
            seen.add(rp)
            sfds.append(p)
    if not sfds:
        print(f"No .sfd files found under {inp}")
        return 0

    failed = 0
    for sfd in sfds:
        rel = sfd.relative_to(inp).with_suffix(".mp4")
        dst = out / rel
        ok = transcode_one(ffmpeg, sfd, dst, args.max_width, args.max_height, args.crf)
        print(f"{'OK' if ok else 'FAIL'}: {rel}")
        if not ok:
            failed += 1
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
