cmake_minimum_required(VERSION 3.16)
project(ptlefix VERSION 0.63.1 LANGUAGES C CXX RC)
option(PTLE_FINAL "Final build: cheats and developer tools locked by default" OFF)
if(PTLE_FINAL)
  add_compile_definitions(PTLE_FINAL=1)
endif()
configure_file(src/res/version.h.in ${CMAKE_BINARY_DIR}/res/version.h @ONLY)
set(CMAKE_RC_FLAGS "${CMAKE_RC_FLAGS} -I${CMAKE_BINARY_DIR}/res -I${CMAKE_SOURCE_DIR}/src/res")

# The game is a 32-bit process: build Win32/x86 only.
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "ptlefix must be built for 32-bit x86 (use -A Win32 or the mingw i686 toolchain)")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(ptlefix SHARED
  src/dllmain.cpp
  src/dinput8.def
  src/res/ptlefix.rc
  src/core/config.cpp
  src/core/testmode.cpp
  src/core/modroots.cpp
  src/core/laa.cpp
  src/core/verbose.cpp
  src/core/loadprof.cpp
  src/core/log.cpp
  src/core/patch.cpp
  src/core/reimpl.cpp
  src/game/camera.cpp
  src/game/renderer.cpp
  src/game/system.cpp
  src/qol/desktop.cpp
  src/qol/graphics.cpp
  src/qol/widescreen.cpp
  src/qol/audio.cpp
  src/qol/musicfx.cpp
  src/qol/enginemem.cpp
  src/qol/soundsafe.cpp
  src/qol/cutscenes.cpp
  src/qol/cinema.cpp
  src/qol/screenshot.cpp
  src/qol/mousecam.cpp
  src/qol/d3dtrace.cpp
  src/qol/jiggle.cpp
  src/qol/legs.cpp
  src/qol/headlook.cpp
  src/qol/sling.cpp
  src/qol/hud.cpp
  src/qol/ssao.cpp
  src/qol/postfx.cpp
  src/qol/bookmenu.cpp
  src/qol/levels.cpp
  src/game/levellist.cpp
  src/qol/objedit.cpp
  src/qol/resmod.cpp
  src/qol/leveldata.cpp
  src/qol/testscene.cpp
  src/qol/exits.cpp
  src/qol/runway.cpp
  src/qol/dsprobe.cpp
  src/qol/dsmix.cpp
  src/qol/hisound.cpp
  src/qol/enginelog.cpp
  src/qol/mapedit.cpp
  src/qol/maptab.cpp
  src/qol/protolevels.cpp
  src/qol/levelrepair.cpp
  src/mapcore/mapfile.cpp
  src/mapcore/compile.cpp
  src/mapcore/editor.cpp
  src/qol/diag.cpp
  src/qol/dev.cpp
  src/qol/tutorials.cpp
  src/qol/cheats.cpp
  src/qol/tuning.cpp
  src/qol/textures.cpp
  src/qol/chest.cpp
  src/qol/bhop.cpp
  src/qol/framerate.cpp
  src/qol/plugins.cpp
  src/qol/shadows.cpp
  src/qol/branding.cpp
  src/qol/water.cpp
  src/qol/mods.cpp
  src/qol/modcheck.cpp
  src/qol/movies.cpp
  src/game/anim.cpp
  src/input/keys.cpp
  src/input/bindings.cpp
  src/input/input.cpp
  src/input/xpad.cpp
  src/ui/menu.cpp
  src/ui/theme.cpp
  src/ui/fonts_data.cpp
  src/ui/overlay.cpp
  src/ui/icons.cpp
  src/qol/fullbright.cpp
    src/qol/icecube.cpp
    src/qol/farlayers.cpp
    src/qol/wet.cpp
    src/qol/gametex.cpp
    src/qol/texpick.cpp
  third_party/imgui/imgui.cpp
  third_party/imgui/imgui_draw.cpp
  third_party/imgui/imgui_tables.cpp
  third_party/imgui/imgui_widgets.cpp
  third_party/imgui/backends/imgui_impl_dx9.cpp
  third_party/imgui/backends/imgui_impl_win32.cpp
)
target_include_directories(ptlefix PRIVATE third_party/imgui)
set_target_properties(ptlefix PROPERTIES OUTPUT_NAME dinput8 PREFIX "")
target_compile_definitions(ptlefix PRIVATE
  PTLEFIX_VERSION="${PROJECT_VERSION}" WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)

