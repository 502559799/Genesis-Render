"""Scene authoring reference for Studio and MCP, not a JSON Schema validator.

Use the serializer's canonical keys, not all names accepted by the loader or
reflected by Lua. Keep this available without the C++ sources or a running
Player; test_studio_component_schema checks the contract against the engine.
"""

from copy import deepcopy


_LAYOUT = dict(
    anchor_min="vec2", anchor_max="vec2", pivot="vec2", offset="vec2", max_offset="vec2", size="vec2",
    layout="free|vertical|horizontal|grid", align="start|center|end|stretch", padding="vec2",
    spacing="number", columns="int", flex_grow="number", clip_children="bool", scrollable="bool",
    z_index="int", visible="bool",
)
_WIDGET = dict(
    kind="panel|label|button|image|progress_bar|toggle|slider|text_input",
    id="string", interactable="bool", text="string", placeholder="string", texture="string",
    uv_min="vec2", uv_max="vec2", preserve_aspect="bool", checked="bool", value="number",
    min_value="number", max_value="number", step="number", max_length="int", font_size="number",
    align="left|center|right", border_width="number", bg_color="rgba", hover_color="rgba",
    accent_color="rgba", border_color="rgba", text_color="rgba",
)
_AUDIO = dict(stream="string", autoplay="bool", loop="bool")
_MIX = dict(bus="string", volume_db="number", pitch_scale="number")
_VISUAL_2D = dict(visible="bool", tint="rgba", texture="string", z_index="int")
_MEDIA = dict(frame="int", playing="bool", loop="bool", speed="number", rotation_degrees="number",
              z_index="int", tint="rgba", billboard="bool", depth_test="bool", visible="bool",
              flip_h="bool", flip_v="bool")
_TRACKER = dict(enabled="bool", source="string")

