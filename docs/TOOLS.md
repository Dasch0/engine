# TOOLS

## art_pipeline.py

`python3 tools/art_pipeline.py <subcommand> [args]`

- `cook-model <input.fbx> [out_name]`
  - `input.fbx`: path or filename under `content/models/raw/`
  - `out_name`: output `.mesh` name under `content/models/cooked/` (defaults to input stem)
- `cook-map <out_name> [cook_map.py flags...]`
  - `out_name`: output stem under `content/maps/cooked/` (writes `<out>.hmap`, `<out>.hbc4`, optional `<out>.hinset`)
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

## cook_map.py

`python3 tools/cook_map.py --out <stem> [--input <file> --world-km W D | --kaguya-moon] [options]`

- `--out <stem>`: output map stem (writes `<stem>.hmap`, `<stem>.hbc4`, and `<stem>.hinset` when `--poi` is passed)
- `--input <file>`: local `.npy` or raw binary raster (`--raw-dims W H --raw-fmt f32le|i16le|i16be|u16le|u16be [--elev-range MIN MAX]`)
- `--world-km W D`: physical map width/depth in km (required with `--input`)
- `--kaguya-moon`: stream JAXA Kaguya TC 8.42 m/px seamless lunar tiles (`--lon-start`, `--lat-start`, `--tiles`, `--workers`)
- `--base-dim N`: coarse `.hmap` resolution (default `2048`)
- `--bc4-grid N`, `--bc4-tile N`, `--bc4-gutter N`, `--bc4-mips N`: tiled `.hbc4` parameters (default `16`, `1024`, `8`, `7`)
- `--poi name:npy_path:cx_km:cz_km:cell_m`: repeatable high-res POI inset spec (emits 2-ring `2x`/`1x` `.hinset`)

## cook_msdf

`cook_msdf <in.svg> <out.png> [size=64] [px_range=8]`

- Outputs RGBA8 MTSDF atlas (`RGB` = multi-channel SDF, `A` = true SDF).

## run_scenario

`run_scenario [--list] [--all | <key_or_id>] [--warmup N] [--ticks N] [--stagger N] [--no-fire-los] [--save-replay PATH]`

- `--list`: lists built-in scenarios from `game::scenario_catalog()`
- `--all | <key_or_id>`: profiles all scenarios or one by key (`500_helis`, `1000_helis`) or numeric id
- `--warmup N`: warmup ticks before measurement (default `120`)
- `--ticks N`: measured ticks (default `60`)
- `--stagger N`: sensor stagger cadence in ticks (default `4`)
- `--no-fire-los`: skips per-unit `sensors_has_los` (`LosWitness`) fire-order probe
- `--save-replay PATH`: writes recorded `.replay` file after the run

## rts_game

`rts_game [--map <name_or_path>] [--bc4 <name_or_path>] [--insets <name_or_path>] [--mesh <name_or_path>] [--trim <name_or_dir>] [--content <dir>] [--editor] [--profile <scenario_key>]`

- `--map`: `.hmap` name in `content/maps/cooked/` or explicit path (auto-loads sibling `.hbc4` and `.hinset` if present)
- `--bc4`: optional override `.hbc4` tiled residual map path
- `--insets`: optional override `.hinset` POI cascade path
- `--mesh`: `.mesh` name in `content/models/cooked/` or explicit path
- `--trim`: trimsheet folder name in `content/materials/trimsheets/` or explicit dir (default `default`)
- `--content`: override `content/` root directory
- `--editor`: launch directly into the Model Viewer
- `--profile <scenario_key>`: runs an automated multi-zoom GPU+CPU frame profile (`500_helis`, `1000_helis`) and exits

## Content Layout

- `content/audio/`: sound files (`.wav`, `.mp3`, `.flac`) played via `audio_play_file`
- `content/config/actions.tpl`: action hotkey template (`key ; label ; category ; primary | alt`)
- `content/config/controls.cfg`: user hotkey overrides
- `content/config/settings.cfg`: persisted graphics settings
- `content/ui/main_menu.rml`, `content/ui/base.rcss`, `content/ui/fonts/`: RmlUi templates, stylesheets, fonts
- `content/maps/raw/`, `content/maps/cooked/`: source rasters and cooked `.hmap` / `.hbc4` / `.hinset` map bundles
- `content/models/raw/`, `content/models/cooked/`: source `.fbx` models and cooked `.mesh` files
- `content/materials/trimsheets/<name>/`: `Diffuse.png` (`albedo.png`), `Normal.png` (`normal.png`), `Roughness.png` (`roughness.png`), `Metallic.png` (`metallic.png`), `Emissive.png` (`emissive.png`)
- `content/icons/raw/`, `content/icons/cooked/`: source `.svg` icons and cooked MSDF `.png` files
