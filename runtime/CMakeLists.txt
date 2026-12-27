# One program per game (SC4Recomp, SC5Recomp): the same runtime, compiled for each game's own
# recompiled code. game.h and the hooks look at GAME_SC4 / GAME_SC5.
set(SCC_RUNTIME_DIR ${CMAKE_CURRENT_SOURCE_DIR} CACHE INTERNAL "")
set(SCC_RUNTIME_BIN ${CMAKE_CURRENT_BINARY_DIR} CACHE INTERNAL "")

function(scc_add_game game)
string(TOUPPER ${game} G)          # SC4: the targets are SC4PPC, SC4Renderer and SC4Recomp
scc_generated_dir(${game} GEN)

# ---------------------------------------------------------------------------
# ${G}PPC: the recompiled game code (generated/ppc_<game>), compiled as one static lib.
# ---------------------------------------------------------------------------
file(GLOB SCC_PPC_SOURCES CONFIGURE_DEPENDS ${GEN}/ppc_recomp.*.cpp)
add_library(${G}PPC STATIC ${SCC_PPC_SOURCES} ${GEN}/ppc_func_mapping.cpp)

target_include_directories(${G}PPC PUBLIC
    ${GEN}
    ${XR_DIR}/thirdparty/simde
    ${SCC_RUNTIME_DIR}/include)

# Every generated file sees our hooks first (timebase, checked indirect calls).
set(SCC_HOOKS_HEADER ${SCC_RUNTIME_DIR}/include/scc_ppc_hooks.h)

if(MSVC) # clang-cl
    target_compile_options(${G}PPC PUBLIC /FI${SCC_HOOKS_HEADER} -msse4.1)
    # Always optimise the generated code: unoptimised it uses enormous stack frames.
    target_compile_options(${G}PPC PRIVATE /W0 /O2 /clang:-fno-strict-aliasing)
else()
    target_compile_options(${G}PPC PUBLIC "SHELL:-include \"${SCC_HOOKS_HEADER}\"" -msse4.1)
    target_compile_options(${G}PPC PRIVATE -w -O2 -fno-strict-aliasing)
endif()

# The 113k-line declarations header is included by all ~440 files.
target_precompile_headers(${G}PPC PRIVATE ${GEN}/ppc_recomp_shared.h)

# ---------------------------------------------------------------------------
# ${G}Recomp: the host program
# ---------------------------------------------------------------------------

