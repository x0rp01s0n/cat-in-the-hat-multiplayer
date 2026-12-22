cmake_minimum_required(VERSION 3.20)
project(cith_recomp LANGUAGES C CXX)

set(CITH_TOOLKIT_DIR "${XBOXRECOMP_DIR}" CACHE PATH "Recomp toolkit source checkout")
set(CITH_PAL_TITLE "${CITH_XBOX_TITLE}" CACHE PATH "Optional generated PAL/NTSC title source")
set(CITH_TARGET "xbox-pal" CACHE STRING "Guest binary edition: xbox-pal or xbox-ntsc")
option(CITH_BUILD_RUNTIME_ONLY "Build copyright-free runtime libraries + standalone installer without game code" OFF)

# Resolve build version string (e.g. v0.1.0-<short-git-hash>)
if(NOT DEFINED CITH_VERSION_STRING OR CITH_VERSION_STRING STREQUAL "")
    find_package(Git QUIET)
    set(_cith_git_hash "")
    if(GIT_FOUND)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            OUTPUT_VARIABLE _cith_git_hash
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
    endif()
    if(_cith_git_hash)
        set(CITH_VERSION_STRING "v0.1.0-${_cith_git_hash}" CACHE STRING "Build version string")
    else()
        set(CITH_VERSION_STRING "v0.1.0" CACHE STRING "Build version string")
    endif()
endif()
add_compile_definitions(CITH_VERSION_STRING="${CITH_VERSION_STRING}")

include(CTest)
if(BUILD_TESTING)
    add_executable(cith-recomp-portal-test portal_hook.c tests/portal_hook_test.c)
    target_compile_features(cith-recomp-portal-test PRIVATE c_std_11)
    target_include_directories(cith-recomp-portal-test PRIVATE
        . "${CITH_TOOLKIT_DIR}/src/hle" "${CITH_TOOLKIT_DIR}/src")
    add_test(NAME cith-recomp-portal COMMAND cith-recomp-portal-test)

    add_executable(cith-recomp-menu-prompts-test menu_prompts.c tests/menu_prompts_test.c)
    target_compile_features(cith-recomp-menu-prompts-test PRIVATE c_std_11)
    target_include_directories(cith-recomp-menu-prompts-test PRIVATE
        . "${CMAKE_CURRENT_SOURCE_DIR}/targets" "${CITH_TOOLKIT_DIR}/src" "${CITH_TOOLKIT_DIR}/src/hle" "${CITH_TOOLKIT_DIR}/src/input")
    add_test(NAME cith-recomp-menu-prompts COMMAND cith-recomp-menu-prompts-test)

    add_executable(cith-recomp-storage-art-test storage_art.c tests/storage_art_test.c)
    target_compile_features(cith-recomp-storage-art-test PRIVATE c_std_11)
    target_include_directories(cith-recomp-storage-art-test PRIVATE
        . "${CMAKE_CURRENT_SOURCE_DIR}/targets" "${CITH_TOOLKIT_DIR}/src" "${CITH_TOOLKIT_DIR}/src/hle")
    add_test(NAME cith-recomp-storage-art COMMAND cith-recomp-storage-art-test)

    add_executable(cith-recomp-title-press-any-test title_press_any.c tests/title_press_any_test.c)
    target_compile_features(cith-recomp-title-press-any-test PRIVATE c_std_11)
    target_include_directories(cith-recomp-title-press-any-test PRIVATE
        . "${CMAKE_CURRENT_SOURCE_DIR}/targets" "${CITH_TOOLKIT_DIR}/src" "${CITH_TOOLKIT_DIR}/src/hle" "${CITH_TOOLKIT_DIR}/src/input")
    add_test(NAME cith-recomp-title-press-any COMMAND cith-recomp-title-press-any-test)

    add_executable(cith-recomp-widescreen-test widescreen.c tests/widescreen_test.c)
    target_compile_features(cith-recomp-widescreen-test PRIVATE c_std_11)
    target_include_directories(cith-recomp-widescreen-test PRIVATE
        . "${CMAKE_CURRENT_SOURCE_DIR}/targets" "${CITH_TOOLKIT_DIR}/src" "${CITH_TOOLKIT_DIR}/src/hle")
    add_test(NAME cith-recomp-widescreen COMMAND cith-recomp-widescreen-test)

    add_executable(cith-recomp-language-config-test tests/recomp_language_config_test.c
        "${CITH_TOOLKIT_DIR}/src/config/recomp_config.c")
    target_compile_features(cith-recomp-language-config-test PRIVATE c_std_11)
    target_include_directories(cith-recomp-language-config-test PRIVATE "${CITH_TOOLKIT_DIR}/src/config")
    add_test(NAME cith-recomp-language-config COMMAND cith-recomp-language-config-test
        "${CMAKE_CURRENT_BINARY_DIR}/language-config-test.conf")

    add_executable(cith-recomp-xdvdfs-test xdvdfs_c.c disc_detect.c tests/xdvdfs_c_test.c)
    target_compile_features(cith-recomp-xdvdfs-test PRIVATE c_std_11)
    target_include_directories(cith-recomp-xdvdfs-test PRIVATE .)
    add_test(NAME cith-recomp-xdvdfs COMMAND cith-recomp-xdvdfs-test
        "${CMAKE_CURRENT_BINARY_DIR}/xdvdfs-test")

    add_executable(cith-recomp-disc-detect-test disc_detect.c xdvdfs_c.c tests/disc_detect_test.c)
    target_compile_features(cith-recomp-disc-detect-test PRIVATE c_std_11)
    target_include_directories(cith-recomp-disc-detect-test PRIVATE .)
    add_test(NAME cith-recomp-disc-detect COMMAND cith-recomp-disc-detect-test
        "${CMAKE_CURRENT_BINARY_DIR}/disc-detect-test")

    add_executable(cith-recomp-shared-menu-core-test
        shared/cith_locales.c shared/cith_menu_core.c tests/shared_menu_core_test.c)
    target_compile_features(cith-recomp-shared-menu-core-test PRIVATE c_std_11)
    target_include_directories(cith-recomp-shared-menu-core-test PRIVATE .)
    if(UNIX)
        target_link_libraries(cith-recomp-shared-menu-core-test PRIVATE m)
    endif()
    add_test(NAME cith-recomp-shared-menu-core COMMAND cith-recomp-shared-menu-core-test)

    if(NOT WIN32)
        add_executable(cith-recomp-menu-input-test menu_input.c tests/menu_input_test.c)
        target_compile_features(cith-recomp-menu-input-test PRIVATE c_std_11)
        target_include_directories(cith-recomp-menu-input-test PRIVATE
            . "${CMAKE_CURRENT_SOURCE_DIR}/targets" "${CITH_TOOLKIT_DIR}/src" "${CITH_TOOLKIT_DIR}/src/hle" "${CITH_TOOLKIT_DIR}/src/input")
        add_test(NAME cith-recomp-menu-input COMMAND cith-recomp-menu-input-test)
    endif()
