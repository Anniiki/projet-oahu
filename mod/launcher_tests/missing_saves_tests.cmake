# Missing save folder: launcher option for a player without any save yet. Included
# from launcher/CMakeLists.txt, so relative paths start in mod/launcher.
add_test(NAME observation_launcher_missing_saves
    COMMAND "${Python3_EXECUTABLE}" -I -B
        "${CMAKE_CURRENT_SOURCE_DIR}/../launcher_tests/run_missing_saves_fixture.py"
        --launcher "$<TARGET_FILE:tdur_observe_launch>"
        --witness "$<TARGET_FILE:tdur_launch_witness>"
        --dll "$<TARGET_FILE:tdur_observation_proxy>"
        --work-root "${CMAKE_BINARY_DIR}/missing-saves-fixture")
set_tests_properties(observation_launcher_missing_saves PROPERTIES
    TIMEOUT 120 RUN_SERIAL TRUE)
