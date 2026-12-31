# The player kit's CMake side: one download for the three games
# (tools/player-kit has the packaging scripts). Included from CMakeLists.txt's
# player kit section, then called once:
#
#   include(tools/player-kit/kit.cmake)
#   qilin_player_kit(NAME wii GAMES wiisports wiiplay wiisportsresort IDS RSPE01 RHAE01 RZTE01
#                    GAME_LIBRARIES rp_game_wiisports rp_game_wiiplay rp_game_wiisportsresort
#                    LIBRARIES rp_runtime qilin_rt qilin_dol qilin_host qilin_imgui qilin_volk SDL3-static)
#
# The games share everything but a small library each (its selector,
# rp/games/select.cpp), so the download carries the shared part once:
#   <NAME>_kit             kit/lib/lib<NAME>_kit.a, LIBRARIES merged into one
#                          archive, and each game's own kit/lib/lib<game>.a
#                          (its GAME_LIBRARIES entry); iOS: <NAME>_ios_kit;
#                          Android: <NAME>_android_kit (android.cmake)
#   <game>_kit_link_check  each game's program linked from them with stand-ins
#                          for the lifted code
#   install component kit: kit/qilin, kit/lib/lib<NAME>_kit.a, kit/lib/lib<game>.a,
#                          kit/build-flags.txt, kit/plans/<ID>[_<rev>].tsv (data/*/plan.tsv),
#                          kit/include/qilin/rt/*.hpp (and kit/lib/icon.o on Windows)
# build-flags.txt is one for the three games: its `libs` names the game's own
# archive as lib$game.a, which the launcher fills in for each game
# (tools/player-kit/launcher/ADOPTING.md, several games in one download).
# Windows: cross-compiled on Linux with llvm-mingw (package.sh). Linux: built
# with the zig the download bundles, so the archive's libc++ is the one the
# player's compiles link with (package-linux.sh). macOS: universal, with
# Apple's clang (package-macos.sh, macos.cmake). iOS: ios.cmake.

# What the lifted code is compiled with, in build-flags.txt: as the games'
# own executables (CMake's Release flags, and -ffp-contract=off).
if(NOT DEFINED QILIN_LIFTED_OPTIONS)
    set(QILIN_LIFTED_OPTIONS -ffp-contract=off)
endif()