if(MSVC)
  # Static CRT: no redistributable needed on the target machine.
  set_property(TARGET ptlefix PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  target_compile_options(ptlefix PRIVATE /W4 /permissive- /Zc:threadSafeInit-)
  target_link_options(ptlefix PRIVATE /SAFESEH:NO)
else()
  target_compile_options(ptlefix PRIVATE -Wall -Wextra -Wno-cast-function-type -O2)
  set_source_files_properties(${CMAKE_SOURCE_DIR}/third_party/imgui/imgui.cpp ${CMAKE_SOURCE_DIR}/third_party/imgui/imgui_draw.cpp
    ${CMAKE_SOURCE_DIR}/third_party/imgui/imgui_tables.cpp ${CMAKE_SOURCE_DIR}/third_party/imgui/imgui_widgets.cpp
    ${CMAKE_SOURCE_DIR}/third_party/imgui/backends/imgui_impl_dx9.cpp ${CMAKE_SOURCE_DIR}/third_party/imgui/backends/imgui_impl_win32.cpp
    PROPERTIES COMPILE_OPTIONS "-w")
  target_link_options(ptlefix PRIVATE -static -static-libgcc -static-libstdc++ -Wl,--enable-stdcall-fixup -Wl,--kill-at -s -Wl,-Map=${CMAKE_BINARY_DIR}/dinput8.map)
endif()
target_link_libraries(ptlefix PRIVATE user32 gdi32 shell32 dwmapi ole32 psapi version dxguid winmm mfuuid windowscodecs)

# Launcher: modern Start.exe replacement sharing the menu code with the overlay.
add_executable(ptlefix_launcher WIN32
  src/launcher/main.cpp
  src/launcher/maps.cpp
  src/launcher/advanced.cpp
  src/game/levellist.cpp
  src/studio/studio.cpp
  src/studio/archive.cpp
  src/studio/mesh.cpp
  src/studio/leveldoc.cpp
  src/studio/mapbuild.cpp
  src/studio/campaign.cpp
  src/studio/extended.cpp
  src/studio/viewport.cpp
  src/studio/analysis.cpp
  src/studio/script.cpp
  src/launcher/builder.cpp
  src/mapcore/mapfile.cpp
  src/mapcore/compile.cpp
  src/mapcore/editor.cpp
  src/qol/leveldata.cpp
  src/launcher/exporter.cpp
  src/launcher/soundkind.cpp
  src/launcher/wiidisc.cpp
  src/launcher/ports.cpp
  src/launcher/zipread.cpp
  src/launcher/inflate.cpp
  src/launcher/xmv.cpp
  third_party/zstd/zstd.c
  src/launcher/legacy.cpp
  src/launcher/shim.cpp
  src/res/launcher.rc
  src/ui/menu.cpp
  src/ui/theme.cpp
  src/ui/fonts_data.cpp
  src/core/config.cpp
  src/core/testmode.cpp
  src/core/modroots.cpp
  src/core/laa.cpp
  src/core/log.cpp
  src/core/patch.cpp
  src/input/keys.cpp
  src/input/bindings.cpp
  src/input/xpad.cpp
  third_party/imgui/imgui.cpp
  third_party/imgui/imgui_draw.cpp
  third_party/imgui/imgui_tables.cpp
  third_party/imgui/imgui_widgets.cpp
  third_party/imgui/backends/imgui_impl_dx9.cpp
  third_party/imgui/backends/imgui_impl_win32.cpp
)
target_include_directories(ptlefix_launcher PRIVATE third_party/imgui)
set_target_properties(ptlefix_launcher PROPERTIES OUTPUT_NAME "PTLE Launcher")
target_compile_definitions(ptlefix_launcher PRIVATE
  PTLEFIX_VERSION="${PROJECT_VERSION}" WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
if(MSVC)
  set_property(TARGET ptlefix_launcher PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
  target_compile_options(ptlefix_launcher PRIVATE -Wall -Wextra -Wno-cast-function-type -O2)
  target_link_options(ptlefix_launcher PRIVATE -static -static-libgcc -static-libstdc++ -mwindows -s)
endif()
target_link_libraries(ptlefix_launcher PRIVATE d3d9 user32 gdi32 shell32 advapi32 dxguid dwmapi ole32 windowscodecs comdlg32 winmm)

# Map editor: Hammer-style editor for the game's brush maps (src/editor), its own window
add_executable(ptle_mapeditor WIN32
  src/editor/main.cpp
  src/editor/doc.cpp
  src/editor/views.cpp
  src/editor/panels.cpp
  src/editor/backdrop.cpp
  src/editor/objects.cpp
  src/editor/gametex.cpp
  src/mapcore/mapfile.cpp
  src/mapcore/compile.cpp
  src/mapcore/geom.cpp
  src/qol/leveldata.cpp
  src/studio/archive.cpp
  src/studio/leveldoc.cpp
  src/studio/mapbuild.cpp
  src/studio/mesh.cpp
  src/game/levellist.cpp
  src/core/modroots.cpp
  src/launcher/inflate.cpp
  src/res/editor.rc
  src/ui/theme.cpp
  src/ui/fonts_data.cpp
  third_party/imgui/imgui.cpp
  third_party/imgui/imgui_draw.cpp
  third_party/imgui/imgui_tables.cpp
  third_party/imgui/imgui_widgets.cpp
  third_party/imgui/backends/imgui_impl_dx9.cpp
  third_party/imgui/backends/imgui_impl_win32.cpp
)
target_include_directories(ptle_mapeditor PRIVATE third_party/imgui third_party/imgui/backends)
set_target_properties(ptle_mapeditor PROPERTIES OUTPUT_NAME "PTLE Map Editor")
target_compile_definitions(ptle_mapeditor PRIVATE
  PTLEFIX_VERSION="${PROJECT_VERSION}" WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
if(MSVC)
  set_property(TARGET ptle_mapeditor PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
  target_compile_options(ptle_mapeditor PRIVATE -Wall -Wextra -Wno-cast-function-type -O2)
  target_link_options(ptle_mapeditor PRIVATE -static -static-libgcc -static-libstdc++ -mwindows -s)
endif()
target_link_libraries(ptle_mapeditor PRIVATE d3d9 user32 gdi32 shell32 advapi32 comdlg32 dwmapi)

# Setup: installs the game as kept (payload folder next to it, tools/release/make_installer.py)
add_executable(ptle_setup WIN32
  src/installer/main.cpp
  src/installer/zip64.cpp
  third_party/zstd/zstd.c
  src/launcher/inflate.cpp
  src/res/installer.rc
  src/ui/theme.cpp
  src/ui/fonts_data.cpp
  third_party/imgui/imgui.cpp
  third_party/imgui/imgui_draw.cpp
  third_party/imgui/imgui_tables.cpp
  third_party/imgui/imgui_widgets.cpp
  third_party/imgui/backends/imgui_impl_dx9.cpp
  third_party/imgui/backends/imgui_impl_win32.cpp
)
target_include_directories(ptle_setup PRIVATE third_party/imgui)
set_target_properties(ptle_setup PROPERTIES OUTPUT_NAME "PTLE Setup")
target_compile_definitions(ptle_setup PRIVATE PTLEFIX_VERSION="${PROJECT_VERSION}" WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
if(MSVC)
  set_property(TARGET ptle_setup PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
  target_compile_options(ptle_setup PRIVATE -Wall -Wextra -Wno-cast-function-type -O2)
  target_link_options(ptle_setup PRIVATE -static -static-libgcc -static-libstdc++ -mwindows -s)
endif()
target_link_libraries(ptle_setup PRIVATE d3d9 user32 gdi32 shell32 ole32 uuid dwmapi windowscodecs)

install(TARGETS ptlefix RUNTIME DESTINATION .)
install(FILES dist/ptlefix.ini DESTINATION .)

# Example plugin (sdk/examples): goes to Game\mods\plugins\ to be loaded.
add_library(harry_info SHARED sdk/examples/harry_info/harry_info.c)
target_include_directories(harry_info PRIVATE sdk)
set_target_properties(harry_info PROPERTIES PREFIX "")
if(NOT MSVC)
  target_compile_options(harry_info PRIVATE -O2 -Wall -Wextra)
  target_link_options(harry_info PRIVATE -static -s)
endif()
