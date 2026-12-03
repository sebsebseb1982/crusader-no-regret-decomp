#!/usr/bin/env python3
"""Sprite upscaler: redraws every frame of SHAPES.FLX with Qwen-Image-2.1 on
the local GPU, each sheet of frames given with in-game screenshots of the
object, and shows the work live in a browser.

  upscale.py prepare [--scale 4] [--shapes 100-200]   frames, screenshots, jobs.json
  upscale.py run [--backend qwen|nearest] [--port 8765]   the model + the dashboard
  upscale.py index                                     out/index.csv from what is done

See tools/upscale/README.md.
"""

from __future__ import annotations

import argparse
import sys
import threading
import time
import webbrowser
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--work", type=Path, default=REPO / "upscale", help="work directory (default: <repo>/upscale)")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("prepare", help="export the frames, take the screenshots, build jobs.json")
    p.add_argument("--data", type=Path, default=REPO / "data", help="game data directory")
    p.add_argument("--bin", type=Path, default=REPO / "build" / "Release", help="where shapedump/mapview are")
    p.add_argument("--scale", type=int, default=4, help="how many times larger (default 4)")
    p.add_argument("--max-gen", type=int, default=2048,
                   help="largest model image side, for a square (default 2048: the model's native 2K)")
    p.add_argument("--per-sheet", type=int, default=4,
                   help="frames of a shape redrawn in one model call (1: one call a frame; default 4)")
    p.add_argument("--margin", type=float, default=0.2,
                   help="room left round each frame for the redrawn sprite, times its longer side (default 0.2)")
    p.add_argument("--min-size", type=int, default=12,
                   help="frames smaller than this (longer side, pixels) are only enlarged pixel for pixel")
    p.add_argument("--contexts", type=int, default=2, choices=(0, 1, 2, 3), help="screenshots a shape")
    p.add_argument("--crop-w", type=int, default=480)
    p.add_argument("--crop-h", type=int, default=360)
    p.add_argument("--shapes", help="only these shapes, e.g. 100-200,305")

    r = sub.add_parser("run", help="run the jobs and serve the live dashboard")
    r.add_argument("--backend", choices=("qwen", "nearest"), default="qwen")
    r.add_argument("--model", default="Qwen/Qwen-Image-2.1-Turbo",
                   help="Hugging Face id or local folder (Qwen/Qwen-Image-2.1: 40 steps, ~5x slower)")
    r.add_argument("--quant", choices=("fp8", "nf4", "none"), default="fp8")
    r.add_argument("--offload", choices=("none", "model", "sequential"), default="model",
                   help="model (default): each part of the model on the GPU only while it works")
    r.add_argument("--steps", type=int, help="denoising steps (default: the model's own)")
    r.add_argument("--alpha", choices=("model", "sprite", "both"), default="model",
                   help="outline of the result: the redrawn one (default), the original sprite's, or their overlap")
    r.add_argument("--input", choices=("smooth", "nearest"), default="smooth",
                   help="how the sprite is enlarged for the model: smoothed (default: no stepped outline to copy), "
                        "or pixel blocks")
    r.add_argument("--min-gen", type=int, default=1536,
                   help="the model draws at least this many pixels on a sheet's longer side (default 1536)")
    r.add_argument("--max-mpx", type=float, default=1.1,
                   help="largest model image, in millions of pixels (default 1.1: fits a 16 GB GPU; more spills "
                        "into shared memory on Windows and runs several times slower)")
    r.add_argument("--describe", action="store_true",
                   help="a description of each shape in the prompt, written once a shape by the model's encoder "
                        "(descriptions.json, can be corrected by hand)")
    r.add_argument("--style", default=None,
                   help="how to redraw, in words (default: a detailed remastered illustration, see run.py STYLE)")
    r.add_argument("--limit", type=int, help="stop after this many model jobs (a trial run)")
    r.add_argument("--shapes", help="only the jobs of these shapes, e.g. 1365,240-260")
    r.add_argument("--host", default="127.0.0.1")
    r.add_argument("--port", type=int, default=8765)
    r.add_argument("--no-browser", action="store_true")

    sub.add_parser("index", help="write out/index.csv")

    args = ap.parse_args()
    work: Path = args.work.resolve()

    if args.cmd == "prepare":
        from prepare import prepare
        prepare(args)
        return 0

    if not (work / "jobs.json").exists():
        print(f"{work / 'jobs.json'} missing: run 'upscale.py prepare' first", file=sys.stderr)
        return 1

    from run import Upscaler, write_index

    if args.cmd == "index":
        up = Upscaler(work, backend=None)
        write_index(work, up.jobs, up.state.all(), up.scale)
        print(f"-> {work / 'out' / 'index.csv'}")
        return 0

    from server import serve

    from prepare import parse_ranges

    up = Upscaler(work, backend=None, alpha=args.alpha, limit=args.limit, only=parse_ranges(args.shapes),
                  style=args.style, input_filter=args.input, min_gen=args.min_gen, describe=args.describe,
                  max_area=args.max_mpx * 1e6)
    httpd = serve(up, args.host, args.port)
    url = f"http://{args.host}:{args.port}/"
    print(f"dashboard: {url}", flush=True)
    if not args.no_browser:
        webbrowser.open(url)

    up.phase = "loading model"
    up.say(f"loading {args.backend} {args.model if args.backend == 'qwen' else ''}")
    try:
        if args.backend == "nearest":
            from backend import NearestBackend
            up.backend = NearestBackend()
        else:
            from backend import QwenBackend
            up.backend = QwenBackend(args.model, args.quant, args.offload, args.steps)
        up.backend_status = up.backend.status()
        up.say(f"model ready: {up.backend_status}")
    except Exception as e:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        up.phase = "model failed"
        up.say(f"cannot load the model: {type(e).__name__}: {e}")
        print("the dashboard stays up; Ctrl+C to quit", flush=True)
        try:
            while True:
                time.sleep(1)
        except KeyboardInterrupt:
            return 1

    worker = threading.Thread(target=up.run, daemon=True)
    worker.start()
    try:
        while worker.is_alive():
            worker.join(0.5)
    except KeyboardInterrupt:
        print("stopping after the current job...", flush=True)
        up.stopping.set()
        worker.join()
    write_index(work, up.jobs, up.state.all(), up.scale)
    httpd.shutdown()
    return 0


if __name__ == "__main__":
    sys.exit(main())
