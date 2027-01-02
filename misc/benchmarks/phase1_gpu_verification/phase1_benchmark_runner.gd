extends Node3D
## Reproducible local-GPU benchmark & visual parity harness for Phase 1 (PR #34, #35, #36 / Issue #45).
##
## Usage (run on a physical Vulkan Forward+ GPU):
##   godot --path misc/benchmarks/phase1_gpu_verification -- --suite=all --res=1080p --frames=120
##   godot --path misc/benchmarks/phase1_gpu_verification -- --suite=decal --screenshots
##   godot --path misc/benchmarks/phase1_gpu_verification -- --suite=cluster --res=1080p,1440p,4k --frames=90
##   godot --path misc/benchmarks/phase1_gpu_verification -- --suite=hiz --frames=120 --screenshots
##
## To compare GPU Hi-Z vs CPU Embree on the Hi-Z suite, run once with default settings (CPU Embree)
## and once with:
##   --rendering-method forward_plus ... (and set rendering/occlusion_culling/gpu_hiz_culling/enable=true
##   in project.godot or via --suite=hiz --hiz-mode=gpu vs --hiz-mode=embree).

const RESOLUTIONS: Dictionary = {
	"1080p": Vector2i(1920, 1080),
	"1440p": Vector2i(2560, 1440),
	"4k": Vector2i(3840, 2160),
}

var _suite: String = "all"
var _res_list: PackedStringArray = PackedStringArray(["1080p"])
var _warmup_frames: int = 20
var _measure_frames: int = 90
var _save_screenshots: bool = false
var _screenshot_dir: String = "user://phase1_captures"
var _hiz_mode: String = "both"
var _enable_gpu_hiz: bool = false

var _scene_root: Node3D = null
var _camera: Camera3D = null
var _shared_decal_tex: ImageTexture = null


func _ready() -> void:
	_parse_args()
	if _enable_gpu_hiz:
		ProjectSettings.set_setting("rendering/occlusion_culling/gpu_hiz_culling/enable", true)
	RenderingServer.viewport_set_measure_render_time(get_viewport().get_viewport_rid(), true)

	if _save_screenshots:
		DirAccess.make_dir_recursive_absolute(ProjectSettings.globalize_path(_screenshot_dir))

	print("=== Phase 1 GPU Verification Harness (Issue #45) ===")
	print("GPU: %s (%s)" % [RenderingServer.get_video_adapter_name(), RenderingServer.get_video_adapter_vendor()])
	print("Suite: %s | Resolutions: %s | Warmup: %d | Measure: %d | Screenshots: %s" % [
		_suite, ", ".join(_res_list), _warmup_frames, _measure_frames, str(_save_screenshots)
	])

	_shared_decal_tex = _create_checker_decal_texture()
	await _run_selected_suites()

	print("=== Phase 1 GPU Verification Harness Complete ===")
	get_tree().quit(0)


func _parse_args() -> void:
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("--suite="):
			_suite = arg.get_slice("=", 1).to_lower()
		elif arg.begins_with("--res="):
			_res_list = arg.get_slice("=", 1).to_lower().split(",", false)
		elif arg.begins_with("--frames="):
			_measure_frames = max(10, int(arg.get_slice("=", 1)))
		elif arg.begins_with("--warmup="):
			_warmup_frames = max(5, int(arg.get_slice("=", 1)))
		elif arg == "--screenshots":
			_save_screenshots = true
		elif arg.begins_with("--screenshot-dir="):
			_screenshot_dir = arg.get_slice("=", 1)
		elif arg.begins_with("--hiz-mode="):
			_hiz_mode = arg.get_slice("=", 1).to_lower()
		elif arg == "--enable-gpu-hiz":
			_enable_gpu_hiz = true


func _run_selected_suites() -> void:
	if _suite == "all" or _suite == "decal":
		await _run_decal_suite()
	if _suite == "all" or _suite == "cluster":
		await _run_cluster_suite()
	if _suite == "all" or _suite == "hiz":
		await _run_hiz_suite()


func _reset_scene() -> void:
	if _scene_root != null:
		_scene_root.queue_free()
		await get_tree().process_frame
	_scene_root = Node3D.new()
	_scene_root.name = "BenchmarkScene"
	add_child(_scene_root)

	var env := WorldEnvironment.new()
	var e := Environment.new()
	e.background_mode = Environment.BG_COLOR
	e.background_color = Color(0.05, 0.06, 0.08)
	e.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	e.ambient_light_color = Color(0.15, 0.15, 0.18)
	env.environment = e
	_scene_root.add_child(env)

	_camera = Camera3D.new()
	_camera.fov = 75.0
	_camera.near = 0.1
	_camera.far = 200.0
	_scene_root.add_child(_camera)


