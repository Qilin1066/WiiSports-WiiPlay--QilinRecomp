# The Android kit's CMake side (arm64-v8a, the NDK's toolchain file), as Mario
# Kart: Double Dash!!'s: included from CMakeLists.txt when ANDROID is set,
# and called by qilin_player_kit (kit.cmake) with the kit's name, the games,
# each game's own library and the libraries they share. Android's runtime has
# no lifted code: the player's PC links the code it lifts from their own disc
# with it (android/build-apk.py, with the NDK through Gradle).
#   <name>_android_kit        android-kit/lib/lib<name>_android_kit.a, the shared
#                             libraries merged into one archive, and each game's
#                             own as android-kit/lib/lib<game>.a
#   <game>_android_link_check each game's library linked with stand-ins for the
#                             lifted code, as the app's libmain.so is
# package-android.py lays the kit out from these.
function(qilin_player_kit_android name games game_libraries)
    set(kit_libraries ${ARGN})
    set(kit_dir "${CMAKE_BINARY_DIR}/android-kit")
    set(archive "${kit_dir}/lib/lib${name}_android_kit.a")
    set(mri "CREATE \"${archive}\"\n")
    foreach(library IN LISTS kit_libraries)
        string(APPEND mri "ADDLIB \"$<TARGET_FILE:${library}>\"\n")
    endforeach()
    string(APPEND mri "SAVE\nEND\n")
    file(GENERATE OUTPUT "${kit_dir}/merge.mri" CONTENT "${mri}")
    set(outputs "${archive}")
    set(copies)
    foreach(game library IN ZIP_LISTS games game_libraries)
        list(APPEND outputs "${kit_dir}/lib/lib${game}.a")
        list(APPEND copies COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:${library}>" "${kit_dir}/lib/lib${game}.a")
    endforeach()
    add_custom_command(OUTPUT ${outputs}
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${kit_dir}/lib"
        COMMAND "${CMAKE_COMMAND}" "-DAR=${CMAKE_AR}" "-DMRI=${kit_dir}/merge.mri" "-DOUT=${archive}"
                -P "${CMAKE_SOURCE_DIR}/tools/player-kit/merge.cmake"
        ${copies}
        DEPENDS ${kit_libraries} ${game_libraries} "${kit_dir}/merge.mri"
        COMMENT "Merging the Android kit's libraries" VERBATIM)
    add_custom_target(${name}_android_kit DEPENDS ${outputs})
    # Whole archives keep SDL's JNI entry points and SDL_main: the Java
    # activity loads this one library (libmain.so), no separate SDL library.
    foreach(game IN LISTS games)
        add_library(${game}_android_link_check SHARED tools/player-kit/link_check.cpp)
        target_include_directories(${game}_android_link_check PRIVATE runtime/include)
        target_link_libraries(${game}_android_link_check PRIVATE "-Wl,--whole-archive" "${kit_dir}/lib/lib${game}.a" "${archive}"
                              "-Wl,--no-whole-archive" SDL3::SDL3-static)
        target_link_options(${game}_android_link_check PRIVATE -Wl,--no-undefined -Wl,-z,max-page-size=16384)
        add_dependencies(${game}_android_link_check ${name}_android_kit)
    endforeach()
endfunction()