function(qilin_player_kit)
    cmake_parse_arguments(PARSE_ARGV 0 kit "" "NAME" "GAMES;IDS;GAME_LIBRARIES;LIBRARIES")
    set(name "${kit_NAME}")
    list(LENGTH kit_GAMES count)
    list(LENGTH kit_IDS ids)
    list(LENGTH kit_GAME_LIBRARIES game_libraries)
    if(NOT name OR count EQUAL 0 OR NOT count EQUAL ids OR NOT count EQUAL game_libraries)
        message(FATAL_ERROR "qilin_player_kit needs NAME, and GAMES, IDS and GAME_LIBRARIES of the same length")
    endif()
    string(JOIN " " lifted_text ${QILIN_LIFTED_OPTIONS})
    if(ANDROID)
        qilin_player_kit_android("${name}" "${kit_GAMES}" "${kit_GAME_LIBRARIES}" ${kit_LIBRARIES})
        return()  # the Android kit has no recompiler, plans or install: package-android.py lays it out
    elseif(QILIN_IOS)
        qilin_player_kit_ios("${name}" "${lifted_text}" "${kit_GAMES}" "${kit_GAME_LIBRARIES}" ${kit_LIBRARIES})
        return()  # the iOS kit has no recompiler, plans or install: package-ios-kit.sh lays it out
    elseif(APPLE)
        qilin_player_kit_macos("${name}" "${lifted_text}" "${kit_GAMES}" "${kit_GAME_LIBRARIES}" ${kit_LIBRARIES})
    else()
        set(kit_dir "${CMAKE_BINARY_DIR}/kit")
        set(kit_archive "${kit_dir}/lib/lib${name}_kit.a")
        set(mri "CREATE ${kit_archive}\n")
        foreach(library IN LISTS kit_LIBRARIES)
            string(APPEND mri "ADDLIB $<TARGET_FILE:${library}>\n")
        endforeach()
        string(APPEND mri "SAVE\nEND\n")
        file(GENERATE OUTPUT "${kit_dir}/${name}_kit.mri" CONTENT "${mri}")
        add_custom_command(OUTPUT "${kit_archive}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${kit_dir}/lib"
            COMMAND "${CMAKE_COMMAND}" "-DAR=${CMAKE_AR}" "-DMRI=${kit_dir}/${name}_kit.mri" "-DOUT=${kit_archive}"
                    -P "${CMAKE_SOURCE_DIR}/tools/player-kit/merge.cmake"
            DEPENDS ${kit_LIBRARIES} "${kit_dir}/${name}_kit.mri"
            COMMENT "Merging the player kit's libraries" VERBATIM)
        add_custom_target(${name}_kit ALL DEPENDS "${kit_archive}")
        add_dependencies(${name}_kit ${kit_GAME_LIBRARIES})
        if(WIN32)
            # The system libraries SDL3 and the runtime need (MinGW names).
            # Lifted calls nest as deeply as the guest's: a 16 MB main stack,
            # as MSVC's /STACK.
            set(kit_system_libraries -lm -lkernel32 -luser32 -lgdi32 -lwinmm -limm32 -lole32 -loleaut32 -lversion -luuid -ladvapi32
                -lsetupapi -lshell32 -ldinput8 -lwinspool -lcomdlg32)
            set(kit_ldflags "-static -O2 -Wl,--stack,16777216")
            set(kit_icon " $kit/lib/icon.o")
            set(kit_native "")  # the launcher's default, -march=native (FMA for the Wii's fused multiply-adds)
        elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # SDL3 loads X11, Wayland, the sound servers and Vulkan at run
            # time: the game links only glibc's own libraries (and zig's libc++).
            # Lifted calls nest deeply: the main thread's stack is the
            # system's (8 MB by default).
            set(kit_system_libraries -lm -ldl -lpthread -lrt)
            set(kit_ldflags "-O2")
            # -g0: zig c++ writes debug information of its own accord. It took 27 to 35 % of a compile's
            # time and made its object 7 to 14 times as large (measured on lifted code, zig 0.17.1).
            string(PREPEND lifted_text "-g0 ")
            set(kit_icon "")
            # For the player's processor: x86-64's -march. ARM64 stays portable, as the packaged runtime is: a
            # processor can be known by a name whose instructions (SVE) its firmware or kernel doesn't offer, and
            # the game then ends with "illegal instruction". zig also builds C++ support libraries as it links, so
            # the link is told the same (MetropolisStreetRacer--QilinRecomp#4).
            if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
                set(kit_native "native = -mcpu=generic\n")
                string(APPEND kit_ldflags " -mcpu=generic")
            else()
                set(kit_native "native = -march=native\n")
            endif()
            # The system the game is compiled for, named: the C library this kit was built on, not the player's. Left
            # out, zig looks at the player's system (/usr/bin/env, its libc, /usr/include) at each call, and the game
            # asks for that C library's newest parts: it then stops starting where another one is in place (a Flatpak's
            # or Steam's container, Bazzite and Silverblue gone back to an earlier image).
            if(CMAKE_CXX_COMPILER MATCHES "zig")
                execute_process(COMMAND getconf GNU_LIBC_VERSION OUTPUT_VARIABLE kit_glibc ERROR_QUIET)
                if(NOT kit_glibc MATCHES "^glibc ([0-9]+\\.[0-9]+)")
                    message(FATAL_ERROR "getconf names no glibc version (${kit_glibc}): the player kit's compiler needs it")
                endif()
                string(REPLACE arm64 aarch64 kit_target "-target ${CMAKE_SYSTEM_PROCESSOR}-linux-gnu.${CMAKE_MATCH_1}")
                string(PREPEND lifted_text "${kit_target} ")
                string(PREPEND kit_ldflags "${kit_target} ")
            endif()
        else()
            message(FATAL_ERROR "no player kit for ${CMAKE_SYSTEM_NAME} yet")
        endif()
        string(JOIN " " kit_system_text ${kit_system_libraries})
        # Read by the launcher (tools/player-kit/launcher/build.cpp): `name = value`
        # lines, $kit the kit's folder, $game the game's name (wiisports...).
        file(WRITE "${kit_dir}/build-flags.txt"
            "# Written by CMake for the player kit (QILIN_PLAYER_KIT): the three games.\n"
            "cxxflags = -O2 -DNDEBUG -std=c++23 -w ${lifted_text} -I$kit/include\n"
            "${kit_native}"
            "ldflags = ${kit_ldflags}\n"
            "libs = $kit/lib/lib$game.a $kit/lib/lib${name}_kit.a${kit_icon} ${kit_system_text}\n")
        # Each game linked with stand-ins for the lifted code: the kit is complete.
        foreach(game library IN ZIP_LISTS kit_GAMES kit_GAME_LIBRARIES)
            add_executable(${game}_kit_link_check ${CMAKE_SOURCE_DIR}/tools/player-kit/link_check.cpp)
            target_include_directories(${game}_kit_link_check PRIVATE ${CMAKE_SOURCE_DIR}/runtime/include)
            target_link_libraries(${game}_kit_link_check PRIVATE "$<TARGET_FILE:${library}>" "${kit_archive}" ${kit_system_libraries})
            add_dependencies(${game}_kit_link_check ${name}_kit)
        endforeach()
        if(WIN32)
            # The game's icon (the launcher's), linked into it on the player's PC.
            add_dependencies(${name}_kit qilin_game_icon)
            install(FILES $<TARGET_OBJECTS:qilin_game_icon> DESTINATION kit/lib RENAME icon.o COMPONENT kit)
        endif()
        install(TARGETS qilin RUNTIME DESTINATION kit COMPONENT kit)
        install(FILES "${kit_archive}" DESTINATION kit/lib COMPONENT kit)
        install(FILES "${kit_dir}/build-flags.txt" DESTINATION kit COMPONENT kit)
        foreach(game library IN ZIP_LISTS kit_GAMES kit_GAME_LIBRARIES)
            install(FILES "$<TARGET_FILE:${library}>" DESTINATION kit/lib RENAME "lib${game}.a" COMPONENT kit)
        endforeach()
    endif()
    # Each build's library plan, named as its folder under data/: a supported build's by its disc ID
    # (RSPE01.tsv), another region's or revision's as <ID>_<revision> (RSPP01_00.tsv), for the games of
    # this kit (the disc ID's first three letters). The games' step.1, qilin lift --plans {kit}/plans,
    # takes main.dol's own; identify refuses a build that has none.
    file(GLOB kit_plans RELATIVE "${CMAKE_SOURCE_DIR}/data" CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/data/*/plan.tsv")
    foreach(plan IN LISTS kit_plans)
        get_filename_component(folder "${plan}" DIRECTORY)
        string(SUBSTRING "${folder}" 0 3 family)
        foreach(id IN LISTS kit_IDS)
            string(SUBSTRING "${id}" 0 3 id_family)
            if(family STREQUAL id_family)
                install(FILES "${CMAKE_SOURCE_DIR}/data/${plan}" DESTINATION kit/plans RENAME "${folder}.tsv" COMPONENT kit)
                break()
            endif()
        endforeach()
    endforeach()
    include(${CMAKE_SOURCE_DIR}/tools/player-kit/kit-headers.cmake)
    qilin_install_kit_headers(kit)
endfunction()
