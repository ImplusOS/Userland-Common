#!/usr/bin/env python3
"""
Turn a flat wallpaper into the layered "spatial" wallpaper the window
manager draws with parallax (Compositor/WM_Spatial.c) -- the desktop
counterpart of iOS 26's spatial scenes, with the pointer standing in for the
gyroscope.

  1. Depth.  Depth Anything V2 Small (Apache-2.0), run through onnxruntime,
     estimates relative depth from the single picture.
  2. Layers. The depth histogram is split into K bands (1-D k-means), and
     each band's mask is snapped onto the picture's own edges with a
     colour-guided filter.
  3. Fill.   Every layer but the front one gets plausible colour under the
     layers in front of it, as far as the parallax can ever uncover: the
     local colour of that layer's own pixels next to it, with the
     picture's grain added back. The back layer is filled everywhere and
     is opaque.
  4. Edges.  Semi-transparent edge pixels have their colour un-mixed from
     what lies behind them, so the layers stacked at rest give back the
     input picture.

Writes, into --out (default: Spatial/ next to the input):
  scene.conf      the manifest WM_Spatial.c reads
  layer<i>.png    layer i, back to front; straight-alpha RGBA cropped to its
                  content (layer 0 is opaque RGB and covers the picture)

The build does not run this: its output is checked in next to the picture.
Re-run it whenever the wallpaper changes -- the manifest records the
picture's size in bytes, and the window manager ignores a scene that no
longer matches.

Needs numpy, Pillow and onnxruntime. The model (~100 MB) is downloaded once
into ~/.cache/ImplusOS/ unless --model names a copy.

  Tools/spatial_wallpaper.py Resource/Background.png --out Resource/Spatial \
      [--layers 3] [--preview DIR]
"""
import argparse
import os
import sys
import urllib.request

import numpy as np
from PIL import Image

MODEL_URL = ("https://huggingface.co/onnx-community/depth-anything-v2-small/"
             "resolve/main/onnx/model.onnx")
MODEL_CACHE = os.path.join(os.path.expanduser("~"), ".cache", "ImplusOS",
                           "depth-anything-v2-small.onnx")

# How far a layer travels, per unit of (depth - focus), when the pointer is
# at the edge of the screen: a fraction of the display's width / height.
# WM_Spatial.c reads them back from the manifest.
STRENGTH_X = 0.025
STRENGTH_Y = 0.015

ALPHA_EPS = 0.02          # below this a layer does not cover a pixel


# --------------------------------------------------------------- utilities

def box_mean(a, r):
    """Mean over a (2r+1)^2 window, shrinking at the borders (summed-area
    table). Works on HxW and HxWxC arrays."""
    if r <= 0:
        return a.astype(np.float32, copy=True)
    a = a.astype(np.float64)
    h, w = a.shape[:2]
    pad = ((1, 0), (1, 0)) + ((0, 0),) * (a.ndim - 2)
    s = np.pad(a.cumsum(0).cumsum(1), pad)
    y0 = np.clip(np.arange(h) - r, 0, h)
    y1 = np.clip(np.arange(h) + r + 1, 0, h)
    x0 = np.clip(np.arange(w) - r, 0, w)
    x1 = np.clip(np.arange(w) + r + 1, 0, w)
    total = (s[y1][:, x1] - s[y0][:, x1] - s[y1][:, x0] + s[y0][:, x0])
    count = ((y1 - y0)[:, None] * (x1 - x0)[None, :]).astype(np.float64)
    if a.ndim == 3:
        count = count[..., None]
    return (total / count).astype(np.float32)


def dilate(mask, r):
    """Square dilation of a boolean mask by r pixels."""
    if r <= 0:
        return mask.copy()
    return box_mean(mask.astype(np.float32), r) > 1e-6


def resize_f(a, size):
    """Bilinear resize of an HxW or HxWxC float array to size=(w, h)."""
    if a.ndim == 2:
        return np.asarray(Image.fromarray(a.astype(np.float32), "F")
                          .resize(size, Image.BILINEAR))
    return np.stack([resize_f(a[..., c], size) for c in range(a.shape[2])],
                    axis=-1)


