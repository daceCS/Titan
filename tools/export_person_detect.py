#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Export TensorFlow Lite Micro's person-detection model for examples/person_detect.asm.

Reads person_detect.tflite (an int8 MobileNet V1 0.25, 96 x 96 grayscale, from
https://github.com/tensorflow/tflite-micro, Apache 2.0) and writes a flat little-endian
file the MIPS program can read with one syscall. Each layer carries everything the
MIPS code needs, precomputed exactly as TFLite does it: per-channel fixed-point
multipliers and shifts, zero points, padding and the activation range.

It also contains a NumPy reference of the integer inference (the same arithmetic as the
TFLite Micro reference kernels), used to check the MIPS output bit for bit.

    pip install numpy tflite
    python3 tools/export_person_detect.py person_detect.tflite examples/person_detect.bin

File layout (32-bit words unless noted):
  header: magic 'PDET', version 1, layer count, input H, W, C, pixel offset (q = pixel +
          offset), arena bytes (largest activation), logits scale (float32 bits),
          logits zero point, class count
  layer:  type (1 conv, 2 depthwise conv, 3 average pool), inH, inW, inC, outH, outW,
          outC, kH, kW, strideH, strideW, padTop, padLeft, input offset (-input zero
          point), output offset (output zero point), activation min, activation max,
          depth multiplier; then for conv layers bias[outC], multiplier[outC],
          shift[outC] (int32) and the int8 weights, padded to a word
          (conv: [outC][kH][kW][inC], depthwise: [kH][kW][outC]).
"""
import math
import struct
import sys

import numpy as np
import tflite

CONV, DWCONV, AVGPOOL = 1, 2, 3


def quantize_multiplier(m):
    """TFLite's QuantizeMultiplier: m = q * 2^(shift - 31), q in [2^30, 2^31)."""
    if m == 0:
        return 0, 0
    q, shift = math.frexp(m)
    qf = int(math.floor(q * (1 << 31) + 0.5))  # std::round, q > 0
    if qf == (1 << 31):
        qf //= 2
        shift += 1
    if shift < -31:
        return 0, 0
    return qf, shift


def op_name(model, op):
    code = model.OperatorCodes(op.OpcodeIndex())
    bc = max(code.BuiltinCode(), code.DeprecatedBuiltinCode())
    for k, v in tflite.BuiltinOperator.__dict__.items():
        if v == bc and not k.startswith("_"):
            return k
    return str(bc)


def pad_for(in_size, out_size, k, stride, same):
    if not same:
        return 0
    return max((out_size - 1) * stride + k - in_size, 0) // 2


def load(path):
    buf = open(path, "rb").read()
    model = tflite.Model.GetRootAsModel(buf, 0)
    g = model.Subgraphs(0)

    def tensor(i):
        t = g.Tensors(i)
        q = t.Quantization()
        scale = q.ScaleAsNumpy().astype(np.float64)
        zp = q.ZeroPointAsNumpy().astype(np.int64)
        data = None
        b = model.Buffers(t.Buffer())
        if b is not None and b.DataLength():
            raw = b.DataAsNumpy().tobytes()
            dt = {9: np.int8, 2: np.int32}[t.Type()]
            data = np.frombuffer(raw, dtype=dt).reshape(t.ShapeAsNumpy())
        return dict(shape=list(t.ShapeAsNumpy()), scale=scale, zp=zp, data=data)

    def act_range(fused, out):
        s, z = out["scale"][0], int(out["zp"][0])
        lo, hi = -128, 127
        if fused in (tflite.ActivationFunctionType.RELU, tflite.ActivationFunctionType.RELU6):
            lo = max(lo, z + int(round(0 / s)))
        if fused == tflite.ActivationFunctionType.RELU6:
            hi = min(hi, z + int(round(6 / s)))
        return lo, hi

    layers = []
    inp = tensor(g.Inputs(0))
    logits = None
    for i in range(g.OperatorsLength()):
        op = g.Operators(i)
        name = op_name(model, op)
        if name in ("RESHAPE", "SOFTMAX"):
            continue
        x = tensor(op.Inputs(0))
        y = tensor(op.Outputs(0))
        _, inH, inW, inC = x["shape"]
        _, outH, outW, outC = y["shape"]
        L = dict(inH=inH, inW=inW, inC=inC, outH=outH, outW=outW, outC=outC,
                 inOff=-int(x["zp"][0]), outOff=int(y["zp"][0]), dm=1)
        o = op.BuiltinOptions()
        if name in ("CONV_2D", "DEPTHWISE_CONV_2D"):
            w = tensor(op.Inputs(1))
            b = tensor(op.Inputs(2))
            if name == "CONV_2D":
                opt = tflite.Conv2DOptions()
                opt.Init(o.Bytes, o.Pos)
                L["type"] = CONV
                _, kH, kW, _ = w["shape"]
            else:
                opt = tflite.DepthwiseConv2DOptions()
                opt.Init(o.Bytes, o.Pos)
                L["type"] = DWCONV
                L["dm"] = opt.DepthMultiplier()
                _, kH, kW, _ = w["shape"]
            assert opt.DilationHFactor() == 1 and opt.DilationWFactor() == 1
            sH, sW = opt.StrideH(), opt.StrideW()
            same = opt.Padding() == tflite.Padding.SAME
            L["act"] = act_range(opt.FusedActivationFunction(), y)
            wscale = w["scale"] if len(w["scale"]) == outC else np.full(outC, w["scale"][0])
            mults, shifts = zip(*[quantize_multiplier(x["scale"][0] * float(ws) / y["scale"][0]) for ws in wscale])
            L.update(w=w["data"].astype(np.int8), bias=b["data"].astype(np.int32),
                     mult=np.array(mults, np.int64), shift=np.array(shifts, np.int64))
            assert np.all(w["zp"] == 0)
        elif name == "AVERAGE_POOL_2D":
            opt = tflite.Pool2DOptions()
            opt.Init(o.Bytes, o.Pos)
            L["type"] = AVGPOOL
            kH, kW, sH, sW = opt.FilterHeight(), opt.FilterWidth(), opt.StrideH(), opt.StrideW()
            same = opt.Padding() == tflite.Padding.SAME
            L["act"] = act_range(opt.FusedActivationFunction(), y)
            assert x["scale"][0] == y["scale"][0] and x["zp"][0] == y["zp"][0]
        else:
            raise SystemExit(f"unsupported op {name}")
        L.update(kH=kH, kW=kW, sH=sH, sW=sW,
                 padT=pad_for(inH, outH, kH, sH, same), padL=pad_for(inW, outW, kW, sW, same))
        layers.append(L)
        logits = y
    return inp, layers, logits


# ---------------------------------------------------------------- integer reference

def mbqm(x, mult, shift):
    """TFLite MultiplyByQuantizedMultiplier, element-wise (int64 arrays holding int32 values)."""
    x = np.asarray(x, np.int64)
    left = np.maximum(shift, 0)
    right = np.maximum(-shift, 0)
    a = ((x << left) + (1 << 31)) % (1 << 32) - (1 << 31)  # int32 wrap
    ab = a * mult
    nudge = np.where(ab >= 0, 1 << 30, 1 - (1 << 30))
    s = ab + nudge
    hi = np.where(s >= 0, s >> 31, -((-s) >> 31))  # divide by 2^31, toward zero
    hi = np.where((a == -(1 << 31)) & (mult == -(1 << 31)), (1 << 31) - 1, hi)
    mask = (np.int64(1) << right) - 1
    rem = hi & mask
    thr = (mask >> 1) + (hi < 0)
    return (hi >> right) + (rem > thr)


def run_layer(L, x):
    """x: int8-valued int64 array [inH, inW, inC] -> [outH, outW, outC]."""
    oH, oW, oC = L["outH"], L["outW"], L["outC"]
    kH, kW, sH, sW, pT, pL = L["kH"], L["kW"], L["sH"], L["sW"], L["padT"], L["padL"]
    inH, inW, inC = L["inH"], L["inW"], L["inC"]
    lo, hi = L["act"]
    out = np.zeros((oH, oW, oC), np.int64)
    if L["type"] == AVGPOOL:
        for oy in range(oH):
            for ox in range(oW):
                y0, x0 = oy * sH - pT, ox * sW - pL
                ys = slice(max(y0, 0), min(y0 + kH, inH))
                xs = slice(max(x0, 0), min(x0 + kW, inW))
                win = x[ys, xs, :]
                n = win.shape[0] * win.shape[1]
                s = win.sum(axis=(0, 1))
                avg = np.where(s > 0, (s + n // 2) // n, -((-s + n // 2) // n))  # C division toward zero
                out[oy, ox] = np.clip(avg, lo, hi)
        return out
    xo = x + L["inOff"]
    w = L["w"].astype(np.int64)
    for oy in range(oH):
        for ox in range(oW):
            acc = L["bias"].astype(np.int64).copy()
            for ky in range(kH):
                iy = oy * sH - pT + ky
                if iy < 0 or iy >= inH:
                    continue
                for kx in range(kW):
                    ix = ox * sW - pL + kx
                    if ix < 0 or ix >= inW:
                        continue
                    v = xo[iy, ix]
                    if L["type"] == CONV:
                        acc += w[:, ky, kx, :] @ v
                    else:
                        acc += w[0, ky, kx, :] * np.repeat(v, L["dm"])
            r = mbqm(acc, L["mult"], L["shift"]) + L["outOff"]
            out[oy, ox] = np.clip(r, lo, hi)
    return out


def reference(layers, img):
    """img: uint8 [96, 96] -> int8 logits."""
    x = (img.astype(np.int64) - 128)[:, :, None]
    for L in layers:
        x = run_layer(L, x)
    return x.reshape(-1)


# ---------------------------------------------------------------- export

def export(inp, layers, logits, path):
    w32 = lambda *v: struct.pack("<" + "i" * len(v), *[int(a) for a in v])
    _, H, W, C = inp["shape"]
    arena = max(max(L["inH"] * L["inW"] * L["inC"], L["outH"] * L["outW"] * L["outC"]) for L in layers)
    out = bytearray(b"PDET")
    out += w32(1, len(layers), H, W, C, -128, arena)  # pixel offset: q = pixel - 128
    out += struct.pack("<f", float(logits["scale"][0])) + w32(int(logits["zp"][0]), logits["shape"][-1])
    for L in layers:
        out += w32(L["type"], L["inH"], L["inW"], L["inC"], L["outH"], L["outW"], L["outC"], L["kH"], L["kW"],
                   L["sH"], L["sW"], L["padT"], L["padL"], L["inOff"], L["outOff"], L["act"][0], L["act"][1], L["dm"])
        if L["type"] != AVGPOOL:
            out += L["bias"].astype("<i4").tobytes() + L["mult"].astype("<i4").tobytes() + L["shift"].astype("<i4").tobytes()
            wb = L["w"].reshape(-1).tobytes() if L["type"] == CONV else L["w"][0].reshape(-1).tobytes()
            out += wb + b"\0" * (-len(wb) % 4)
    open(path, "wb").write(out)
    return len(out)


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    inp, layers, logits = load(sys.argv[1])
    # input: real = (q - zp) * scale with zp = -1, scale = 1/127.5, so q = pixel - 128
    assert inp["shape"] == [1, 96, 96, 1] and inp["zp"][0] == -1
    n = export(inp, layers, logits, sys.argv[2])
    macs = sum(L["outH"] * L["outW"] * L["outC"] * L["kH"] * L["kW"] * (L["inC"] if L["type"] == CONV else 1)
               for L in layers if L["type"] != AVGPOOL)
    print(f"wrote {sys.argv[2]}: {n} bytes, {len(layers)} layers, {macs / 1e6:.1f} M multiply-adds per image")


if __name__ == "__main__":
    main()