# Each entry: reflected name, fields for every prompt, additional fields
# for the full reference. Split at the definition so the views cannot drift.
_COMPONENTS = {
    "ui_layout": ("UILayout", _LAYOUT, {}),
    "ui_widget": ("UIWidget", _WIDGET, {}),
    "script": ("Script", dict(path="string"), dict(language="lua|js", enabled="bool", code="string")),
    "tag": ("Tag", dict(tag="string"), dict(layer="int")),
    "text": ("Text", dict(text="string", size="number", screen_space="bool"),
             dict(color="rgba", offset="vec3", outline="number", outline_color="rgba",
                  billboard="bool", depth_test="bool", visible="bool")),
    "camera": ("Camera", dict(active="bool", fov="number", orthographic="bool", ortho_size="number"),
               dict(near="number", far="number", clear_color="rgba")),
    "controller": ("CameraController", dict(mode="orbit|fly|none", target="vec3", distance="number"),
                   dict(yaw="number", pitch="number", move_speed="number")),
    "light": ("Light", dict(type="directional|point|spot", intensity="number", color="rgba"),
              dict(range="number", inner_angle="number", outer_angle="number", cast_shadow="bool", active="bool")),
    "environment": ("Environment", dict(hdr="string", skybox="bool", ibl="bool"),
                    dict(intensity="number", rotation="number")),
    "rigidbody": ("RigidBody", dict(type="dynamic|static|kinematic", mass="number", use_gravity="bool"),
                  dict(restitution="number", friction="number", linear_damping="number", angular_damping="number",
                       gravity_scale="number", linear_velocity="vec3", angular_velocity="vec3", allow_sleep="bool")),
    "collider": ("Collider", dict(shape="box|sphere|plane|capsule", half_extents="vec3", radius="number"),
                 dict(height="number", center="vec3", is_trigger="bool", debug_draw="bool")),
    "hinge": ("HingeJoint", dict(other="int", anchor="vec3", axis="vec3"),
              dict(enable_limit="bool", min_angle="number", max_angle="number",
                   enable_motor="bool", motor_speed="number", motor_force="number")),
    "terrain3d": ("Terrain3D", dict(enabled="bool", seed="int"),
                  dict(radius="int", budget="int", density="int", amplitude="number",
                       vegetation="bool", collision="bool")),
    "camera2d": ("Camera2D", dict(center="vec2", zoom="number", view_height="number", follow="string"),
                 dict(offset="vec2", active="bool", bounded="bool", bounds_min="vec2", bounds_max="vec2",
                      background="rgba")),
    "physics2d": ("Physics2D", dict(position="vec2", size="vec2", velocity="vec2", dynamic="bool"),
                  dict(_VISUAL_2D, sensor="bool", gravity="number", restitution="number")),
    "tilemap": ("TileMap", dict(columns="int", rows="int", tile_size="int", cells="int[]"),
                dict(_VISUAL_2D, position="vec2", atlas_columns="int", atlas_rows="int", solid="bool", one_way_id="int")),
    "sprite": ("SpriteAnimation",
               dict(texture="string", sequence="string", size="number", screen_space="bool"),
               dict(_MEDIA, screen_position="vec3", columns="int", rows="int", frame_count="int", fps="number",
                    play_mode="loop|pingpong|once|reverse", start_frame="int", end_frame="int")),
    "video": ("Video", dict(path="string", size="number", screen_space="bool"),
              dict(_MEDIA, screen_position="vec3", poster="string", autoplay="bool", audio_enabled="bool", volume="number",
                   bus="string", max_dimension="int", keep_aspect="bool")),
    "skeleton": ("Skeleton", dict(gpu_skinning="bool", animation_lod="bool"),
                 dict(lod_near="number", lod_far="number",
                      ik=dict(enabled="bool", tip="int", weight="number", target="vec3", pole="vec3"))),
    "animation_player": ("AnimationPlayer", dict(initial_clip="string", auto_play="bool"),
                         dict(enabled="bool", speed="number", apply_root_motion="bool", clips="string[]")),
    "animation_tree": ("AnimationTree", dict(graph="string", active="bool"),
                       dict(version=1, kind="string", enabled="bool", initial_state="string",
                            parameters="object", bool_parameters="object",
                            clip_events="object", root="object")),
    "nav_mesh": ("NavMesh", dict(cell_size="number", debug_draw="bool"),
                 dict(enabled="bool", auto_bake="bool", agent_radius="number", agent_height="number",
                      max_slope_degrees="number", max_step_height="number", bounds_min="vec3",
                      bounds_max="vec3", auto_bounds="bool", navmesh_asset="string")),
    "nav_obstacle": ("NavObstacle", dict(shape="box|cylinder", carve="bool"),
                     dict(enabled="bool", half_extents="vec3", radius="number", height="number", area_cost="number")),
    "nav_agent": ("NavAgent", dict(max_speed="number", avoidance_enabled="bool"),
                  dict(enabled="bool", radius="number", height="number", acceleration="number",
                       angular_speed="number", stopping_distance="number", avoidance_radius="number",
                       avoidance_weight="number", auto_repath_interval="number",
                       sync_animation_speed="bool", debug_draw="bool")),
    "behavior_tree": ("BehaviorTree", dict(tree="string", active="bool"),
                      dict(version=1, kind="string", enabled="bool", tick_interval="number",
                           name="string", blackboard="object", root="object")),
    "audio_listener_2d": ("AudioListener2D", dict(current="bool"), dict(pan_range="number")),
    "audio_listener_3d": ("AudioListener3D", dict(current="bool"), {}),
    "audio_player": ("AudioStreamPlayer", _AUDIO, dict(_MIX, pan="number")),
    "audio_player_2d": ("AudioStreamPlayer2D", _AUDIO,
                        dict(_MIX, max_distance="number", attenuation="number", panning_strength="number")),
    "audio_player_3d": ("AudioStreamPlayer3D", _AUDIO,
                        dict(_MIX, attenuation_model="inverse|inverse_square|logarithmic|disabled",
                             unit_size="number", max_db="number", max_distance="number",
                             panning_strength="number", attenuation_exponent="number",
                             emission_angle_enabled="bool", emission_angle_degrees="number",
                             emission_angle_filter_attenuation_db="number",
                             attenuation_filter_cutoff_hz="number", attenuation_filter_db="number",
                             doppler_tracking="disabled|idle|physics", doppler_scale="number",
                             occlusion_enabled="bool", occlusion_damp_db="number",
                             occlusion_cutoff_hz="number", occlusion_smoothing="number",
                             reverb_send_scale="number", debug_draw="bool")),
    "multiplayer_sync": ("MultiplayerSync", dict(network_id="int"), dict(smooth_ms="number")),
    "audio_reverb_zone": ("AudioReverbZone", dict(shape="sphere|box", reverb_bus="string"),
                          dict(enabled="bool", radius="number", half_extents="vec3", blend_distance="number",
                               send_level="number", override_bus_reverb="bool", room_size="number",
                               damping="number", wet="number", spread="number", priority="int", debug_draw="bool")),
    "audio_reactive": ("AudioReactive", dict(bus="string", gain="number"),
                       dict(enabled="bool", band="full|sub_bass|bass|low_mid|mid|high_mid|treble",
                            smoothing="number", drive_particles="bool", base_emission_rate="number",
                            reactive_emission_rate="number", modulate_color="bool", idle_color="rgba",
                            peak_color="rgba", burst_on_beat="bool", beat_burst_count="int",
                            drive_scale="bool", base_scale="vec3", reactive_scale_add="vec3")),
    "camera_capture": ("CameraCapture", dict(enabled="bool", device="int", mirror="bool", background="bool"),
                       dict(width="int", height="int", fps="int", inference_fps="int")),
    "face_tracker": ("FaceTracker", dict(_TRACKER, pucker_threshold="number"), {}),
    "hand_tracker": ("HandTracker", dict(_TRACKER, hand_index="int"), {}),
    "particle_emitter": ("Particles", dict(emission_rate="number", texture="string"),
                         dict(version=1, enabled="bool", emitting="bool", capacity="int", lifetime_min="number",
                              lifetime_max="number", speed_min="number", speed_max="number", direction="vec3",
                              spread="number", gravity="vec3", damping="number", turbulence="number",
                              turbulence_frequency="number", radial_acceleration="number",
                              vortex_strength="number", angular_velocity="number",
                              start_rotation_min="number", start_rotation_max="number", shape="int",
                              shape_extents="vec3", shape_radius="number", shape_angle="number",
                              local_coords="bool", one_shot="bool", prewarm="number",
                              start_delay="number", duration="number", looping="bool", seed="int",
                              fixed_fps="number", base_size="number", blend_mode="int", additive="bool",
                              render_mode="int", mesh_source="string", soft_distance="number",
                              gpu_simulation="bool", velocity_stretch="number", length_scale="number",
                              sheet_columns="int", sheet_rows="int", sheet_fps="number",
                              sheet_random_start="bool", trail_enabled="bool", trail_segments="int",
                              trail_lifetime="number", trail_width_scale="number", trail_min_distance="number",
                              collision_enabled="bool", collision_radius="number", bounce="number",
                              friction="number", kill_on_collision="bool", vfx_asset="string",
                              color_gradient=[dict(time="number", color="rgba")],
                              size_curve=[dict(time="number", size="number")],
                              velocity_curve=[dict(time="number", size="number")],
                              bursts=[dict(time="number", count="int", cycles="int", interval="number")],
                              sub_emitters=[dict(trigger="on_birth|on_collision|on_death", target="string",
                                                 count="int", probability="number", inherit_velocity="number")])),
    "trail_renderer": ("TrailRenderer", dict(lifetime="number", texture="string"),
                       dict(version=1, width_start="number", enabled="bool", emitting="bool", min_vertex_distance="number",
                            max_points="int", width_end="number", blend_mode="alpha|additive",
                            alignment="view|world_up|local_y", uv_mode="stretch|tile", tile_length="number",
                            local_coords="bool", fixed_fps="number",
                            width_curve=[dict(time="number", size="number")],
                            color_gradient=[dict(time="number", color="rgba")])),
}

