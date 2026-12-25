# Documentation

The repository's [main README](../README.md) and
[contributor guide](../CONTRIBUTING.md) are available in English and French.
Research notes are published in English, and every evidence note is in the
[evidence folder](evidence/). Original addresses, type names, commands and
evidence limitations are retained in those notes.

| Area | Starting points |
| --- | --- |
| Controller preview | [Player Guide](players/PLAYER-GUIDE.md), [French guide](players/GUIDE-JOUEUR.fr.md), [FAQ](players/FAQ.md), [Release notes](players/RELEASE-NOTES.md) |
| Scope and priorities | [Roadmap](roadmap.md) |
| Building and releases | [Building and testing](building.md), [development releases](releases.md), [tools package and installer](evidence/installer_tooling.md) |
| Startup and configuration | [Lifecycle composition](evidence/startup_lifecycle_binding.md), [service registration](evidence/startup_completion.md), [service cycles](evidence/startup_service_cycles.md), [mode work queue](evidence/startup_mode_queue.md), [file sources](evidence/startup_file_sources.md), [configuration loading](evidence/configuration_drivers.md) |
| World loading | [Area and sector preparation](evidence/startup_service_preparations.md), [area resources](evidence/startup_area_resource.md), [sector resources](evidence/startup_sector_resource.md), [area and sector loading](evidence/startup_world_loaders.md), [loading queue](evidence/startup_world_sync.md) |
| Native rendering | [Renderer plan](native_renderer_plan.md), [D3D12 draw batches](evidence/d3d12_draw_batches.md), [material inspection](evidence/native_material_inspection.md), [texture viewer](evidence/d3d12_texture_viewer.md), [mesh viewer](evidence/d3d12_mesh_viewer.md), [D3D9 program translation](evidence/sm2_translation.md), [native zone client](evidence/native_zone_client.md), [shared D3D12 core](evidence/d3d12_core.md), [our D3D9 device](evidence/d3d9_device.md), [HUD overlay](evidence/hud_overlay.md), [D3D9 resources on D3D12](evidence/d3d9_resources.md), [3D scene on our device](evidence/d3d9_scene.md), [driving draws on our device](evidence/d3d9_drive.md), [preparing and presenting the direct renderer](evidence/direct_presentation.md), [the direct renderer on its own thread](evidence/render_thread.md), [vertex attribute cache](evidence/d3d9_raw_cache.md) |
| Native client evidence | [Display queue completion](evidence/gpu_trial_drain.md), [Material and shader matching](evidence/native_material_identity.md), [Scene geometry and materials](evidence/native_scenery.md), [Sunlight and ground shadows](evidence/native_sun.md), [Sector seams](evidence/native_stream.md), [Building exteriors](evidence/native_spot_scenery.md), [Onboard views, drivetrain and tires](evidence/native_vehicle_views.md) |
| Game data | [Banks](evidence/bank_archive.md), [3DD scenes](evidence/scene_3dd.md), [3DG geometry](evidence/geometry_3dg.md), [materials](evidence/material_2dm_reader.md), [databases](evidence/database.md), [terrain tiles](evidence/terrain_heightmap.md), [level spots](evidence/world_spots.md), [world zone placement](evidence/world_zone.md), [car physical data](evidence/car_physics.md), [road graph](evidence/road_network_ia.md), [traffic data](evidence/traffic_config.md), [XMB documents](evidence/xmb_document.md), [ADPCM sounds](evidence/wave_adpcm.md) |
| Simulation and driving | [Fixed-step calendar](evidence/fixed_step.md), [physics worker](evidence/fixed_physics_worker.md), [automatic transmission](evidence/adaptive_automatic.md), [shift band after the finish line](evidence/retail_finish_band.md), [native driving client](evidence/native_driving_client.md), [fixed-step loop](evidence/fixed_step_pump.md), [ground queries](evidence/terrain_field.md), [inspection vehicle model](evidence/drive_vehicle.md), [chase camera](evidence/chase_camera.md), [driving commands](evidence/drive_commands.md), [car data tuning and bench](evidence/car_tuning.md), [native traffic](evidence/native_traffic.md), [engine sound](evidence/vehicle_sound.md), [sound mixer](evidence/vehicle_sound_mixer.md), [synthetic road sound](evidence/native_road_sound.md), [audio output](evidence/wasapi_output.md) |
| Controllers | [SDL3 transport](evidence/sdl_gamepads.md), [bindings](evidence/controller_bindings.md), [mod gamepad bridge](input_gamepad_proxy.md) |
| Interface | [VMF execution](evidence/vmf_execution.md), [menu registry](evidence/vmf_menu_registry.md), [global commands](evidence/vmf_fscommand_global.md), [GetURL host bridge](evidence/vmf_host_url.md), [native driving HUD](evidence/native_hud_client.md), [HUD values](evidence/hud_gauges.md), [VMF shapes and fonts](evidence/vmf_shapes.md), [VMF static scene](evidence/vmf_static_scene.md) |
| Launcher | [Launcher window](evidence/launcher_window.md) |
| Observations | [performance panel](evidence/perf_panel.md), [steering wheel setup](evidence/wheel_map.md), [Observation mod](mod-observation.md), [loading probe](evidence/loading_probe.md), [guarded streaming recovery](evidence/stream_fix.md), [frame profile](evidence/frame_profile.md), [Present timing diagnostics](frametime_recording.md), [crash and hang diagnostics](evidence/crash_hang_diagnostics.md), [save-path witness](evidence/save_path_witness.md), [Shell-free save deletion](evidence/shell_delete_without_shell.md) |
| Dependencies | [Versions and notices](dependencies.md) |

Evidence distinguishes the official PC executable, secondary references and
captured runtime windows. A byte match does not establish routine execution,
transitive behavior or a playable subsystem. Component tests and verified game
sessions remain separate milestones.
