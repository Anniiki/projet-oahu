# Launcher of Projet Oahu and its signed updates.
# x64 only. Shipped programs and their tests use the static C++ runtime, so
# that nothing has to be installed on a player's machine.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(TDUR_LAUNCHER_VERSION "0.1.3" CACHE STRING
    "Version of the launcher package (MAJOR.MINOR.PATCH)")

set(tdur_launcher_core_sources
    basics.cpp
    car_names.cpp
    command_line.cpp
    envelope.cpp
    game_folder.cpp
    install_root.cpp
    install_state.cpp
    json.cpp
    manifest.cpp
    options.cpp
    game_log.cpp
    play_history.cpp
    test_report.cpp
    player.cpp
    shader_preparation.cpp
    presence_session.cpp
    system_preferences.cpp
    uninstall.cpp
    updater.cpp
    url_policy.cpp
    win_crypto.cpp
    win_files.cpp
    win_http.cpp
    "${PROJECT_SOURCE_DIR}/src/input/wheel_map.cpp") # for the test report

# The launcher reads car names from the running game's banks.
# Rebuild the required sources
# of tdur_assets and tdur_database_resources that this needs, built here with
# the launcher's static runtime.
add_library(tdur_launcher_game_data STATIC
    "${PROJECT_SOURCE_DIR}/src/assets/bank_archive.cpp"
    "${PROJECT_SOURCE_DIR}/src/assets/database.cpp"
    "${PROJECT_SOURCE_DIR}/src/crypto/xtea_words.cpp"
    "${PROJECT_SOURCE_DIR}/src/game/database_resource_key.cpp"
    "${PROJECT_SOURCE_DIR}/src/game/installation.cpp")
target_include_directories(tdur_launcher_game_data PUBLIC
    "${PROJECT_SOURCE_DIR}/include")
