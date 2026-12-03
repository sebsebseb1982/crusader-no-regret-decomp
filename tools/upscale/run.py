"""Runs the jobs of jobs.json through the model, one at a time, and serves the
live dashboard. The state (state.db) survives a stop: a new run goes on where
the last one stopped.

Outputs, in the work directory:
  out/<shape>/<frame>.png   each frame, `scale` times larger, RGBA
  out/index.csv             shape,frame,width,height,xoff,yoff (the anchor, scaled)
  jobs/<id>/                what the dashboard shows: before.png, input.png,
                            raw.png (the model's image), after.png, prompt.txt
"""

from __future__ import annotations

import json
import math
import sqlite3
import threading
import time
import traceback
import zlib
from collections import deque
from pathlib import Path

from PIL import Image, ImageFilter

MAX_ASPECT = 4.0  # sheets wider or taller than this are padded (the model takes 1:8..8:1)


class State:
    """Status of each job, in SQLite (shared by the worker and the server threads)."""

    def __init__(self, path: Path, jobs: list[dict]):
        self.lock = threading.Lock()
        self.db = sqlite3.connect(path, check_same_thread=False)
        self.db.execute("""CREATE TABLE IF NOT EXISTS jobs (
            id TEXT PRIMARY KEY, status TEXT NOT NULL, attempt INTEGER DEFAULT 0, seed INTEGER,
            started REAL, finished REAL, seconds REAL, error TEXT, gen_w INTEGER, gen_h INTEGER)""")
        known = {r[0] for r in self.db.execute("SELECT id FROM jobs")}
        for j in jobs:
            if j["id"] not in known:
                self.db.execute("INSERT INTO jobs (id, status) VALUES (?, ?)", (j["id"], "pending"))
        # A job cut short by a stop runs again.
        self.db.execute("UPDATE jobs SET status = 'pending' WHERE status = 'running'")
        self.db.commit()

    def get(self, job_id: str) -> dict | None:
        with self.lock:
            cur = self.db.execute("SELECT * FROM jobs WHERE id = ?", (job_id,))
            row = cur.fetchone()
            return dict(zip([c[0] for c in cur.description], row)) if row else None

    def all(self) -> dict[str, dict]:
        with self.lock:
            cur = self.db.execute("SELECT * FROM jobs")
            cols = [c[0] for c in cur.description]
            return {r[0]: dict(zip(cols, r)) for r in cur.fetchall()}

    def update(self, job_id: str, **fields) -> None:
        with self.lock:
            sets = ", ".join(f"{k} = ?" for k in fields)
            self.db.execute(f"UPDATE jobs SET {sets} WHERE id = ?", (*fields.values(), job_id))
            self.db.commit()