_SCENE = dict(version=2, name="string", entities="entity[]", materials="material[]",
              material_files="string[]", render="object", physics="object", audio="object")
_ENTITY = dict(
    name="string", parent="entity name", components="object", material="material name",
    transform=dict(position="vec3", rotation="quat", euler="vec3", scale="vec3"),
    mesh=dict(kind="box|sphere|plane|torus|cylinder|capsule", size="number", detail="int", model="string",
              fallback_model="string", auto_normalize_size="number", ground_align="bool", visible="bool"),
    prefab=dict(source="string", overrides="object: local path -> patch"),
)
_LUA = {
    **{f"genesis.ui_{event}": "(target) -> bool" for event in ("clicked", "hovered", "changed", "submitted")},
    **{f"genesis.ui_{name}": f"(target[, {kind}]) -> {kind}"
       for name, kind in (("checked", "bool"), ("value", "number"), ("text", "string"), ("visible", "bool"))},
    "genesis.ui_scroll": "(target[, scroll_y]) -> scroll_y, content_height",
    "genesis.ui_rect": "(target) -> x, y, w, h",
    "genesis.spawn_prefab": "(path[, parent[, name[, overrides]]]) -> root_id or nil,error",
    "genesis.prefab_child": "(root, local_path) -> child_id or nil",
}
_EXAMPLES = {
    "scene": dict(version=2, entities=[
        dict(name="HUD", components=dict(ui_layout=dict(layout="vertical", size=[240, 140]),
                                         script=dict(path="scripts/main.lua"))),
        dict(name="Add", parent="HUD", components=dict(ui_layout=dict(size=[0, 44]),
                                                      ui_widget=dict(kind="button", id="add", text="+1"))),
        dict(name="Score", parent="HUD", components=dict(ui_layout=dict(size=[0, 36]),
                                                        ui_widget=dict(kind="label", id="score", text="0"))),
    ]),
    "scripts/main.lua": """local score=0
function start(id) end
function tick(dt,id)
  if genesis.ui_clicked("add") then
    score=score+1
    genesis.ui_text("score",tostring(score))
  end
end""",
    "prefab_instance": dict(name="Row", prefab=dict(source="prefabs/mission_row.prefab.json", overrides={
        "": dict(ui_layout=dict(offset=[16, 160])), "Summary": dict(ui_widget=dict(text="New mission")),
    })),
}