file(GLOB_RECURSE SCC_RUNTIME_SOURCES CONFIGURE_DEPENDS
    ${SCC_RUNTIME_DIR}/src/*.cpp
    ${SCC_RUNTIME_DIR}/src/*.h)
file(GLOB_RECURSE SCC_KERNEL_SOURCES CONFIGURE_DEPENDS ${SCC_RUNTIME_DIR}/src/kernel/*.cpp)

# Logging stubs for every import not implemented under src/kernel.
set(SCC_STUBS_CPP ${SCC_RUNTIME_BIN}/import_stubs_${game}.cpp)
add_custom_command(
    OUTPUT ${SCC_STUBS_CPP}
    COMMAND Python3::Interpreter ${SCC_ROOT}/tools/gen_import_stubs.py
            ${GEN}/ppc_recomp_shared.h
            ${SCC_RUNTIME_DIR}/src/kernel
            ${SCC_STUBS_CPP}
    DEPENDS ${SCC_ROOT}/tools/gen_import_stubs.py ${GEN}/ppc_recomp_shared.h ${SCC_KERNEL_SOURCES}
    COMMENT "Generating import stubs")

# The renderer bridge is compiled with Xenia's settings (C++17, its include paths).
list(FILTER SCC_RUNTIME_SOURCES EXCLUDE REGEX "/src/(gpu/xenia_bridge|apu/xenia_apu_bridge)\\.cpp$")
if(SCC_RENDERER)
    add_library(${G}Renderer STATIC ${SCC_RUNTIME_DIR}/src/gpu/xenia_bridge.cpp
                            ${SCC_RUNTIME_DIR}/src/apu/xenia_apu_bridge.cpp)
    xe_target(${G}Renderer)
    target_include_directories(${G}Renderer PRIVATE ${SCC_RUNTIME_DIR}/src ${XE_TP}/stb ${SCC_VERSION_INCLUDE})
    target_link_libraries(${G}Renderer PUBLIC xe_gpu xe_apu)
    if(WIN32)
        target_link_libraries(${G}Renderer PUBLIC xe_gpu_d3d12 dxguid)
        target_compile_definitions(${G}Renderer PRIVATE SCC_HAVE_D3D12=1)
    endif()
else()
    add_library(${G}Renderer STATIC ${SCC_RUNTIME_DIR}/renderer_stub/renderer_stub.cpp
                            ${SCC_RUNTIME_DIR}/renderer_stub/apu_stub.cpp)
    target_include_directories(${G}Renderer PRIVATE ${SCC_RUNTIME_DIR}/src)
endif()

add_executable(${G}Recomp ${SCC_RUNTIME_SOURCES} ${SCC_STUBS_CPP})
# The F1 menu's pictures, inside the program (menu_art.cpp).
file(GLOB SCC_ART_FILES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/launcher/art/*.png
     ${CMAKE_SOURCE_DIR}/launcher/art_side/*.png)
set_source_files_properties(${SCC_RUNTIME_DIR}/src/menu_art.cpp PROPERTIES
                            COMPILE_DEFINITIONS "SCC_ART_DIR=\"${CMAKE_SOURCE_DIR}/launcher\"" OBJECT_DEPENDS "${SCC_ART_FILES}")
if(WIN32)
    # The game's icon (launcher/game.ico): the exe and its window (Xenia loads MAINICON).
    target_sources(${G}Recomp PRIVATE ${SCC_RUNTIME_DIR}/${game}recomp.rc)
    set_source_files_properties(${SCC_RUNTIME_DIR}/${game}recomp.rc PROPERTIES
                                OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/launcher/${game}.ico;${CMAKE_SOURCE_DIR}/launcher/versioninfo.rc;${CMAKE_BINARY_DIR}/generated_include/scc_version_rc.h")
endif()
# XenonUtils headers come via the XenonUtils link (after ${G}PPC, so the generated
# ppc_context.h wins over the template of the same name).
target_include_directories(${G}Recomp PRIVATE ${SCC_RUNTIME_DIR}/src ${XR_DIR}/thirdparty/TinySHA1 ${SCC_VERSION_INCLUDE})
target_link_libraries(${G}Recomp PRIVATE ${G}PPC ${G}Renderer XenonUtils Threads::Threads)

if(SCC_HAVE_SDL)
    target_link_libraries(${G}Recomp PRIVATE SDL2::SDL2-static)
    target_compile_definitions(${G}Recomp PRIVATE SCC_HAVE_SDL=1)
endif()

if(WIN32)
    target_compile_definitions(${G}Recomp PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    if(MINGW)
        target_link_libraries(${G}Recomp PRIVATE xinput1_4 winmm dxgi mfplat mfreadwrite mfuuid ole32)
        # Guest code recurses deeply; give the main thread a big stack too.
        # The map file lets tools/resolve_profile.py name profiled addresses.
        target_link_options(${G}Recomp PRIVATE -Wl,--stack,16777216 -Wl,-Map=$<TARGET_FILE_DIR:${G}Recomp>/${G}Recomp.map)
        # A windowed app (no console window); main() stays the entry point.
        target_link_options(${G}Recomp PRIVATE -Wl,--subsystem,windows)
        # Release builds drop the symbol/debug sections (the .map above keeps the names for
        # tools/resolve_profile.py); smaller exe, fewer antivirus false positives.
        target_link_options(${G}Recomp PRIVATE $<$<CONFIG:Release>:-s>)
    else()
        target_link_libraries(${G}Recomp PRIVATE xinput winmm dxgi mfplat mfreadwrite mfuuid ole32)
        target_link_options(${G}Recomp PRIVATE /MAP:$<TARGET_FILE_DIR:${G}Recomp>/${G}Recomp.map /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
    endif()
endif()
if(MSVC)
    target_compile_options(${G}Recomp PRIVATE /clang:-fno-strict-aliasing -Wno-unused-parameter)
    # Guest code recurses deeply; give the main thread a big stack too.
    target_link_options(${G}Recomp PRIVATE /STACK:16777216)
else()
    target_compile_options(${G}Recomp PRIVATE -fno-strict-aliasing -Wall -Wno-unused-parameter -Wno-unused-function)
endif()

# HD replacements for the game's button icons (assets/hd_textures, see prompts.cpp).
if(EXISTS ${CMAKE_SOURCE_DIR}/assets/hd_textures)
    add_custom_command(TARGET ${G}Recomp POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/assets/hd_textures
                $<TARGET_FILE_DIR:${G}Recomp>/hd_textures)
endif()

target_compile_definitions(${G}Recomp PRIVATE GAME_${G}=1)
target_compile_definitions(${G}Renderer PRIVATE GAME_${G}=1)
set_target_properties(${G}Recomp PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/runtime)
endfunction()
