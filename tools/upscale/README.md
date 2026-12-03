# Sprite upscaler

Redraws every frame of `SHAPES.FLX` at a higher resolution with
[Qwen-Image-2.1](https://huggingface.co/Qwen/Qwen-Image-2.1), run locally on the GPU. Each call to the model gets:

1. a **sheet**: up to 16 frames of one shape (an animation, the angles of an object), enlarged pixel for pixel, so that
   the frames of an animation are redrawn together and stay alike;
2. one or two **in-game screenshots** where the object is used, framed in red (`mapview --shots`). A shape that is
   placed on no map (actors, effects, weapons) gets two screenshots that only show the look of the game;
3. for a shape whose frames take several sheets, the shape's **first sheet, already redrawn**, so that its style
   carries over.

A local web page shows the work live: progress, speed, time left, the job being drawn (its step, its inputs), the
latest result (original / redrawn, a slider between them), every result, failed jobs, and a button to redo a job with
another seed.

The game does not read the results yet: they are its sprites at `scale` times their size, with their anchors, ready
for a high-resolution renderer.

## Setup (once)

Python 3.12 and an NVIDIA GPU (tested: RTX 4080 SUPER, 16 GB, with 32 GB of RAM).

```sh
python -m venv tools/upscale/.venv
tools/upscale/.venv/Scripts/python -m pip install torch torchvision --index-url https://download.pytorch.org/whl/cu128
tools/upscale/.venv/Scripts/python -m pip install -r tools/upscale/requirements.txt
tools/upscale/.venv/Scripts/hf download Qwen/Qwen-Image-2.1-Turbo      # 31 GB, in the Hugging Face cache
cmake --build build --config Release --target shapedump mapview
```

## Use

```sh
PY=tools/upscale/.venv/Scripts/python
$PY tools/upscale/upscale.py prepare            # ~2 min: frames, map dumps, screenshots, sheets, upscale/jobs.json
$PY tools/upscale/upscale.py run --limit 5      # a trial: 5 jobs, then it waits (the page stays up)
$PY tools/upscale/upscale.py run                # everything; Ctrl+C stops after the current job
```

The page opens at http://127.0.0.1:8765/. A stopped run goes on where it was (`upscale/state.db`); a job cut short is
done again. A job is redone from the page (its result window, "Redo": another seed). `run --shapes 758,1365` runs
only the jobs of those shapes that are still to do.

Everything goes in `upscale/` at the root of the repository (not in git):

| Path | What |
|---|---|
| `frames/<shape>/<frame>.png`, `frames/index.csv` | the original frames (`shapedump --frames`) |
| `maps/mapNNN.csv` | every item of each map (`mapview --dump`) |
| `context/<shape>_<n>.png` | the screenshots given to the model |
| `sheets/<job>.png` | the frames of a job, packed |
| `jobs.json` | the jobs, most placed shapes first |
| `jobs/<job>/` | `before.png` (enlarged pixel for pixel), `input.png`, `raw.png` (the model's image), `after.png`, `prompt.txt` |
| `out/<shape>/<frame>.png` | **the results**: each frame, `scale` times larger, RGBA |
| `out/index.csv` | `shape,frame,width,height,xoff,yoff` of the results (the anchor scaled) |

## Options

`prepare`:

- `--scale 4`: how many times larger. The model draws at least 1024 pixels on the longer side and at most 2048 x 2048
  pixels, then the result is reduced to the scale.
- `--per-sheet 16`: frames a model call (1: one call a frame, slower and the frames of an animation drift apart).
- `--min-size 12`: frames smaller than that (longer side) are only enlarged pixel for pixel: 15,000 of the 35,000
  frames are bits of debris, sparks, smoke. The black floors of the void are too. The 53 editor-only shapes (eggs,
  monster spawns) are left out.
- `--contexts 2`, `--crop-w 480 --crop-h 360`: screenshots a shape and their size.
- `--shapes 100-200,305`: only some shapes.

`run`:

- `--model Qwen/Qwen-Image-2.1-Turbo` (default, 8 steps) or `Qwen/Qwen-Image-2.1` (40 steps, about 5 times slower;
  another 33 GB download).
- `--quant fp8` (default): transformer stored in float8, text encoder in 4 bits (nf4), everything on the GPU (about
  14 GB). `nf4`: both in 4 bits (about 10 GB). `none` with `--offload model`: bf16, needs more RAM than the 33 GB of
  weights.
- `--alpha sprite` (default): the result keeps the original sprite's outline, smoothed, so that it covers the same
  pixels in the game; `model`: the model's own transparency; `both`: where both are opaque.
- `--steps N`, `--limit N`, `--shapes ...`, `--port 8765`, `--no-browser`, `--backend nearest` (no model: tries the
  pipeline and the page without the GPU).

`index` writes `out/index.csv` again (a run writes it when it stops).

## Known limits

- Floor tiles are redrawn one by one: their edges do not always join their neighbours'.
- The model may move a detail by a few pixels; the outline is the original's (`--alpha sprite`), not the detail.
- The colours are the model's (24 bits): the result is not in the game palette.