_UI = {
    "layout": "Top-left px,+Y down. Pair ui_widget+ui_layout. Equal anchors=size+pivot; split=insets.",
    "events": "Poll in tick. target=entity ID or widget id/name. clicked/changed/submitted reset each frame.",
}
_UI_DETAILS = {
    "containers": "Roots use the viewport; free uses parent inner rect. Vertical/horizontal override child anchors: "
                  "size + flex_grow share the main axis; parent align controls cross axis. Grid uses columns and "
                  "max row height. Siblings sorted by z_index. scrollable clips to padding and scrolls vertically.",
    "defaults": dict(ui_layout=dict(anchor_min=[0, 0], anchor_max=[0, 0], pivot=[0, 0], size=[220, 44],
                                    layout="free", align="stretch", padding=[12, 12], spacing=8, columns=2),
                     ui_widget=dict(kind="panel", interactable=True, min_value=0, max_value=1, value=0.5,
                                    step=0, max_length=64, font_size=18, align="left", border_width=1.5)),
    "bounds": "0<=anchor_min<=anchor_max<=1; pivot and UVs 0..1; offsets ±1e6; size 0..32768; padding and "
              "spacing 0..4096; columns 1..64; flex_grow 0..1000; z_index ±100000. min_value<=max_value, "
              "values ±1e6, step 0..1e6, max_length 1..2048, font_size 6..256, border_width 0..32.",
    "display": "panel: background; label: text with align; image: texture, uv_min/max, preserve_aspect, "
               "text_color tint; progress_bar: value in min_value..max_value. These are not hit targets.",
    "input": "Only interactable button, toggle (checked), slider (value, step), text_input (single-line UTF-8, "
             "placeholder, max_length) receive pointer hits. Hover is a state; click/change/submit reset each frame.",
    "state": "Optional second arguments set and return state, not input events. ui_value clamps but does not "
             "snap to step. ui_visible, ui_scroll and ui_rect target layout; other ui_* calls target the widget. "
             "Do not serialize event flags, focus, rect or scroll_y.",
    "lua_widget_writable": "kind id interactable text placeholder texture checked value min_value max_value "
                           "step font_size bg_color accent_color text_color".split(),
}