target_compile_definitions(tdur_launcher_game_data PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(tdur_launcher_game_data PUBLIC bcrypt)
tdur_compile_options(tdur_launcher_game_data)

# The same cache source as the offline tool, with the player static CRT.
add_library(tdur_launcher_shaders STATIC
    "${PROJECT_SOURCE_DIR}/src/render/d3d9sm2/sm2_program.cpp"
    "${PROJECT_SOURCE_DIR}/src/render/d3d9sm2/sm2_hlsl.cpp"
    "${PROJECT_SOURCE_DIR}/src/render/d3d9sm2/dxc_compiler.cpp"
    "${PROJECT_SOURCE_DIR}/src/render/d3d9sm2/cache.cpp")
target_include_directories(tdur_launcher_shaders PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_definitions(tdur_launcher_shaders PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
tdur_compile_options(tdur_launcher_shaders)

function(tdur_launcher_library name)
    add_library(${name} STATIC ${tdur_launcher_core_sources})
    target_include_directories(${name} PUBLIC "${PROJECT_SOURCE_DIR}/include")
    target_compile_definitions(${name} PUBLIC
        WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 UNICODE _UNICODE)
    target_link_libraries(${name} PUBLIC bcrypt winhttp shell32 advapi32 ole32
        uuid runtimeobject tdur_presence tdur_launcher_game_data tdur_launcher_shaders)
    tdur_compile_options(${name})
endfunction()

tdur_launcher_library(tdur_launcher_core)

# Public Discord application ID. Set it to none to disable presence.
set(TDUR_DISCORD_APPLICATION_ID_RELEASE "" CACHE STRING
    "Discord application of the published launcher (empty: the project's)")
set(tdur_discord_release "1576840632679399574")
foreach(build release)
    string(TOUPPER "${build}" upper)
    set(setting "${TDUR_DISCORD_APPLICATION_ID_${upper}}")
    if(setting STREQUAL "none")
        set(tdur_discord_${build} "")
    elseif(NOT setting STREQUAL "")
        string(LENGTH "${setting}" length)
        if(NOT setting MATCHES "^[0-9]+$" OR length LESS 17 OR
           length GREATER 20)
            message(FATAL_ERROR "TDUR_DISCORD_APPLICATION_ID_${upper} must be "
                "a Discord application identifier (17 to 20 digits) or none")
        endif()
        set(tdur_discord_${build} "${setting}")
    endif()
endforeach()

# The launcher sends presence updates to Discord
# through a local pipe.
add_library(tdur_presence STATIC
    "${PROJECT_SOURCE_DIR}/src/presence/activity.cpp"
    "${PROJECT_SOURCE_DIR}/src/presence/discord_ipc.cpp")
target_include_directories(tdur_presence PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_definitions(tdur_presence PUBLIC
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 UNICODE _UNICODE)
tdur_compile_options(tdur_presence)

# The window: its model and its drawing (Direct2D, DirectWrite, XInput; WIC
# for the PNG previews of the tests). Options and the player mode are in the
# core, shared with the test variants.
set(tdur_launcher_window_sources ui_art.cpp ui_model.cpp ui_window.cpp
    wheel_page.cpp)
set(tdur_launcher_window_libraries d2d1 dwmapi dwrite xinput windowscodecs ole32
    tdur_launcher_wheel)

# The wheel's assistant and devices, with the launcher's static runtime.
add_library(tdur_launcher_wheel STATIC
    "${PROJECT_SOURCE_DIR}/src/input/wheel_assistant.cpp"
    "${PROJECT_SOURCE_DIR}/src/input/wheel_devices.cpp")
target_include_directories(tdur_launcher_wheel PUBLIC
    "${PROJECT_SOURCE_DIR}/include")
target_compile_definitions(tdur_launcher_wheel PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_link_libraries(tdur_launcher_wheel PUBLIC dxguid)
tdur_compile_options(tdur_launcher_wheel)

add_executable(tdur_launcher WIN32 launcher_main.cpp trusted_keys.cpp
    ${tdur_launcher_window_sources} launcher.manifest)
target_link_libraries(tdur_launcher PRIVATE tdur_launcher_core
    ${tdur_launcher_window_libraries})
target_compile_definitions(tdur_launcher PRIVATE
    TDUR_LAUNCHER_VERSION="${TDUR_LAUNCHER_VERSION}"
    TDUR_DISCORD_APPLICATION_ID="${tdur_discord_release}")
tdur_compile_options(tdur_launcher)

add_executable(tdur_bootstrap WIN32 bootstrap_main.cpp launcher.manifest)
set_target_properties(tdur_bootstrap PROPERTIES OUTPUT_NAME ProjetOahu)
target_link_libraries(tdur_bootstrap PRIVATE tdur_launcher_core)
tdur_compile_options(tdur_bootstrap)

# The DLLs imported by the shipped programs come from System32 only: a DLL
# dropped beside them is never loaded.
target_link_options(tdur_launcher PRIVATE /DEPENDENTLOADFLAG:0x800)
target_link_options(tdur_bootstrap PRIVATE /DEPENDENTLOADFLAG:0x800)

# Local signing utility. Do not ship with the launcher.
add_executable(tdur_release_sign release_sign_main.cpp)
target_link_libraries(tdur_release_sign PRIVATE tdur_launcher_core ncrypt)
tdur_compile_options(tdur_release_sign)

if(BUILD_TESTING)
    add_executable(launcher_core_test
        "${PROJECT_SOURCE_DIR}/tests/launcher/launcher_core_test.cpp"
        trusted_keys.cpp)
    target_link_libraries(launcher_core_test PRIVATE tdur_launcher_core)
    tdur_compile_options(launcher_core_test)
    add_test(NAME launcher_update_core COMMAND launcher_core_test)
    set_tests_properties(launcher_update_core PROPERTIES TIMEOUT 60)

    # Discord presence against a fake Discord on a pipe of the test's own.
    add_executable(presence_ipc_test
        "${PROJECT_SOURCE_DIR}/tests/presence_ipc_test.cpp")
    target_link_libraries(presence_ipc_test PRIVATE tdur_presence)
    tdur_compile_options(presence_ipc_test)
    add_test(NAME presence_discord_ipc COMMAND presence_ipc_test)
    set_tests_properties(presence_discord_ipc PROPERTIES TIMEOUT 60)
    add_executable(presence_activity_test
        "${PROJECT_SOURCE_DIR}/tests/presence_activity_test.cpp")
    target_link_libraries(presence_activity_test PRIVATE tdur_presence)
    tdur_compile_options(presence_activity_test)
    add_test(NAME presence_activity COMMAND presence_activity_test)
    set_tests_properties(presence_activity PROPERTIES TIMEOUT 30)
    # The Discord status of a session: the state the mod
    # publishes, the game process checked, the trial's and the player's
    # records, the presence shown then cleared through a fake Discord of the
    # test's own pipe, never discord-ipc-*.
    add_executable(launcher_presence_session_test
        "${PROJECT_SOURCE_DIR}/tests/launcher/presence_session_test.cpp")
    target_link_libraries(launcher_presence_session_test PRIVATE
        tdur_launcher_core)
    tdur_compile_options(launcher_presence_session_test)
    add_test(NAME launcher_presence_session
        COMMAND launcher_presence_session_test)
    set_tests_properties(launcher_presence_session PROPERTIES TIMEOUT 60)
    # The commercial names of the cars, on synthetic tables.
    add_executable(launcher_car_names_test
        "${PROJECT_SOURCE_DIR}/tests/launcher/car_names_test.cpp")
    target_link_libraries(launcher_car_names_test PRIVATE tdur_launcher_core)
    tdur_compile_options(launcher_car_names_test)
    add_test(NAME launcher_car_names COMMAND launcher_car_names_test)
    set_tests_properties(launcher_car_names PROPERTIES TIMEOUT 30)

    # The playtester's report: what it holds and never holds.
    add_executable(launcher_test_report_test
        "${PROJECT_SOURCE_DIR}/tests/launcher/test_report_test.cpp")
    target_link_libraries(launcher_test_report_test PRIVATE tdur_launcher_core)
    tdur_compile_options(launcher_test_report_test)
    add_test(NAME launcher_test_report COMMAND launcher_test_report_test)
    set_tests_properties(launcher_test_report PROPERTIES TIMEOUT 30)

    # Options and window model, without a window.
    add_executable(launcher_ui_test
        "${PROJECT_SOURCE_DIR}/tests/launcher/launcher_ui_test.cpp"
        ui_model.cpp)
    target_link_libraries(launcher_ui_test PRIVATE tdur_launcher_core)
    tdur_compile_options(launcher_ui_test)
    add_test(NAME launcher_ui_model COMMAND launcher_ui_test)
    set_tests_properties(launcher_ui_model PROPERTIES TIMEOUT 60)

    # Every page of the window drawn into PNG files, without a window.
    add_executable(tdur_launcher_preview
        "${PROJECT_SOURCE_DIR}/tests/launcher/launcher_preview.cpp"
        ${tdur_launcher_window_sources})
    target_include_directories(tdur_launcher_preview PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(tdur_launcher_preview PRIVATE tdur_launcher_core
        ${tdur_launcher_window_libraries})
    tdur_compile_options(tdur_launcher_preview)
    add_test(NAME launcher_window_preview
        COMMAND tdur_launcher_preview
            --out "${CMAKE_BINARY_DIR}/launcher-window-preview")
    set_tests_properties(launcher_window_preview PROPERTIES TIMEOUT 120)
endif()
