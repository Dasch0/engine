# API

## audio/audio.h

- `AudioSystem`: `{ impl, content_root, active }`
- `audio_init(AudioSystem*, const std::string& content_root) -> bool`: initializes `miniaudio` engine; returns false without aborting if no output device is available
- `audio_shutdown(AudioSystem*) -> void`: stops active voices and shuts down `miniaudio`
- `audio_set_master_volume(AudioSystem*, float volume) -> void`: sets master output gain (`>= 0`)
- `audio_play_file(AudioSystem*, const std::string& name_or_path, float volume = 1.0f) -> bool`: plays a 2D sound file (`.wav`/`.mp3`/`.flac`) from `content/audio/<name>` or an explicit path
- `audio_stop_all(AudioSystem*) -> void`: stops and releases all currently playing voices

## core/config.h

- `WindowMode`: `Windowed`, `Borderless`, `Fullscreen`
- `ShadowQuality`: `Off`, `Simple2K`, `Vsm8K`, `Vsm16K`
- `RenderDetail`: `Low`, `Medium`, `High`, `Ultra`
- `TerrainShadeMode`: `ClayPbr` (24-oct FBM normal detail), `Heightmap`, `ClayPbrFlat` (bare heightmap)
- `GraphicsSettings`: `{ width, height, window_mode, shadows, render_detail, ao_enabled, terrain_pom, terrain_mode }`
- `kResolutionPresets[]`, `kResolutionPresetCount`: `{ 1280x720, 1600x900, 1920x1080, 2560x1440, 3840x2160 }`
- `detail_clod_error_px(RenderDetail) -> float`: pixel error threshold for CLOD DAG cut
- `detail_terrain_split_mult(RenderDetail) -> float`: CDLOD split distance multiplier
- `shadow_vsm_virtual_pages(ShadowQuality) -> uint32_t`: virtual pages per axis (`64` for 8K, `128` for 16K)
- `settings_load(const std::string& path, GraphicsSettings* out) -> bool`: reads `key = value` config file
- `settings_save(const std::string& path, const GraphicsSettings& s) -> bool`: writes `key = value` config file

## core/gpu.h

- `gpu_init(GpuContext* gpu, const char* title, const GraphicsSettings& settings, const char* shaders_dir) -> bool`: creates SDL3 window, Vulkan/MoltenVK device, context, swapchain, and shader factory
- `gpu_shutdown(GpuContext* gpu) -> void`: waits idle and releases GPU + SDL resources
- `gpu_apply_display(GpuContext* gpu, uint32_t width, uint32_t height, WindowMode mode) -> void`: updates window size/mode and resizes swapchain
- `gpu_on_resize(GpuContext* gpu, uint32_t fb_w, uint32_t fb_h) -> void`: resizes swapchain and refreshes `fb_w`, `fb_h`, `dpi`
- `gpu_present(GpuContext* gpu) -> void`: presents swapchain frame
- `gpu_default_samplers() -> GpuSamplers`: returns `linear_clamp`, `linear_wrap_aniso`, `point_clamp`, `shadow_cmp`
- `gpu_create_static_buffer(GpuContext*, name, data, bytes, bind) -> RefCntAutoPtr<IBuffer>`: creates immutable buffer
- `gpu_create_dynamic_buffer(GpuContext*, name, bytes, bind) -> RefCntAutoPtr<IBuffer>`: creates CPU-writable dynamic buffer
- `gpu_create_structured_buffer(GpuContext*, name, count, stride, bind, usage, cpu_access) -> RefCntAutoPtr<IBuffer>`: creates structured buffer
- `gpu_create_texture_2d(GpuContext*, name, w, h, fmt, bind, sample_count, mips) -> RefCntAutoPtr<ITexture>`: creates 2D texture
- `gpu_upload_rgba_texture(GpuContext*, name, w, h, rgba, fmt, gen_mips) -> RefCntAutoPtr<ITexture>`: uploads RGBA8 texture with optional mipmap generation
- `gpu_load_shader(GpuContext*, file, entry, type, macros, macro_count) -> RefCntAutoPtr<IShader>`: compiles HLSL shader from `shaders_dir`
- `mat_look_at_rh(eye, target, up) -> float4x4`
- `mat_perspective_rh_zo(fov_y, aspect, zn, zf) -> float4x4`: right-handed depth `[0, 1]`
- `mat_ortho_rh_zo(half_w, half_h, zn, zf) -> float4x4`: right-handed depth `[0, 1]`
- `mat_trs(pos, quat_xyzw, scale) -> float4x4`

