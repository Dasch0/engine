# TOOLS

## art_pipeline.py

`python3 tools/art_pipeline.py <subcommand> [args]`

- `cook-model <input.fbx> [out_name]`
  - `input.fbx`: path or filename under `content/models/raw/`
  - `out_name`: output `.mesh` name under `content/models/cooked/` (defaults to input stem)
- `cook-map <input> <out_name> [cook_heightmap flags...]`
  - `input`: path or filename under `content/maps/raw/` (`.png`, `.tif`, `.img`, `.r16`, `.raw`)
  - `out_name`: output `.hmap` name under `content/maps/cooked/`
- `fetch-mola <region> <out_name> [--size-km KM] [--stride N] [--lat DEG --lon DEG] [--raw-out PATH]`
  - `region`: `valles` | `olympus` | `jezero` | `hellas` | `gale`
  - `out_name`: output `.hmap` name under `content/maps/cooked/`
  - `--size-km`: square crop width/depth in km (default `1900.0`)
  - `--stride`: integer subsample stride (`1` = 463 m/px, `2` = 926 m/px)
  - `--lat`, `--lon`: override preset center coordinates in degrees
  - `--raw-out`: optional raw `.r16` export path (defaults under `content/maps/raw/`)
- `cook-icon <input.svg> [out_name] [--size N] [--px-range R]`
  - `input.svg`: path or filename under `content/icons/raw/`
  - `out_name`: output `.png` name under `content/icons/cooked/` (defaults to input stem)
  - `--size`: output pixel dimension (default `64`)
  - `--px-range`: MSDF distance range in pixels (default `8.0`)
- `cook-all`
  - cooks all `.fbx` in `content/models/raw/` and `.svg` in `content/icons/raw/`
- `validate`
  - checks `content/` directory structure and trimsheet texture sets

## cook_mesh

`cook_mesh <input.fbx> <output.mesh>`

- Outputs `TMSH` v3 binary with CLOD cluster DAG, tangents, submeshes, and `sock_*` sockets.

## cook_heightmap

`cook_heightmap <input | --test-mola-4000km> <output.hmap> [options]`

- `--world-km W [D]`: physical map width/depth in km
- `--world-m W [D]`: physical map width/depth in meters
- `--elev-range MIN MAX`: min/max elevation in meters
- `--raw-dims W H`: pixel dimensions for headerless `.r16`/`.raw` inputs
- `--raw-fmt FMT`: `u16le` | `u16be` | `i16le` | `i16be` | `f32le`
- `--crop X Y W H`: pixel sub-rectangle crop
- `--downsample N`: integer stride downsample (default `1`)
- `--test-mola-4000km [--test-size N]`: generates synthetic 4000 km test `.hmap`

## fetch_mola.py

`python3 tools/fetch_mola.py --out <output.hmap> [options]`

- `--region`: `valles` | `olympus` | `jezero` | `hellas` | `gale` (default `valles`)
- `--lat DEG`, `--lon DEG`: custom center coordinates (`-90..90`, `-180..180`)
- `--size-km KM`: square crop size in km (default `1900.0`)
- `--stride N`: subsample stride (default `1`)
- `--workers N`: parallel HTTP range workers (default `8`)
- `--raw-out PATH`: optional `.r16` + `.txt` export for GIS/TerreSculptor

## cook_msdf

`cook_msdf <in.svg> <out.png> [size=64] [px_range=8]`

- Outputs RGBA8 MTSDF atlas (`RGB` = multi-channel SDF, `A` = true SDF).

## rts_game

`rts_game [--map <name_or_path>] [--mesh <name_or_path>] [--trim <name_or_dir>] [--content <dir>] [--editor]`

- `--map`: `.hmap` name in `content/maps/cooked/` or explicit path
- `--mesh`: `.mesh` name in `content/models/cooked/` or explicit path
- `--trim`: trimsheet folder name in `content/materials/trimsheets/` or explicit dir (default `default`)
- `--content`: override `content/` root directory
- `--editor`: launch directly into the Model Viewer (also reachable via Main Menu -> Editor -> Model Viewer; supports drag-and-drop `.mesh` files)

## Content Layout

- `content/config/actions.tpl`: action hotkey template (`key ; label ; category ; primary | alt`)
- `content/config/controls.cfg`: user hotkey overrides
- `content/config/settings.cfg`: persisted graphics settings
- `content/ui/main_menu.rml`, `content/ui/base.rcss`, `content/ui/fonts/`: RmlUi templates, stylesheets, fonts
- `content/maps/raw/`, `content/maps/cooked/`: source DEMs/GIS exports and cooked `.hmap` files
- `content/models/raw/`, `content/models/cooked/`: source `.fbx` models and cooked `.mesh` files
- `content/materials/trimsheets/<name>/`: `Diffuse.png` (`albedo.png`), `Normal.png` (`normal.png`), `Roughness.png` (`roughness.png`), `Metallic.png` (`metallic.png`), `Emissive.png` (`emissive.png`)
- `content/icons/raw/`, `content/icons/cooked/`: source `.svg` icons and cooked MSDF `.png` files
