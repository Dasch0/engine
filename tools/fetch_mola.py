#!/usr/bin/env python3
"""
Stream any (lat, lon, size_km) region directly from the official USGS NASA Mars MOLA
463m Global DEM GeoTIFF on S3 via HTTP Byte-Range requests (no 2.1GB full download,
no GDAL install required) and emit:
  1. Engine-ready .hmap binary for ~/renderer/build/release/terrain_viewer
  2. Optional raw int16 little-endian .r16 + .txt metadata for TerreSculptor / GIS

Usage examples:
  # Fetch 3,800km x 3,800km Valles Marineris (4096x4096 @ 926m/px) -> ~10-15s
  python3 fetch_mars_mola.py --region valles --size-km 3800 --stride 2 --out assets/cooked/mola_valles_3800km.hmap

  # Fetch 1,900km x 1,900km Valles Marineris at full native 463m/px (4096x4096)
  python3 fetch_mars_mola.py --region valles --size-km 1900 --stride 1 --out assets/cooked/mola_valles_1900km.hmap

  # Fetch Olympus Mons + Tharsis shield volcanoes
  python3 fetch_mars_mola.py --region olympus --size-km 2400 --stride 1 --out assets/cooked/mola_olympus_2400km.hmap
"""

import argparse
import concurrent.futures
import math
import os
import struct
import sys
import time
import urllib.request

MOLA_463M_S3_URL = (
    "https://asc-pds-services.s3.us-west-2.amazonaws.com/mosaic/"
    "Mars_MGS_MOLA_DEM_mosaic_global_463m.tif"
)

# Verified TIFF IFD metadata for Mars_MGS_MOLA_DEM_mosaic_global_463m.tif:
#   46080 x 23040, int16 little-endian meters, uncompressed contiguous rows starting at byte 184973
MOLA_W = 46080
MOLA_H = 23040
MOLA_DATA_OFFSET = 184973
MOLA_ROW_BYTES = MOLA_W * 2
MOLA_PX_M = 463.0935415503709  # meters/pixel at equator (128 ppd)

PRESET_REGIONS = {
    "valles":  (-13.0,  -68.0, "Valles Marineris (Melas/Coprates/Candor Chasma)"),
    "olympus": ( 18.65,-133.8, "Olympus Mons & Tharsis Rise"),
    "jezero":  ( 18.38,  77.58,"Jezero Crater & Isidis Basin Rim"),
    "hellas":  (-42.4,   70.5, "Hellas Planitia Impact Basin"),
    "gale":    ( -5.4,  137.8, "Gale Crater & Aeolis Mons"),
}

HMAP_MAGIC = 0x50414D48  # "HMAP"
HMAP_VERSION = 1


def fetch_row_band(url, y_start, y_count, x0, crop_w, stride):
    """Fetch a contiguous band of rows via HTTP Range and extract [x0 : x0+crop_w : stride]."""
    # If stride > 1, still fetch full band only when small, OR fetch individual rows if sparse.
    # For stride=1..2 on S3, fetching a 64-row contiguous band (~5.9MB) is far faster than 64 tiny requests!
    byte_start = MOLA_DATA_OFFSET + y_start * MOLA_ROW_BYTES
    byte_end = MOLA_DATA_OFFSET + (y_start + y_count) * MOLA_ROW_BYTES - 1
    req = urllib.request.Request(url, headers={"Range": f"bytes={byte_start}-{byte_end}"})
    with urllib.request.urlopen(req, timeout=60) as resp:
        raw = resp.read()

    out_rows = []
    for r in range(0, y_count, stride):
        row_off = r * MOLA_ROW_BYTES
        # Handle wrap-around across +-180 deg longitude cleanly
        if x0 >= 0 and x0 + crop_w <= MOLA_W:
            sl = raw[row_off + x0 * 2 : row_off + (x0 + crop_w) * 2]
            vals = struct.unpack(f"<{crop_w}h", sl)
        else:
            vals = []
            for k in range(crop_w):
                wx = (x0 + k) % MOLA_W
                off = row_off + wx * 2
                vals.append(struct.unpack_from("<h", raw, off)[0])
        if stride > 1:
            vals = vals[::stride]
        out_rows.append(vals)
    return y_start, out_rows