## core/camera.h

- `RtsCamera::configure_world(double world_w_m, double world_d_m)`: sets pan bounds and zoom limits
- `RtsCamera::snap_to(double tx, double tz, double dist, double yaw_rad, double explicit_pitch_rad, const HeightFn& sample_h)`: places camera without damping; pass `explicit_pitch_rad <= 0` for auto pitch
- `RtsCamera::reset_orbit()`: resets yaw and pitch bias to zero
- `RtsCamera::update(double dt, const HeightFn& sample_h)`: advances damped position, zoom, yaw, pitch, and near/far clip
- `RtsCamera::pan_keys(double forward_in, double right_in, double dt)`: ground-plane pan scaled by zoom distance
- `RtsCamera::orbit_delta(double dx_px, double dy_px)`: adjusts target yaw and pitch bias
- `RtsCamera::zoom_at_cursor(double wheel_y, double mx, double my, double win_w, double win_h, double h_min, double h_max, const HeightFn& sample_h)`: zooms toward terrain point under cursor
- `RtsCamera::begin_grab(double mx, double my, double win_w, double win_h, double h_min, double h_max, const HeightFn& sample_h)`: pins terrain point for 1:1 grab-pan
- `RtsCamera::update_grab(double mx, double my, double win_w, double win_h)`: drags pinned terrain point under cursor
- `RtsCamera::end_grab()`: releases grab-pan
- `RtsCamera::build_matrices(float aspect, float4x4* out_view_rel, float4x4* out_proj, float4x4* out_vp_rel)`: builds camera-relative view and `[0, 1]` projection matrices
- `RtsCamera::raycast_terrain(double mx, double my, double win_w, double win_h, double h_min, double h_max, const HeightFn& sample_h, double* out_x, double* out_y, double* out_z) -> bool`
- `OrbitCamera::frame_bounds(const float bmin[3], const float bmax[3])`: centers and frames orbital camera on AABB
- `OrbitCamera::focus_point(float3 p, float focus_dist)`: moves orbit target to `p`
- `OrbitCamera::orbit_delta(float dx_px, float dy_px)`: orbits yaw/pitch around target
- `OrbitCamera::pan_delta(float dx_px, float dy_px)`: pans target in camera screen plane
- `OrbitCamera::zoom_wheel(float wheel_y)`: zooms distance toward target
- `OrbitCamera::eye_pos() -> float3`
- `camera_view_from_rts(const RtsCamera&, float aspect) -> CameraView`
- `camera_view_from_orbit(const OrbitCamera&, float aspect) -> CameraView`

## core/input.h

- `input_register_action(InputMap*, const ActionTemplate&) -> ActionId`: registers bindable action (`{ key, label, category, default_primary, default_alt }`)
- `input_find_action(const InputMap*, const std::string& key) -> ActionId`: returns `kInvalidAction` if not found
- `input_reset_defaults(InputMap*) -> void`: restores all actions to template defaults
- `input_load_template(InputMap*, const std::string& path) -> bool`: parses `key ; label ; category ; primary | alt` lines
- `input_load_bindings(InputMap*, const std::string& path) -> bool`: loads `key = primary | alt` overrides
- `input_save_bindings(const InputMap*, const std::string& path) -> bool`: writes `key = primary | alt` overrides
- `input_set_binding(InputMap*, ActionId, int slot, const InputBinding&) -> void`: `slot` in `{0, 1}`
- `input_get_binding(const InputMap*, ActionId, int slot) -> const InputBinding&`
- `input_begin_frame(InputMap*, uint64_t now_ms) -> void`: clears per-frame triggers and expires sequence/capture timers
- `input_process_event(InputMap*, const SDL_Event& ev, uint64_t now_ms, bool allow_mouse_triggers = true) -> void`: updates held keys, chord/sequence triggers, or active capture
- `input_pressed(const InputMap*, ActionId) -> bool`: true on frame action triggered
- `input_down(const InputMap*, ActionId) -> bool`: true while any single-step binding for action is held
- `input_start_capture(InputMap*, ActionId, int slot, uint64_t now_ms) -> void`: begins interactive rebind capture
- `input_cancel_capture(InputMap*) -> void`: aborts capture without saving
- `input_clear_capture_slot(InputMap*) -> void`: unbinds captured slot and exits capture
- `input_commit_capture(InputMap*) -> void`: commits captured binding to slot
- `input_consume_capture_committed(InputMap*) -> bool`: returns true once after a capture commits
- `input_capture_preview(const InputMap*) -> std::string`
- `input_pending_sequence(const InputMap*) -> std::string`