func _set_resolution(res_name: String) -> Vector2i:
	var sz: Vector2i = RESOLUTIONS.get(res_name, Vector2i(1920, 1080))
	get_viewport().size = sz
	if DisplayServer.get_name() != "headless":
		DisplayServer.window_set_size(sz)
	return sz


func _measure_gpu_timings(label: String, frames: int, per_frame_cb: Callable = Callable()) -> Dictionary:
	var vp_rid: RID = get_viewport().get_viewport_rid()
	for i in _warmup_frames:
		if per_frame_cb.is_valid():
			per_frame_cb.call(i)
		await get_tree().process_frame

	var gpu_samples: PackedFloat64Array = PackedFloat64Array()
	var cpu_samples: PackedFloat64Array = PackedFloat64Array()
	gpu_samples.resize(frames)
	cpu_samples.resize(frames)

	for i in frames:
		if per_frame_cb.is_valid():
			per_frame_cb.call(_warmup_frames + i)
		await get_tree().process_frame
		gpu_samples[i] = RenderingServer.viewport_get_measured_render_time_gpu(vp_rid)
		cpu_samples[i] = RenderingServer.viewport_get_measured_render_time_cpu(vp_rid)

	gpu_samples.sort()
	cpu_samples.sort()
	var gpu_avg := _mean(gpu_samples)
	var gpu_p50 := gpu_samples[frames / 2]
	var gpu_p95 := gpu_samples[int(frames * 0.95)]
	var cpu_avg := _mean(cpu_samples)
	var draw_calls := RenderingServer.viewport_get_render_info(vp_rid, RenderingServer.VIEWPORT_RENDER_INFO_TYPE_VISIBLE, RenderingServer.VIEWPORT_RENDER_INFO_DRAW_CALLS_IN_FRAME)

	print("[RESULT] %-42s | GPU avg: %6.3f ms (p50: %6.3f, p95: %6.3f) | CPU avg: %6.3f ms | Draws: %d" % [
		label, gpu_avg, gpu_p50, gpu_p95, cpu_avg, draw_calls
	])
	return {
		"gpu_avg_ms": gpu_avg,
		"gpu_p50_ms": gpu_p50,
		"gpu_p95_ms": gpu_p95,
		"cpu_avg_ms": cpu_avg,
		"draw_calls": draw_calls,
	}


func _mean(arr: PackedFloat64Array) -> float:
	if arr.is_empty():
		return 0.0
	var s: float = 0.0
	for v in arr:
		s += v
	return s / float(arr.size())


func _capture_screenshot(filename: String) -> void:
	if not _save_screenshots:
		return
	await RenderingServer.frame_post_draw
	var img: Image = get_viewport().get_texture().get_image()
	if img != null:
		var out_path := _screenshot_dir.path_join(filename)
		img.save_png(out_path)
		print("  Saved screenshot: %s" % ProjectSettings.globalize_path(out_path))


func _create_checker_decal_texture() -> ImageTexture:
	var img := Image.create(64, 64, false, Image.FORMAT_RGBA8)
	for y in 64:
		for x in 64:
			var border: bool = x < 4 or x >= 60 or y < 4 or y >= 60
			var checker: bool = ((x / 8) + (y / 8)) % 2 == 0
			var c: Color
			if border:
				c = Color(1.0, 0.2, 0.1, 0.95)
			elif x < 32 and y < 32:
				# Asymmetric quadrant marker so mirroring/flipping is visually obvious.
				c = Color(0.1, 0.9, 0.2, 0.9) if checker else Color(0.05, 0.3, 0.1, 0.9)
			else:
				c = Color(0.9, 0.9, 0.9, 0.85) if checker else Color(0.2, 0.4, 0.9, 0.85)
			img.set_pixel(x, y, c)
	img.generate_mipmaps()
	return ImageTexture.create_from_image(img)


