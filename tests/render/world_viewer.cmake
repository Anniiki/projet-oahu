# Native x64 zone client. Needs the root project's world modules;
# the standalone tests/render project does not build it.
if(TARGET tdur_world_zone AND TARGET tdur_world_spots)
    add_executable(tdur_view_world
        "${CMAKE_CURRENT_LIST_DIR}/../../src/world_viewer_main.cpp")
    target_compile_definitions(tdur_view_world PRIVATE UNICODE _UNICODE)
    target_link_libraries(tdur_view_world PRIVATE tdur_d3d12_mesh_viewer
        tdur_world_zone tdur_world_spots user32)
    target_compile_options(tdur_view_world PRIVATE
        /std:c++latest /W4 /WX /permissive- /utf-8 /EHsc)
endif()
# Native x64 driving client: the world zone driven with a gamepad
# through the SDL3 transport, on the fixed 90 Hz steps. Needs the SDL build.
# Traffic: road graph, population data and traffic cars.
if(TARGET tdur_world_zone AND TARGET tdur_world_spots AND
   TARGET tdur_drive_commands AND TARGET tdur_sdl_gamepads AND
   TARGET tdur_vehicle_sound_mixer AND TARGET tdur_wasapi_output)
    add_executable(tdur_drive_world
        "${CMAKE_CURRENT_LIST_DIR}/../../src/drive_world_main.cpp")
    target_compile_definitions(tdur_drive_world PRIVATE UNICODE _UNICODE)
    # Car data and engine sound.
    target_link_libraries(tdur_drive_world PRIVATE tdur_d3d12_mesh_viewer
        tdur_world_zone tdur_world_spots tdur_terrain_field
        tdur_fixed_step_pump tdur_chase_camera tdur_drive_vehicle
        tdur_car_physics_catalog tdur_car_tuning
        tdur_drive_commands tdur_sdl_gamepads tdur_vehicle_sound_mixer
        tdur_wave_adpcm tdur_wasapi_output tdur_traffic_flow
        tdur_traffic_config tdur_database_resources user32
        tdur_d3d12_hud_overlay tdur_vmf_static_scene tdur_hud_gauges)
    target_compile_options(tdur_drive_world PRIVATE
        /std:c++latest /W4 /WX /permissive- /utf-8 /EHsc)
    add_executable(scenery_warp_test scenery_warp_test.cpp)
    target_compile_definitions(scenery_warp_test PRIVATE UNICODE _UNICODE)
    target_link_libraries(scenery_warp_test PRIVATE tdur_d3d12_mesh_viewer
        tdur_world_zone tdur_terrain_field tdur_contacts tdur_fixed_step_pump
        tdur_d3d12_hud_overlay tdur_vmf_static_scene tdur_hud_gauges user32)
    target_compile_options(scenery_warp_test PRIVATE
        /std:c++latest /W4 /WX /permissive- /utf-8 /EHsc)
    add_test(NAME d3d12_scenery_warp COMMAND scenery_warp_test)
endif()