## core/sim.h

- `ModelComp`: `{ mesh_id, trimsheet_id, scale_x, scale_y, scale_z, flags }` (ECS component)
- `VolumeComp`: `{ local_offset[3], local_dir[3], length, radius_end, color[4], fresnel_pow, axial_pow, shadow_density }` (ECS component)
- `sim_init(SimSession*, lockstep::WorldConfig cfg, std::string* err_out = nullptr) -> bool`: initializes `lockstep::World` and registers `ModelComp`, `VolumeComp`
- `sim_start(SimSession*) -> bool`: finalizes schema and starts simulation/network session
- `sim_step(SimSession*, double real_dt) -> void`: steps lockstep world and networking
- `sim_submit_cmd(SimSession*, lockstep::CmdPacket cmd) -> bool`: submits sparse local player command
- `sim_shutdown(SimSession*) -> void`: shuts down `lockstep::World`
- `sim_extract_scene(const SimSession*, double cam_x, double cam_y, double cam_z, ExtractedScene* out) -> void`: interpolates `SimTransform` between previous/current frames into camera-relative `models` and `volumes`

## sim/movement.h

- `AltitudeMode`: `Low` (~8 m AGL, reduced speed, tight agility), `High` (~100 m AGL, high speed, wider banked turns)
- `AirMoverSpec`: tunable helicopter flight envelope (high/low AGL & speed, accel/decel, climb/descent, yaw rate/accel, turn enter/exit hysteresis, spool time constant, lateral drag, attitude limits)
- `AirMoverComp`: `{ vx, vy, vz, yaw, yaw_rate, pitch, roll, thrust_spool, alt_blend, ground_y, turn_state, altitude_mode }` (ECS component)
- `MoveOrderComp`: `{ target_x, target_z, has_target }` (ECS component)
- `air_mover_default_helicopter() -> AirMoverSpec`: default BA-style helicopter profile
- `air_mover_step_unit(SimTransform*, AirMoverComp*, MoveOrderComp*, const AirMoverSpec&, const HeightMapAsset* terrain, double dt) -> void`: steps one air unit deterministically with terrain-following lookahead, thrust spool/curve, yaw hysteresis, lateral drift, and pitch/roll attitude
- `air_mover_step_frame(Frame*, const AirMoverSpec&, const HeightMapAsset* terrain, double dt) -> void`: steps all entities with `SimTransform`, `AirMoverComp`, and `MoveOrderComp`

## sim/sensors.h

