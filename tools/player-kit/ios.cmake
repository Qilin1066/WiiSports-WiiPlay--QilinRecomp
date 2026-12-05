# The iOS kit's CMake side (iPadOS and iOS; tools/player-kit/package-ios-kit.sh
# lays the kit out), as Toy Commander's: included from CMakeLists.txt when
# CMAKE_SYSTEM_NAME is iOS, for a device (CMAKE_OSX_SYSROOT=iphoneos) or the
# Simulator (iphonesimulator), arm64 only.

# MoltenVK's static library for the SDK being built for, from its release
# (MoltenVK.xcframework's ios-arm64 or ios-arm64_x86_64-simulator folder):
# merged into the kit's archive, so the app needs no framework of its own.
set(QILIN_MOLTENVK_STATIC "" CACHE FILEPATH "MoltenVK's libMoltenVK.a for this SDK (its release's static MoltenVK.xcframework)")

# The iOS kit for the three games (called by qilin_player_kit in kit.cmake
# with the kit's name, the lifted code's flags, the games, each game's own
# library and the libraries they share): the shared part in one static
# archive, lib/lib<name>_ios_kit.a (the runtime, the host layer, SDL3, Dear
# ImGui, volk, MoltenVK), each game's own as lib/lib<game>_ios.a, and
# build-flags.txt, which the Mac launcher compiles the player's lifted code
# with (xcrun --sdk iphoneos clang++). The launcher merges the game's own
# archive into the lifted code's (build-flags.txt's game_lib), and the
# kit's Xcode project (tools/player-kit/ios) links that with the shared one.
function(qilin_player_kit_ios name lifted_text games game_libraries)
    set(kit_libraries ${ARGN})
    if(NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
        message(FATAL_ERROR "the iOS kit is arm64 only: configure it with -DCMAKE_OSX_ARCHITECTURES=arm64")
    endif()
    if(NOT QILIN_MOLTENVK_STATIC OR NOT EXISTS "${QILIN_MOLTENVK_STATIC}")
        message(FATAL_ERROR "the iOS kit needs MoltenVK's static library: -DQILIN_MOLTENVK_STATIC=<MoltenVK.xcframework/.../libMoltenVK.a>")
    endif()
    # The device's SDK or the Simulator's: the lifted code's target.
    if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
        set(target "arm64-apple-ios${CMAKE_OSX_DEPLOYMENT_TARGET}-simulator")
        set(sdk iphonesimulator)
    else()
        set(target "arm64-apple-ios${CMAKE_OSX_DEPLOYMENT_TARGET}")
        set(sdk iphoneos)
    endif()
    # Apple's libtool merges archives (Apple's ar has no MRI scripts), as for macOS.
    find_program(QILIN_APPLE_LIBTOOL NAMES libtool PATHS /usr/bin NO_DEFAULT_PATH REQUIRED)
    set(kit_dir "${CMAKE_BINARY_DIR}/ios-kit")
    set(ios_archive "${kit_dir}/lib/lib${name}_ios_kit.a")
    set(inputs)
    foreach(library IN LISTS kit_libraries)
        list(APPEND inputs "$<TARGET_FILE:${library}>")
    endforeach()
    set(outputs "${ios_archive}")
    set(copies)
    foreach(game library IN ZIP_LISTS games game_libraries)
        list(APPEND outputs "${kit_dir}/lib/lib${game}_ios.a")
        list(APPEND copies COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:${library}>" "${kit_dir}/lib/lib${game}_ios.a")
    endforeach()
    add_custom_command(OUTPUT ${outputs}
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${kit_dir}/lib"
        COMMAND "${CMAKE_COMMAND}" -E rm -f "${ios_archive}"
        COMMAND "${QILIN_APPLE_LIBTOOL}" -static -no_warning_for_no_symbols -o "${ios_archive}" ${inputs} "${QILIN_MOLTENVK_STATIC}"
        ${copies}
        DEPENDS ${kit_libraries} ${game_libraries} "${QILIN_MOLTENVK_STATIC}"
        COMMENT "Merging the iOS kit's libraries (${sdk})" VERBATIM)
    add_custom_target(${name}_ios_kit ALL DEPENDS ${outputs})
    # Read by the Mac launcher: `name = value` lines, $kit the ios-kit folder.
    # The player's lifted code is compiled with these (xcrun --sdk <sdk>
    # clang++) and archived with the game's own library (game_lib, $game the
    # game's name) into one static library, which the Xcode project links with
    # the shared one (kit_lib; QILIN_LIFTED_LIB, QILIN_KIT_LIB). No native
    # line: the code is built for every arm64 iPad and iPhone the iOS version runs on.
    file(WRITE "${kit_dir}/build-flags.txt"
        "# Written by CMake for the iOS kit (QILIN_PLAYER_KIT, CMAKE_SYSTEM_NAME=iOS): ${sdk}, arm64, the three games.\n"
        "sdk = ${sdk}\n"
        "cxxflags = -target ${target} -O2 -DNDEBUG -std=c++23 -w ${lifted_text} -I$kit/include\n"
        "kit_lib = lib/lib${name}_ios_kit.a\n"
        "game_lib = lib/lib$game_ios.a\n")
endfunction()