# ============================================================================
# Suite 1: DecalData (#34) - 256+ Overlapping Decals + Mirrored/Sheared Parity
# ============================================================================
func _run_decal_suite() -> void:
	print("\n--- Suite 1: DecalData (#34) ---")
	_set_resolution(_res_list[0])

	# 1A: 256+ overlapping decals clustered bandwidth & GPU time benchmark.
	await _reset_scene()
	_camera.position = Vector3(0.0, 6.0, 10.0)
	_camera.look_at(Vector3.ZERO, Vector3.UP)

	var dir_light := DirectionalLight3D.new()
	dir_light.rotation_degrees = Vector3(-45.0, 30.0, 0.0)
	_scene_root.add_child(dir_light)

	var receiver := MeshInstance3D.new()
	var plane := PlaneMesh.new()
	plane.size = Vector2(20.0, 20.0)
	receiver.mesh = plane
	_scene_root.add_child(receiver)

	var rng := RandomNumberGenerator.new()
	rng.seed = 34001
	const DECAL_COUNT := 288
	for i in DECAL_COUNT:
		var d := Decal.new()
		d.texture_albedo = _shared_decal_tex
		d.size = Vector3(rng.randf_range(1.5, 4.0), 2.0, rng.randf_range(1.5, 4.0))
		d.position = Vector3(rng.randf_range(-6.0, 6.0), 0.0, rng.randf_range(-6.0, 6.0))
		d.rotation.y = rng.randf_range(0.0, TAU)
		d.modulate = Color.from_hsv(float(i) / float(DECAL_COUNT), 0.7, 0.9, 0.75)
		d.upper_fade = 0.5
		d.lower_fade = 0.5
		_scene_root.add_child(d)

	await _measure_gpu_timings("DecalData 288 overlapping decals", _measure_frames)
	await _capture_screenshot("decal_288_overlap.png")

	# 1B: Visual parity scene — standard, rotated, mirrored (-X, -Y, -Z, -XYZ), and sheared parent.
	await _reset_scene()
	_camera.position = Vector3(0.0, 8.0, 8.0)
	_camera.look_at(Vector3.ZERO, Vector3.UP)

	var sun := DirectionalLight3D.new()
	sun.rotation_degrees = Vector3(-55.0, 20.0, 0.0)
	_scene_root.add_child(sun)

	var floor_mesh := MeshInstance3D.new()
	var floor_plane := PlaneMesh.new()
	floor_plane.size = Vector2(24.0, 12.0)
	floor_mesh.mesh = floor_plane
	_scene_root.add_child(floor_mesh)

	var cases: Array[Dictionary] = [
		{"name": "Identity", "x": -7.5, "basis": Basis.IDENTITY},
		{"name": "Rotated45", "x": -4.5, "basis": Basis(Vector3.UP, deg_to_rad(45.0))},
		{"name": "MirrorX", "x": -1.5, "basis": Basis.from_scale(Vector3(-1.0, 1.0, 1.0))},
		{"name": "MirrorY", "x": 1.5, "basis": Basis.from_scale(Vector3(1.0, -1.0, 1.0))},
		{"name": "MirrorXYZ", "x": 4.5, "basis": Basis.from_scale(Vector3(-1.0, -1.0, -1.0))},
		{
			"name": "ShearedParent",
			"x": 7.5,
			"basis": Basis(Vector3(1.0, 0.0, 0.0), Vector3(0.0, 1.0, 0.0), Vector3(0.5, 0.0, 1.0)),
		},
	]
	# Top row (z = -2.2): normal_fade = 0.25 (shows upside-down MirrorY/MirrorXYZ normal-fade rejection).
	# Bottom row (z = +2.2): normal_fade = 0.0 (shows UV/mirror projection for all 6 transforms, plus known #41 shear-discard).
	var rows: Array[Dictionary] = [
		{"suffix": "_NF025", "z": -2.2, "normal_fade": 0.25},
		{"suffix": "_NF000", "z": 2.2, "normal_fade": 0.0},
	]
	for row in rows:
		for c in cases:
			var parent := Node3D.new()
			parent.name = c["name"] + row["suffix"]
			parent.transform = Transform3D(c["basis"], Vector3(c["x"], 0.0, row["z"]))
			_scene_root.add_child(parent)

			var d := Decal.new()
			d.texture_albedo = _shared_decal_tex
			d.size = Vector3(2.0, 2.0, 2.0)
			d.normal_fade = row["normal_fade"]
			parent.add_child(d)

	for _i in 10:
		await get_tree().process_frame
	await _capture_screenshot("decal_parity_mirrored_sheared.png")
	print("[INFO] Decal visual parity scene rendered (Identity, Rotated45, MirrorX, MirrorY, MirrorXYZ, ShearedParent).")


