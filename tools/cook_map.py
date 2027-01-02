#!/usr/bin/env python3
"""
Cook a terrain map bundle (<out>.hmap + <out>.hbc4 + optional <out>.hinset) from either:
  1. A local raw/NumPy elevation raster (--raw-dims W H --raw-fmt f32le|i16le|i16be|u16le, or .npy)
  2. Streamed JAXA Kaguya TC 8.42 m/px seamless lunar tiles (--kaguya-moon)
"""

import argparse
import concurrent.futures
import ctypes
import math
import os
import struct
import sys
import urllib.request
import numpy as np


MAGIC_HMAP = 0x50414D48  # "HMAP"
MAGIC_HBC4 = 0x34434248  # "HBC4"
MAGIC_HINS = 0x534E4948  # "HINS"

KAGUYA_URL    = "https://data.darts.isas.jaxa.jp/pub/pds3/sln-l-tc-5-dtm-map-seamless-v2.0"
MOON_DEG_M    = 1737400.0 * math.pi / 180.0
KAGUYA_NATIVE = 10800


def load_bc4_lib(root):
    names = ("libbc4_enc.dylib", "libbc4_enc.so", "bc4_enc.dll")
    dirs = (
        os.path.join(root, "build", "release"),
        os.path.join(root, "build", "release", "Release"),
        os.path.join(root, "build", "debug"),
        os.path.join(root, "build", "debug", "Debug"),
    )
    for d in dirs:
        for name in names:
            p = os.path.join(d, name)
            if os.path.isfile(p):
                lib = ctypes.CDLL(p)
                lib.encode_bc4_image.argtypes = [
                    ctypes.POINTER(ctypes.c_float), ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_uint8)
                ]
                return lib
    sys.stderr.write("error: bc4_enc library not found; build with `cmake --build --preset release`\n")
    sys.exit(1)


def bilinear_sample(grid, u, v):
    h, w = grid.shape
    fx = np.clip(u * (w - 1), 0.0, w - 1.00001)
    fy = np.clip(v * (h - 1), 0.0, h - 1.00001)
    x0 = fx.astype(np.int32)
    y0 = fy.astype(np.int32)
    x1 = np.minimum(x0 + 1, w - 1)
    y1 = np.minimum(y0 + 1, h - 1)
    dx = (fx - x0).astype(np.float32)
    dy = (fy - y0).astype(np.float32)
    return (grid[y0, x0] * (1.0 - dx) + grid[y0, x1] * dx) * (1.0 - dy) + \
           (grid[y1, x0] * (1.0 - dx) + grid[y1, x1] * dx) * dy


