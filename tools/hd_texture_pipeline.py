#!/usr/bin/env python3
"""
Offline HD Texture Remastering Pipeline for Fallout 1 CE (NVIDIA NIM Cloud Compute).

Pipeline architecture (0% local GPU load — all AI inference runs on NVIDIA cloud):
  1. Extracts authentic 1997 Fallout 1 assets (.rix, .frm, color.pal) directly from
     bin/classic/master.dat using a pure-Python DAT v1 + LZSS reader.
  2. Uses NVIDIA Nemotron-3.5-Super-VL-120B (integrate.api.nvidia.com) to analyze
     representative Fallout 1 surfaces and write exact material prompts.
  3. Uses NVIDIA FLUX.2-klein-4B (ai.api.nvidia.com) to synthesize 1024x1024
     high-resolution PBR-style material sheets (cached in tools/.hd_cache/materials/).
  4. Applies frequency-separated micro-detail injection onto the upscaled authentic
     1997 assets, preserving 100% exact button alignment, isometric diamond silhouettes,
     tile-to-tile seams, and Fallout 1's gritty retro-futuristic color palette.
  5. Writes 32-bit PNG overrides directly into bin/classic/DATA/hd/ where fallout-ce
     auto-discovers and renders them natively.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import io
import json
import os
import re
import struct
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path
from typing import Dict, List, Optional, Tuple

from PIL import Image, ImageChops, ImageEnhance, ImageFilter


NVIDIA_CHAT_ENDPOINT = "https://integrate.api.nvidia.com/v1/chat/completions"
NVIDIA_VL_MODEL = "nvidia/nemotron-3.5-super-vl-120b-a12b"
NVIDIA_FLUX2_ENDPOINT = "https://ai.api.nvidia.com/v1/genai/black-forest-labs/flux.2-klein-4b"


# ---------------------------------------------------------------------------
# Fallout 1 DAT v1 + LZSS reader (pure Python)
# ---------------------------------------------------------------------------

def lzss_decompress(data: bytes, expected_len: int) -> bytes:
    ring = bytearray(b" " * 4096)
    r = 4078
    out = bytearray()
    i = 0
    n = len(data)
    while i < n and len(out) < expected_len:
        flags = data[i]
        i += 1
        for bit in range(8):
            if len(out) >= expected_len:
                break
            if flags & (1 << bit):
                if i >= n:
                    break
                b = data[i]
                i += 1
                out.append(b)
                ring[r] = b
                r = (r + 1) & 4095
            else:
                if i + 1 >= n:
                    break
                lo = data[i]
                hi = data[i + 1]
                i += 2
                offset = lo | ((hi & 0xF0) << 4)
                length = (hi & 0x0F) + 3
                for k in range(length):
                    if len(out) >= expected_len:
                        break
                    b = ring[(offset + k) & 4095]
                    out.append(b)
                    ring[r] = b
                    r = (r + 1) & 4095
    return bytes(out)


class DatArchive:
    def __init__(self, path: Path) -> None:
        self.path = path
        self.entries: Dict[str, Tuple[int, int, int, int]] = {}
        self._load_index()

    def _load_index(self) -> None:
        with self.path.open("rb") as f:
            dir_count, _, _, _ = struct.unpack(">4I", f.read(16))
            dirs: List[str] = []
            for _ in range(dir_count):
                dlen = f.read(1)[0]
                dirs.append(f.read(dlen).decode("latin1"))
            for dname in dirs:
                fcount, _, _, _ = struct.unpack(">4I", f.read(16))
                prefix = "" if dname in (".", "") else dname.replace("\\", "/").strip("/") + "/"
                for _ in range(fcount):
                    flen = f.read(1)[0]
                    fname = f.read(flen).decode("latin1")
                    flags, offset, unpacked, packed = struct.unpack(">4I", f.read(16))
                    self.entries[(prefix + fname).lower()] = (flags, offset, unpacked, packed)

    def has(self, rel_path: str) -> bool:
        return rel_path.replace("\\", "/").lower() in self.entries

    def list_prefix(self, prefix: str) -> List[str]:
        norm = prefix.replace("\\", "/").lower()
        return sorted(k for k in self.entries.keys() if k.startswith(norm))

    def read_bytes(self, rel_path: str) -> bytes:
        key = rel_path.replace("\\", "/").lower()
        if key not in self.entries:
            raise FileNotFoundError(f"{rel_path} not found in {self.path}")
        flags, offset, unpacked, packed = self.entries[key]
        with self.path.open("rb") as f:
            f.seek(offset)
            mode = flags & 0xF0
            if mode == 0x20:
                return f.read(unpacked)
            if mode == 0x10 or flags == 0:
                return lzss_decompress(f.read(packed), unpacked)
            if mode == 0x40:
                out = bytearray()
                while len(out) < unpacked:
                    hdr = struct.unpack(">H", f.read(2))[0]
                    if hdr & 0x8000:
                        raw_len = hdr & 0x7FFF
                        out.extend(f.read(raw_len))
                    else:
                        chunk = f.read(hdr)
                        out.extend(lzss_decompress(chunk, unpacked - len(out)))
                return bytes(out[:unpacked])
        raise ValueError(f"Unsupported DAT flags {flags:#x} for {rel_path}")


# ---------------------------------------------------------------------------
# Fallout 1 color.pal / .rix / .frm decoders
# ---------------------------------------------------------------------------

def expand_vga_palette(pal6: bytes) -> List[Tuple[int, int, int]]:
    out: List[Tuple[int, int, int]] = []
    for i in range(256):
        r = min(255, (pal6[i * 3] << 2) | (pal6[i * 3] >> 4))
        g = min(255, (pal6[i * 3 + 1] << 2) | (pal6[i * 3 + 1] >> 4))
        b = min(255, (pal6[i * 3 + 2] << 2) | (pal6[i * 3 + 2] >> 4))
        out.append((r, g, b))
    return out


def decode_rix(raw: bytes) -> Image.Image:
    if len(raw) < 10 + 768 + 640 * 480 or raw[:4] != b"RIX3":
        raise ValueError("Invalid RIX3 splash image")
    width, height = struct.unpack("<HH", raw[4:8])
    pal = expand_vga_palette(raw[10:778])
    pixels = raw[778 : 778 + width * height]
    rgba = bytearray(width * height * 4)
    for idx, p in enumerate(pixels):
        r, g, b = pal[p]
        base = idx * 4
        rgba[base] = r
        rgba[base + 1] = g
        rgba[base + 2] = b
        rgba[base + 3] = 255
    return Image.frombytes("RGBA", (width, height), bytes(rgba))


def decode_frm_frames(
    raw: bytes,
    palette: List[Tuple[int, int, int]],
    opaque: bool = False,
    preserve_emissive_alpha: bool = True,
) -> List[Tuple[int, int, Image.Image]]:
    """Decode all valid (direction, frame_index, RGBA image) entries in a Fallout 1 FRM."""
    if len(raw) < 62:
        raise ValueError("FRM file too short")
    frames_per_dir = struct.unpack(">H", raw[8:10])[0]
    dir_offsets = struct.unpack(">6I", raw[34:58])
    if frames_per_dir == 0:
        return []

    results: List[Tuple[int, int, Image.Image]] = []
    seen_offsets = set()
    for direction in range(6):
        off = dir_offsets[direction]
        if direction > 0 and (off == 0 or off in seen_offsets):
            continue
        seen_offsets.add(off)
        pos = 62 + off
        for f_idx in range(frames_per_dir):
            if pos + 12 > len(raw):
                break
            w, h, size, _, _ = struct.unpack(">HHIhh", raw[pos : pos + 12])
            pos += 12
            if w == 0 or h == 0 or pos + w * h > len(raw):
                pos += size
                continue
            pix = raw[pos : pos + w * h]
            pos += size
            rgba = bytearray(w * h * 4)
            for idx, p in enumerate(pix):
                r, g, b = palette[p]
                base = idx * 4
                rgba[base] = r
                rgba[base + 1] = g
                rgba[base + 2] = b
                if opaque:
                    rgba[base + 3] = 255
                elif p == 0 or (preserve_emissive_alpha and p >= 229):
                    # Index 0 is transparent; indices >= 229 are palette-cycled fire/monitors/slime
                    # left transparent so live animations & emissive bloom shine through untouched!
                    rgba[base + 3] = 0
                else:
                    rgba[base + 3] = 255
            results.append((direction, f_idx, Image.frombytes("RGBA", (w, h), bytes(rgba))))
    return results


# ---------------------------------------------------------------------------
# Secret loading (NEVER printed or written to disk)
# ---------------------------------------------------------------------------

def load_nvidia_api_key() -> str:
    key = os.environ.get("NVIDIA_API_KEY", "").strip()
    if key:
        return key
    hermes_env = Path.home() / ".hermes" / ".env"
    if hermes_env.is_file():
        for line in hermes_env.read_text(encoding="utf-8", errors="ignore").splitlines():
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            if k.strip() == "NVIDIA_API_KEY":
                return v.strip().strip('"').strip("'")
    raise RuntimeError("NVIDIA_API_KEY not found in environment or ~/.hermes/.env")


# ---------------------------------------------------------------------------
# NVIDIA NIM Cloud Calls (Nemotron-3.5-Super-VL + FLUX.2-klein-4B)
# ---------------------------------------------------------------------------

def call_nvidia_vl_describe(api_key: str, img: Image.Image, instruction: str, timeout: int = 45) -> str:
    """Use NVIDIA Nemotron-3.5-Super-VL-120B to analyze a real Fallout 1 image."""
    buf = io.BytesIO()
    img.convert("RGB").resize((min(512, img.width * 2), min(512, img.height * 2)), Image.LANCZOS).save(
        buf, format="JPEG", quality=88
    )
    b64 = base64.b64encode(buf.getvalue()).decode("ascii")
    payload = {
        "model": NVIDIA_VL_MODEL,
        "messages": [
            {
                "role": "user",
                "content": [
                    {"type": "text", "text": instruction},
                    {"type": "image_url", "image_url": {"url": f"data:image/jpeg;base64,{b64}"}},
                ],
            }
        ],
        "max_tokens": 180,
        "temperature": 0.2,
    }
    req = urllib.request.Request(
        NVIDIA_CHAT_ENDPOINT,
        data=json.dumps(payload).encode("utf-8"),
        headers={
            "Authorization": f"Bearer {api_key}",
            "Content-Type": "application/json",
            "Accept": "application/json",
        },
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            data = json.loads(resp.read().decode("utf-8"))
            content = data["choices"][0]["message"].get("content", "")
            return " ".join(content.strip().split())
    except Exception:
        return ""


def call_nvidia_flux2_generate(
    api_key: str,
    prompt: str,
    width: int = 1024,
    height: int = 1024,
    steps: int = 4,
    timeout: int = 90,
    max_retries: int = 3,
) -> Image.Image:
    payload = {
        "prompt": prompt,
        "width": width,
        "height": height,
        "steps": steps,
        "cfg_scale": 1.0,
    }
    raw_body = json.dumps(payload).encode("utf-8")

    last_err: Optional[Exception] = None
    for attempt in range(1, max_retries + 1):
        req = urllib.request.Request(
            NVIDIA_FLUX2_ENDPOINT,
            data=raw_body,
            headers={
                "Authorization": f"Bearer {api_key}",
                "Content-Type": "application/json",
                "Accept": "application/json",
            },
            method="POST",
        )
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                data = json.loads(resp.read().decode("utf-8"))
                art = data["artifacts"][0]
                b64_str = art.get("base64", "")
                if not b64_str:
                    reason = art.get("finishReason", "UNKNOWN")
                    raise RuntimeError(f"NVIDIA FLUX.2 returned empty image (finishReason={reason})")
                return Image.open(io.BytesIO(base64.b64decode(b64_str))).convert("RGB")
        except urllib.error.HTTPError as e:
            body_preview = e.read().decode("utf-8", errors="replace")[:240]
            last_err = RuntimeError(f"HTTP {e.code}: {body_preview}")
            if e.code in (429, 500, 502, 503, 504) and attempt < max_retries:
                wait = 3 * attempt
                print(f"    retry {attempt}/{max_retries} after HTTP {e.code} (sleep {wait}s)...", flush=True)
                time.sleep(wait)
                continue
            raise last_err
        except Exception as e:
            last_err = e
            if "CONTENT_FILTERED" in str(e):
                raise last_err
            if attempt < max_retries:
                wait = 3 * attempt
                print(f"    retry {attempt}/{max_retries} after {type(e).__name__} (sleep {wait}s)...", flush=True)
                time.sleep(wait)
                continue
            raise
    assert last_err is not None
    raise last_err


# ---------------------------------------------------------------------------
# Material families & frequency-separated HD detail injection
# ---------------------------------------------------------------------------

MATERIAL_PROMPTS: Dict[str, str] = {
    "desert": (
        "Seamless top-down orthographic PBR ground texture of dry desert soil and fine ochre sand, "
        "tiny natural pebbles, subtle dry surface cracks, dusty mineral grain, even neutral diffuse lighting, "
        "no directional shadows, photorealistic game terrain material"
    ),
    "cave": (
        "Seamless top-down orthographic PBR texture of rough underground limestone cave rock floor, "
        "natural dark grey-brown stone, fine mineral grit, subtle fractures and dust, even neutral diffuse lighting, "
        "no harsh shadows, photorealistic game terrain material"
    ),
    "vault_metal": (
        "Seamless top-down orthographic PBR texture of weathered industrial dark steel floor plating, "
        "fine brushed gunmetal grain, subtle oxidation patina, micro-scratches, faint workshop wear, "
        "even neutral lighting, photorealistic game floor material"
    ),
    "adobe": (
        "Seamless top-down orthographic PBR texture of sun-baked terracotta clay and packed desert earth plaster, "
        "fine natural clay grain, tiny dry fibers, subtle hairline cracks, even neutral diffuse lighting, "
        "photorealistic architectural terrain material"
    ),
    "asphalt": (
        "Seamless top-down orthographic PBR texture of weathered aged dark asphalt road surface, "
        "coarse aggregate stone grain, fine surface cracks, dry dust in crevices, "
        "even neutral lighting, photorealistic game terrain material"
    ),
    "concrete": (
        "Seamless top-down orthographic PBR texture of weathered poured industrial concrete slab, "
        "fine porous cement grain, hairline stress cracks, subtle weathering stains, "
        "even neutral lighting, photorealistic architectural material"
    ),
    "wood": (
        "Seamless top-down orthographic PBR texture of dry weathered sun-bleached wooden planks, "
        "fine natural timber grain fibers, aged rustic boards, subtle dust, "
        "even neutral lighting, photorealistic architectural material"
    ),
    "brick": (
        "Flat top-down architectural photograph of red clay tile pavers and dry mortar lines, "
        "natural matte ceramic surface grain, even soft studio daylight"
    ),
    "slime": (
        "Flat top-down macro photograph of green botanical pond water ripples and translucent gel surface, "
        "smooth glossy organic wave texture, soft even daylight"
    ),
    "painted_metal": (
        "Seamless fine surface detail texture of vintage weathered brushed steel and painted canvas grain, "
        "subtle metallic brush marks, fine patina, micro-scratches, neutral mid-grey luminosity, "
        "pure material micro-texture"
    ),
    "rust_machinery": (
        "Flat top-down studio macro photograph of weathered brushed gunmetal machinery casing with fine patina, "
        "subtle rivets, hairline metal scratches, matte industrial finish, soft even daylight"
    ),
    "foliage": (
        "Flat top-down studio macro photograph of dry desert bark, weathered wood fibers, and sparse arid botanical leaves, "
        "natural organic surface grain, soft even daylight"
    ),
}


def classify_tile_material(rel_path: str) -> str:
    low = rel_path.lower()
    name = Path(rel_path).stem.lower()
    if low.startswith("art/walls/"):
        if any(k in name for k in ("cav", "rock", "mnt")):
            return "cave"
        if any(k in name for k in ("adb", "mud", "tent")):
            return "adobe"
        if any(k in name for k in ("wood", "fence", "shck", "barn", "doorw")):
            return "wood"
        if any(k in name for k in ("brk", "brick")):
            return "brick"
        if any(k in name for k in ("vlt", "met", "tech", "bos", "mil", "door", "steel", "pipe")):
            return "vault_metal"
        return "concrete"
    if low.startswith("art/scenery/"):
        if any(k in name for k in ("tree", "cact", "bush", "plan", "weed", "palm", "shrb", "gras", "vine")):
            return "foliage"
        if any(k in name for k in ("rock", "bldr", "cav", "stal", "rbl")):
            return "cave"
        if any(k in name for k in ("wood", "tabl", "chri", "bed", "desk", "shlf", "book", "crat", "box", "sign", "post", "fenc")):
            return "wood"
        if any(k in name for k in ("car", "comp", "term", "mach", "gen", "vlt", "door", "pipe", "tank", "barr", "lock", "elev", "tube", "consol", "mon")):
            return "rust_machinery"
        return "concrete"
    if low.startswith("art/items/"):
        if any(k in name for k in ("wood", "box", "crat", "book", "bag", "sack", "rope", "spear")):
            return "wood"
        return "rust_machinery"
    if name.startswith(("cav", "mnt", "rock")):
        return "cave"
    if name.startswith(("tp", "vlt", "met", "tank", "aft", "saus", "mbrf", "grof", "yrf", "ruf", "towr")):
        return "vault_metal"
    if name.startswith(("adb",)):
        return "adobe"
    if name.startswith(("road", "curb", "stop", "foot")):
        return "asphalt"
    if name.startswith(("bld", "hol", "conc", "crta", "crtp", "crbm")):
        return "concrete"
    if name.startswith(("wroof", "wood")):
        return "wood"
    if name.startswith(("brick",)):
        return "brick"
    if name.startswith(("slime", "goo")):
        return "slime"
    return "desert"


def get_or_generate_material_sheet(
    material: str,
    cache_dir: Path,
    api_key: str,
    steps: int,
    sample_img: Optional[Image.Image] = None,
    use_vl: bool = False,
) -> Image.Image:
    cache_dir.mkdir(parents=True, exist_ok=True)
    sheet_path = cache_dir / f"{material}.png"
    if sheet_path.is_file():
        return Image.open(sheet_path).convert("RGB")

    prompt = MATERIAL_PROMPTS.get(material, MATERIAL_PROMPTS["desert"])
    if use_vl and sample_img is not None:
        vl_desc = call_nvidia_vl_describe(
            api_key,
            sample_img,
            "Describe ONLY the surface material texture in this Fallout 1 game tile in one short sentence "
            "(material type, grain, cracks, wear). Do not mention isometric shape or black borders.",
        )
        if vl_desc:
            prompt = f"{prompt}. Surface cues from original Fallout 1 asset: {vl_desc}"

    t0 = time.monotonic()
    candidates = [
        prompt,
        f"Flat top-down studio macro photograph of natural {material.replace('_', ' ')} surface texture, even soft lighting",
        "Flat top-down studio macro photograph of natural weathered stone and mineral grain surface, even neutral lighting",
    ]
    sheet: Optional[Image.Image] = None
    last_err: Optional[Exception] = None
    for idx, cand_prompt in enumerate(candidates):
        try:
            tag = material if idx == 0 else f"{material} (fallback {idx})"
            print(f"  [nvidia-flux2] generating 1024x1024 material sheet '{tag}'...", flush=True)
            sheet = call_nvidia_flux2_generate(api_key, cand_prompt, width=1024, height=1024, steps=steps)
            break
        except Exception as e:
            last_err = e
            print(f"  [nvidia-flux2] '{tag}' skipped ({e}), trying fallback...", flush=True)
    if sheet is None:
        raise last_err if last_err is not None else RuntimeError(f"Failed to generate material sheet {material}")
    tmp = sheet_path.with_suffix(".png.tmp")
    sheet.save(tmp, format="PNG", optimize=True)
    tmp.replace(sheet_path)
    print(f"  [nvidia-flux2] cached {sheet_path} ({time.monotonic() - t0:.1f}s)", flush=True)
    return sheet


def inject_high_frequency_detail(
    base_rgb: Image.Image,
    material_sheet: Image.Image,
    seed_key: str,
    detail_strength: float = 0.24,
    blur_radius: float = 3.5,
    crop_scale: float = 2.0,
) -> Image.Image:
    """
    Frequency-separated micro-detail injection:
    - Low frequencies come 100% from the authentic Fallout 1 asset (zero seam shift,
      100% preserved lighting, roads, cracks, buttons, and color identity).
    - High frequencies (micro-grain, rock pores, steel scratches, desert grit) come
      from the NVIDIA FLUX.2 1024x1024 cloud-generated material sheet.
    """
    tw, th = base_rgb.size
    sw, sh = material_sheet.size

    # Deterministic per-asset crop window so adjacent tiles vary organically
    digest = hashlib.sha256(seed_key.encode("utf-8")).digest()
    crop_w = min(sw, max(tw, int(round(tw * crop_scale))))
    crop_h = min(sh, max(th, int(round(th * crop_scale))))
    max_ox = max(1, sw - crop_w + 1)
    max_oy = max(1, sh - crop_h + 1)
    ox = int.from_bytes(digest[0:4], "little") % max_ox
    oy = int.from_bytes(digest[4:8], "little") % max_oy

    patch = material_sheet.crop((ox, oy, ox + crop_w, oy + crop_h)).resize((tw, th), Image.LANCZOS)
    patch_luma = patch.convert("L")
    patch_low = patch_luma.filter(ImageFilter.GaussianBlur(radius=blur_radius))

    # Fast C-level Pillow high-pass detail injection (attenuated in deep black void < 16 luma).
    pos_hi = ImageChops.subtract(patch_luma, patch_low)
    neg_hi = ImageChops.subtract(patch_low, patch_luma)
    lut = [min(255, int(round(v * detail_strength))) for v in range(256)]
    pos_scaled = pos_hi.point(lut)
    neg_scaled = neg_hi.point(lut)

    # Mask out near-black shadow borders/void so deep blacks remain pure black
    base_luma = base_rgb.convert("L")
    luma_mask = base_luma.point(lambda v: 0 if v < 14 else (255 if v >= 46 else ((v - 14) * 255) // 32))
    pos_masked = ImageChops.multiply(pos_scaled, luma_mask)
    neg_masked = ImageChops.multiply(neg_scaled, luma_mask)

    pos_rgb = Image.merge("RGB", (pos_masked, pos_masked, pos_masked))
    neg_rgb = Image.merge("RGB", (neg_masked, neg_masked, neg_masked))
    return ImageChops.subtract(ImageChops.add(base_rgb, pos_rgb), neg_rgb)


# ---------------------------------------------------------------------------
# Asset remastering & presets
# ---------------------------------------------------------------------------

def target_output_relpath(asset_path: str) -> str:
    low = asset_path.replace("\\", "/").lower()
    stem, _ = os.path.splitext(low)
    return stem + ".png"


def target_frame_relpath(asset_path: str, direction: int, frame_index: int, multi_dir: bool, multi_frame: bool) -> str:
    low = asset_path.replace("\\", "/").lower()
    stem, _ = os.path.splitext(low)
    if multi_dir:
        return f"{stem}_d{direction}_f{frame_index}.png"
    if multi_frame:
        return f"{stem}_f{frame_index}.png"
    return stem + ".png"


def remaster_asset(
    dat: DatArchive,
    palette: List[Tuple[int, int, int]],
    asset_path: str,
    out_root: Path,
    cache_dir: Path,
    api_key: str,
    steps: int,
    splash_mode: str,
    use_vl: bool,
    force: bool,
    dry_run: bool,
    material_cache: Dict[str, Image.Image],
) -> int:
    """Remasters all frames of an asset. Returns number of PNG files written."""
    low = asset_path.lower()
    is_splash = low.startswith("art/splash/")
    is_mainmenu = low == "art/intrface/mainmenu.frm"
    is_backdrop = is_splash or is_mainmenu

    # Fast skip check for single-frame assets when not --force
    if not force:
        default_out = out_root / target_output_relpath(asset_path)
        if default_out.exists():
            return 0

    raw = dat.read_bytes(asset_path)
    if low.endswith(".rix"):
        frames = [(0, 0, decode_rix(raw))]
    elif low.endswith(".frm"):
        frames = decode_frm_frames(raw, palette, opaque=is_backdrop, preserve_emissive_alpha=not is_backdrop)
    else:
        raise ValueError(f"Unsupported asset format: {asset_path}")

    if not frames:
        return 0

    max_dir = max(d for d, _, _ in frames)
    max_frame = max(f for _, f, _ in frames)
    multi_dir = max_dir > 0
    multi_frame = max_frame > 0

    # Check if all target frames already exist
    pending_frames = []
    for d, f_idx, orig_rgba in frames:
        rel_out = target_frame_relpath(asset_path, d, f_idx, multi_dir, multi_frame)
        out_file = out_root / rel_out
        if force or not out_file.exists():
            pending_frames.append((d, f_idx, orig_rgba, rel_out, out_file))
    if not pending_frames:
        return 0

    if dry_run:
        mat = "painted_metal" if is_backdrop else classify_tile_material(asset_path)
        for _, _, orig_rgba, rel_out, _ in pending_frames:
            ow, oh = orig_rgba.size
            print(f"  [dry-run] {asset_path} ({ow}x{oh}) -> {rel_out} ({ow*2}x{oh*2}) [mat={mat}]", flush=True)
        return len(pending_frames)

    if is_splash and splash_mode == "reimagine":
        _, _, orig_rgba, rel_out, out_file = pending_frames[0]
        ow, oh = orig_rgba.size
        target_w, target_h = ow * 2, oh * 2
        t0 = time.monotonic()
        print(f"  [reimagine] {asset_path} -> {rel_out} via NVIDIA Nemotron-VL + FLUX.2...", flush=True)
        vl_desc = call_nvidia_vl_describe(
            api_key,
            orig_rgba,
            "Describe this 1997 painted loading screen artwork in 2 concise sentences: subject, setting, "
            "color palette, and lighting. Do not mention pixelation.",
        )
        prompt = (
            f"Retro-futuristic oil-painted concept art illustration, {vl_desc}. "
            "Weathered steel, desert dust, atmospheric dramatic lighting, ochre and gunmetal tones, no text."
        )
        gen = call_nvidia_flux2_generate(api_key, prompt, width=1024, height=768, steps=steps)
        final_img = gen.resize((target_w, target_h), Image.LANCZOS)
        out_file.parent.mkdir(parents=True, exist_ok=True)
        tmp = out_file.with_suffix(".png.tmp")
        final_img.save(tmp, format="PNG", optimize=True)
        tmp.replace(out_file)
        print(f"  [ok] {rel_out} ({out_file.stat().st_size / 1024.0:.1f} KiB in {time.monotonic() - t0:.1f}s)", flush=True)
        return 1

    mat = "painted_metal" if is_backdrop else classify_tile_material(asset_path)
    if mat not in material_cache:
        material_cache[mat] = get_or_generate_material_sheet(
            mat, cache_dir, api_key, steps=steps, sample_img=pending_frames[0][2], use_vl=use_vl
        )
    sheet = material_cache[mat]

    written = 0
    for d, f_idx, orig_rgba, rel_out, out_file in pending_frames:
        ow, oh = orig_rgba.size
        target_w, target_h = ow * 2, oh * 2
        base_rgb = orig_rgba.convert("RGB").resize((target_w, target_h), Image.LANCZOS)

        if is_backdrop:
            base_rgb = base_rgb.filter(ImageFilter.UnsharpMask(radius=1.2, percent=95, threshold=3))
            enhanced = inject_high_frequency_detail(
                base_rgb,
                sheet,
                seed_key=asset_path,
                detail_strength=0.14 if is_mainmenu else 0.18,
                blur_radius=4.0,
                crop_scale=0.8,
            )
            final_img = ImageEnhance.Contrast(enhanced).enhance(1.03)
        else:
            # Stronger mid+high frequency surface detail so rich PBR texture survives into the map & 2x CAS.
            base_rgb = base_rgb.filter(ImageFilter.UnsharpMask(radius=1.0, percent=95, threshold=2))
            enhanced = inject_high_frequency_detail(
                base_rgb,
                sheet,
                seed_key=f"{asset_path}#d{d}#f{f_idx}",
                detail_strength=0.40,
                blur_radius=4.5,
                crop_scale=2.0,
            )
            enhanced = ImageEnhance.Contrast(enhanced).enhance(1.05)
            alpha_mask = orig_rgba.split()[3].resize((target_w, target_h), Image.NEAREST)
            r, g, b = enhanced.split()
            final_img = Image.merge("RGBA", (r, g, b, alpha_mask))

        out_file.parent.mkdir(parents=True, exist_ok=True)
        tmp_file = out_file.with_suffix(".png.tmp")
        final_img.save(tmp_file, format="PNG", optimize=True)
        tmp_file.replace(out_file)
        written += 1
    return written


def resolve_preset_assets(dat: DatArchive, preset: str) -> List[str]:
    if preset == "backdrops":
        assets = ["art/intrface/mainmenu.frm"]
        assets.extend(a for a in dat.list_prefix("art/splash/") if a.endswith((".rix", ".frm")))
        return [a for a in assets if dat.has(a)]
    if preset == "core_tiles":
        tiles = [t for t in dat.list_prefix("art/tiles/") if t.endswith(".frm")]
        prefixes = ("edg", "cav", "adb", "road", "curb", "tp", "brick", "slime", "bld", "wroof", "ruf")
        return [t for t in tiles if Path(t).stem.lower().startswith(prefixes)]
    if preset == "tiles_all":
        return [t for t in dat.list_prefix("art/tiles/") if t.endswith(".frm")]
    if preset == "walls":
        return [w for w in dat.list_prefix("art/walls/") if w.endswith(".frm")]
    if preset == "scenery":
        return [s for s in dat.list_prefix("art/scenery/") if s.endswith(".frm")]
    if preset == "items":
        return [i for i in dat.list_prefix("art/items/") if i.endswith(".frm")]
    if preset == "world_all":
        out = resolve_preset_assets(dat, "backdrops")
        out.extend(resolve_preset_assets(dat, "tiles_all"))
        out.extend(resolve_preset_assets(dat, "walls"))
        out.extend(resolve_preset_assets(dat, "scenery"))
        out.extend(resolve_preset_assets(dat, "items"))
        return out
    raise ValueError(f"Unknown preset: {preset}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Fallout 1 CE Offline HD Texture Pipeline (NVIDIA NIM)")
    parser.add_argument("--dat", default="bin/classic/master.dat", help="Path to Fallout 1 master.dat")
    parser.add_argument("--out", default="bin/classic/DATA/hd", help="Output HD override directory")
    parser.add_argument("--cache", default="tools/.hd_cache/materials", help="Cached NVIDIA FLUX.2 material sheets")
    parser.add_argument(
        "--preset",
        choices=["backdrops", "core_tiles", "tiles_all", "walls", "scenery", "items", "world_all"],
        help="Asset preset batch",
    )
    parser.add_argument("--assets", nargs="*", help="Explicit asset paths inside DAT")
    parser.add_argument("--list", dest="list_prefix", help="List assets inside DAT matching prefix and exit")
    parser.add_argument("--limit", type=int, default=0, help="Maximum number of assets to process (0 = unlimited)")
    parser.add_argument("--steps", type=int, default=4, help="NVIDIA FLUX.2 inference steps (default: 4)")
    parser.add_argument(
        "--splash-mode",
        choices=["detail", "reimagine"],
        default="detail",
        help="Splash screen mode: 'detail' (100%% faithful 2x + FLUX.2 grain) or 'reimagine' (Nemotron-VL + FLUX.2 art)",
    )
    parser.add_argument("--use-vl", action="store_true", help="Enrich material prompts via NVIDIA Nemotron-3.5-Super-VL")
    parser.add_argument("--force", action="store_true", help="Overwrite already-generated PNGs")
    parser.add_argument("--dry-run", action="store_true", help="Preview assets without calling NVIDIA API")
    args = parser.parse_args()

    dat_path = Path(args.dat)
    if not dat_path.is_file():
        print(f"ERROR: DAT archive not found: {dat_path}", file=sys.stderr)
        return 1

    dat = DatArchive(dat_path)
    if args.list_prefix is not None:
        matches = dat.list_prefix(args.list_prefix)
        for m in matches[:200]:
            print(m)
        print(f"Total matching '{args.list_prefix}': {len(matches)}")
        return 0

    targets: List[str] = []
    if args.preset:
        targets.extend(resolve_preset_assets(dat, args.preset))
    if args.assets:
        targets.extend(args.assets)
    if not targets:
        parser.print_help()
        return 1

    seen = set()
    unique_targets: List[str] = []
    for t in targets:
        k = t.replace("\\", "/").lower()
        if k not in seen:
            seen.add(k)
            unique_targets.append(k)
    if args.limit > 0:
        unique_targets = unique_targets[: args.limit]

    palette = expand_vga_palette(dat.read_bytes("color.pal")[:768])
    api_key = "" if args.dry_run else load_nvidia_api_key()
    out_root = Path(args.out)
    cache_dir = Path(args.cache)

    print(f"Fallout 1 HD Pipeline: {len(unique_targets)} target(s) -> {out_root}", flush=True)
    t_start = time.monotonic()
    material_cache: Dict[str, Image.Image] = {}
    generated = 0
    skipped = 0
    failed = 0

    for idx, asset in enumerate(unique_targets, 1):
        try:
            count = remaster_asset(
                dat, palette, asset, out_root, cache_dir, api_key,
                args.steps, args.splash_mode, args.use_vl, args.force, args.dry_run, material_cache
            )
            if count > 0:
                generated += count
            else:
                skipped += 1
        except Exception as e:
            failed += 1
            print(f"  [ERR] {asset}: {e}", file=sys.stderr, flush=True)
        if not args.dry_run and (idx % 100 == 0 or idx == len(unique_targets)):
            print(
                f"  progress {idx}/{len(unique_targets)} "
                f"(generated={generated}, skipped={skipped}, failed={failed}, elapsed={time.monotonic() - t_start:.1f}s)",
                flush=True,
            )

    print(
        f"Done in {time.monotonic() - t_start:.1f}s: "
        f"generated={generated}, skipped={skipped}, failed={failed}, materials={len(material_cache)}",
        flush=True,
    )
    return 0 if failed == 0 else 2


if __name__ == "__main__":
    raise SystemExit(main())
