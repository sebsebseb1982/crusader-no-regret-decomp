"""Image models the upscaler can call. A backend turns the inputs of a job
(the sheet first, then the context screenshots) and a prompt into one image
of the requested size."""

from __future__ import annotations

import os
import time

# transformers fetches kernels from the Hub (liger-kernels) that need triton,
# which Windows does not have; its own code does the same work.
os.environ.setdefault("USE_HUB_KERNELS", "NO")
os.environ.setdefault("HF_HUB_DISABLE_SYMLINKS_WARNING", "1")
from typing import Callable

from PIL import Image

StepCallback = Callable[[int, int], None]  # (step done, total steps)


class NearestBackend:
    """No model: the sheet enlarged pixel for pixel. To try the pipeline and
    the dashboard without a GPU."""

    name = "nearest"

    def __init__(self, delay: float = 0.3):
        self.delay = delay

    def status(self) -> dict:
        return {"backend": self.name}

    def describe(self, images: list[Image.Image], question: str, max_tokens: int = 160) -> str:
        return ""

    def generate(self, images: list[Image.Image], prompt: str, width: int, height: int, seed: int,
                 on_step: StepCallback | None = None) -> Image.Image:
        steps = 4
        for i in range(steps):
            time.sleep(self.delay / steps)
            if on_step:
                on_step(i + 1, steps)
        return images[0].resize((width, height), Image.NEAREST)


class QwenBackend:
    """Qwen-Image-2.1 (or its Turbo) through diffusers, on the local GPU.

    The bf16 weights (text encoder 17.5 GB, transformer 14.2 GB) fit neither a
    16 GB GPU nor 32 GB of RAM with offloading, so by default (quant="fp8")
    the transformer is stored in float8 (computed in bf16) and the text encoder
    is quantised to 4 bits (bitsandbytes nf4): about 14 GB, all on the GPU.
    quant="nf4" quantises both (about 10 GB); quant="none" keeps bf16 and
    needs offload="model" (and more RAM than the weights)."""

    name = "qwen"

    def __init__(self, model: str, quant: str = "fp8", offload: str = "none", steps: int | None = None):
        import torch
        from diffusers import QwenImage21Pipeline

        self.torch = torch
        self.model = model
        self.quant = quant
        self.steps = steps
        self.turbo = "turbo" in model.lower()
        kwargs: dict = {"dtype": torch.bfloat16}
        if quant in ("fp8", "nf4"):
            from diffusers.quantizers import PipelineQuantizationConfig

            components = ["text_encoder"] if quant == "fp8" else ["text_encoder", "transformer"]
            kwargs["quantization_config"] = PipelineQuantizationConfig(
                quant_backend="bitsandbytes_4bit",
                quant_kwargs={"load_in_4bit": True, "bnb_4bit_quant_type": "nf4",
                              "bnb_4bit_compute_dtype": torch.bfloat16},
                components_to_quantize=components,
            )
        elif quant != "none":
            raise ValueError(f"unknown quantisation {quant!r}")
        t0 = time.time()
        pipe = QwenImage21Pipeline.from_pretrained(model, **kwargs)
        if quant == "fp8":
            pipe.transformer.enable_layerwise_casting(storage_dtype=torch.float8_e4m3fn,
                                                      compute_dtype=torch.bfloat16)
        if offload == "model":
            pipe.enable_model_cpu_offload()
        elif offload == "sequential":
            pipe.enable_sequential_cpu_offload()
        else:
            pipe.to("cuda")
        pipe.set_progress_bar_config(disable=True)
        self.pipe = pipe
        self.load_seconds = time.time() - t0

    def status(self) -> dict:
        torch = self.torch
        free, total = torch.cuda.mem_get_info()
        return {
            "backend": self.name, "model": self.model, "quant": self.quant,
            "gpu": torch.cuda.get_device_name(0),
            "vram_used_gb": round((total - free) / 2**30, 1), "vram_total_gb": round(total / 2**30, 1),
            "vram_peak_gb": round(torch.cuda.max_memory_allocated() / 2**30, 1),
            "load_seconds": round(self.load_seconds),
        }

    def describe(self, images: list[Image.Image], question: str, max_tokens: int = 160) -> str:
        """Asks the pipeline's own vision-language text encoder (Qwen3-VL) a
        question about the images: no other model to load."""
        torch = self.torch
        content = [{"type": "image", "image": im} for im in images] + [{"type": "text", "text": question}]
        proc = self.pipe.processor
        inputs = proc.apply_chat_template([{"role": "user", "content": content}], tokenize=True,
                                          add_generation_prompt=True, return_dict=True, return_tensors="pt")
        inputs = inputs.to("cuda")
        encoder = self.pipe.text_encoder
        # With the offload, the encoder goes to the GPU only when the pipeline
        # calls it: its hook is run by hand here (the transformer's own hook
        # sends it back to the processor's memory at the next image).
        hook = getattr(encoder, "_hf_hook", None)
        if hook is not None and hasattr(hook, "pre_forward"):
            hook.pre_forward(encoder)
        with torch.inference_mode():
            out = encoder.generate(**inputs, max_new_tokens=max_tokens, do_sample=False)
        text = proc.batch_decode(out[:, inputs["input_ids"].shape[1]:], skip_special_tokens=True)[0]
        return " ".join(text.split())

    def generate(self, images: list[Image.Image], prompt: str, width: int, height: int, seed: int,
                 on_step: StepCallback | None = None) -> Image.Image:
        torch = self.torch
        kwargs: dict = {
            "prompt": prompt,
            "image": images if len(images) > 1 else images[0],
            "width": width, "height": height,
            "generator": torch.Generator("cpu").manual_seed(seed),
        }
        if self.steps:
            kwargs["num_inference_steps"] = self.steps
        if self.turbo:
            kwargs["use_kv_cache"] = True
        if on_step:
            total = self.steps or (8 if self.turbo else 40)

            def callback(pipe, step, timestep, cb_kwargs):
                on_step(step + 1, getattr(pipe, "num_timesteps", None) or total)
                return cb_kwargs

            kwargs["callback_on_step_end"] = callback
        with torch.inference_mode():
            try:
                out = self.pipe(**kwargs)
            except TypeError as e:
                # A pipeline without one of the optional arguments.
                for key in ("callback_on_step_end", "use_kv_cache"):
                    if key in str(e):
                        kwargs.pop(key, None)
                out = self.pipe(**kwargs)
        return out.images[0]