def box_2x(img):
    h, w = img.shape
    h2, w2 = (h // 2) * 2, (w // 2) * 2
    a = img[:h2, :w2]
    return 0.25 * (a[0::2, 0::2] + a[0::2, 1::2] + a[1::2, 0::2] + a[1::2, 1::2])


def smooth_2d(img, passes=4):
    a = img.astype(np.float32, copy=True)
    for _ in range(passes):
        p = np.pad(a, 1, mode="edge")
        a = 0.25 * (p[1:-1, :-2] + 2.0 * p[1:-1, 1:-1] + p[1:-1, 2:])
        p = np.pad(a, 1, mode="edge")
        a = 0.25 * (p[:-2, 1:-1] + 2.0 * p[1:-1, 1:-1] + p[2:, 1:-1])
    return a


def fill_nodata(arr):
    bad = (arr <= -9990) | (arr > 30000) | ~np.isfinite(arr)
    out = arr.astype(np.float32, copy=True)
    if not np.any(bad):
        return out
    valid = ~bad
    out[bad] = float(np.median(out[valid])) if np.any(valid) else 0.0
    for _ in range(12):
        if not np.any(bad):
            break
        nb = (np.roll(out, 1, 0) * np.roll(valid, 1, 0) + np.roll(out, -1, 0) * np.roll(valid, -1, 0) +
              np.roll(out, 1, 1) * np.roll(valid, 1, 1) + np.roll(out, -1, 1) * np.roll(valid, -1, 1))
        cnt = (np.roll(valid, 1, 0).astype(np.float32) + np.roll(valid, -1, 0).astype(np.float32) +
               np.roll(valid, 1, 1).astype(np.float32) + np.roll(valid, -1, 1).astype(np.float32))
        upd = bad & (cnt > 0)
        if not np.any(upd):
            break
        out[upd] = nb[upd] / cnt[upd]
        valid[upd] = True
        bad[upd] = False
    return out


def write_hmap_and_bc4(bc4_lib, mosaic, world_w_m, world_d_m, out_stem, source_name, base_dim, grid, tile_size, gutter, mips):
    h_min = float(np.min(mosaic))
    h_max = float(np.max(mosaic))
    hrng  = max(h_max - h_min, 1.0)

    tmp = mosaic
    while min(tmp.shape) >= base_dim * 2:
        tmp = box_2x(tmp)
    u_b = np.linspace(0.0, 1.0, base_dim, dtype=np.float32)
    base_f = bilinear_sample(tmp, u_b[None, :], u_b[:, None])
    base_u16 = np.clip(np.rint((base_f - h_min) / hrng * 65535.0), 0, 65535).astype(np.uint16)

    hmap_path = out_stem + ".hmap"
    os.makedirs(os.path.dirname(os.path.abspath(hmap_path)), exist_ok=True)
    name_b = source_name.encode("ascii", errors="ignore")[:127].ljust(128, b"\x00")
    with open(hmap_path, "wb") as f:
        f.write(struct.pack("<4I4d2I128s", MAGIC_HMAP, 1, base_dim, base_dim,
                            world_w_m, world_d_m, h_min, h_max, 0, 0, name_b))
        f.write(base_u16.astype("<u2").tobytes())

    base_gpu_f = h_min + (base_u16.astype(np.float32) / 65535.0) * hrng
    usable = tile_size - 2 * gutter
    eff_dim = grid * usable
    eff_cell_m = 0.5 * (world_w_m + world_d_m) / float(eff_dim)

    mip_bytes = []
    d = tile_size
    for _ in range(mips):
        mip_bytes.append((d // 4) * (d // 4) * 8)
        d = max(4, d >> 1)
    tile_total = sum(mip_bytes)

    metas = []
    blobs = []
    for ty in range(grid):
        for tx in range(grid):
            gx = tx * usable - gutter + np.arange(tile_size, dtype=np.float32)
            gy = ty * usable - gutter + np.arange(tile_size, dtype=np.float32)
            u = np.clip((gx + 0.5) / float(eff_dim), 0.0, 1.0)
            v = np.clip((gy + 0.5) / float(eff_dim), 0.0, 1.0)
            res = bilinear_sample(mosaic, u[None, :], v[:, None]) - bilinear_sample(base_gpu_f, u[None, :], v[:, None])
            rmin = float(np.min(res))
            rscale = max(float(np.max(res)) - rmin, 1.0)
            norm = np.ascontiguousarray(np.clip((res - rmin) / rscale, 0.0, 1.0), dtype=np.float32)
            metas.append((rmin, rscale, float(ty * grid + tx), 0.0))

            blob = bytearray(tile_total)
            off = 0
            cur = norm
            for m in range(mips):
                md = cur.shape[0]
                mb = (md // 4) * (md // 4) * 8
                enc = np.empty(mb, dtype=np.uint8)
                bc4_lib.encode_bc4_image(cur.ctypes.data_as(ctypes.POINTER(ctypes.c_float)), md, md,
                                         enc.ctypes.data_as(ctypes.POINTER(ctypes.c_uint8)))
                blob[off : off + mb] = enc.tobytes()
                off += mb
                if m + 1 < mips:
                    cur = np.ascontiguousarray(box_2x(cur), dtype=np.float32)
            blobs.append(bytes(blob))

    hbc4_path = out_stem + ".hbc4"
    with open(hbc4_path, "wb") as f:
        f.write(struct.pack("<8I2d4f", MAGIC_HBC4, 1, grid, grid, tile_size, gutter, mips,
                            len(blobs), world_w_m, world_d_m, eff_cell_m, 0.0, 0.0, 0.0))
        for (rmin, rscale, sl, fl) in metas:
            f.write(struct.pack("<4f", rmin, rscale, sl, fl))
        for b in blobs:
            f.write(b)

    print(f"wrote {hmap_path} ({os.path.getsize(hmap_path)/(1024*1024):.1f} MB) + "
          f"{hbc4_path} ({os.path.getsize(hbc4_path)/(1024*1024):.1f} MB, {eff_cell_m:.1f} m/px)")


def write_insets(out_path, mosaic_base, world_w_m, world_d_m, poi_list, page_size=1024, gutter=16, lp_size=64):
    """poi_list: list of (name, src_grid, cx_m, cz_m, src_cell_m, ring_scales_and_skirts)."""
    usable = page_size - 2 * gutter
    metas = []
    pages_u16 = []
    lps_u16 = []
    finest_cell = 1e9

    for (name, src_grid, cx_m, cz_m, src_cell_m, rings) in poi_list:
        sh, sw = src_grid.shape
        src_w_m = sw * src_cell_m
        src_d_m = sh * src_cell_m
        src_min_x = cx_m - 0.5 * src_w_m
        src_min_z = cz_m - 0.5 * src_d_m

        for ridx, (r_suffix, step, skirt_m) in enumerate(rings):
            cell_m = src_cell_m * step
            finest_cell = min(finest_cell, cell_m)
            ww = usable * cell_m
            wd = usable * cell_m
            wmin_x = cx_m - 0.5 * ww
            wmin_z = cz_m - 0.5 * wd

            offs = (np.arange(page_size, dtype=np.float64) - gutter + 0.5) * cell_m
            wx = wmin_x + offs[None, :]
            wz = wmin_z + offs[:, None]
            u = (wx - src_min_x) / src_w_m
            v = (wz - src_min_z) / src_d_m

            src = smooth_2d(src_grid, passes=2) if step > 1.5 else src_grid
            page_f = bilinear_sample(src, u, v)
            hmin = float(np.min(page_f))
            hmax = float(np.max(page_f))
            hrng = max(hmax - hmin, 1.0)
            pages_u16.append(np.clip(np.rint((page_f - hmin) / hrng * 65535.0), 0, 65535).astype(np.uint16))

            if ridx == 0:
                lp_offs = np.linspace(0.0, 1.0, lp_size, dtype=np.float64)
                lu = np.clip((wmin_x + lp_offs[None, :] * ww) / world_w_m + 0.5, 0.0, 1.0)
                lv = np.clip((wmin_z + lp_offs[:, None] * wd) / world_d_m + 0.5, 0.0, 1.0)
                lp_f = bilinear_sample(mosaic_base, lu, lv)
            else:
                lp_f = bilinear_sample(smooth_2d(page_f[gutter:-gutter, gutter:-gutter], passes=14),
                                       np.linspace(0.0, 1.0, lp_size)[None, :],
                                       np.linspace(0.0, 1.0, lp_size)[:, None])
            lps_u16.append(np.clip(np.rint((lp_f - hmin) / hrng * 65535.0), 0, 65535).astype(np.uint16))
            metas.append((f"{name}_{r_suffix}", wmin_x, wmin_z, ww, wd, hmin, hmax, len(pages_u16) - 1, 1, 1, skirt_m, cell_m))

    with open(out_path, "wb") as f:
        f.write(struct.pack("<6IfI", MAGIC_HINS, 2, page_size, gutter, len(metas), len(pages_u16), float(finest_cell), lp_size))
        for (nm, wx0, wz0, ww, wd, hmin, hmax, sl, cols, rows, skirt, cm) in metas:
            nb = nm.encode("ascii", errors="ignore")[:31].ljust(32, b"\x00")
            f.write(struct.pack("<32s6d3Iff3I", nb, wx0, wz0, ww, wd, hmin, hmax, sl, cols, rows, skirt, cm, 0, 0, 0))
        for lp in lps_u16:
            f.write(lp.astype("<u2").tobytes())
        for pq in pages_u16:
            f.write(pq.astype("<u2").tobytes())
    print(f"wrote {out_path} ({os.path.getsize(out_path)/(1024*1024):.2f} MB, {len(metas)} inset rings)")


def load_local_raster(path, args):
    if path.endswith(".npy"):
        return fill_nodata(np.load(path).astype(np.float32))
    if not args.raw_dims:
        sys.stderr.write("error: raw input requires --raw-dims W H\n")
        sys.exit(1)
    w, h = args.raw_dims
    dtype_map = {"f32le": "<f4", "i16le": "<i2", "i16be": ">i2", "u16le": "<u2", "u16be": ">u2"}
    arr = np.fromfile(path, dtype=dtype_map[args.raw_fmt]).reshape(h, w).astype(np.float32)
    if args.elev_range and args.raw_fmt.startswith("u16"):
        emin, emax = args.elev_range
        arr = emin + (arr / 65535.0) * (emax - emin)
    return fill_nodata(arr)


def stream_kaguya_moon(args, cache_dir):
    lon0, lat0, n_tiles = args.lon_start, args.lat_start, args.tiles
    lons = [(lon0 + 3 * i) % 360 for i in range(n_tiles)]
    lats = [lat0 + 3 * i for i in range(n_tiles)]
    ds = 8
    tile_ds = KAGUYA_NATIVE // ds
    os.makedirs(cache_dir, exist_ok=True)

    def fetch_one(lon, lat_s):
        cp = os.path.join(cache_dir, f"ds8_N{lat_s+3:02d}E{lon:03d}.npy")
        if os.path.exists(cp):
            return
        fn = f"DTM_MAPs02_N{lat_s+3:02d}E{lon:03d}N{lat_s:02d}E{lon+3:03d}SC.img"
        url = f"{KAGUYA_URL}/lon{lon:03d}/data/{fn}"
        with urllib.request.urlopen(url, timeout=90) as r:
            raw = r.read()
        arr = np.frombuffer(raw, dtype=">i2").reshape(KAGUYA_NATIVE, KAGUYA_NATIVE)
        blk = arr.reshape(tile_ds, ds, tile_ds, ds)
        valid = (blk > -9990) & (blk < 30000)
        cnt = valid.sum(axis=(1, 3), dtype=np.int32)
        s = np.where(valid, blk, 0).sum(axis=(1, 3), dtype=np.int64)
        out = fill_nodata(np.where(cnt > 0, np.rint(s / np.maximum(cnt, 1)), -9999).astype(np.int16))
        np.save(cp + ".tmp.npy", np.rint(out).astype(np.int16))
        os.replace(cp + ".tmp.npy", cp)

    tasks = [(lo, la) for la in lats for lo in lons]
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as ex:
        futs = [ex.submit(fetch_one, lo, la) for lo, la in tasks]
        for i, fut in enumerate(concurrent.futures.as_completed(futs), 1):
            fut.result()
            if i % 8 == 0 or i == len(tasks):
                print(f"  kaguya tiles: {i}/{len(tasks)}", flush=True)

    full = n_tiles * tile_ds
    mosaic = np.empty((full, full), dtype=np.float32)
    for ri, lat_s in enumerate(reversed(lats)):
        for ci, lon in enumerate(lons):
            p = os.path.join(cache_dir, f"ds8_N{lat_s+3:02d}E{lon:03d}.npy")
            mosaic[ri*tile_ds:(ri+1)*tile_ds, ci*tile_ds:(ci+1)*tile_ds] = np.load(p).astype(np.float32)

    span_deg = 3.0 * n_tiles
    center_lat = lat0 + 0.5 * span_deg
    world_d = span_deg * MOON_DEG_M
    world_w = world_d * math.cos(math.radians(center_lat))
    return mosaic, world_w, world_d


def main():
    ap = argparse.ArgumentParser(prog="cook_map.py")
    ap.add_argument("--input", default=None, help="Local elevation raster (.npy or raw binary)")
    ap.add_argument("--kaguya-moon", action="store_true", help="Stream JAXA Kaguya 8.42 m/px seamless lunar tiles")
    ap.add_argument("--out", required=True, help="Output map stem (writes <out>.hmap and <out>.hbc4)")
    ap.add_argument("--world-km", type=float, nargs=2, default=None, metavar=("W", "D"))
    ap.add_argument("--raw-dims", type=int, nargs=2, default=None, metavar=("W", "H"))
    ap.add_argument("--raw-fmt", choices=["f32le", "i16le", "i16be", "u16le", "u16be"], default="f32le")
    ap.add_argument("--elev-range", type=float, nargs=2, default=None, metavar=("MIN", "MAX"))
    ap.add_argument("--base-dim", type=int, default=2048)
    ap.add_argument("--bc4-grid", type=int, default=16)
    ap.add_argument("--bc4-tile", type=int, default=1024)
    ap.add_argument("--bc4-gutter", type=int, default=8)
    ap.add_argument("--bc4-mips", type=int, default=7)
    ap.add_argument("--lon-start", type=int, default=336)
    ap.add_argument("--lat-start", type=int, default=0)
    ap.add_argument("--tiles", type=int, default=12)
    ap.add_argument("--workers", type=int, default=6)
    ap.add_argument("--poi", action="append", default=[],
                    help="Inset POI: name:npy_path:cx_km:cz_km:cell_m (adds 2-ring 2x/1x inset)")
    args = ap.parse_args()

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    bc4_lib = load_bc4_lib(root)
    out_stem = args.out[:-5] if args.out.endswith(".hmap") else args.out

    if args.kaguya_moon:
        cache_dir = os.path.join(root, "content", "maps", "raw", "kaguya_cache")
        mosaic, world_w, world_d = stream_kaguya_moon(args, cache_dir)
        src_name = f"JAXA_Kaguya_TC_{args.tiles}x{args.tiles}"
    elif args.input:
        if not args.world_km:
            sys.stderr.write("error: --input requires --world-km W D\n")
            sys.exit(1)
        mosaic = load_local_raster(args.input, args)
        world_w, world_d = args.world_km[0] * 1000.0, args.world_km[1] * 1000.0
        src_name = os.path.basename(args.input)
    else:
        sys.stderr.write("error: specify --input <file> or --kaguya-moon\n")
        sys.exit(1)

    write_hmap_and_bc4(bc4_lib, mosaic, world_w, world_d, out_stem, src_name,
                       args.base_dim, args.bc4_grid, args.bc4_tile, args.bc4_gutter, args.bc4_mips)

    if args.poi:
        pois = []
        for spec in args.poi:
            nm, npy_p, cx_km, cz_km, cm = spec.split(":")
            grid_p = fill_nodata(np.load(npy_p).astype(np.float32))
            pois.append((nm, grid_p, float(cx_km) * 1000.0, float(cz_km) * 1000.0, float(cm),
                         [("mid", 2.0, 1400.0), ("core", 1.0, 850.0)]))
        write_insets(out_stem + ".hinset", mosaic, world_w, world_d, pois)


if __name__ == "__main__":
    main()