# ============================================================================
# Suite 2: ClusterBuilderRD (#35) - 128+ Omni/Spot Lights @ 1080p/1440p/4K
# ============================================================================
func _run_cluster_suite() -> void:
	print("\n--- Suite 2: ClusterBuilderRD (#35) ---")
	await _reset_scene()
	_camera.position = Vector3(0.0, 4.0, 14.0)
	_camera.look_at(Vector3(0.0, 1.5, 0.0), Vector3.UP)

	# Dense geometry receiver grid so all screen tiles and depth slices are populated.
	var box_mesh := BoxMesh.new()
	box_mesh.size = Vector3(1.2, 1.2, 1.2)
	var mat := StandardMaterial3D.new()
	mat.roughness = 0.45
	mat.metallic = 0.15

	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_3D
	mm.mesh = box_mesh
	mm.instance_count = 144
	for z in 12:
		for x in 12:
			var idx := z * 12 + x
			var pos := Vector3((x - 5.5) * 2.2, 0.6 + float((x + z) % 3) * 0.8, (z - 5.5) * 2.2)
			mm.set_instance_transform(idx, Transform3D(Basis.IDENTITY, pos))
	var mmi := MultiMeshInstance3D.new()
	mmi.multimesh = mm
	mmi.material_override = mat
	_scene_root.add_child(mmi)

	# 128 lights: 64 OmniLight3D + 64 SpotLight3D (including frustum-edge & near-plane lights).
	var rng := RandomNumberGenerator.new()
	rng.seed = 35001
	var lights: Array[Light3D] = []
	for i in 64:
		var omni := OmniLight3D.new()
		if i < 4:
			# Near-plane boundary lights.
			omni.position = _camera.position + Vector3(rng.randf_range(-0.6, 0.6), rng.randf_range(-0.4, 0.4), -0.35)
			omni.omni_range = 3.0
		else:
			omni.position = Vector3(rng.randf_range(-14.0, 14.0), rng.randf_range(0.5, 5.0), rng.randf_range(-14.0, 14.0))
			omni.omni_range = rng.randf_range(3.5, 8.0)
		omni.light_color = Color.from_hsv(float(i) / 64.0, 0.8, 1.0)
		omni.light_energy = 1.2
		omni.shadow_enabled = false
		_scene_root.add_child(omni)
		lights.append(omni)

	for i in 64:
		var spot := SpotLight3D.new()
		spot.position = Vector3(rng.randf_range(-15.0, 15.0), rng.randf_range(2.0, 7.0), rng.randf_range(-15.0, 15.0))
		spot.rotation_degrees = Vector3(rng.randf_range(-85.0, -30.0), rng.randf_range(0.0, 360.0), 0.0)
		spot.spot_range = rng.randf_range(5.0, 12.0)
		spot.spot_angle = rng.randf_range(20.0, 70.0)
		spot.light_color = Color.from_hsv(float(i) / 64.0, 0.65, 1.0)
		spot.light_energy = 1.5
		spot.shadow_enabled = false
		_scene_root.add_child(spot)
		lights.append(spot)

	var orbit_cb := func(frame_idx: int) -> void:
		var t := float(frame_idx) * 0.015
		_camera.position = Vector3(sin(t) * 14.0, 4.5, cos(t) * 14.0)
		_camera.look_at(Vector3(0.0, 1.2, 0.0), Vector3.UP)

	for res_name in _res_list:
		var sz := _set_resolution(res_name)
		await _measure_gpu_timings("ClusterBuilderRD 128 lights @ %dx%d" % [sz.x, sz.y], _measure_frames, orbit_cb)
		await _capture_screenshot("cluster_128_lights_%s.png" % res_name)