def guided_filter(guide, p, r, eps):
    """He et al.'s guided filter with a colour guide: an edge-preserving
    smoothing of p that follows the edges of guide (HxWx3, [0,1])."""
    mean_i = box_mean(guide, r)
    mean_p = box_mean(p, r)
    mean_ip = box_mean(guide * p[..., None], r)
    cov_ip = mean_ip - mean_i * mean_p[..., None]
    var = np.empty(guide.shape[:2] + (3, 3), np.float32)
    for a in range(3):
        for b in range(a, 3):
            v = box_mean(guide[..., a] * guide[..., b], r) - \
                mean_i[..., a] * mean_i[..., b]
            var[..., a, b] = v
            var[..., b, a] = v
    var += eps * np.eye(3, dtype=np.float32)
    coef = np.linalg.solve(var, cov_ip[..., None])[..., 0]
    bias = mean_p - (coef * mean_i).sum(-1)
    return (box_mean(coef, r) * guide).sum(-1) + box_mean(bias, r)


def local_fill(color, known):
    """Fills the pixels where `known` is False with the mean of the known
    pixels around them, in the smallest window that has enough of them:
    normalized box filters from coarse to fine, each finer one taking over
    where it is confident. Unlike a pyramid, a pixel next to the known
    region gets that region's local colour, not a blend with the average
    of everything far away -- and next to the known region is exactly what
    the parallax uncovers."""
    w = known.astype(np.float32)
    if not np.any(w):
        return np.zeros_like(color, dtype=np.float32)
    total = float(w.sum())
    out = np.broadcast_to((color * w[..., None]).sum((0, 1)) / total,
                          color.shape).astype(np.float32)
    radii = []
    r = 2
    while r < max(color.shape[:2]):
        radii.append(r)
        r *= 2
    for r in reversed(radii):
        den = box_mean(w, r)
        num = box_mean(color * w[..., None], r)
        est = num / np.maximum(den, 1e-6)[..., None]
        conf = np.clip(den / 0.15, 0.0, 1.0)[..., None]
        out = est * conf + out * (1.0 - conf)
    return np.where(known[..., None], color, out).astype(np.float32)


# ------------------------------------------------------------------ depth

def load_model(path):
    if path:
        return path
    if not os.path.exists(MODEL_CACHE):
        os.makedirs(os.path.dirname(MODEL_CACHE), exist_ok=True)
        print("downloading Depth Anything V2 Small (~100 MB) to",
              MODEL_CACHE, file=sys.stderr)
        tmp = MODEL_CACHE + ".part"
        urllib.request.urlretrieve(MODEL_URL, tmp)
        os.replace(tmp, MODEL_CACHE)
    return MODEL_CACHE


def estimate_depth(rgb, model_path):
    """Relative depth, 0 = farthest .. 1 = nearest, at the picture's size."""
    import onnxruntime as ort
    h, w = rgb.shape[:2]
    scale = 518.0 / min(w, h)
    mw = max(14, int(round(w * scale / 14.0)) * 14)
    mh = max(14, int(round(h * scale / 14.0)) * 14)
    small = Image.fromarray((rgb * 255.0 + 0.5).astype(np.uint8)) \
        .resize((mw, mh), Image.BICUBIC)
    x = np.asarray(small, np.float32) / 255.0
    x = (x - np.array([0.485, 0.456, 0.406], np.float32)) / \
        np.array([0.229, 0.224, 0.225], np.float32)
    x = x.transpose(2, 0, 1)[None].astype(np.float32)
    session = ort.InferenceSession(model_path,
                                   providers=["CPUExecutionProvider"])
    out = session.run(None, {session.get_inputs()[0].name: x})[0]
    d = np.asarray(out, np.float32).reshape(out.shape[-2], out.shape[-1])
    d = resize_f(d, (w, h))
    lo, hi = np.percentile(d, [1.0, 99.0])
    return np.clip((d - lo) / max(hi - lo, 1e-6), 0.0, 1.0)


