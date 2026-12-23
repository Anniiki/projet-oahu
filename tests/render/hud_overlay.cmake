# Native HUD overlay of the x64 client. Include after the mesh
# viewer targets in tests/render/CMakeLists.txt.
get_filename_component(TDUR_HUD_OVERLAY_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
add_library(tdur_d3d12_hud_overlay STATIC
    "${TDUR_HUD_OVERLAY_ROOT}/src/render/d3d12/hud_overlay.cpp")
target_link_libraries(tdur_d3d12_hud_overlay PUBLIC tdur_d3d12_mesh_viewer
    PRIVATE d3dcompiler)
target_compile_options(tdur_d3d12_hud_overlay PRIVATE
    /std:c++latest /W4 /WX /permissive- /utf-8 /EHsc)

add_executable(tdur_d3d12_hud_overlay_test "${CMAKE_CURRENT_LIST_DIR}/hud_overlay_test.cpp")
target_link_libraries(tdur_d3d12_hud_overlay_test PRIVATE tdur_d3d12_hud_overlay)
target_compile_options(tdur_d3d12_hud_overlay_test PRIVATE
    /std:c++latest /W4 /WX /permissive- /utf-8 /EHsc)
add_test(NAME d3d12_hud_overlay_hardware COMMAND tdur_d3d12_hud_overlay_test)
add_test(NAME d3d12_hud_overlay_warp COMMAND tdur_d3d12_hud_overlay_test --warp)
set_tests_properties(d3d12_hud_overlay_hardware d3d12_hud_overlay_warp
    PROPERTIES TIMEOUT 60)