_NOTES = {
    "entity": "Use unique names. transform.euler in degrees wins over rotation; saved as quaternion. "
              "Use mesh.kind or mesh.model (normalization and ground alignment bake into transform). "
              "Loader also accepts components.mesh and components.prefab; save writes both at entity level.",
    "prefab": "Create or reference a project-relative prefabs/*.prefab.json. Save only the instance root. "
              "overrides keys are '' for root or slash-separated member paths "
              "excluding root. Objects merge recursively, arrays replace. Patch transform, mesh, material, "
              "prefab or components; component keys alone are shorthand. Cannot rename/reparent via patches. "
              "Inline instance fields also merge into root. Avoid cycles; depth >=16 rejected.",
    "script": "Studio requires project Lua paths, not engine-only inline code or JS.",
    "audio": "Use stream (e.g. audio/hit.wav), not the reflected stream_path. Scene audio.bus_layout loads a reusable "
             "audio/*.bus.json (buses, 17 DSP effects, sidechain ducking, mix snapshots). Use components.audio_player_3d "
             "(with occlusion_enabled + Doppler + emission cone) and components.audio_reverb_zone for 3D acoustics.",
    "animation": "sprite/video size is a single width. Use sprite.texture + atlas counts or sprite.sequence. "
                 "skeleton only configures a skeleton initialized by a skinned/animated mesh.model. "
                 "Use components.animation_player for single-clip playback or standalone animations/*.anim.json clips, "
                 "and components.animation_tree (with animations/*.animgraph.json) for StateMachine, BlendSpace1D/2D, "
                 "layered bone masks and clip_events.",
    "vision": "Physical camera only on request. device 0..63, width 160..3840, height 120..2160, fps and "
              "inference_fps 1..60. Tracker source = capture entity name or '' for active capture; hand_index "
              "0 or 1, pucker_threshold 0..1. Never serialize live status, tracking or landmarks.",
    "tilemap": "Flat columns*rows cells; 0 empty, atlas IDs start at 1.",
    "particle_emitter": "Version 1 uses integer shape (0..5: point,sphere,sphere_surface,box,cone,ring), "
                        "blend_mode (0 alpha, 1 additive), render_mode (0..4: billboard,stretched,horizontal,vertical,mesh). "
                        "Mesh uses the first static mesh of a named mesh_source entity or a cube if empty. "
                        "soft_distance is a depth fade in world units, 0 disables. gpu_simulation opts into "
                        "compute for compatible additive world-space billboards and meshes. "
                        "Built-in textures: builtin:soft|spark|ring|smoke|star. Supports flipbooks, particle trails, "
                        "velocity_curve, radial/vortex forces, start_delay/duration/looping and sub_emitters. "
                        "Preset shorthand: preset=fountain|fire|smoke|sparks|snow|magic|explosion|trail|skill_nova|hit_impact.",
    "trail_renderer": "World-space 3D ribbon trail attached to moving entities (weapons, spells, projectiles). "
                      "Shorthand accepts preset=energy|fire|blade|smoke. Clear after teleport with genesis.vfx_clear_trail.",
    "vfx_asset": "Reusable multi-layer effects live in vfx/*.vfx.json (vfx_version=1, layers=[{name,parent,position,"
                 "rotation|euler,scale,particle_emitter?,trail_renderer?}]). Instantiate with genesis.spawn_vfx.",
    "navigation_bt": "Bake scene NavMesh with components.nav_mesh, carve dynamic obstacles with components.nav_obstacle, "
                     "move agents with components.nav_agent (A* + local avoidance + AnimationTree speed sync), and author "
                     "reusable AI trees in ai/*.bt.json referenced by components.behavior_tree.tree.",
}