def split_depth(depth, k):
    """1-D k-means over the depth values: the sorted centres, and k-1
    thresholds between them. A threshold goes in the emptiest part of the
    histogram between two centres when that is a real valley -- a cut
    through a populated depth band shreds whatever lies at that depth --
    and halfway between them otherwise."""
    v = depth[::4, ::4].ravel()
    centres = np.quantile(v, (np.arange(k) + 0.5) / k)
    for _ in range(100):
        idx = np.argmin(np.abs(v[:, None] - centres[None, :]), axis=1)
        new = np.array([v[idx == i].mean() if np.any(idx == i) else centres[i]
                        for i in range(k)])
        if np.allclose(new, centres, atol=1e-5):
            break
        centres = new
    centres = np.sort(centres)
    thresholds = []
    for lo, hi in zip(centres[:-1], centres[1:]):
        mid = (lo + hi) * 0.5
        counts, edges = np.histogram(v, bins=48, range=(lo, hi))
        counts = np.convolve(counts, np.ones(3) / 3.0, mode="same")
        inner = counts[3:-3]                      # away from both peaks
        if len(inner) == 0:
            thresholds.append(mid)
            continue
        best = int(np.argmin(inner)) + 3
        if counts[best] < 0.25 * min(counts[:3].max(), counts[-3:].max()):
            thresholds.append(float((edges[best] + edges[best + 1]) * 0.5))
        else:
            thresholds.append(mid)
    return centres, np.array(thresholds)


# ----------------------------------------------------------------- layers

def build_layers(rgb, depth, k, edge_radius, band):
    """Returns (colours, alphas, centres): K straight-alpha layers back to
    front, each the size of the picture."""
    h, w = depth.shape
    centres, thresholds = split_depth(depth, k)

    # Coverage of "layer i or anything in front of it", snapped to the
    # picture's edges; M[0] = 1 and M[k] = 0 bracket them.
    guide = box_mean(rgb, 1)             # the grain is not an edge
    cover = [np.ones((h, w), np.float32)]
    for t in thresholds:
        hard = (depth >= t).astype(np.float32)
        soft = guided_filter(guide, hard, edge_radius, 2e-4)
        # Where the picture has a real edge the filter is already sharp;
        # where it has none (a dark hill on a dark mountain) its ramp is
        # wide, and a wide translucent seam smears once the layers move.
        cover.append(np.clip((soft - 0.5) * 4.0 + 0.5, 0.0, 1.0))
    cover.append(np.zeros((h, w), np.float32))
    for i in range(2, k):                # nested: front within behind
        cover[i] = np.minimum(cover[i], cover[i - 1])

    # The grain of the picture, to put back on top of the smooth fill.
    luma = rgb @ np.array([0.299, 0.587, 0.114], np.float32)
    grain_sigma = float(np.std(luma - box_mean(luma, 2)))
    rng = np.random.default_rng(1)

    # Which layer a covered pixel would show if uncovered: the layer of the
    # uncovered pixels around it, by a local fill of one-hot labels.
    owner = np.zeros((h, w), np.int32)
    for i in range(1, k):
        owner[cover[i] >= 0.5] = i

    colours, alphas = [], []
    below = None                         # composite of the layers behind
    for i in range(k):
        front = cover[i + 1] > ALPHA_EPS                  # in front of i
        own_core = (cover[i] > 0.98) & ~dilate(front, 2)
        if i > 0:
            own_core &= ~dilate(cover[i] < 0.5, 2)
        if not np.any(own_core):
            own_core = (owner == i)
        smooth = local_fill(rgb, own_core)
        fill = smooth + rng.normal(0.0, grain_sigma, (h, w, 1)) \
            .astype(np.float32)
        fill = np.clip(fill, 0.0, 1.0)

        # Pixels at or near the layers in front -- the mask can be a pixel
        # short of the picture's edge -- are theirs and get fill here,
        # unless they look like this layer (within the grain of its fill):
        # those keep their own colour, and the layers in front leave them
        # alone. Fill there would make a front layer carry a faint copy of
        # the grain, or of a half-covered edge pixel, along its rim once it
        # moves.
        near_front = dilate(front, 2)
        own_rim = near_front & (cover[i + 1] < 0.999) & \
            (np.abs(rgb - smooth).max(-1) < 3.0 * grain_sigma + 0.02)
        theirs = near_front & ~own_rim
        colour = np.where(theirs[..., None], fill, rgb)
        if i == 0:
            alpha = np.ones((h, w), np.float32)
        else:
            # Opaque fill under the layers in front, where this layer is
            # what they would uncover, for as far as they can move.
            behind = (cover[i + 1] >= 0.5)
            labels = np.zeros((h, w, i + 1), np.float32)
            for j in range(i + 1):
                labels[..., j] = (owner == j)
            uncover = local_fill(labels, ~behind).argmax(-1)
            reach = dilate(~behind, band)
            band_mask = front & (uncover == i) & reach
            alpha = np.where(band_mask, 1.0, cover[i]).astype(np.float32)
            # Un-mix this layer's edge from what is behind it:
            #   I = a F + (1 - a) B  ->  F = B + (I - B) / a
            # Where the layers behind already show the picture, this one
            # stays out. Elsewhere coverage is raised to the least that
            # lets an F in [0, 1] reproduce the pixel -- a mask a pixel
            # short leaves it too low -- so the stack at rest is the
            # picture itself.
            diff = rgb - below
            edge = ~theirs & (alpha < 0.999) & dilate(cover[i] > ALPHA_EPS, 2)
            same = np.abs(diff).max(-1) < 1e-6
            alpha = np.where(edge & same, 0.0, alpha).astype(np.float32)
            edge &= ~same
            need = np.where(diff > 0, diff / np.maximum(1.0 - below, 1e-3),
                            -diff / np.maximum(below, 1e-3)).max(-1)
            alpha = np.where(edge, np.clip(np.maximum(alpha, need), 0.0, 1.0),
                             alpha).astype(np.float32)
            a = alpha[..., None]
            unmixed = np.clip(below + diff / np.maximum(a, 1e-3), 0.0, 1.0)
            colour = np.where(edge[..., None], unmixed, colour)
            alpha = np.where(alpha > 1e-3, alpha, 0.0).astype(np.float32)
        colours.append(colour.astype(np.float32))
        alphas.append(alpha)
        a = alpha[..., None]
        below = colour if below is None else colour * a + below * (1.0 - a)
    return colours, alphas, centres


