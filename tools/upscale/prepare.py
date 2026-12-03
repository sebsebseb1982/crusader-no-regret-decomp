"""Builds the upscaler's work list: the frames of SHAPES.FLX packed into sheets
(one model call each), with one or two in-game screenshots for each shape.

Work directory layout (all made here, read by run.py):
  frames/<shape>/<frame>.png, frames/index.csv   shapedump --frames
  maps/mapNNN.csv                                mapview --dump
  context/<shape>_<n>.png                        mapview --shots, sprite framed in red
  sheets/<job>.png                               the frames of a job, packed
  jobs.json                                      the jobs, in the order run.py takes them
"""

from __future__ import annotations

import csv
import json
import struct
import subprocess
import sys
from collections import defaultdict
from dataclasses import dataclass
from pathlib import Path

from PIL import Image, ImageDraw

SCREEN_W, SCREEN_H = 640, 480


@dataclass
class Frame:
    shape: int
    frame: int
    width: int
    height: int
    xoff: int
    yoff: int


def run_tool(exe: Path, *args: str, stdout=None) -> str:
    result = subprocess.run([str(exe), *args], capture_output=stdout is None, stdout=stdout, text=True)
    if result.returncode != 0:
        raise SystemExit(f"{exe.name} {' '.join(args)} failed:\n{result.stderr}")
    return result.stdout or ""


def map_numbers(data: Path) -> list[int]:
    """The non-empty maps of FIXED.DAT (a Flex archive: count at 0x54, index at 0x80)."""
    raw = (data / "STATIC" / "FIXED.DAT").read_bytes()
    count = struct.unpack_from("<I", raw, 0x54)[0]
    return [i for i in range(count) if struct.unpack_from("<II", raw, 0x80 + 8 * i)[1] > 0]


def export_frames(bins: Path, data: Path, work: Path) -> list[Frame]:
    out = work / "frames"
    if not (out / "index.csv").exists():
        print("exporting frames...", flush=True)
        run_tool(bins / "shapedump.exe", str(data / "STATIC" / "SHAPES.FLX"), "all",
                 str(data / "STATIC" / "GAMEPAL.PAL"), str(out), "--frames")
    with open(out / "index.csv", newline="") as f:
        return [Frame(*(int(r[k]) for k in ("shape", "frame", "width", "height", "xoff", "yoff")))
                for r in csv.DictReader(f)]


def dump_maps(bins: Path, data: Path, work: Path) -> dict[int, list[dict]]:
    """Every item of every map, by map number."""
    out = work / "maps"
    out.mkdir(parents=True, exist_ok=True)
    maps = {}
    for m in map_numbers(data):
        path = out / f"map{m:03d}.csv"
        if not path.exists():
            with open(path, "w", newline="") as f:
                run_tool(bins / "mapview.exe", str(data), str(m), "--dump", stdout=f)
        with open(path, newline="") as f:
            maps[m] = list(csv.DictReader(f))
    return maps


TYPEFLAG_EDITOR = 1 << 16  # ShapeInfo::kEditor: markers seen in the editor only (eggs, monster spawns)


