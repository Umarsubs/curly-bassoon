cmake_minimum_required(VERSION 3.20)
project(NewEngine CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Engine sources shared by the game, the tests and the cooker CLI
# (the cooker links the real decoders/terrain, not copies).
set(NE_SOURCES
    src/app/lobby_app.cpp
    src/app/character_loader.cpp
    src/app/map_app.cpp
    src/app/model_viewer.cpp
    src/core/engine.cpp
    src/lobby/lobby.cpp
    src/mods/mods.cpp
    src/mods/mod_package.cpp
    src/mods/mod_sync.cpp
    src/ui/font.cpp
    src/assets/map_import.cpp
    src/assets/fastfile.cpp
    src/assets/xmodel_decode.cpp
    src/assets/material_decode.cpp
    src/assets/sound_decode.cpp
    src/assets/texture_compress.cpp
    src/assets/pack.cpp
    src/assets/obj_import.cpp
    src/assets/cooker.cpp
    src/audio/synth.cpp
    src/audio/audio_output.cpp
    src/app/settings.cpp
    src/app/profile.cpp
    src/net/socket.cpp
    src/net/session.cpp
    src/net/validation.cpp
    src/net/discovery.cpp
    src/server/dedicated_server.cpp
    src/game/terrain.cpp
    src/game/buildings.cpp
    src/game/roads.cpp
    src/game/environment.cpp
    src/game/editor.cpp
)

add_executable(NewEngine src/main.cpp ${NE_SOURCES})
add_executable(test_core tests/test_core.cpp ${NE_SOURCES})
# Asset pipeline CLI: cook .map/.terrain/.ff/.obj/textures to .nepack.
add_executable(ne_cooker tools/cooker_main.cpp ${NE_SOURCES})

foreach(target NewEngine test_core ne_cooker)
    target_include_directories(${target} PRIVATE src)
    if(WIN32)
        # DX11 device + Win32 window live behind _WIN32 in lobby_app.cpp.
        # _WIN32_WINNT=Win10: SetProcessDpiAwarenessContext /
        # GetDpiForWindow (platform/window.h) are Win10 APIs and
        # MinGW's default _WIN32_WINNT hides them. NOMINMAX /
        # WIN32_LEAN_AND_MEAN globally so no TU can pull windows.h
        # in macro-poisoned form by including it first.
        # test_core/ne_cooker compile lobby_app.cpp/map_app.cpp too,
        # whose _WIN32 halves reference the DX11 renderer: they need
        # the same sources/libs/definitions as the game or the
        # Windows link fails with unresolved RenderDevice/D3DCompile.
        target_compile_definitions(${target} PRIVATE
            _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000000
            NOMINMAX WIN32_LEAN_AND_MEAN)
        target_sources(${target} PRIVATE src/render/render_device.cpp)
        target_link_libraries(${target} PRIVATE
            d3d11 dxgi d3dcompiler xinput ole32 ws2_32)
    endif()
endforeach()

find_package(ZLIB QUIET)
if(ZLIB_FOUND)
    foreach(target NewEngine test_core ne_cooker)
        target_link_libraries(${target} PRIVATE ZLIB::ZLIB)
    endforeach()
endif()
enable_testing()
add_test(NAME test_core COMMAND test_core)