def crop_box(alpha):
    ys, xs = np.nonzero(alpha > 0)
    if len(xs) == 0:
        return None
    return int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1


# ---------------------------------------------------------------- preview

def composite(colours, alphas, boxes, depths, focus, size, tilt):
    """What the window manager shows at a tilt, at the picture's own size:
    the same overscan and offsets WM_Spatial.c computes."""
    w, h = size
    reach = max(abs(d - focus) for d in depths)
    mx = int(np.ceil(reach * STRENGTH_X * w))
    my = int(np.ceil(reach * STRENGTH_Y * h))
    ew, eh = w + 2 * mx, h + 2 * my
    scale = max(ew / w, eh / h)
    ox = (ew - w * scale) * 0.5
    oy = (eh - h * scale) * 0.5
    out = np.zeros((eh, ew, 3), np.float32)
    for colour, alpha, box, d in zip(colours, alphas, boxes, depths):
        x0, y0, x1, y1 = box
        dw = int(round((x1 - x0) * scale))
        dh = int(round((y1 - y0) * scale))
        px = int(round(ox + x0 * scale - tilt[0] * (d - focus) * STRENGTH_X * w))
        py = int(round(oy + y0 * scale - tilt[1] * (d - focus) * STRENGTH_Y * h))
        c = resize_f(colour[y0:y1, x0:x1] * alpha[y0:y1, x0:x1, None], (dw, dh))
        a = resize_f(alpha[y0:y1, x0:x1], (dw, dh))
        sx0, sy0 = max(0, -px), max(0, -py)
        dx0, dy0 = max(0, px), max(0, py)
        cw = min(dw - sx0, ew - dx0)
        ch = min(dh - sy0, eh - dy0)
        if cw <= 0 or ch <= 0:
            continue
        dst = out[dy0:dy0 + ch, dx0:dx0 + cw]
        dst[:] = c[sy0:sy0 + ch, sx0:sx0 + cw] + \
            dst * (1.0 - a[sy0:sy0 + ch, sx0:sx0 + cw, None])
    return out[my:my + h, mx:mx + w]


