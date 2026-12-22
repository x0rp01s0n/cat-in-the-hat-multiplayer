cmake_minimum_required(VERSION 3.20)
project(cith_ps2 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT DEFINED CITH_VERSION_STRING OR CITH_VERSION_STRING STREQUAL "")
    execute_process(
        COMMAND git rev-parse --short HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE _cith_git_hash
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _cith_git_rc
    )
    if(_cith_git_rc EQUAL 0 AND NOT _cith_git_hash STREQUAL "")
        set(CITH_VERSION_STRING "v0.1.0-${_cith_git_hash}" CACHE STRING "Build version string")
    else()
        set(CITH_VERSION_STRING "v0.1.0" CACHE STRING "Build version string")
    endif()
endif()
add_compile_definitions(CITH_VERSION_STRING="${CITH_VERSION_STRING}")

set(PS2RECOMP_SRC_DIR "" CACHE PATH "Path to PS2Recomp source tree")
set(PS2RECOMP_BUILD_DIR "" CACHE PATH "Path to PS2Recomp build tree")
set(CITH_PS2_RECOMP_DIR "" CACHE PATH "Path to ps2_recomp generated C++ directory")
set(CITH_PS2_GEN_DIR "" CACHE PATH "Path to ps2_snr1.py generated headers directory")
set(CITH_PS2_FRONTEND_RECOMP_DIR "" CACHE PATH "Optional path to recompiled FRONTEND.REL C++ directory")
set(CITH_PS2_HUB_RECOMP_DIR "" CACHE PATH "Optional path to recompiled HUB.REL C++ directory")
set(CITH_PS2_TEST_RECOMP_DIR "" CACHE PATH "Optional path to recompiled TEST.REL C++ directory")
set(CITH_PS2_LEVEL_RECOMP_DIR "" CACHE PATH "Optional path to recompiled LEVEL.REL C++ directory")
set(CITH_PS2_DEFAULT_ELF "" CACHE STRING "Optional default guest ELF path")

if(NOT PS2RECOMP_SRC_DIR OR NOT PS2RECOMP_BUILD_DIR OR NOT CITH_PS2_RECOMP_DIR)
    message(FATAL_ERROR "Must set PS2RECOMP_SRC_DIR, PS2RECOMP_BUILD_DIR, and CITH_PS2_RECOMP_DIR")
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED libavformat libavcodec libswresample libswscale libavutil)
find_package(OpenGL REQUIRED)
find_package(Threads REQUIRED)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

