cmake_minimum_required(VERSION 3.20)
project(BioShockVR LANGUAGES C CXX RC)

# 32-bit only, because the game is 32-bit:
#   cmake -S mod -B build\cmake -A Win32
#   cmake --build build\cmake --config Release
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "Configure with -A Win32. The game is 32-bit.")
endif()

add_library(minhook STATIC
  third_party/minhook/src/buffer.c
  third_party/minhook/src/hook.c
  third_party/minhook/src/trampoline.c
  third_party/minhook/src/hde/hde32.c)
target_include_directories(minhook PUBLIC third_party/minhook/include)

add_library(xinput1_3 SHARED src/main.cpp src/proxy.cpp src/pad.cpp src/sound.cpp src/sigs.cpp src/stream.cpp src/engine.cpp src/picture.cpp src/xr.cpp src/runtime.cpp src/window.cpp src/monitor.cpp src/settings.cpp src/menu.cpp src/menudraw.cpp src/mod.rc src/xinput1_3.def
  third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp third_party/imgui/backends/imgui_impl_dx11.cpp)
target_compile_features(xinput1_3 PRIVATE cxx_std_17)
target_compile_definitions(xinput1_3 PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(xinput1_3 PRIVATE /W3 /EHsc /utf-8)
set(OPENXR_DIR "" CACHE PATH "The unpacked OpenXR loader release from Khronos")
if(NOT EXISTS "${OPENXR_DIR}/include/openxr/openxr.h")
  message(FATAL_ERROR "Give the unpacked OpenXR loader folder with -DOPENXR_DIR=...")
endif()
target_include_directories(xinput1_3 PRIVATE ${OPENXR_DIR}/include third_party/minhook/include third_party/imgui)
target_link_libraries(xinput1_3 PRIVATE minhook dxguid dxgi d3d11 winmm bcrypt psapi windowscodecs ole32 d3dcompiler)
set_property(TARGET xinput1_3 minhook PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
target_link_options(xinput1_3 PRIVATE /SAFESEH:NO)
add_custom_command(TARGET xinput1_3 POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:xinput1_3> ${CMAKE_CURRENT_SOURCE_DIR}/../build/xinput1_3.dll
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${OPENXR_DIR}/Win32/bin/openxr_loader.dll ${CMAKE_CURRENT_SOURCE_DIR}/../build/openxr_loader.dll)