def pick_contexts(maps: dict[int, list[dict]], per_shape: int) -> tuple[dict, dict, dict, set, dict]:
    """For each shape: up to `per_shape` items to photograph (different maps
    first, the brightest of a map), how many times it is placed, its class;
    the editor-only shapes; and each shape's mean brightness."""
    by_shape: dict[int, list[tuple[int, dict]]] = defaultdict(list)
    classes: dict[int, str] = {}
    editor: set[int] = set()
    for m, items in maps.items():
        for it in items:
            shape = int(it["shape"])
            if it["class"]:
                classes[shape] = it["class"]
            if int(it["typeflags"], 16) & TYPEFLAG_EDITOR:
                editor.add(shape)
                continue
            # lum -1: nothing drawn.
            if int(it["lum"]) < 0:
                continue
            by_shape[shape].append((m, it))
    lums = {s: sum(int(it["lum"]) for _, it in occ) / len(occ) for s, occ in by_shape.items()}
    counts = {s: len(v) for s, v in by_shape.items()}
    picks: dict[int, list[tuple[int, int]]] = {}
    for shape, occ in by_shape.items():
        per_map: dict[int, list[dict]] = defaultdict(list)
        for m, it in occ:
            per_map[m].append(it)
        chosen = []
        # Maps where the shape is most used first: the typical scene for it.
        for m in sorted(per_map, key=lambda m: -len(per_map[m])):
            # Several candidates a map, spread over it: an item may lie on the
            # map's edge or behind a wall; the richest picture is kept.
            items = per_map[m]
            n = min(4, len(items))
            chosen.append([(m, int(items[i * len(items) // n]["id"])) for i in range(n)])
            if len(chosen) >= per_shape + 1:
                break
        picks[shape] = chosen
    return picks, counts, classes, editor, lums


def shoot_contexts(bins: Path, data: Path, work: Path, picks: dict, per_shape: int, crop: tuple[int, int]) -> dict:
    """Takes the screenshots: a screen centred on each chosen item, its sprite
    framed in red, cropped to `crop` round it. Returns shape -> [png paths]."""
    out = work / "context"
    out.mkdir(parents=True, exist_ok=True)
    raw = work / "context_raw"
    raw.mkdir(parents=True, exist_ok=True)
    # Every candidate of every shape, map by map (one mapview run a map).
    wanted: dict[int, list[tuple[int, int, Path]]] = defaultdict(list)
    for shape, per_map in picks.items():
        for cands in per_map:
            for m, item in cands:
                wanted[m].append((shape, item, raw / f"m{m:03d}_{item}.png"))
    rects: dict[tuple[int, int], tuple[int, int, int, int] | None] = {}
    for m, shots in sorted(wanted.items()):
        todo = [(s, i, p) for s, i, p in shots if not p.exists() or not p.with_suffix(".txt").exists()]
        for s, i, p in shots:
            if (s, i, p) not in todo:
                rects[(m, i)] = parse_rect(p.with_suffix(".txt").read_text())
        if not todo:
            continue
        print(f"  map {m}: {len(todo)} screenshots", flush=True)
        listing = raw / f"shots_{m:03d}.txt"
        listing.write_text("".join(f"{i} {p.as_posix()}\n" for _, i, p in todo))
        for line in run_tool(bins / "mapview.exe", str(data), str(m), "--shots", str(listing)).splitlines():
            parts = line.split(" ", 1)
            item = int(parts[0])
            p = raw / f"m{m:03d}_{item}.png"
            p.with_suffix(".txt").write_text(parts[1])
            rects[(m, item)] = parse_rect(parts[1])

    contexts: dict[int, list[str]] = {}
    scores: dict[tuple[int, int], float] = {}
    for shape, per_map in picks.items():
        paths = []
        for cands in per_map:
            best, best_score = None, 0.0
            for m, item in cands:
                rect = rects.get((m, item))
                if rect is None or not visible(rect):
                    continue
                if (m, item) not in scores:
                    scores[(m, item)] = scene_score(raw / f"m{m:03d}_{item}.png", rect, crop)
                if scores[(m, item)] > best_score:
                    best, best_score = (m, item, rect), scores[(m, item)]
            if best is None:
                continue
            m, item, rect = best
            dst = out / f"{shape:04d}_{len(paths)}.png"
            frame_context(raw / f"m{m:03d}_{item}.png", rect, crop, dst)
            paths.append(dst.relative_to(work).as_posix())
            if len(paths) >= per_shape:
                break
        contexts[shape] = paths
    return contexts


def crop_box(rect, crop: tuple[int, int]) -> tuple[int, int, int, int]:
    l, t, r, b = rect
    cw, ch = crop
    x0 = min(max((l + r) // 2 - cw // 2, 0), SCREEN_W - cw)
    y0 = min(max((t + b) // 2 - ch // 2, 0), SCREEN_H - ch)
    return x0, y0, x0 + cw, y0 + ch


def scene_score(src: Path, rect, crop: tuple[int, int]) -> float:
    """How much of the picture shows something (not the black void), 0 when
    the sprite itself is mostly black there (hidden, or drawn over the void)."""
    img = Image.open(src).convert("L")
    def lit(box) -> float:
        hist = img.crop(box).histogram()
        total = sum(hist)
        return sum(hist[12:]) / total if total else 0.0
    l, t, r, b = rect
    if lit((max(l, 0), max(t, 0), min(r, SCREEN_W), min(b, SCREEN_H))) < 0.5:
        return 0.0
    return lit(crop_box(rect, crop)) + 1e-3


def parse_rect(text: str) -> tuple[int, int, int, int] | None:
    parts = text.split()
    if len(parts) != 4:
        return None  # "hidden" / "missing"
    return tuple(int(v) for v in parts)  # type: ignore[return-value]


def visible(rect: tuple[int, int, int, int]) -> bool:
    l, t, r, b = rect
    return r - l >= 2 and b - t >= 2 and l < SCREEN_W and t < SCREEN_H and r > 0 and b > 0


def frame_context(src: Path, rect, crop: tuple[int, int], dst: Path) -> None:
    img = Image.open(src).convert("RGB")
    l, t, r, b = rect
    draw = ImageDraw.Draw(img)
    draw.rectangle([l - 3, t - 3, r + 2, b + 2], outline=(255, 0, 0), width=2)
    img.crop(crop_box(rect, crop)).save(dst)


def pack(frames: list[Frame], max_w: int, max_h: int, max_count: int,
         margin: float) -> list[list[tuple[Frame, int, int, int]]]:
    """Shelf-packs a shape's frames, in order, into sheets of at most max_w x
    max_h source pixels and max_count frames. Each frame gets a transparent
    margin (`margin` times its longer side, 4 pixels at least) where the
    redrawn sprite may spill over its old outline. A frame larger than a sheet
    gets one of its own. Returns (frame, x, y, margin): x, y its top left."""
    sheets: list[list[tuple[Frame, int, int, int]]] = []
    cur: list[tuple[Frame, int, int, int]] = []
    x = y = shelf_h = 0
    for fr in frames:
        m = max(4, round(margin * max(fr.width, fr.height)))
        cw, ch = fr.width + 2 * m, fr.height + 2 * m
        nx, ny, nshelf = x, y, shelf_h
        if x > 0 and x + cw > max_w:  # next shelf
            nx, ny, nshelf = 0, y + shelf_h, 0
        if cur and (len(cur) >= max_count or ny + ch > max_h):  # next sheet
            sheets.append(cur)
            cur, nx, ny, nshelf = [], 0, 0, 0
        cur.append((fr, nx + m, ny + m, m))
        x, y, shelf_h = nx + cw, ny, max(nshelf, ch)
    if cur:
        sheets.append(cur)
    return sheets


def build_sheet(work: Path, placed: list[tuple[Frame, int, int, int]]) -> Image.Image:
    w = max(x + f.width + m for f, x, _, m in placed)
    h = max(y + f.height + m for f, _, y, m in placed)
    sheet = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    for f, x, y, _ in placed:
        sheet.paste(Image.open(work / "frames" / f"{f.shape:04d}" / f"{f.frame:03d}.png").convert("RGBA"), (x, y))
    return sheet


def parse_ranges(text: str | None) -> set[int] | None:
    if not text:
        return None
    out: set[int] = set()
    for part in text.split(","):
        if "-" in part:
            a, b = part.split("-")
            out.update(range(int(a, 0), int(b, 0) + 1))
        elif part:
            out.add(int(part, 0))
    return out


def prepare(args) -> None:
    work: Path = args.work
    bins: Path = args.bin
    data: Path = args.data
    work.mkdir(parents=True, exist_ok=True)
    for exe in ("shapedump.exe", "mapview.exe"):
        if not (bins / exe).exists():
            raise SystemExit(f"{bins / exe} not found: build it (cmake --build build --config Release --target {exe[:-4]})")

    frames = export_frames(bins, data, work)
    print(f"{len(frames)} frames", flush=True)
    print("reading the maps...", flush=True)
    maps = dump_maps(bins, data, work)
    picks, counts, classes, editor, lums = pick_contexts(maps, args.contexts)
    print(f"{len(picks)} shapes placed on {len(maps)} maps ({len(editor)} editor-only shapes left out); "
          "screenshots...", flush=True)
    contexts = shoot_contexts(bins, data, work, picks, args.contexts, (args.crop_w, args.crop_h))

    # Scenes for the shapes never placed on a map (actors, effects, weapons):
    # they show the game's look only. From much-used, well-lit shapes (not the
    # black floors of the void), one a map.
    generic: list[str] = []
    for shape in sorted(counts, key=lambda s: -counts[s]):
        if lums.get(shape, 0) >= 70 and contexts.get(shape) and len(generic) < args.contexts:
            generic.append(contexts[shape][0])

    only = parse_ranges(args.shapes)
    by_shape: dict[int, list[Frame]] = defaultdict(list)
    for f in frames:
        if (only is None or f.shape in only) and f.shape not in editor:
            by_shape[f.shape].append(f)

    # Sheet size in source pixels: the model's image is at most ~2048 x 2048.
    max_src = max(16, args.max_gen // args.scale)
    (work / "sheets").mkdir(exist_ok=True)
    jobs = []
    for shape, fs in by_shape.items():
        # The black floors and slabs of the void: nothing to redraw.
        black = lums.get(shape, 255) < 10
        big = [f for f in fs if max(f.width, f.height) >= args.min_size and not black]
        small = [f for f in fs if max(f.width, f.height) < args.min_size or black]
        sheets = pack(big, max_src, max_src, max(1, args.per_sheet), args.margin)
        ctx = contexts.get(shape) or []
        for part, placed in enumerate(sheets):
            job_id = f"{shape:04d}_{part:02d}"
            sheet_path = work / "sheets" / f"{job_id}.png"
            img = build_sheet(work, placed)
            img.save(sheet_path)
            jobs.append({
                "id": job_id, "shape": shape, "part": part, "parts": len(sheets),
                "sheet": sheet_path.relative_to(work).as_posix(), "size": list(img.size),
                "frames": [{"frame": f.frame, "x": x, "y": y, "w": f.width, "h": f.height, "m": m,
                            "xoff": f.xoff, "yoff": f.yoff} for f, x, y, m in placed],
                "contexts": ctx, "generic_context": not ctx and bool(generic),
                "class": classes.get(shape, ""), "placed": counts.get(shape, 0),
            })
        if small:
            # Too small for the model: enlarged without it (nearest), so the set is complete.
            jobs.append({
                "id": f"{shape:04d}_small", "shape": shape, "part": -1, "parts": len(sheets),
                "sheet": None, "size": [0, 0], "skip": "small",
                "frames": [{"frame": f.frame, "x": 0, "y": 0, "w": f.width, "h": f.height, "m": 0,
                            "xoff": f.xoff, "yoff": f.yoff} for f in small],
                "contexts": [], "class": classes.get(shape, ""), "placed": counts.get(shape, 0),
            })

    # Most seen shapes first: the first hours of a run already change the game's look.
    jobs.sort(key=lambda j: (j.get("skip") is not None, -j["placed"], j["shape"], j["part"]))
    manifest = {
        "scale": args.scale, "max_gen": args.max_gen, "margin": args.margin,
        "generic_contexts": generic[: args.contexts], "jobs": jobs,
    }
    (work / "jobs.json").write_text(json.dumps(manifest, indent=1))
    n_frames = sum(len(j["frames"]) for j in jobs if not j.get("skip"))
    print(f"{len(jobs)} jobs ({sum(1 for j in jobs if not j.get('skip'))} for the model, {n_frames} frames) "
          f"-> {work / 'jobs.json'}", flush=True)


if __name__ == "__main__":
    sys.exit("run: python tools/upscale/upscale.py prepare")
