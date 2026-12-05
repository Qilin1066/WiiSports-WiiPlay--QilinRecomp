# The player kit's CMake side for all three games (tools/player-kit has the
# packaging scripts). Included from CMakeLists.txt's player kit section, once,
# then called once per game:
#
#   include(tools/player-kit/kit.cmake)
#   qilin_player_kit(GAME wiisports PLAN data/RSPE01/plan.tsv
#                    LIBRARIES wiisports_kit_main qilin_rt qilin_dol qilin_host qilin_imgui qilin_volk SDL3-static)
#
# GAME is the executable's name (wiisports, wiiplay, wiisportsresort); LIBRARIES
# are the targets merged into the game's archive (its runtime first); PLAN is
# the game's library plan, installed as kit/plan.tsv. Per game it makes:
#   <game>_kit             the archive, kit/<game>/lib<game>_kit.a (iOS: <game>_ios_kit)
#   <game>_kit_link_check  the archive linked with stand-ins for the lifted code
#   install component <game>: kit/qilin, kit/lib/lib<game>_kit.a, kit/build-flags.txt,
#                          kit/plan.tsv, kit/include/qilin/rt/*.hpp (and kit/lib/icon.o on Windows)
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
    cmake_parse_arguments(PARSE_ARGV 0 kit "" "GAME;PLAN" "LIBRARIES")
    set(game "${kit_GAME}")
    string(JOIN " " lifted_text ${QILIN_LIFTED_OPTIONS})
    if(QILIN_IOS)
        qilin_player_kit_ios("${game}" "${lifted_text}" ${kit_LIBRARIES})
    elseif(APPLE)
        qilin_player_kit_macos("${game}" "${lifted_text}" ${kit_LIBRARIES})
    else()
        set(kit_dir "${CMAKE_BINARY_DIR}/kit/${game}")
        set(kit_archive "${kit_dir}/lib${game}_kit.a")
        set(mri "CREATE ${kit_archive}\n")
        foreach(library IN LISTS kit_LIBRARIES)
            string(APPEND mri "ADDLIB $<TARGET_FILE:${library}>\n")
        endforeach()
        string(APPEND mri "SAVE\nEND\n")
        file(GENERATE OUTPUT "${kit_dir}/${game}_kit.mri" CONTENT "${mri}")
        add_custom_command(OUTPUT "${kit_archive}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${kit_dir}"
            COMMAND "${CMAKE_COMMAND}" "-DAR=${CMAKE_AR}" "-DMRI=${kit_dir}/${game}_kit.mri" "-DOUT=${kit_archive}"
                    -P "${CMAKE_SOURCE_DIR}/tools/player-kit/merge.cmake"
            DEPENDS ${kit_LIBRARIES} "${kit_dir}/${game}_kit.mri"
            COMMENT "Merging ${game}'s player kit libraries" VERBATIM)
        add_custom_target(${game}_kit ALL DEPENDS "${kit_archive}")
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
            set(kit_icon "")
            # For the player's processor: x86-64's -march, ARM's -mcpu.
            if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
                set(kit_native "native = -mcpu=native\n")
            else()
                set(kit_native "native = -march=native\n")
            endif()
        else()
            message(FATAL_ERROR "no player kit for ${CMAKE_SYSTEM_NAME} yet")
        endif()
        string(JOIN " " kit_system_text ${kit_system_libraries})
        # Read by the launcher (tools/player-kit/launcher/build.cpp): `name = value`
        # lines, $kit the kit's folder.
        file(WRITE "${kit_dir}/build-flags.txt"
            "# Written by CMake for ${game}'s player kit (QILIN_PLAYER_KIT).\n"
            "cxxflags = -O2 -DNDEBUG -std=c++23 -w ${lifted_text} -I$kit/include\n"
            "${kit_native}"
            "ldflags = ${kit_ldflags}\n"
            "libs = $kit/lib/lib${game}_kit.a${kit_icon} ${kit_system_text}\n")
        # Linked with stand-ins for the lifted code: the kit is complete.
        add_executable(${game}_kit_link_check ${CMAKE_SOURCE_DIR}/tools/player-kit/link_check.cpp)
        target_include_directories(${game}_kit_link_check PRIVATE ${CMAKE_SOURCE_DIR}/runtime/include)
        target_link_libraries(${game}_kit_link_check PRIVATE "${kit_archive}" ${kit_system_libraries})
        add_dependencies(${game}_kit_link_check ${game}_kit)
        if(WIN32)
            # The game's icon (the launcher's), linked into it on the player's PC.
            add_dependencies(${game}_kit qilin_game_icon)
            install(FILES $<TARGET_OBJECTS:qilin_game_icon> DESTINATION kit/lib RENAME icon.o COMPONENT ${game})
        endif()
        install(TARGETS qilin RUNTIME DESTINATION kit COMPONENT ${game})
        install(FILES "${kit_archive}" DESTINATION kit/lib COMPONENT ${game})
        install(FILES "${kit_dir}/build-flags.txt" DESTINATION kit COMPONENT ${game})
    endif()
    install(FILES "${kit_PLAN}" DESTINATION kit COMPONENT ${game})
    file(GLOB kit_headers ${CMAKE_SOURCE_DIR}/runtime/include/qilin/rt/*.hpp)
    install(FILES ${kit_headers} DESTINATION kit/include/qilin/rt COMPONENT ${game})
endfunction()