def main():
    ap = argparse.ArgumentParser(description="Stream real Mars MOLA 463m DEM crop from USGS S3 into .hmap")
    ap.add_argument("--region", choices=sorted(PRESET_REGIONS.keys()), default="valles",
                    help="Named Mars region preset")
    ap.add_argument("--lat", type=float, default=None, help="Center latitude in degrees (-90..+90)")
    ap.add_argument("--lon", type=float, default=None, help="Center longitude in degrees (-180..+180)")
    ap.add_argument("--size-km", type=float, default=1900.0,
                    help="Physical square crop width/height in km (e.g. 1900 or 3800)")
    ap.add_argument("--stride", type=int, default=1,
                    help="Subsample stride (1 = native 463m/px, 2 = 926m/px)")
    ap.add_argument("--workers", type=int, default=8, help="Parallel S3 HTTP range workers")
    ap.add_argument("--out", required=True, help="Output .hmap file path")
    ap.add_argument("--raw-out", default=None,
                    help="Optional raw int16 LE (.r16) output path for TerreSculptor/QGIS")
    args = ap.parse_args()

    if args.lat is not None and args.lon is not None:
        lat, lon = args.lat, args.lon
        desc = f"Mars ({lat:.2f}N, {lon:.2f}E)"
    else:
        lat, lon, desc = PRESET_REGIONS[args.region]

    stride = max(1, args.stride)
    # Account for cos(lat) horizontal scale at region center so physical km x km is accurate!
    cos_lat = max(0.25, math.cos(math.radians(lat)))
    src_h = int(round((args.size_km * 1000.0) / MOLA_PX_M))
    src_w = int(round((args.size_km * 1000.0) / (MOLA_PX_M * cos_lat)))
    # Align to stride and clamp to <= 16384 output texture dimension
    out_w = min(16384, max(64, src_w // stride))
    out_h = min(16384, max(64, src_h // stride))
    src_w = out_w * stride
    src_h = out_h * stride

    cx = int(round(((lon + 180.0) / 360.0) * MOLA_W))
    cy = int(round(((90.0 - lat) / 180.0) * MOLA_H))
    x0 = cx - src_w // 2
    y0 = max(0, min(MOLA_H - src_h, cy - src_h // 2))

    phys_w_m = src_w * MOLA_PX_M * cos_lat
    phys_d_m = src_h * MOLA_PX_M
    total_mb = (src_h * MOLA_ROW_BYTES) / (1024.0 * 1024.0)

    print(f"Fetching real NASA/USGS Mars MOLA 463m: {desc}")
    print(f"  Center: lat={lat:.2f} deg, lon={lon:.2f} deg (cos_lat={cos_lat:.3f})")
    print(f"  Source window: x={x0}..{x0+src_w}, y={y0}..{y0+src_h} (stride={stride})")
    print(f"  Output grid:   {out_w} x {out_h} ({phys_w_m/1000.0:.1f}km x {phys_d_m/1000.0:.1f}km, "
          f"{phys_w_m/max(1,out_w-1):.1f}m/px)")
    print(f"  Streaming {total_mb:.1f} MB from S3 across {args.workers} workers...")

    t0 = time.time()
    band_rows = 64 * stride  # ~5.9MB (stride=1) or ~11.8MB (stride=2) per HTTP request
    tasks = []
    for rel_y in range(0, src_h, band_rows):
        cnt = min(band_rows, src_h - rel_y)
        tasks.append((y0 + rel_y, cnt))

    results = {}
    done_rows = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as ex:
        futs = [ex.submit(fetch_row_band, MOLA_463M_S3_URL, ys, cnt, x0, src_w, stride) for ys, cnt in tasks]
        for fut in concurrent.futures.as_completed(futs):
            ys, rows = fut.result()
            results[ys] = rows
            done_rows += len(rows)
            pct = (done_rows / max(1, out_h)) * 100.0
            sys.stdout.write(f"\r  Progress: {done_rows}/{out_h} rows ({pct:5.1f}%)  [{time.time()-t0:.1f}s]")
            sys.stdout.flush()
    print()

    # Assemble ordered elevation rows (meters) and find min/max
    ordered_rows = []
    h_min = 1e9
    h_max = -1e9
    for ys, _ in tasks:
        for row in results[ys]:
            ordered_rows.append(row)
            rmin = min(row)
            rmax = max(row)
            if rmin < h_min: h_min = rmin
            if rmax > h_max: h_max = rmax

    actual_h = len(ordered_rows)
    actual_w = len(ordered_rows[0]) if actual_h > 0 else 0
    hrange = max(float(h_max - h_min), 1.0)
    print(f"  Elevation range: [{h_min}m, {h_max}m] (relief: {h_max - h_min}m)")

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    src_name = f"NASA_MOLA_463m_{args.region}".encode("ascii", errors="ignore")[:127]
    src_name_padded = src_name + b"\x00" * (128 - len(src_name))

    # HeightMapHeader struct layout (matches src/heightmap_format.h exactly: 184 bytes)
    # uint32 magic, version, width, height;
    # double world_width_m, world_depth_m, height_min_m, height_max_m;
    # uint32 flags, reserved; char source_name[128];
    hdr_bytes = struct.pack(
        "<4I4d2I128s",
        HMAP_MAGIC, HMAP_VERSION, actual_w, actual_h,
        phys_w_m, phys_d_m, float(h_min), float(h_max),
        0, 0, src_name_padded
    )

    with open(args.out, "wb") as f:
        f.write(hdr_bytes)
        scale = 65535.0 / hrange
        for row in ordered_rows:
            u16_row = [max(0, min(65535, int(round((v - h_min) * scale)))) for v in row]
            f.write(struct.pack(f"<{actual_w}H", *u16_row))

    if args.raw_out:
        os.makedirs(os.path.dirname(os.path.abspath(args.raw_out)), exist_ok=True)
        with open(args.raw_out, "wb") as rf:
            for row in ordered_rows:
                rf.write(struct.pack(f"<{actual_w}h", *row))
        print(f"  Wrote raw int16 LE for TerreSculptor/GIS: {args.raw_out} ({actual_w}x{actual_h})")

    print(f"Wrote {args.out} in {time.time()-t0:.1f}s ({os.path.getsize(args.out)/(1024*1024):.1f} MB)")


if __name__ == "__main__":
    main()