endif()

if(CITH_PAL_TITLE)
    set(_cith_icon_dir "${CMAKE_CURRENT_SOURCE_DIR}/..")
    set(CITH_APP_ICON_ICO "${_cith_icon_dir}/cathat.ico" CACHE FILEPATH "Local Windows application icon")
    set(CITH_APP_ICON_PNG "${_cith_icon_dir}/cathut.png" CACHE FILEPATH "Local Linux and macOS application icon")

    set(XBOXRECOMP_DIR "${CITH_TOOLKIT_DIR}" CACHE PATH "Toolkit path for the upstream title template" FORCE)
    set(XBOXRECOMP_SDL_RENDER ON)
    add_compile_definitions(RECOMP_APP_PROFILE="org.cith.Recomp" RECOMP_APP_TITLE_ID=0x56550028u)
    if(WIN32)
        # g_cpu is plain POD zero-initialized TLS accessed millions of times per
        # frame across all lifted recomp_00*.c units. Without /GA and disabling
        # dynamic C++ TLS on-demand init guards, Windows compilers emit a
        # _tls_index + __tls_guard + __dyn_tls_on_demand_init check around every
        # single Xbox register read/write (~4x code bloat and L1i thrashing).
        include(CheckCCompilerFlag)
        if(MSVC)
            add_compile_options(/Zc:threadSafeInit-)
            if(CMAKE_C_COMPILER_ID MATCHES "Clang")
                add_compile_options(/clang:-fno-ms-tls-guards)
            else()
                check_c_compiler_flag("/Zc:tlsGuards-" CITH_HAS_ZC_TLS_GUARDS)
                if(CITH_HAS_ZC_TLS_GUARDS)
                    add_compile_options(/Zc:tlsGuards-)
                endif()
            endif()
        else()
            check_c_compiler_flag("-fno-ms-tls-guards" CITH_HAS_FNO_MS_TLS_GUARDS)
            if(CITH_HAS_FNO_MS_TLS_GUARDS)
                add_compile_options(-fno-ms-tls-guards)
            endif()
        endif()
    endif()
    add_subdirectory("${CITH_PAL_TITLE}" title)
    include(cmake/windows_title_icon.cmake)
    set(_cith_quiet_log_h "${CMAKE_CURRENT_SOURCE_DIR}/quiet_log.h")
    if(MSVC)
        set(_cith_quiet_flag "/FI${_cith_quiet_log_h}")
    else()
        set(_cith_quiet_flag "-include" "${_cith_quiet_log_h}")
    endif()
    foreach(_cith_tk_target
        xbox_kernel xbox_hle xbox_d3d8 xbox_apu xbox_nv2a xbox_config
        xbox_video xbox_input xbox_dsound xbox_host xbox_usb xbox_net platform)
        if(TARGET ${_cith_tk_target})
            target_compile_options(${_cith_tk_target} PRIVATE
                $<$<COMPILE_LANGUAGE:C>:${_cith_quiet_flag}>)
        endif()
    endforeach()
    if(EXISTS "${CITH_PAL_TITLE}/src/main.c")
        if(MSVC)
            set_source_files_properties("${CITH_PAL_TITLE}/src/main.c"
                PROPERTIES COMPILE_OPTIONS "/FI${_cith_quiet_log_h}")
        else()
            set_source_files_properties("${CITH_PAL_TITLE}/src/main.c"
                PROPERTIES COMPILE_OPTIONS "-include;${_cith_quiet_log_h}")
        endif()
    endif()
    if(TARGET xbox_host)
        target_compile_definitions(xbox_host PRIVATE XBOXRECOMP_TITLE_APP_ID="org.cith.Recomp")
    endif()
    # PAL static geometry, skinned characters and the particle program each
    # write clip position from a different projection matrix.
    recomp_title_widescreen(HOR_PLUS REGISTER 96 54 102 CENTRE_2D)
    target_sources(cat-eu_recomp PRIVATE
        portal_hook.c menu_input.c menu_prompts.c display_menu.c language.c
        storage_art.c title_press_any.c widescreen.c xact_perf.c
        xdvdfs_c.c disc_detect.c first_run_setup.c)
    target_include_directories(cat-eu_recomp PRIVATE
        . "${CMAKE_CURRENT_SOURCE_DIR}/targets"
        "${CITH_TOOLKIT_DIR}/src/hle" "${CITH_TOOLKIT_DIR}/src/input" "${CITH_TOOLKIT_DIR}/src/config"
        "${CITH_TOOLKIT_DIR}/src/platform")
    if(CITH_TARGET STREQUAL "xbox-ntsc")
        target_compile_definitions(cat-eu_recomp PRIVATE CITH_TARGET_XBOX_NTSC)
    endif()
    if(WIN32)
        target_link_libraries(cat-eu_recomp PRIVATE ole32 shell32 uuid d3dcompiler)
    endif()
    # Integrated Co-op multiplayer is unconditionally embedded in every build.
    if(TRUE)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        set(_coop_dir "${CMAKE_CURRENT_SOURCE_DIR}/../coop")
        set(_coop_gen_dir "${CMAKE_CURRENT_BINARY_DIR}/coop-gen")
        set(_coop_material_inc "${_coop_gen_dir}/pal-player-material.inc")
        add_custom_command(
            OUTPUT "${_coop_material_inc}"
            COMMAND "${Python3_EXECUTABLE}" "${_coop_dir}/coop_manifest.py" --material-inc "${_coop_material_inc}"
            DEPENDS "${_coop_dir}/pal-player-material.hlsl" "${_coop_dir}/coop_manifest.py"
            COMMENT "Generating Co-op player material HLSL header"
            VERBATIM
        )
        add_custom_target(cith_coop_material DEPENDS "${_coop_material_inc}")
        add_dependencies(cat-eu_recomp cith_coop_material)
        set(_coop_sources
            pal-coop-hle.c pal-store.c pal-net.c
            pal-coopnet-stream.c pal-online-ui.c
            coopnet/coopnet_socket.c coopnet/coopnet_proto.c coopnet/coopnet_client.c
            coopnet/coopnet_discovery.c coopnet/coopnet_ed25519.c coopnet/coopnet_dht.c
            pal-session.c pal-campaign.c pal-house-route.c pal-latejoin.c pal-pickup-trace.c pal-magic-stock.c
            pal-magic-sync.c pal-menu.c pal-nickname.c pal-lobby.c pal-join-address.c pal-join-view.c
            pal-player.c pal-player-stock.c pal-avatar-fade.c
            pal-player-tint.c pal-gpu-tint.c pal-profile-preview.c pal-box.c pal-checkpoint.c
            pal-key.c
            pal-platform-trace.c pal-crumble.c pal-rider.c pal-switch.c pal-hazard.c
            pal-enemy-trace.c pal-enemy-pose.c pal-enemy-stock.c pal-enemy-projectile.c
            pal-enemy-lifecycle.c pal-enemy-lifecycle-stock.c pal-enemy-capture.c
            pal-enemy-capture-stock.c pal-goo.c pal-goo-stock.c pal-finish.c
            pal-damage-trace.c pal-bonus-stock.c pal-pause-nickname.c pal-bonus-chase.c pal-bonus-sync.c
            pal-bonus-session.c pal-team.c pal-team-stock.c pal-team-shell.c pal-spectator-hint.c
            pal-boss.c pal-boss-supply.c pal-dialogue.c
            pal-sprite.c pal-world-text.c pal-bubble-visual.c pal-bubble-visual-stock.c pal-object-qa.c pal-object-qa-core.c
        )
        list(TRANSFORM _coop_sources PREPEND "${_coop_dir}/")
        target_sources(cat-eu_recomp PRIVATE ${_coop_sources} "${_coop_material_inc}")
        target_include_directories(cat-eu_recomp PRIVATE
            "${_coop_gen_dir}"
            "${_coop_dir}"
            "${CITH_TOOLKIT_DIR}/src"
            "${CITH_TOOLKIT_DIR}/src/d3d"
            "${CITH_TOOLKIT_DIR}/templates/runtime")
        target_compile_definitions(cat-eu_recomp PRIVATE
            CITH_COOP_DIRECT_HOOKS
            CITH_PAL_NATIVE_NET
            CITH_UPSTREAM_PAUSE_MENU
            CITH_UPSTREAM_PAUSE_CONFIRM)
        if(WIN32)
            target_link_libraries(cat-eu_recomp PRIVATE ws2_32 winhttp)
        endif()
        if(UNIX AND NOT APPLE)
            target_compile_definitions(cat-eu_recomp PRIVATE _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE)
        endif()
        if(MSVC)
            target_compile_definitions(cat-eu_recomp PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        target_compile_features(cat-eu_recomp PRIVATE c_std_11)
    endif()
    if(UNIX AND NOT APPLE AND NOT XBOXRECOMP_VULKAN)
        target_compile_definitions(cat-eu_recomp PRIVATE CITH_NO_LANGUAGE_SCREEN)
    endif()
    set_target_properties(cat-eu_recomp PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/bin>")
    if(UNIX AND EXISTS "${CITH_APP_ICON_PNG}" AND NOT IS_DIRECTORY "${CITH_APP_ICON_PNG}")
        configure_file("${CITH_APP_ICON_PNG}" "${CMAKE_BINARY_DIR}/bin/cathut.png" COPYONLY)
    endif()
    if(APPLE)
        configure_file(input_bindings.json "${CMAKE_BINARY_DIR}/bin/input_bindings.json" COPYONLY)
    endif()

    if(BUILD_TESTING AND NOT WIN32 AND TARGET SDL3::SDL3)
        add_executable(cith-recomp-sdl-submix-test tests/check_sdl_submix_lifetime.c)
        target_compile_features(cith-recomp-sdl-submix-test PRIVATE c_std_11)
        target_link_libraries(cith-recomp-sdl-submix-test PRIVATE xbox_hle SDL3::SDL3)
        add_test(NAME cith-recomp-sdl-submix COMMAND cith-recomp-sdl-submix-test)
        set_tests_properties(cith-recomp-sdl-submix PROPERTIES ENVIRONMENT
            "SDL_AUDIO_DRIVER=dummy;RECOMP_MUTE=0;RECOMP_AUDIO_GAIN=1;RECOMP_AUDIO_CAPTURE=${CMAKE_CURRENT_BINARY_DIR}/submix-test.wav"
            TIMEOUT 10)
    endif()
elseif(CITH_BUILD_RUNTIME_ONLY)
    # Copyright-free build: precompiles ONLY xboxrecomp runtime + SDL3 + cith-recomp
    # + coop into static libraries, plus the standalone cith-installer GUI.
    set(XBOXRECOMP_DIR "${CITH_TOOLKIT_DIR}" CACHE PATH "Toolkit path" FORCE)
    set(XBOXRECOMP_SDL_RENDER ON)
    add_compile_definitions(
        WIN32_LEAN_AND_MEAN NOMINMAX
        RECOMP_APP_PROFILE="org.cith.Recomp"
        RECOMP_APP_TITLE_ID=0x56550028u
    )
    if(WIN32)
        include(CheckCCompilerFlag)
        if(MSVC)
            add_compile_options(/Zc:threadSafeInit-)
            if(CMAKE_C_COMPILER_ID MATCHES "Clang")
                add_compile_options(/clang:-fno-ms-tls-guards)
            endif()
        else()
            check_c_compiler_flag("-fno-ms-tls-guards" CITH_HAS_FNO_MS_TLS_GUARDS)
            if(CITH_HAS_FNO_MS_TLS_GUARDS)
                add_compile_options(-fno-ms-tls-guards)
            endif()
        endif()
    endif()

    add_subdirectory("${CITH_TOOLKIT_DIR}" xboxrecomp)

    set(_cith_quiet_log_h "${CMAKE_CURRENT_SOURCE_DIR}/quiet_log.h")
    if(MSVC)
        set(_cith_quiet_flag "/FI${_cith_quiet_log_h}")
    else()
        set(_cith_quiet_flag "-include" "${_cith_quiet_log_h}")
    endif()
    foreach(_cith_tk_target
        xbox_kernel xbox_hle xbox_d3d8 xbox_apu xbox_nv2a xbox_config
        xbox_video xbox_input xbox_dsound xbox_host xbox_usb xbox_net platform)
        if(TARGET ${_cith_tk_target})
            target_compile_options(${_cith_tk_target} PRIVATE
                $<$<COMPILE_LANGUAGE:C>:${_cith_quiet_flag}>)
        endif()
    endforeach()
    if(TARGET xbox_host)
        target_compile_definitions(xbox_host PRIVATE XBOXRECOMP_TITLE_APP_ID="org.cith.Recomp")
    endif()
    recomp_title_widescreen(HOR_PLUS REGISTER 96 54 102 CENTRE_2D)

    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(_coop_dir "${CMAKE_CURRENT_SOURCE_DIR}/../coop")
    set(_coop_gen_dir "${CMAKE_CURRENT_BINARY_DIR}/coop-gen")
    set(_coop_material_inc "${_coop_gen_dir}/pal-player-material.inc")
    add_custom_command(
        OUTPUT "${_coop_material_inc}"
        COMMAND "${Python3_EXECUTABLE}" "${_coop_dir}/coop_manifest.py" --material-inc "${_coop_material_inc}"
        DEPENDS "${_coop_dir}/pal-player-material.hlsl" "${_coop_dir}/coop_manifest.py"
        COMMENT "Generating Co-op player material HLSL header"
        VERBATIM
    )
    add_custom_target(cith_coop_material DEPENDS "${_coop_material_inc}")

    set(_coop_sources
        pal-coop-hle.c pal-store.c pal-net.c
            pal-coopnet-stream.c pal-online-ui.c
            coopnet/coopnet_socket.c coopnet/coopnet_proto.c coopnet/coopnet_client.c
            coopnet/coopnet_discovery.c coopnet/coopnet_ed25519.c coopnet/coopnet_dht.c
        pal-session.c pal-campaign.c pal-house-route.c pal-latejoin.c pal-pickup-trace.c pal-magic-stock.c
        pal-magic-sync.c pal-menu.c pal-nickname.c pal-lobby.c pal-join-address.c pal-join-view.c
        pal-player.c pal-player-stock.c pal-avatar-fade.c
        pal-player-tint.c pal-gpu-tint.c pal-profile-preview.c pal-box.c pal-checkpoint.c
        pal-key.c
        pal-platform-trace.c pal-crumble.c pal-rider.c pal-switch.c pal-hazard.c
        pal-enemy-trace.c pal-enemy-pose.c pal-enemy-stock.c pal-enemy-projectile.c
        pal-enemy-lifecycle.c pal-enemy-lifecycle-stock.c pal-enemy-capture.c
        pal-enemy-capture-stock.c pal-goo.c pal-goo-stock.c pal-finish.c
        pal-damage-trace.c pal-bonus-stock.c pal-pause-nickname.c pal-bonus-chase.c pal-bonus-sync.c
        pal-bonus-session.c pal-team.c pal-team-stock.c pal-team-shell.c pal-spectator-hint.c
        pal-boss.c pal-boss-supply.c pal-dialogue.c
        pal-sprite.c pal-world-text.c pal-bubble-visual.c pal-bubble-visual-stock.c pal-object-qa.c pal-object-qa-core.c
    )
    list(TRANSFORM _coop_sources PREPEND "${_coop_dir}/")

    set(_cith_runtime_sources
        portal_hook.c menu_input.c menu_prompts.c display_menu.c language.c
        storage_art.c title_press_any.c widescreen.c xact_perf.c
        xdvdfs_c.c disc_detect.c first_run_setup.c
        ${_coop_sources} "${_coop_material_inc}"
    )
    foreach(_rt_pair "cith_runtime;xbox-pal" "cith_runtime_ntsc;xbox-ntsc")
        list(GET _rt_pair 0 _rt_name)
        list(GET _rt_pair 1 _rt_edition)
        add_library(${_rt_name} STATIC ${_cith_runtime_sources})
        add_dependencies(${_rt_name} cith_coop_material)
        target_include_directories(${_rt_name} PRIVATE
            . "${CMAKE_CURRENT_SOURCE_DIR}/targets" "${_coop_gen_dir}" "${_coop_dir}"
            "${CITH_TOOLKIT_DIR}/include"
            "${CITH_TOOLKIT_DIR}/src"
            "${CITH_TOOLKIT_DIR}/src/hle"
            "${CITH_TOOLKIT_DIR}/src/d3d"
            "${CITH_TOOLKIT_DIR}/src/input"
            "${CITH_TOOLKIT_DIR}/src/config"
            "${CITH_TOOLKIT_DIR}/src/platform"
            "${CITH_TOOLKIT_DIR}/templates/runtime"
        )
        target_link_libraries(${_rt_name} PUBLIC xboxrecomp)
        target_compile_definitions(${_rt_name} PRIVATE
            CITH_COOP_DIRECT_HOOKS
            CITH_PAL_NATIVE_NET
            CITH_UPSTREAM_PAUSE_MENU
            CITH_UPSTREAM_PAUSE_CONFIRM
        )
        if(_rt_edition STREQUAL "xbox-ntsc")
            target_compile_definitions(${_rt_name} PRIVATE CITH_TARGET_XBOX_NTSC)
        endif()
        if(UNIX AND NOT APPLE)
            target_compile_definitions(${_rt_name} PRIVATE _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE)
        endif()
        if(MSVC)
            target_compile_definitions(${_rt_name} PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        target_compile_features(${_rt_name} PRIVATE c_std_11)
    endforeach()

    add_executable(cith-installer installer_main.c xdvdfs_c.c iso9660_c.c disc_detect.c)
    target_compile_features(cith-installer PRIVATE c_std_11)
    target_include_directories(cith-installer PRIVATE .)
    target_link_libraries(cith-installer PRIVATE SDL3::SDL3)
    if(WIN32)
        set_target_properties(cith-installer PROPERTIES WIN32_EXECUTABLE ON)
        target_link_libraries(cith-installer PRIVATE ole32 shell32 uuid)
    elseif(UNIX AND NOT APPLE)
        target_compile_definitions(cith-installer PRIVATE _POSIX_C_SOURCE=200809L)
    endif()
    set_target_properties(cith-installer PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/bin>")
endif()
