#!/usr/bin/env python3
"""Convert videos (+ optional .srt subtitles) to TI-Nspire CX II .mpg.tns format."""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

VALID_MPEG1_FPS = (23.976, 24, 25, 29.97, 30)


def escape_ffmpeg_filter_path(path: Path) -> str:
    """Escape a file path for FFmpeg's subtitles filter."""
    s = str(path.resolve()).replace("\\", "/")
    s = s.replace(":", r"\:")
    s = s.replace("'", r"\'")
    return s


def build_video_filter(mode: str, srt_path: Path | None, font_size: int) -> str:
    if mode == "crop":
        vf_parts = [
            "scale=320:240:force_original_aspect_ratio=increase:flags=lanczos",
            "crop=320:240",
        ]
    elif mode == "stretch":
        vf_parts = ["scale=320:240:flags=lanczos"]
    else:  # fit (default: preserves full chessboard + eval bar)
        vf_parts = [
            "scale=320:240:force_original_aspect_ratio=decrease:flags=lanczos",
            "pad=320:240:(ow-iw)/2:(oh-ih)/2:black",
        ]

    if srt_path and srt_path.is_file():
        escaped = escape_ffmpeg_filter_path(srt_path)
        style = (
            f"FontName=DejaVu Sans,FontSize={font_size},"
            "PrimaryColour=&H00FFFFFF,OutlineColour=&H00000000,"
            "BorderStyle=1,Outline=1.5,Shadow=0,MarginV=8"
        )
        vf_parts.append(f"subtitles='{escaped}':force_style='{style}'")

    return ",".join(vf_parts)


def convert_video(
    input_path: Path,
    output_path: Path,
    fps: float = 24,
    quality: int = 10,
    bitrate: str | None = None,
    mode: str = "fit",
    srt_path: Path | None = None,
    font_size: int = 17,
) -> None:
    if fps not in VALID_MPEG1_FPS:
        raise ValueError(f"MPEG-1 requires fps in {VALID_MPEG1_FPS}, got {fps}")

    # Auto-detect matching .srt file next to input video if not explicitly specified
    if srt_path is None:
        candidate = input_path.with_suffix(".srt")
        if candidate.is_file():
            srt_path = candidate
            print(f"[subtitles] Auto-detected: {srt_path.name}")

    # Copy SRT to a simple temp filename so spaces/brackets in video names never break FFmpeg
    temp_dir = None
    safe_srt = None
    if srt_path and srt_path.is_file():
        temp_dir = tempfile.mkdtemp(prefix="ti_sub_")
        safe_srt = Path(temp_dir) / "subs.srt"
        shutil.copy2(srt_path, safe_srt)

    try:
        vf = build_video_filter(mode, safe_srt, font_size)
        output_path.parent.mkdir(parents=True, exist_ok=True)

        cmd = [
            "ffmpeg",
            "-y",
            "-i", str(input_path),
            "-vf", vf,
            "-c:v", "mpeg1video",
            "-pix_fmt", "yuv420p",
            "-r", str(fps),
            "-g", str(int(round(fps * 2))),  # Keyframe every ~2s for snappy seeking
            "-bf", "0",                       # No B-frames: faster ARM decode & lower RAM
            "-an",                            # Strip audio (CX II-T has no speaker)
            "-f", "mpeg",                     # MPEG-1 Program Stream required by pl_mpeg
        ]

        if bitrate:
            cmd += ["-b:v", bitrate]
        else:
            cmd += ["-q:v", str(quality)]

        cmd.append(str(output_path))

        print("[ffmpeg]", " ".join(cmd))
        subprocess.run(cmd, check=True)

        size_mb = output_path.stat().st_size / (1024 * 1024)
        print(f"[done] {output_path.name} -> {size_mb:.2f} MB")
        if size_mb > 85.0:
            print(
                f"[warning] {output_path.name} is {size_mb:.1f} MB — may exceed CX II-T free flash (~90 MB). "
                "Try increasing --quality (e.g. 14) or setting --bitrate 140k."
            )
    finally:
        if temp_dir:
            shutil.rmtree(temp_dir, ignore_errors=True)


def main() -> int:
    parser = argparse.ArgumentParser(description="Encode video to TI-Nspire CX II .mpg.tns")
    parser.add_argument("input", type=Path, help="Input video file")
    parser.add_argument("output", type=Path, help="Output .mpg.tns file")
    parser.add_argument("--fps", type=float, default=24, help="MPEG-1 framerate (default: 24)")
    parser.add_argument(
        "--quality", type=int, default=10,
        help="VBR quality 2 (best) to 31 (smallest). 10-14 is ideal for chess videos (default: 10)",
    )
    parser.add_argument("--bitrate", type=str, default=None, help="Optional target bitrate, e.g. 160k")
    parser.add_argument("--mode", choices=["fit", "crop", "stretch"], default="fit")
    parser.add_argument("--subtitles", type=Path, default=None, help="Optional .srt subtitle file")
    parser.add_argument("--font-size", type=int, default=15, help="Subtitle font size (default: 15)")
    args = parser.parse_args()

    convert_video(
        input_path=args.input,
        output_path=args.output,
        fps=args.fps,
        quality=args.quality,
        bitrate=args.bitrate,
        mode=args.mode,
        srt_path=args.subtitles,
        font_size=args.font_size,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
