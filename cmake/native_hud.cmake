# Native driving HUD of the x64 client: one library per circuit,
# each with its test and its note docs/evidence/<module>.md. The D3D12
# overlay is declared with the other device targets in tests/render.
add_library(tdur_vmf_shapes STATIC src/assets/vmf_shapes.cpp)
target_include_directories(tdur_vmf_shapes PUBLIC include)
target_link_libraries(tdur_vmf_shapes PUBLIC tdur_assets)
tdur_compile_options(tdur_vmf_shapes)

add_library(tdur_hud_gauges STATIC src/ui/hud_gauges.cpp)
target_link_libraries(tdur_hud_gauges PUBLIC tdur_vmf_static_scene)
target_include_directories(tdur_hud_gauges PUBLIC include)
tdur_compile_options(tdur_hud_gauges)

add_library(tdur_vmf_static_scene STATIC src/ui/vmf_static_scene.cpp)
target_link_libraries(tdur_vmf_static_scene PUBLIC
    tdur_vmf_shapes tdur_vmf_display_data tdur_vmf_transform)
tdur_compile_options(tdur_vmf_static_scene)

if(BUILD_TESTING)
    add_executable(vmf_shapes_test tests/vmf_shapes_test.cpp)
    target_link_libraries(vmf_shapes_test PRIVATE tdur_vmf_shapes)
    tdur_compile_options(vmf_shapes_test)
    add_test(NAME vmf_shapes_definitions COMMAND vmf_shapes_test)
    set_tests_properties(vmf_shapes_definitions PROPERTIES TIMEOUT 20)

    add_executable(hud_gauges_test tests/hud_gauges_test.cpp)
    target_link_libraries(hud_gauges_test PRIVATE tdur_hud_gauges)
    tdur_compile_options(hud_gauges_test)
    add_test(NAME hud_gauges_mnghud COMMAND hud_gauges_test)
    set_tests_properties(hud_gauges_mnghud PROPERTIES TIMEOUT 20)

    add_executable(vmf_static_scene_test tests/vmf_static_scene_test.cpp)
    target_link_libraries(vmf_static_scene_test PRIVATE tdur_vmf_static_scene)
    tdur_compile_options(vmf_static_scene_test)
    add_test(NAME vmf_static_scene_frames COMMAND vmf_static_scene_test)
    set_tests_properties(vmf_static_scene_frames PROPERTIES TIMEOUT 20)
endif()

# Read-only inspector: decodes the visual definitions of every PC film of
# FrontEnd/<res> and prints the HUD layout of a car (no file written).
add_executable(tdur_inspect_hud src/hud_inspector_main.cpp)
target_link_libraries(tdur_inspect_hud PRIVATE
    tdur_vmf_static_scene tdur_hud_gauges tdur_assets)
tdur_compile_options(tdur_inspect_hud)