def reference(compact=False):
    """Return an independent JSON-ready dict; compact keeps all keys, UI fields and Lua calls."""
    result = dict(
        scene=_SCENE, entity=_ENTITY,
        prefab_asset=dict(prefab_version=1, entities="entity[] (root first)"),
        components={key: dict(core) if compact else {**core, **extra}
                    for key, (_, core, extra) in _COMPONENTS.items()},
        types="vecN=number[N], quat=[x,y,z,w], euler=degrees, rgba=number[4] 0..1, |=choices. "
              "Relative paths; mesh kind OR model.",
        ui=dict(_UI), lua=_LUA, examples=dict(_EXAMPLES),
    )
    if compact:
        result["scope"] = "Selected JSON fields. '' patches prefab root."
    else:
        result["lua_types"] = dict(transform="Transform", mesh="Mesh", prefab="PrefabInstance",
                                   **{key: entry[0] for key, entry in _COMPONENTS.items()})
        result["vfx_asset"] = dict(vfx_version=1, name="string", duration="number", looping="bool",
                                   layers="layer[] (particle_emitter / trail_renderer)")
        result["vfx_lua"] = {
            "genesis.spawn_vfx": "(path[, parent[, name[, x, y, z]]]) -> root_id or nil,error",
            "genesis.vfx_play": "(target) -> bool",
            "genesis.vfx_stop": "(target) -> bool",
            "genesis.vfx_restart": "(target) -> bool",
            "genesis.vfx_burst": "(target[, count]) -> int",
            "genesis.vfx_finished": "(target) -> bool",
            "genesis.vfx_preset": "(target, preset_name) -> bool",
            "genesis.vfx_clear_trail": "(target) -> bool",
        }
        result["anim_graph_asset"] = dict(version=1, kind="Genesis.AnimationTree", active="bool",
                                          initial_state="string", parameters="object", bool_parameters="object",
                                          clip_events="object",
                                          root="clip|blend2|add2|blend_space_1d|blend_space_2d|state_machine")
        result["anim_lua"] = {
            "genesis.anim_play": "(target, clip[, fade_seconds]) -> bool",
            "genesis.anim_travel": "(target, state) -> bool",
            "genesis.anim_state": "(target) -> current_state, previous_state, transition_weight",
            "genesis.anim_set_float": "(target, name, value) -> bool",
            "genesis.anim_get_float": "(target, name[, fallback]) -> number",
            "genesis.anim_set_bool": "(target, name, value) -> bool",
            "genesis.anim_trigger": "(target, name) -> bool",
            "genesis.anim_event": "(target[, name]) -> bool or string|nil",
            "genesis.anim_load_graph": "(target, path) -> bool, error",
        }
        result["bt_asset"] = dict(version=1, kind="Genesis.BehaviorTree", name="string",
                                  blackboard="object", root="sequence|selector|parallel|inverter|repeater|cooldown|timeout|succeeder|bb_check|check_target_in_range|check_arrived|wait|move_to|patrol|set_bb|anim_trigger|anim_set_float|anim_set_bool|lua_callback")
        result["nav_bt_lua"] = {
            "genesis.nav_bake": "() -> bool",
            "genesis.nav_set_target": "(target, x, y, z | goal_entity) -> bool",
            "genesis.nav_stop": "(target) -> bool",
            "genesis.nav_find_path": "(sx, sy, sz, gx, gy, gz) -> waypoints[], partial",
            "genesis.nav_status": "(target) -> idle|moving|arrived|partial|blocked",
            "genesis.nav_remaining": "(target) -> number",
            "genesis.bt_load": "(target, path) -> bool, error",
            "genesis.bt_set": "(target, key, bool|number|string|x,y,z|nil) -> bool",
            "genesis.bt_get": "(target, key) -> value",
            "genesis.bt_status": "(target) -> status, active_leaf",
            "genesis.bt_reset": "(target) -> bool",
        }
        result["audio_bus_asset"] = dict(version=1, active_snapshot="string",
                                         buses="bus[] (name, send, volume_db, mute, solo, bypass_effects, ducking?, effects[])",
                                         snapshots="snapshot[] (name, buses[])")
        result["net_lua"] = {
            "genesis.net_status": "() -> {role='offline'|'host'|'client', connected, age_ms, sent, received, rejected}",
            "genesis.net_input": "([x,y,buttons]) -> remote x,y,buttons on host. Client sends held axes [-1,1] and uint16 buttons.",
        }
        result["audio_lua"] = {
            "genesis.audio_load_bus_layout": "(path) -> bool",
            "genesis.audio_set_bus_db": "(bus, db) -> bool",
            "genesis.audio_get_bus_db": "(bus) -> number",
            "genesis.audio_set_bus_mute": "(bus, mute) -> bool",
            "genesis.audio_set_bus_solo": "(bus, solo) -> bool",
            "genesis.audio_set_bus_bypass": "(bus, bypass) -> bool",
            "genesis.audio_set_bus_ducking": "(bus, source_bus, threshold_db, amount_db[, attack_ms[, release_ms]]) -> bool",
            "genesis.audio_add_effect": "(bus, type_name) -> effect_idx",
            "genesis.audio_set_effect_param": "(bus, effect_idx, key, value) -> bool",
            "genesis.audio_save_snapshot": "(name) -> bool",
            "genesis.audio_apply_snapshot": "(name[, fade_seconds]) -> bool",
            "genesis.audio_active_snapshot": "() -> string",
            "genesis.audio_bus_meter": "(bus) -> {peak_l, peak_r, rms_l, rms_r, duck_db, volume_db, mute, solo, active}",
            "genesis.audio_play_3d": "(path, x, y, z[, volume_db[, bus[, pitch[, loop]]]]) -> voice_id",
            "genesis.audio_player_info": "(target) -> {distance, occlusion, reverb_send, reverb_bus, playing}",
        }
        result["ui"].update(_UI_DETAILS)
        result["notes"] = _NOTES
        result["physics"] = dict(backend="builtin|jolt", gravity="vec3", fixed_timestep="number",
                                 iterations="int", enabled="bool", debug_draw="bool", sleeping="bool")
        result["material"] = dict(name="string", base_color="rgba", metallic="number", roughness="number",
                                  emissive="rgba", emissive_strength="number", normal_scale="number",
                                  occlusion_strength="number", alpha_cutoff="number", subsurface="number",
                                  subsurface_color="rgba", sheen="number", sheen_roughness="number",
                                  sheen_color="rgba", thickness="number", uv_scale="vec2", uv_offset="vec2",
                                  shading="default|cook_torrance|blinn_phong|unlit|subsurface|cloth|surface_fx",
                                  fx_layer="bool", fx_strength="number", fx_duration="number", fx_loop="bool",
                                  fx_curve="[[time01, strength01], ...] (max 16)",
                                  distortion="number", dissolve="number", edge_width="number", edge_color="rgb",
                                  fresnel="number", fresnel_power="number", depth_fade="number",
                                  noise_scale="number", flow_speed="number",
                                  blend="opaque|masked|transparent|additive", cull="back|front|none",
                                  double_sided="bool", depth_test="bool", depth_write="bool", textures="object")
        result["examples"]["spawn_lua"] = """local root,err=genesis.spawn_prefab("prefabs/mission_row.prefab.json",nil,"Task",{
  Summary={ui_widget={text="New mission"}}
})
if root then
  local bar=genesis.prefab_child(root,"Progress")
  if bar then genesis.ui_value(bar,0.25) end
end"""
    return deepcopy(result)