def write_preview(directory, colours, alphas, boxes, depths, focus, size, rgb):
    os.makedirs(directory, exist_ok=True)
    tilts = {"left": (-1, 0), "right": (1, 0), "up": (0, -1), "down": (0, 1),
             "rest": (0, 0)}
    frames = []
    for name, tilt in tilts.items():
        img = composite(colours, alphas, boxes, depths, focus, size, tilt)
        Image.fromarray((np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8)) \
            .save(os.path.join(directory, "tilt_%s.png" % name))
    for t in np.linspace(0, 2 * np.pi, 24, endpoint=False):
        img = composite(colours, alphas, boxes, depths, focus, size,
                        (np.cos(t), np.sin(t)))
        frames.append(Image.fromarray(
            (np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8))
            .resize((size[0] // 2, size[1] // 2), Image.BILINEAR))
    frames[0].save(os.path.join(directory, "orbit.gif"), save_all=True,
                   append_images=frames[1:], duration=60, loop=0)
    # At rest the screen shows the picture zoomed by the overscan; compare
    # the layers' own stack, before any zoom, with the input.
    stack = np.zeros_like(rgb)
    for colour, alpha in zip(colours, alphas):
        stack = colour * alpha[..., None] + stack * (1.0 - alpha[..., None])
    err = np.abs(stack - rgb).max(-1) * 255.0
    worst = np.unravel_index(np.argmax(err), err.shape)
    print("rest stack vs input: mean %.3f, max %.1f of 255 at x=%d y=%d, "
          "%d px over 8" % (err.mean(), err.max(), worst[1], worst[0],
                            int((err > 8).sum())), file=sys.stderr)


# ------------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("image")
    ap.add_argument("--out", help="output directory (default: Spatial/ "
                    "next to the image)")
    ap.add_argument("--layers", type=int, default=3)
    ap.add_argument("--model", help="Depth Anything V2 ONNX file")
    ap.add_argument("--depth", help="use this depth PNG (white = near) "
                    "instead of running the model")
    ap.add_argument("--preview", help="write tilt previews here")
    args = ap.parse_args()
    if not 2 <= args.layers <= 4:
        ap.error("--layers must be 2..4 (WM_SPATIAL_MAX_LAYERS)")

    src = Image.open(args.image).convert("RGB")
    rgb = np.asarray(src, np.float32) / 255.0
    h, w = rgb.shape[:2]
    if args.depth:
        depth = np.asarray(Image.open(args.depth).convert("L")
                           .resize((w, h), Image.BILINEAR), np.float32) / 255.0
    else:
        depth = estimate_depth(rgb, load_model(args.model))

    k = args.layers
    # Snap radius ~0.4% of the picture; the fill reaches as far as the
    # nearest and farthest layers can ever be apart, plus a margin.
    edge_radius = max(2, int(round(min(w, h) * 0.004)))
    band = int(np.ceil(max(STRENGTH_X * w, STRENGTH_Y * h))) + 8
    colours, alphas, centres = build_layers(rgb, depth, k, edge_radius, band)
    depths = [float(c) for c in centres]
    focus = float(np.median(depths))

    out = args.out or os.path.join(os.path.dirname(os.path.abspath(args.image)),
                                   "Spatial")
    os.makedirs(out, exist_ok=True)
    boxes = []
    lines = [
        "# ImplusOS spatial wallpaper -- written by Tools/spatial_wallpaper.py;",
        "# regenerate instead of editing. See Compositor/WM_Spatial.h.",
        "spatial 1",
        "source %s %d" % (os.path.basename(args.image),
                          os.path.getsize(args.image)),
        "size %d %d" % (w, h),
        "focus %.4f" % focus,
        "strength %.4f %.4f" % (STRENGTH_X, STRENGTH_Y),
    ]
    for i, (colour, alpha) in enumerate(zip(colours, alphas)):
        box = (0, 0, w, h) if i == 0 else crop_box(alpha)
        if box is None:
            continue
        boxes.append(box)
        x0, y0, x1, y1 = box
        c8 = (np.clip(colour[y0:y1, x0:x1], 0, 1) * 255 + 0.5).astype(np.uint8)
        name = "layer%d.png" % i
        if i == 0:
            Image.fromarray(c8, "RGB").save(os.path.join(out, name),
                                            optimize=True)
        else:
            a8 = (np.clip(alpha[y0:y1, x0:x1], 0, 1) * 255 + 0.5) \
                .astype(np.uint8)
            Image.fromarray(np.dstack([c8, a8]), "RGBA") \
                .save(os.path.join(out, name), optimize=True)
        lines.append("layer %s %.4f %d %d" % (name, depths[i], x0, y0))
    with open(os.path.join(out, "scene.conf"), "w") as f:
        f.write("\n".join(lines) + "\n")
    print("wrote %s: %d layers, depths %s, focus %.3f"
          % (out, len(boxes), " ".join("%.3f" % d for d in depths), focus),
          file=sys.stderr)

    if args.preview:
        kept = [i for i in range(k) if i == 0 or crop_box(alphas[i])]
        write_preview(args.preview, [colours[i] for i in kept],
                      [alphas[i] for i in kept], boxes,
                      [depths[i] for i in kept], focus, (w, h), rgb)


if __name__ == "__main__":
    main()