class Upscaler:
    def __init__(self, work: Path, backend, alpha: str = "model", limit: int | None = None,
                 only: set[int] | None = None, style: str | None = None, input_filter: str = "smooth",
                 min_gen: int = 1536, describe: bool = False, max_area: float = 1.1e6):
        self.work = work
        self.max_area = max_area
        self.input_filter = input_filter
        self.min_gen = min_gen
        self.describe = describe
        self.descriptions_path = work / "descriptions.json"
        try:
            self.descriptions: dict[str, str] = json.loads(self.descriptions_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            self.descriptions = {}
        self.only = only
        self.style = style or STYLE
        self.manifest = json.loads((work / "jobs.json").read_text())
        self.jobs: list[dict] = self.manifest["jobs"]
        self.by_id = {j["id"]: j for j in self.jobs}
        self.scale: int = self.manifest["scale"]
        self.max_gen: int = self.manifest["max_gen"]
        self.state = State(work / "state.db", self.jobs)
        self.backend = backend
        self.alpha = alpha
        self.limit = limit
        self.paused = threading.Event()
        self.stopping = threading.Event()
        self.priority: deque[str] = deque()
        self.current: dict | None = None
        self.phase = "starting"
        self.backend_status: dict = {}
        self.events: deque[dict] = deque(maxlen=400)  # recent finished jobs, newest last
        self.log: deque[str] = deque(maxlen=200)
        (work / "out").mkdir(exist_ok=True)
        (work / "jobs").mkdir(exist_ok=True)

    # --- worker -------------------------------------------------------------

    def say(self, text: str) -> None:
        line = time.strftime("%H:%M:%S ") + text
        self.log.append(line)
        print(line, flush=True)

    def next_job(self) -> dict | None:
        states = self.state.all()
        while self.priority:
            job_id = self.priority.popleft()
            if states.get(job_id, {}).get("status") == "pending":
                return self.by_id[job_id]
        for j in self.jobs:
            if states[j["id"]]["status"] == "pending" and (self.only is None or j["shape"] in self.only):
                return j
        return None

    def run(self) -> None:
        done_here = 0
        self.phase = "running"
        while not self.stopping.is_set():
            if self.paused.is_set():
                self.phase = "paused"
                time.sleep(0.5)
                continue
            self.phase = "running"
            job = self.next_job()
            if job is None:
                self.phase = "finished"
                self.say("every job is done")
                write_index(self.work, self.jobs, self.state.all(), self.scale)
                # Stay up for the dashboard, and for retries asked there.
                while not self.stopping.is_set() and not self.priority:
                    time.sleep(1)
                continue
            if self.limit is not None and done_here >= self.limit and not job.get("skip"):
                self.phase = "limit reached"
                write_index(self.work, self.jobs, self.state.all(), self.scale)
                while not self.stopping.is_set() and not self.priority:
                    time.sleep(1)
                if self.priority:
                    self.limit += 1
                continue
            self.process(job)
            if not job.get("skip"):
                done_here += 1
        self.phase = "stopped"

    def process(self, job: dict) -> None:
        row = self.state.get(job["id"]) or {}
        attempt = row.get("attempt") or 0
        seed = zlib.crc32(job["id"].encode()) + attempt * 7919
        t0 = time.time()
        self.state.update(job["id"], status="running", started=t0, error=None, seed=seed)
        if job.get("skip"):
            self.enlarge_small(job)
            self.state.update(job["id"], status="skipped", finished=time.time(), seconds=0)
            return
        self.current = {"id": job["id"], "started": t0, "step": 0, "steps": 0, "attempt": attempt}
        try:
            gen_w, gen_h = self.upscale(job, seed)
            secs = time.time() - t0
            self.state.update(job["id"], status="done", finished=time.time(), seconds=secs, gen_w=gen_w, gen_h=gen_h)
            self.events.append({"id": job["id"], "status": "done", "t": time.time(), "seconds": secs})
            self.say(f"{job['id']}  {len(job['frames'])} frame(s)  {gen_w}x{gen_h}  {secs:.1f}s")
        except Exception as e:  # noqa: BLE001 - one bad job must not stop the run
            err = f"{type(e).__name__}: {e}"
            self.state.update(job["id"], status="failed", finished=time.time(), seconds=time.time() - t0,
                              error=err + "\n" + traceback.format_exc()[-2000:])
            self.events.append({"id": job["id"], "status": "failed", "t": time.time()})
            self.say(f"{job['id']}  FAILED  {err}")
            if "out of memory" in str(e).lower():
                try:
                    import torch
                    torch.cuda.empty_cache()
                except ImportError:
                    pass
        finally:
            self.current = None
            try:
                self.backend_status = self.backend.status()
            except Exception:  # noqa: BLE001
                pass

    def enlarge_small(self, job: dict) -> None:
        s = self.scale
        for f in job["frames"]:
            src = Image.open(self.work / "frames" / f"{job['shape']:04d}" / f"{f['frame']:03d}.png").convert("RGBA")
            dst = self.work / "out" / f"{job['shape']:04d}"
            dst.mkdir(parents=True, exist_ok=True)
            src.resize((src.width * s, src.height * s), Image.NEAREST).save(dst / f"{f['frame']:03d}.png")

    def description_of(self, job: dict, context_paths: list[str]) -> str:
        """What the shape shows, in a sentence or two, written once a shape by
        the model's vision-language encoder from its first sheet and its
        screenshots (descriptions.json: can be corrected by hand)."""
        key = str(job["shape"])
        if key in self.descriptions:
            return self.descriptions[key]
        first = self.by_id.get(f"{job['shape']:04d}_00", job)
        sheet = Image.open(self.work / first["sheet"]).convert("RGBA")
        # On white, 4 times larger: the encoder sees small sprites poorly.
        big = sheet.resize((sheet.width * 4, sheet.height * 4), Image.NEAREST)
        flat = Image.new("RGB", big.size, (255, 255, 255))
        flat.paste(big, mask=big.getchannel("A"))
        images = [flat] + [Image.open(self.work / c).convert("RGB") for c in context_paths]
        question = describe_question(job, len(context_paths), not job["contexts"])
        if self.current is not None:
            self.current.update(step=0, steps=0, describing=True)
        text = self.backend.describe(images, question)
        if self.current is not None:
            self.current.pop("describing", None)
        self.descriptions[key] = text
        self.descriptions_path.write_text(json.dumps(self.descriptions, indent=1, ensure_ascii=False),
                                          encoding="utf-8")
        self.say(f"shape {job['shape']}: {text}")
        return text

    def generation_size(self, w: int, h: int) -> tuple[int, int, float]:
        """Size of the model's image for a w x h sheet: `scale` times larger,
        at least min_gen on the longer side (detail), at most max_gen^2 pixels."""
        k = float(self.scale)
        if max(w, h) * k < self.min_gen:
            k = self.min_gen / max(w, h)
        if w * h * k * k > self.max_gen ** 2:
            k = self.max_gen / math.sqrt(w * h)
        # Past about 1.1 million pixels, the model no longer fits in 16 GB: Windows
        # spills it into shared memory and a sheet takes minutes instead of 40 s.
        if w * h * k * k > self.max_area:
            k = math.sqrt(self.max_area / (w * h))
        # The pipeline wants multiples of 32.
        return max(256, round(w * k / 32) * 32), max(256, round(h * k / 32) * 32), k

    def upscale(self, job: dict, seed: int) -> tuple[int, int]:
        s = self.scale
        jdir = self.work / "jobs" / job["id"]
        jdir.mkdir(parents=True, exist_ok=True)
        sheet = Image.open(self.work / job["sheet"]).convert("RGBA")
        w, h = sheet.size

        # Very long sheets are padded: the model does not draw past 1:8.
        pad_l = pad_t = 0
        if w / h > MAX_ASPECT:
            ph = math.ceil(w / MAX_ASPECT)
            pad_t = (ph - h) // 2
            padded = Image.new("RGBA", (w, ph), (0, 0, 0, 0))
            padded.paste(sheet, (0, pad_t))
            sheet = padded
        elif h / w > MAX_ASPECT:
            pw = math.ceil(h / MAX_ASPECT)
            pad_l = (pw - w) // 2
            padded = Image.new("RGBA", (pw, h), (0, 0, 0, 0))
            padded.paste(sheet, (pad_l, 0))
            sheet = padded
        pw_, ph_ = sheet.size
        gen_w, gen_h, _ = self.generation_size(pw_, ph_)

        before = sheet.resize((pw_ * s, ph_ * s), Image.NEAREST)
        before.crop((pad_l * s, pad_t * s, (pad_l + w) * s, (pad_t + h) * s)).save(jdir / "before.png")
        # Smooth: the pixel steps are not shown, so the redrawn outline does not follow them.
        model_in = sheet.resize((gen_w, gen_h), Image.NEAREST if self.input_filter == "nearest" else Image.BICUBIC)
        model_in.save(jdir / "input.png")

        images = [model_in]
        context_paths = job["contexts"] or (self.manifest.get("generic_contexts", []) if job.get("generic_context") else [])
        style_ref = None
        if job["part"] > 0:
            first = f"{job['shape']:04d}_00"
            if (self.state.get(first) or {}).get("status") == "done" and (self.work / "jobs" / first / "after.png").exists():
                style_ref = Image.open(self.work / "jobs" / first / "after.png").convert("RGBA")
                # Each image costs tokens, and memory: past ~16 GB Windows spills
                # into shared memory and a sheet takes minutes. The reference
                # is reduced, and one screenshot is enough beside it.
                style_ref.thumbnail((640, 640), Image.LANCZOS)
                context_paths = context_paths[:1]
        # The screenshots at their own size (480 x 360).
        images += [Image.open(self.work / c).convert("RGB") for c in context_paths]
        if style_ref is not None:
            images.append(style_ref)
        description = self.description_of(job, context_paths) if self.describe else ""
        prompt = build_prompt(job, len(context_paths), not job["contexts"], style_ref is not None, self.style,
                              self.input_filter, description)
        (jdir / "prompt.txt").write_text(prompt, encoding="utf-8")
        (jdir / "inputs.json").write_text(json.dumps({
            "contexts": context_paths, "style_ref": style_ref is not None, "gen": [gen_w, gen_h], "seed": seed,
            "pad": [pad_l, pad_t]}))

        def on_step(step: int, total: int) -> None:
            if self.current is not None:
                self.current.update(step=step, steps=total)

        raw = self.backend.generate(images, prompt, gen_w, gen_h, seed, on_step)
        raw.save(jdir / "raw.png")
        if raw.size != (gen_w, gen_h):
            raw = raw.resize((gen_w, gen_h), Image.LANCZOS)

        # Back to `scale` x the padded sheet, then the padding off.
        target = (pw_ * s, ph_ * s)
        model = raw.convert("RGBA")
        if raw.mode not in ("RGBA", "LA") or model.getchannel("A").getextrema()[0] > 250:
            # No transparency came out: the background is keyed out.
            model.putalpha(key_background(model))
        if self.alpha == "model":
            # Whatever stair of the old pixels is left on the outline, rounded off.
            model = smooth_edge(model, gen_w / pw_)
        model = model.convert("RGBa").resize(target, Image.LANCZOS).convert("RGBA")
        if self.alpha == "model":
            after = model
        else:
            # The original outline; where the redrawing left holes, the original shows through.
            sprite_alpha = soft_alpha(sheet.getchannel("A"), target)
            after = Image.alpha_composite(before.convert("RGBA"), model)
            if self.alpha == "both":
                from PIL import ImageChops
                sprite_alpha = ImageChops.darker(model.getchannel("A"), sprite_alpha)
            after.putalpha(sprite_alpha)
        after = after.crop((pad_l * s, pad_t * s, (pad_l + w) * s, (pad_t + h) * s))
        after.save(jdir / "after.png")

        # Each frame: its cell (the frame and its margin), cut to what was drawn.
        out_dir = self.work / "out" / f"{job['shape']:04d}"
        out_dir.mkdir(parents=True, exist_ok=True)
        written = []
        for f in job["frames"]:
            m = f.get("m", 0)
            cell = after.crop(((f["x"] - m) * s, (f["y"] - m) * s,
                               (f["x"] + f["w"] + m) * s, (f["y"] + f["h"] + m) * s))
            box = cell.getchannel("A").point(lambda v: 255 if v > 8 else 0).getbbox() or (0, 0, 1, 1)
            cell.crop(box).save(out_dir / f"{f['frame']:03d}.png")
            written.append({"frame": f["frame"], "width": box[2] - box[0], "height": box[3] - box[1],
                            "xoff": (m + f["xoff"]) * s - box[0], "yoff": (m + f["yoff"]) * s - box[1]})
        (jdir / "frames.json").write_text(json.dumps(written))
        return gen_w, gen_h

    # --- dashboard ----------------------------------------------------------

    def summary(self) -> dict:
        states = self.state.all()
        counts: dict[str, int] = {}
        frames: dict[str, int] = {}
        for j in self.jobs:
            st = states[j["id"]]["status"]
            counts[st] = counts.get(st, 0) + 1
            frames[st] = frames.get(st, 0) + len(j["frames"])
        model_jobs = [j for j in self.jobs if not j.get("skip")]
        recent = sorted((r for r in states.values() if r["status"] == "done" and r["seconds"]),
                        key=lambda r: r["finished"])[-30:]
        avg = sum(r["seconds"] for r in recent) / len(recent) if recent else None
        remaining = sum(1 for j in model_jobs if states[j["id"]]["status"] in ("pending", "running"))
        hour_ago = time.time() - 3600
        last_hour = [r for r in states.values() if r["status"] == "done" and (r["finished"] or 0) > hour_ago]
        cur = None
        if self.current:
            j = self.by_id[self.current["id"]]
            cur = {**self.current, "elapsed": time.time() - self.current["started"], "shape": j["shape"],
                   "part": j["part"], "parts": j["parts"], "frames": len(j["frames"]), "class": j["class"],
                   "sheet": j["sheet"], "contexts": j["contexts"] or (
                       self.manifest.get("generic_contexts", []) if j.get("generic_context") else []),
                   "generic": not j["contexts"]}
        return {
            "now": time.time(), "phase": self.phase, "paused": self.paused.is_set(), "scale": self.scale,
            "jobs": counts, "frames": frames, "total_jobs": len(self.jobs), "model_jobs": len(model_jobs),
            "total_frames": sum(len(j["frames"]) for j in self.jobs),
            "avg_seconds": avg, "eta_seconds": avg * remaining if avg else None, "remaining_jobs": remaining,
            "frames_last_hour": sum(len(self.by_id[r["id"]]["frames"]) for r in last_hour if r["id"] in self.by_id),
            "current": cur, "backend": self.backend_status, "log": list(self.log)[-30:],
            "recent": list(self.events)[-60:],
        }

    def job_list(self, status: str | None, query: str | None, offset: int, limit: int) -> dict:
        states = self.state.all()
        rows = []
        for j in self.jobs:
            st = states[j["id"]]
            if status and st["status"] != status:
                continue
            if query and query not in j["id"] and query.lower() not in j["class"].lower():
                continue
            rows.append(j)
        if status in ("done", "failed"):
            rows.sort(key=lambda j: -(states[j["id"]]["finished"] or 0))
        page = rows[offset: offset + limit]
        return {"total": len(rows), "jobs": [self.job_brief(j, states[j["id"]]) for j in page]}

    def job_brief(self, j: dict, st: dict) -> dict:
        return {"id": j["id"], "shape": j["shape"], "part": j["part"], "parts": j["parts"], "class": j["class"],
                "frames": len(j["frames"]), "placed": j["placed"], "status": st["status"], "seconds": st["seconds"],
                "finished": st["finished"], "attempt": st["attempt"], "skip": j.get("skip")}

    def job_detail(self, job_id: str) -> dict | None:
        j = self.by_id.get(job_id)
        if not j:
            return None
        st = self.state.get(job_id) or {}
        jdir = self.work / "jobs" / job_id
        extra = {}
        if (jdir / "prompt.txt").exists():
            extra["prompt"] = (jdir / "prompt.txt").read_text(encoding="utf-8")
        if (jdir / "inputs.json").exists():
            extra["inputs"] = json.loads((jdir / "inputs.json").read_text())
        files = {name: f"jobs/{job_id}/{name}.png" for name in ("before", "input", "raw", "after")
                 if (jdir / f"{name}.png").exists()}
        contexts = j["contexts"] or (self.manifest.get("generic_contexts", []) if j.get("generic_context") else [])
        return {**self.job_brief(j, st), **extra, "error": st.get("error"), "seed": st.get("seed"),
                "gen": [st.get("gen_w"), st.get("gen_h")], "sheet": j["sheet"], "contexts": contexts,
                "generic": not j["contexts"], "files": files, "frame_list": j["frames"]}

    def retry(self, job_id: str) -> bool:
        st = self.state.get(job_id)
        if not st or st["status"] == "running" or job_id not in self.by_id:
            return False
        self.state.update(job_id, status="pending", attempt=(st["attempt"] or 0) + 1)
        self.priority.append(job_id)
        return True


def smooth_edge(img: Image.Image, k: float) -> Image.Image:
    """Rounds off an outline drawn on a grid of k x k pixel blocks: the alpha
    blurred over about half a block, then sharpened back to a clean edge."""
    a = img.getchannel("A").filter(ImageFilter.GaussianBlur(k * 0.6))
    a = a.point(lambda v: 0 if v < 80 else 255 if v > 176 else (v - 80) * 255 // 96)
    out = img.copy()
    out.putalpha(a)
    return out


def soft_alpha(alpha: Image.Image, size: tuple[int, int]) -> Image.Image:
    """The sprite's own outline at `size`: smooth edges, no halo."""
    big = alpha.resize(size, Image.BILINEAR).filter(ImageFilter.GaussianBlur(radius=max(size[0] / alpha.width, 1) / 4))
    return big.point(lambda v: 0 if v < 64 else 255 if v > 192 else (v - 64) * 2)


STYLE = ("highly detailed digital artwork for a modern remastered isometric game, with realistic materials, crisp "
         "clean edges, soft shading and highlights")


def describe_question(job: dict, n_context: int, generic: bool) -> str:
    n = len(job["frames"])
    what = f"{n} sprites (frames of one object or character)" if n > 1 else "a sprite"
    lines = [f"Image 1 shows {what} from Crusader: No Regret (1996), an isometric science-fiction action game, "
             "drawn as small low-resolution pixel art."]
    if job["class"]:
        lines.append(f"In the game's scripts the object is called {job['class']}.")
    if n_context and not generic:
        lines.append("The other images are in-game screenshots where it is the object inside the red frame.")
    lines.append("For an artist who will redraw it at high resolution, describe in one or two sentences what it is "
                 "and its main visible parts, materials and colours. Do not describe the pose, the animation, the "
                 "pixels or the screenshots. Answer with the description only.")
    return " ".join(lines)


def build_prompt(job: dict, n_context: int, generic: bool, style_ref: bool, style: str,
                 input_filter: str = "nearest", description: str = "") -> str:
    """The edit instruction, written after Qwen-Image-2.1's prompt guide (the
    system prompt of its rewriter, Qwen-Image-2.1-PE-I2I): one paragraph that
    starts with the operation, names the change of medium, says what stays
    fixed by pointing at <image1>, gives each image its role, and states every
    requirement affirmatively (2.1 has no negative prompt). It is wrapped in
    the README's wording for a transparent (RGBA) picture."""
    n = len(job["frames"])
    subject = f"the {n} sprites" if n > 1 else "the sprite"
    each = "each sprite" if n > 1 else "the sprite"
    source = ("blurry low-resolution pixel art" if input_filter == "smooth" else "low-resolution pixel art")
    parts = [
        f"Redraw {subject} in <image1>, {source} from the 1996 isometric science-fiction game Crusader: No Regret, "
        f"as {style}.",
    ]
    if job["class"]:
        parts.append(f"The game calls this object {job['class']}.")
    if description:
        parts.append(description.rstrip(".") + ".")
    parts.append(
        f"Keep {each} exactly where it is on the canvas of <image1>, at the same size, with the same pose, "
        "isometric viewing angle, design and colour scheme" + (", each sprite separate from the others" if n > 1
                                                               else "") + ".")
    parts.append("Keep the exact colours of <image1>: every part keeps its hue, saturation and brightness.")
    parts.append("Turn the flat patches of colour of the original palette into smooth, even shading, and give every "
                 "material clean, realistic surfaces with sharp, smooth outlines.")
    if n_context:
        tags = " and ".join(f"<image{i + 2}>" for i in range(n_context))
        verb = "is an in-game screenshot" if n_context == 1 else "are in-game screenshots"
        if generic:
            parts.append(f"{tags} {verb} showing the look of the game, for reference only.")
        else:
            parts.append(f"{tags} {verb} with this object framed in red, for reference only: they show what it is "
                         "and where it stands in the game.")
    if style_ref:
        parts.append(f"<image{n_context + 2}> shows other frames of the same object already redrawn: match its "
                     "design, materials and level of detail.")
    return ("This is an RGBA image with transparency. " + " ".join(parts) +
            " The image has alpha channel and the background is transparent.")


def key_background(img: Image.Image) -> Image.Image:
    """An alpha for a picture drawn on a plain background: the colour of its
    border (the median of its edge pixels) becomes transparent."""
    import numpy as np

    a = np.asarray(img.convert("RGB")).astype(np.int16)
    edge = np.concatenate([a[0], a[-1], a[:, 0], a[:, -1]])
    bg = np.median(edge, axis=0)
    dist = np.abs(a - bg).max(axis=2)
    return Image.fromarray(np.clip((dist - 16) * 8, 0, 255).astype(np.uint8))


def write_index(work: Path, jobs: list[dict], states: dict[str, dict], scale: int) -> None:
    """out/index.csv: every frame written so far, its anchor scaled."""
    rows = []
    for j in jobs:
        status = states.get(j["id"], {}).get("status")
        frames_json = work / "jobs" / j["id"] / "frames.json"
        if status == "done" and frames_json.exists():
            for f in json.loads(frames_json.read_text()):
                rows.append((j["shape"], f["frame"], f["width"], f["height"], f["xoff"], f["yoff"]))
        elif status == "skipped":
            for f in j["frames"]:
                rows.append((j["shape"], f["frame"], f["w"] * scale, f["h"] * scale,
                             f["xoff"] * scale, f["yoff"] * scale))
    rows.sort()
    with open(work / "out" / "index.csv", "w", newline="") as fh:
        fh.write(f"# scale {scale}\nshape,frame,width,height,xoff,yoff\n")
        fh.writelines(",".join(map(str, r)) + "\n" for r in rows)