- `SensorKind`: `Optical`, `Thermal`, `ActiveRadar`, `PassiveRwr`
- `TrackQuality`: `None`, `EmissionPing`, `Detected`, `Identified`
- `SignatureComp`: `{ optical, thermal, radar_rcs, em_emission }` (ECS component)
- `SensorSlot`: `{ kind, enabled, max_range_m, cos_half_fov, sensitivity }` (`cos_half_fov <= -1` for 360-deg omni)
- `SensorComp`: `{ slots[4], slot_count, team, active_radar_on }` (ECS component)
- `TrackEntry`: `{ target_raw, last_seen_tick, last_x, last_y, last_z, quality, source_kind }`
- `TeamIntelState`: fixed-capacity per-team track tables (`4` teams x `512` tracks, lockstep singleton)
- `LosWitness`: `{ hx, hz, terrain_y, target_raw }` (temporal ridge cache for repeated per-unit fire-order LOS)
- `TerrainLosIndex`: hierarchical power-of-two min/max mip pyramids for base and inset heightmap layers
- `SensorStepConfig`: `{ query_layer_mask, team_layer_base, track_memory_ticks, stagger_ticks, eye_offset_m }`
- `SensorScratch`: reusable transient buffers for 2D counting-sort cone grid, unspotted-cell counters, active emitters, O(1) track lookup, and symmetric LOS cache
- `SensorProfileStats`: optional per-phase timing and counter breakdown
- `terrain_los_build(TerrainLosIndex*, const HeightMapAsset*, uint32_t grid_dim = 512) -> void`: builds conservative min/max mip pyramids for base and inset layers
- `terrain_los_trace(const HeightMapAsset*, const TerrainLosIndex*, ax, ay, az, bx, by, bz, double* out_hit_t = nullptr) -> bool`: flat-plane hierarchical min/max pyramid DDA LOS (no planetary curvature); writes hit fraction `[0..1]` if blocked
- `sensors_has_los(const Frame*, const HeightMapAsset*, const TerrainLosIndex*, Entity a, Entity b, double eye_offset_m = 2.0, LosWitness* witness = nullptr) -> bool`: exact per-unit LOS query for weapon firing orders with optional temporal ridge witness
- `sensors_step_frame(Frame*, const HeightMapAsset*, const TerrainLosIndex*, const SensorStepConfig&, SensorScratch* scratch = nullptr, SensorProfileStats* stats = nullptr) -> void`: builds flat 2D counting-sort grid, traverses cone-culled unspotted cells + active-emitter RWR pass, checks cached pyramid LOS, and updates `TeamIntelState`
- `team_intel_find(const TeamIntelState*, uint8_t team, Entity target) -> const TrackEntry*`: returns active or decaying track entry for `target`, or `nullptr`

## sim/replay.h

- `kReplayMagic` (`"RPLY"`), `kReplayVersion` (`1`), `kReplayMaxBatches`, `kReplayMaxCmdsPerTick`
- `ReplayHeader`: `{ map_name[64], initial_seed, tick_rate_hz, total_ticks, schema_hash, player_count }` (96 bytes, trivially copyable)
- `ReplayTickBatch`: `{ tick, cmds }`
- `ReplayData`: `{ header, batches }`
- `ReplayRecorder`: `{ data, last_tick, has_recorded, active }`
- `ReplayPlayer`: `{ data, cursor, finished }`
- `replay_header_set_map(ReplayHeader*, std::string_view map_name) -> void`
- `replay_recorder_begin(ReplayRecorder*, const ReplayHeader&) -> void`: initializes recorder state
- `replay_recorder_record_tick(ReplayRecorder*, lockstep::Tick, std::span<const lockstep::CmdPacket>) -> void`: appends non-empty tick command batch and advances `total_ticks`
- `replay_save(const ReplayData&, const std::string& path) -> bool`: writes binary `.replay` file
- `replay_load(const std::string& path, ReplayData* out) -> bool`: reads and validates binary `.replay` file
- `replay_list_files(const std::string& replays_dir) -> std::vector<std::string>`: returns sorted `.replay` paths in `replays_dir`
- `replay_player_init(ReplayPlayer*, const ReplayData&) -> void`
- `replay_player_reset(ReplayPlayer*) -> void`
- `replay_player_cmds_for_tick(ReplayPlayer*, lockstep::Tick) -> std::span<const lockstep::CmdPacket>`: returns recorded commands for `tick` in monotonic order

## assets/asset_loader.h

