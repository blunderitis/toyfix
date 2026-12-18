"""Encode a ToyFix scene to an H.264 MP4 using FFmpeg."""
import argparse
import os
import pathlib
import subprocess
import tempfile


CREATION_FLAGS = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
CHECK_TIMEOUT_SECONDS = 10


def encoder_command(ffmpeg, width, height, fps, output):
    return [
        ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
        "-f", "rawvideo", "-pixel_format", "rgb24",
        "-video_size", f"{width}x{height}", "-framerate", str(fps),
        "-i", "pipe:0", "-vf", "vflip,pad=ceil(iw/2)*2:ceil(ih/2)*2",
        "-c:v", "libx264", "-profile:v", "baseline",
        "-pix_fmt", "yuv420p", "-movflags", "+faststart", os.fspath(output),
    ]


def check_encoder(ffmpeg):
    # Exercise our actual filters, encoder and MP4 muxer without starting ToyFix.
    # An odd-sized RGB frame also exercises padding for 4:2:0 output.
    width, height = 17, 17
    with tempfile.TemporaryDirectory(prefix="toyfix-video-") as directory:
        sample = pathlib.Path(directory) / "check.mp4"
        try:
            result = subprocess.run(
                encoder_command(ffmpeg, width, height, 24, sample),
                input=bytes(width * height * 3), capture_output=True,
                creationflags=CREATION_FLAGS, timeout=CHECK_TIMEOUT_SECONDS,
            )
        except FileNotFoundError:
            raise RuntimeError("FFmpeg not found. Install FFmpeg with libx264 and add it to PATH") from None
        except OSError as error:
            raise RuntimeError(f"Cannot start FFmpeg. {error.strerror}") from None
        except subprocess.TimeoutExpired:
            raise RuntimeError("FFmpeg timed out. Check your FFmpeg installation") from None
        if result.returncode:
            detail = result.stderr.decode("utf-8", errors="replace").strip()
            if "libx264" in detail and ("Unknown encoder" in detail or "not found" in detail):
                raise RuntimeError("Install an FFmpeg build with the libx264 encoder")
            reason = detail.splitlines()[0] if detail else f"exit code {result.returncode}"
            raise RuntimeError(f"FFmpeg H.264 check failed. {reason}")
        if not sample.is_file() or not sample.stat().st_size:
            raise RuntimeError("FFmpeg produced no MP4. Check your FFmpeg installation")


def encode(renderer, scene, output, ffmpeg):
    command = [os.fspath(renderer.resolve()), os.fspath(scene)]
    width, height, fps, _ = subprocess.check_output(command + ["--info"], text=True, creationflags=CREATION_FLAGS).split()
    output = output.resolve()
    descriptor, temporary = tempfile.mkstemp(prefix=".toyfix-", suffix=".mp4", dir=output.parent)
    os.close(descriptor)
    encoded = pathlib.Path(temporary)
    try:
        with subprocess.Popen(command + ["--raw"], stdout=subprocess.PIPE, creationflags=CREATION_FLAGS) as frames:
            try:
                subprocess.run(encoder_command(ffmpeg, width, height, fps, encoded),
                               stdin=frames.stdout, check=True, creationflags=CREATION_FLAGS)
            finally:
                frames.stdout.close()
            if frames.wait():
                raise RuntimeError("ToyFix rendering failed")
        encoded.replace(output)
    finally:
        encoded.unlink(missing_ok=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("renderer", type=pathlib.Path, nargs="?")
    parser.add_argument("scene", type=pathlib.Path, nargs="?")
    parser.add_argument("output", type=pathlib.Path, nargs="?")
    parser.add_argument("--ffmpeg", default="ffmpeg")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="Test MP4 encoding without loading a scene")
    # The desktop app already ran --check before presenting the save dialogs.
    mode.add_argument("--prechecked", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.check and args.renderer:
        parser.error("--check takes no project arguments")
    if not args.check and not args.output:
        parser.error("expected renderer, scene and output")
    try:
        if not args.prechecked:
            check_encoder(args.ffmpeg)
        if args.check:
            print("FFmpeg H.264 MP4 export is available")
        else:
            encode(args.renderer, args.scene, args.output, args.ffmpeg)
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"ToyFix video: {error}\n")