# ============================================================================
# Suite 3: Hi-Z (#36) - High-Instance Occlusion, Fast-Turn/Teleport, Motion Pass
# ============================================================================
func _run_hiz_suite() -> void:
	print("\n--- Suite 3: Hi-Z Occlusion Culling (#36) ---")
	_set_resolution(_res_list[0])
	await _reset_scene()

	var sun := DirectionalLight3D.new()
	sun.rotation_degrees = Vector3(-40.0, 35.0, 0.0)
	_scene_root.add_child(sun)

	# Large near occluder wall (z = -6) hiding 1,024 high-poly spheres behind it (z = -12..-42).
	var wall_mesh := BoxMesh.new()
	wall_mesh.size = Vector3(18.0, 10.0, 0.8)
	var wall := MeshInstance3D.new()
	wall.mesh = wall_mesh
	wall.position = Vector3(0.0, 3.0, -6.0)
	_scene_root.add_child(wall)

	# Matching CPU Embree occluder for apples-to-apples CPU Embree vs GPU Hi-Z comparison.
	var embree_occ := OccluderInstance3D.new()
	var box_occ := BoxOccluder3D.new()
	box_occ.size = wall_mesh.size
	embree_occ.occluder = box_occ
	embree_occ.position = wall.position
	_scene_root.add_child(embree_occ)

	var sphere := SphereMesh.new()
	sphere.radial_segments = 24
	sphere.rings = 16
	sphere.radius = 0.45
	var mat := StandardMaterial3D.new()
	mat.roughness = 0.5

	var moving_meshes: Array[MeshInstance3D] = []
	for z in 16:
		for y in 4:
			for x in 16:
				var mi := MeshInstance3D.new()
				mi.mesh = sphere
				mi.material_override = mat
				mi.position = Vector3((x - 7.5) * 1.1, 0.5 + y * 1.4, -10.0 - z * 1.8)
				_scene_root.add_child(mi)
				if z == 0 and y == 0:
					moving_meshes.append(mi)

	_camera.position = Vector3(0.0, 3.0, 2.0)
	_camera.look_at(Vector3(0.0, 3.0, -10.0), Vector3.UP)

	var hiz_enabled: bool = bool(ProjectSettings.get_setting("rendering/occlusion_culling/gpu_hiz_culling/enable", false))
	print("[INFO] ProjectSettings rendering/occlusion_culling/gpu_hiz_culling/enable = %s" % str(hiz_enabled))

	# 3A: Steady-state occluded timing (CPU Embree off vs on; GPU Hi-Z follows ProjectSetting).
	if _hiz_mode == "both" or _hiz_mode == "embree":
		get_viewport().use_occlusion_culling = true
		await _measure_gpu_timings("Hi-Z scene (CPU Embree ON, Hi-Z=%s)" % str(hiz_enabled), _measure_frames)

	if _hiz_mode == "both" or _hiz_mode == "gpu":
		get_viewport().use_occlusion_culling = false
		await _measure_gpu_timings("Hi-Z scene (CPU Embree OFF, Hi-Z=%s)" % str(hiz_enabled), _measure_frames)

	# 3B: Fast-turn (120 deg snap) & teleportation (20m jump) zero-popping check.
	var cut_cb := func(frame_idx: int) -> void:
		var phase := frame_idx % 4
		if phase == 0:
			_camera.position = Vector3(0.0, 3.0, 2.0)
			_camera.look_at(Vector3(0.0, 3.0, -10.0), Vector3.UP)
		elif phase == 1:
			# 120-degree sudden turn away from the occluder wall.
			_camera.rotation_degrees.y += 120.0
		elif phase == 2:
			# Teleport 20m behind the occluder wall looking directly at the 1,024 spheres.
			_camera.position = Vector3(0.0, 3.0, -7.5)
			_camera.look_at(Vector3(0.0, 3.0, -25.0), Vector3.UP)
		else:
			_camera.position = Vector3(20.0, 6.0, -20.0)
			_camera.look_at(Vector3(0.0, 2.0, -20.0), Vector3.UP)

	await _measure_gpu_timings("Hi-Z fast-turn + teleportation cuts", 40, cut_cb)
	# Explicitly verify zero-popping on the very first frame after teleporting from behind the occluder wall.
	_camera.position = Vector3(0.0, 3.0, 2.0)
	_camera.look_at(Vector3(0.0, 3.0, -10.0), Vector3.UP)
	await get_tree().process_frame
	await get_tree().process_frame
	_camera.position = Vector3(0.0, 3.0, -7.5)
	_camera.look_at(Vector3(0.0, 3.0, -25.0), Vector3.UP)
	await get_tree().process_frame
	await _capture_screenshot("hiz_post_teleport_disocclusion.png")

	# 3C: Motion-pass end-to-end check (TAA enabled + moving meshes behind/around occluder).
	get_viewport().use_taa = true
	_camera.position = Vector3(0.0, 3.0, -7.5)
	_camera.look_at(Vector3(0.0, 3.0, -25.0), Vector3.UP)
	var motion_cb := func(frame_idx: int) -> void:
		var t := float(frame_idx) * 0.1
		for idx in moving_meshes.size():
			moving_meshes[idx].position.y = 1.5 + sin(t + float(idx) * 0.4) * 1.2
	await _measure_gpu_timings("Hi-Z motion-pass end-to-end (TAA ON)", 60, motion_cb)
	await _capture_screenshot("hiz_motion_pass_taa.png")
	get_viewport().use_taa = false