- `assets_init(AssetStore*, const std::string& content_root) -> void`
- `assets_shutdown(AssetStore*) -> void`: releases GPU buffers and textures
- `assets_load_mesh(AssetStore*, GpuContext*, const std::string& name_or_path, bool force_reload = false) -> uint32_t`: loads cooked `.mesh` (`content/models/cooked/<name>.mesh` or explicit path); caches unless `force_reload`
- `assets_create_sphere_mesh(AssetStore*, GpuContext*, const std::string& name, float radius = 4.0f, uint32_t rings = 16, uint32_t sectors = 24) -> uint32_t`: builds and caches a procedural unit sphere `MeshAsset` compatible with the CLOD PBR pipeline
- `assets_load_trimsheet(AssetStore*, GpuContext*, const std::string& name_or_dir, bool force_reload = false) -> uint32_t`: loads PBR trimsheet directory (`content/materials/trimsheets/<name>` or explicit dir) with neutral fallbacks
- `assets_list_cooked_meshes(const AssetStore*) -> std::vector<std::string>`: lists `*.mesh` files under `content/models/cooked/`
- `assets_list_trimsheets(const AssetStore*) -> std::vector<std::string>`: lists directories under `content/materials/trimsheets/`
- `assets_list_maps(const AssetStore*) -> std::vector<std::string>`: lists cooked map stems (`*.hmap`) under `content/maps/cooked/`
- `assets_load_heightmap(const AssetStore*, GpuContext*, const std::string& name_or_path, HeightMapAsset* out) -> bool`: loads `.hmap` coarse base (`content/maps/cooked/<name>.hmap` or explicit path) and auto-loads sibling `.hbc4` and `.hinset` layers if present
- `assets_load_heightmap_bc4(const AssetStore*, GpuContext*, const std::string& name_or_path, HeightBc4Layer* out) -> bool`: loads tiled `BC4_UNORM` residual heightmap (`Texture2DArray` + tile metadata + mip-0 CPU blocks)
- `assets_load_heightmap_insets(const AssetStore*, GpuContext*, const std::string& name_or_path, HeightInsetLayer* out) -> bool`: loads nested high-res POI inset cascade (`Texture2DArray` pages + lowpass + CPU pages)
- `assets_load_icon_atlas(const AssetStore*, GpuContext*, const std::string& name_or_path, float px_range, IconAtlasAsset* out) -> bool`: loads cooked MSDF `.png` (`content/icons/cooked/<name>.png` or explicit path)
- `heightmap_sample_m(const HeightMapAsset* map, double wx, double wz) -> double`: world-space height query in meters (inset -> base + BC4 residual)

## render/renderer.h

- `renderer_init(Renderer*, GpuContext*, GraphicsSettings*, InputMap*, const std::string& content_root) -> bool`: initializes shadows, AO, models, volumes, terrain, lines, tonemap, and RmlUi
- `renderer_shutdown(Renderer*) -> void`
- `renderer_resize(Renderer*, GpuContext*, uint32_t fb_w, uint32_t fb_h) -> void`: recreates HDR/depth/AO targets and rebinds SRBs
- `renderer_set_terrain(Renderer*, const HeightMapAsset* map) -> void`: binds terrain heightmap and builds CDLOD elevation pyramid
- `renderer_invalidate_materials(Renderer*) -> void`: clears cached model/shadow SRBs after trimsheet reload
- `FrameProfile`: optional per-pass timing/counter struct (`sync_gpu`, pass timings in ms, `model_count`, `line_instances`)
- `renderer_render_frame(Renderer*, GpuContext*, const AssetStore*, const GraphicsSettings&, const CameraView&, const ExtractedScene&, float3 light_dir, bool render_terrain = true, std::function<void(LineBatch*)> draw_lines = {}, FrameProfile* profile = nullptr) -> void`: executes full frame (prepass, SSAO, shadows + volume transmittance, HDR opaque + volumes, tonemap, lines, RmlUi)

## editor/model_viewer.h

- `model_viewer_refresh_lists(ModelViewer*, const AssetStore*) -> void`: rescans cooked meshes and trimsheets
- `model_viewer_load_mesh(ModelViewer*, AssetStore*, GpuContext*, const std::string& name_or_path, bool force_reload = false) -> bool`: loads or hot-reloads `.mesh` and initializes socket FX slots
- `model_viewer_load_trimsheet(ModelViewer*, AssetStore*, GpuContext*, Renderer*, const std::string& name_or_dir, bool force_reload = false) -> bool`: loads or hot-reloads PBR trimsheet
- `model_viewer_frame(ModelViewer*, const AssetStore*) -> void`: frames orbital camera on loaded mesh bounds
- `model_viewer_focus_socket(ModelViewer*, const AssetStore*, int socket_idx) -> void`: selects socket and focuses orbital camera on it
- `model_viewer_toggle_socket_fx(ModelViewer*, int socket_idx) -> void`: toggles preview volumetric cone on socket
- `model_viewer_build_scene(const ModelViewer*, const AssetStore*, ExtractedScene* out) -> void`: builds camera-relative model and socket preview volumes
- `model_viewer_draw_overlays(const ModelViewer*, const AssetStore*, LineBatch* lb) -> void`: draws floor grid, bounds box, and 3D/2D socket gizmos

## render/lines.h