set(CITH_COOP_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/coop-gen")
set(CITH_COOP_GLSL_MATERIAL_INC "${CITH_COOP_GEN_DIR}/pal-player-material-glsl.inc")
add_custom_command(
    OUTPUT "${CITH_COOP_GLSL_MATERIAL_INC}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CITH_COOP_GEN_DIR}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../../coop/coop_manifest.py"
            --glsl-material-inc "${CITH_COOP_GLSL_MATERIAL_INC}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/../../coop/coop_manifest.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../coop/pal-player-material.hlsl"
    COMMENT "Generating GLSL 3.30 procedural Cat coat shader from coop/pal-player-material.hlsl"
    VERBATIM
)
add_custom_target(cith_ps2_coop_glsl DEPENDS "${CITH_COOP_GLSL_MATERIAL_INC}")

file(GLOB RECOMP_CPP_FILES CONFIGURE_DEPENDS "${CITH_PS2_RECOMP_DIR}/*.cpp")
if(NOT RECOMP_CPP_FILES)
    message(FATAL_ERROR "No generated .cpp files found in ${CITH_PS2_RECOMP_DIR}")
endif()

set(CITH_PS2_GUEST_OPT "-O2" CACHE STRING "Optimization flag for recompiled guest C++")

add_library(cith_ps2_guest STATIC ${RECOMP_CPP_FILES})
set_target_properties(cith_ps2_guest PROPERTIES
    UNITY_BUILD ON
    UNITY_BUILD_BATCH_SIZE 24
)
target_include_directories(cith_ps2_guest PUBLIC
    "${CITH_PS2_RECOMP_DIR}"
    "${PS2RECOMP_SRC_DIR}/ps2xRuntime/include"
    "${PS2RECOMP_SRC_DIR}/ps2xRuntime/src/lib/Kernel"
    "${PS2RECOMP_SRC_DIR}/ps2xIOP/include"
)
target_compile_options(cith_ps2_guest PRIVATE ${CITH_PS2_GUEST_OPT} -msse4.1 -Wno-unused-variable -Wno-unused-label)
target_precompile_headers(cith_ps2_guest PRIVATE
    "${PS2RECOMP_SRC_DIR}/ps2xRuntime/include/ps2_runtime_macros.h"
    "${PS2RECOMP_SRC_DIR}/ps2xRuntime/include/ps2_runtime.h"
    "${CITH_PS2_RECOMP_DIR}/ps2_recompiled_functions.h"
    "${CITH_PS2_RECOMP_DIR}/ps2_recompiled_stubs.h"
    "${PS2RECOMP_SRC_DIR}/ps2xRuntime/include/ps2_syscalls.h"
    "${PS2RECOMP_SRC_DIR}/ps2xRuntime/include/ps2_stubs.h"
)

set(CITH_OVERLAY_LIBS "")
if(CITH_PS2_FRONTEND_RECOMP_DIR AND EXISTS "${CITH_PS2_FRONTEND_RECOMP_DIR}/register_functions.cpp")
    file(GLOB FRONTEND_CPP_FILES CONFIGURE_DEPENDS "${CITH_PS2_FRONTEND_RECOMP_DIR}/*.cpp")
    add_library(cith_ps2_overlay_frontend STATIC ${FRONTEND_CPP_FILES})
    set_target_properties(cith_ps2_overlay_frontend PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 32)
    target_include_directories(cith_ps2_overlay_frontend PRIVATE
        "${CITH_PS2_FRONTEND_RECOMP_DIR}"
        "${PS2RECOMP_SRC_DIR}/ps2xRuntime/include"
        "${PS2RECOMP_SRC_DIR}/ps2xRuntime/src/lib/Kernel"
        "${PS2RECOMP_SRC_DIR}/ps2xIOP/include"
    )
    target_compile_options(cith_ps2_overlay_frontend PRIVATE ${CITH_PS2_GUEST_OPT} -msse4.1 -Wno-unused-variable -Wno-unused-label)
    list(APPEND CITH_OVERLAY_LIBS cith_ps2_overlay_frontend)
endif()

if(CITH_PS2_HUB_RECOMP_DIR AND EXISTS "${CITH_PS2_HUB_RECOMP_DIR}/register_functions.cpp")
    file(GLOB HUB_CPP_FILES CONFIGURE_DEPENDS "${CITH_PS2_HUB_RECOMP_DIR}/*.cpp")
    add_library(cith_ps2_overlay_hub STATIC ${HUB_CPP_FILES})
    set_target_properties(cith_ps2_overlay_hub PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 32)
    target_include_directories(cith_ps2_overlay_hub PRIVATE
        "${CITH_PS2_HUB_RECOMP_DIR}"
        "${PS2RECOMP_SRC_DIR}/ps2xRuntime/include"
        "${PS2RECOMP_SRC_DIR}/ps2xRuntime/src/lib/Kernel"
        "${PS2RECOMP_SRC_DIR}/ps2xIOP/include"
    )
    target_compile_options(cith_ps2_overlay_hub PRIVATE ${CITH_PS2_GUEST_OPT} -msse4.1 -Wno-unused-variable -Wno-unused-label)
    list(APPEND CITH_OVERLAY_LIBS cith_ps2_overlay_hub)
endif()

if(CITH_PS2_TEST_RECOMP_DIR AND EXISTS "${CITH_PS2_TEST_RECOMP_DIR}/register_functions.cpp")
    file(GLOB TEST_CPP_FILES CONFIGURE_DEPENDS "${CITH_PS2_TEST_RECOMP_DIR}/*.cpp")
    add_library(cith_ps2_overlay_test STATIC ${TEST_CPP_FILES})
    set_target_properties(cith_ps2_overlay_test PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 32)
    target_include_directories(cith_ps2_overlay_test PRIVATE
        "${CITH_PS2_TEST_RECOMP_DIR}"
        "${PS2RECOMP_SRC_DIR}/ps2xRuntime/include"
        "${PS2RECOMP_SRC_DIR}/ps2xRuntime/src/lib/Kernel"
        "${PS2RECOMP_SRC_DIR}/ps2xIOP/include"
    )
    target_compile_options(cith_ps2_overlay_test PRIVATE ${CITH_PS2_GUEST_OPT} -msse4.1 -Wno-unused-variable -Wno-unused-label)
    list(APPEND CITH_OVERLAY_LIBS cith_ps2_overlay_test)
    set(CITH_PS2_HAS_LEVEL_OVERLAYS 1)
endif()

if(CITH_PS2_LEVEL_RECOMP_DIR AND EXISTS "${CITH_PS2_LEVEL_RECOMP_DIR}/register_functions.cpp")
    file(GLOB LEVEL_CPP_FILES CONFIGURE_DEPENDS "${CITH_PS2_LEVEL_RECOMP_DIR}/*.cpp")
    add_library(cith_ps2_overlay_level STATIC ${LEVEL_CPP_FILES})
    set_target_properties(cith_ps2_overlay_level PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 32)
    target_include_directories(cith_ps2_overlay_level PRIVATE
        "${CITH_PS2_LEVEL_RECOMP_DIR}"
        "${PS2RECOMP_SRC_DIR}/ps2xRuntime/include"
        "${PS2RECOMP_SRC_DIR}/ps2xRuntime/src/lib/Kernel"
        "${PS2RECOMP_SRC_DIR}/ps2xIOP/include"
    )
    target_compile_options(cith_ps2_overlay_level PRIVATE ${CITH_PS2_GUEST_OPT} -msse4.1 -Wno-unused-variable -Wno-unused-label)
    list(APPEND CITH_OVERLAY_LIBS cith_ps2_overlay_level)
endif()

set(CITH_PS2_SOURCES
    cith_ps2_main.cpp
    cith_ps2_overrides.cpp
    cith_ps2_gl_gs.cpp
    cith_ps2_coop.cpp
    cith_ps2_stock_sync.cpp
    cith_ps2_object_qa.cpp
    cith_ps2_fmv.cpp
    cith_settings.cpp
    ../shared/cith_locales.c
    ../shared/cith_menu_core.c
    ../../coop/pal-store.c
    ../../coop/pal-net.c
    ../../coop/pal-coopnet-stream.c
    ../../coop/pal-online-ui.c
    ../../coop/coopnet/coopnet_socket.c
    ../../coop/coopnet/coopnet_proto.c
    ../../coop/coopnet/coopnet_client.c
    ../../coop/coopnet/coopnet_discovery.c
    ../../coop/coopnet/coopnet_ed25519.c
    ../../coop/coopnet/coopnet_dht.c
    ../../coop/pal-lobby.c
    ../../coop/pal-player.c
    ../../coop/pal-player-tint.c
    ../../coop/pal-world-text.c
    ../../coop/pal-join-view.c
    ../../coop/pal-nickname.c
    ../../coop/pal-join-address.c
    ../../coop/pal-avatar-fade.c
    ../../coop/pal-house-route.c
    ../../coop/pal-bubble-visual.c
    ../../coop/pal-crumble.c
    ../../coop/pal-bonus-session.c
    ../../coop/pal-campaign.c
    ../../coop/pal-magic-sync.c
    ../../coop/pal-checkpoint.c
    ../../coop/pal-team.c
    ../../coop/pal-enemy-lifecycle.c
    ../../coop/pal-enemy-capture.c
    ../../coop/pal-goo.c
    ../../coop/pal-box.c
    ../../coop/pal-key.c
    ../../coop/pal-switch.c
    ../../coop/pal-finish.c
    ../../coop/pal-dialogue.c
    ../../coop/pal-rider.c
    ../../coop/pal-platform-trace.c
    ../../coop/pal-hazard.c
    ../../coop/pal-enemy-pose.c
    ../../coop/pal-enemy-stock.c
    ../../coop/pal-enemy-projectile.c
    ../../coop/pal-bonus-sync.c
    ../../coop/pal-bonus-chase.c
    ../../coop/pal-boss.c
    ../../coop/pal-boss-supply.c
    ../../coop/pal-object-qa-core.c
)
set_source_files_properties(cith_ps2_gl_gs.cpp PROPERTIES
    COMPILE_OPTIONS "-O3;-mavx2;-mfma"
)
if(CITH_PS2_GEN_DIR AND EXISTS "${CITH_PS2_GEN_DIR}/cith_ps2_vu1_aot.cpp")
    list(APPEND CITH_PS2_SOURCES "${CITH_PS2_GEN_DIR}/cith_ps2_vu1_aot.cpp")
    set_source_files_properties("${CITH_PS2_GEN_DIR}/cith_ps2_vu1_aot.cpp" PROPERTIES
        COMPILE_OPTIONS "-O3;-mavx2;-mfma;-Wno-unused-label;-Wno-unused-variable"
    )
    set(CITH_PS2_HAS_VU1_AOT 1)
endif()

add_executable(cith-ps2 ${CITH_PS2_SOURCES})
add_dependencies(cith-ps2 cith_ps2_coop_glsl)
target_compile_definitions(cith-ps2 PRIVATE CITH_PAL_NATIVE_NET=1 CITH_TARGET_PS2=1)
if(CITH_PS2_HAS_VU1_AOT)
    target_compile_definitions(cith-ps2 PRIVATE CITH_PS2_HAS_VU1_AOT=1)
endif()
if(CITH_OVERLAY_LIBS)
    target_compile_definitions(cith-ps2 PRIVATE CITH_PS2_HAS_OVERLAYS=1)
endif()
if(CITH_PS2_HAS_LEVEL_OVERLAYS)
    target_compile_definitions(cith-ps2 PRIVATE CITH_PS2_HAS_LEVEL_OVERLAYS=1)
endif()
target_include_directories(cith-ps2 PRIVATE
    "${CITH_COOP_GEN_DIR}"
    "${CITH_PS2_GEN_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/.."
    "${CMAKE_CURRENT_SOURCE_DIR}/../../coop"
    "${CITH_PS2_RECOMP_DIR}"
    "${PS2RECOMP_SRC_DIR}/ps2xRuntime/include"
    "${PS2RECOMP_SRC_DIR}/ps2xRuntime/src/lib/Kernel"
    "${PS2RECOMP_SRC_DIR}/ps2xIOP/include"
    "${PS2RECOMP_BUILD_DIR}/_deps/raylib-src/src"
    "${PS2RECOMP_BUILD_DIR}/_deps/raylib-src/src/external/glfw/include"
    ${FFMPEG_INCLUDE_DIRS}
)
if(CITH_PS2_DEFAULT_ELF)
    target_compile_definitions(cith-ps2 PRIVATE CITH_PS2_DEFAULT_ELF="${CITH_PS2_DEFAULT_ELF}")
endif()
target_compile_options(cith-ps2 PRIVATE -O2 -msse4.1)

# Link --whole-archive on cith_ps2_guest so register_functions.cpp static ctor is kept.
target_link_libraries(cith-ps2 PRIVATE
    -Wl,--whole-archive cith_ps2_guest -Wl,--no-whole-archive
    ${CITH_OVERLAY_LIBS}
    "${PS2RECOMP_BUILD_DIR}/ps2xRuntime/libps2_runtime.a"
    "${PS2RECOMP_BUILD_DIR}/ps2xIOP/libps2_iop.a"
    "${PS2RECOMP_BUILD_DIR}/_deps/raylib-build/raylib/libraylib.a"
    ${FFMPEG_LIBRARIES}
    OpenGL::GL
    OpenGL::GLX
    OpenGL::GLU
    Threads::Threads
    dl
    m
    rt
)
if(WIN32)
    target_link_libraries(cith-ps2 PRIVATE ws2_32 winhttp)
endif()
target_link_options(cith-ps2 PRIVATE -flto=auto)