- `lines_color_hex(uint32_t rgb, float a = 1.0f) -> float4`: converts `0xRRGGBB` + alpha to sRGB float4
- `lines_bind_atlas(LineBatch*, const IconAtlasAsset* atlas) -> void`: binds MSDF icon atlas for `lines_icon_2d`
- `lines_project_world(const LineBatch*, float3 rel_pos, float2* out_dp) -> bool`: projects camera-relative 3D point to logical UI dp
- `lines_line_2d(lb, a, b, thickness_dp, col0, col1, round_caps, dash_period_dp, dash_ratio, dash_phase_dp)`
- `lines_ring_2d(lb, center, radius_dp, thickness_dp, col0, col1, angle_start, angle_span, round_caps, dash_count, dash_ratio, dash_phase, track_bg)`
- `lines_disc_2d(lb, center, radius_dp, col)`
- `lines_rect_2d(lb, center, half_size_dp, corner_r_dp, thickness_dp, stroke_or_fill, bg_fill)`
- `lines_bar_2d(lb, center, half_size_dp, corner_r_dp, fill_frac, fill_col, track_col, border_dp)`
- `lines_bracket_2d(lb, center, half_size_dp, arm_len_dp, thickness_dp, corner_r_dp, col, bg_tint)`
- `lines_poly_2d(lb, center, radius_dp, sides, rotation_rad, thickness_dp, corner_r_dp, col, bg_fill)`
- `lines_icon_2d(lb, center, half_size_dp, fill_col, outline_col, outline_dp, rotation_rad, glow_dp, uv0, uv1)`
- `lines_line_3d(lb, a_rel, b_rel, thickness_dp, col0, col1, round_caps, depth_test, occlude_alpha, dash_period_dp, dash_ratio, dash_phase_dp)`
- `lines_ring_3d(lb, center_rel, u_axis, v_axis, radius_m, thickness, col0, col1, angle_start, angle_span, round_caps, depth_test, occlude_alpha, dash_count, dash_ratio, dash_phase, world_thick)`
- `lines_poly_3d(lb, center_rel, u_axis, v_axis, radius_m, sides, rotation_rad, thickness, corner_r_m, col, depth_test, occlude_alpha, world_thick)`

## render/ui.h

- `ui_process_event(UiSystem*, SDL_Window*, SDL_Event*) -> void`
- `ui_wants_mouse(const UiSystem*) -> bool`
- `ui_sync(UiSystem*) -> void`: pushes `GraphicsSettings` and `InputMap` state into RmlUi data model
- `ui_set_menu_open(UiSystem*, bool open) -> void`
- `ui_is_menu_open(const UiSystem*) -> bool`
- `ui_set_screen(UiSystem*, int screen) -> void`: `0=Main, 1=Settings, 2=Editor, 4=Play, 5=Lobby, 6=Scenarios`
- `ui_consume_quit(UiSystem*) -> bool`
- `ui_consume_settings_changed(UiSystem*) -> bool`
- `ui_consume_display_changed(UiSystem*) -> bool`
- `ui_consume_bindings_changed(UiSystem*) -> bool`
- `ui_sync_model_viewer(UiSystem*, meshes, sel_mesh, trims, sel_trim, info_text, socket_names, socket_fx, sel_socket, show_sockets, show_grid, show_bounds) -> void`: updates Model Viewer dock state
- `ui_sync_lobby(UiSystem*, is_leader, status, host_ip, host_port, maps, sel_map, map_label, deck_names, sel_deck, local_ready, players) -> void`: updates Lobby state
- `ui_sync_scenarios(UiSystem*, scenarios, replays, status = {}) -> void`: updates Scenarios & Replays screen state
- `ui_sync_match(UiSystem*, in_match, status, deploy_units, armed_unit_id, sandbox_tools = false, active_team = 0, reveal_all = false, playback = {}) -> void`: updates in-match deploy or playback HUD bar and pause menu state
- `ui_sync_match_perf(UiSystem*, perf_text) -> void`: updates in-match perf readout variable without dirtying other UI bindings
- `ui_consume_editor_actions(UiSystem*, std::vector<UiEditorAction>* out) -> void`: drains queued editor UI commands
- `ui_consume_match_actions(UiSystem*, std::vector<UiMatchAction>* out) -> void`: drains queued deck/lobby/match/playback UI commands
