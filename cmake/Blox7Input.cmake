# Copyright 2026 Mocktail Project Authors
# Licensed under the Apache License, Version 2.0.

include_guard(GLOBAL)

find_package(PkgConfig REQUIRED)
pkg_check_modules(UTF8PROC REQUIRED IMPORTED_TARGET libutf8proc)
find_package(SDL3_ttf REQUIRED CONFIG)

get_filename_component(BLOX7_INPUT_ROOT "${CMAKE_CURRENT_LIST_DIR}/.."
  ABSOLUTE
)

add_library(blox7_input_runtime STATIC
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_capture_source.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_cloud_assets.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_code_site.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_gamepad_input.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_hardware_cursor.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_input_native_adapter.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_input_router.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_mouse_lock.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_native_text_box_info_reader.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_preview_buffers.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_resolution_target.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_texture_filter.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_start_input.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_text_display_state.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_text_editor.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_text_font_resolver.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_text_surface_overlay.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_window_focus.cc
  ${BLOX7_INPUT_ROOT}/src/runtime/roblox_window_input_runtime.cc
)
target_include_directories(blox7_input_runtime PUBLIC
  ${BLOX7_INPUT_ROOT}/include
)
target_include_directories(blox7_input_runtime PRIVATE
  ${BLOX7_INPUT_ROOT}/src
)
target_link_libraries(blox7_input_runtime PUBLIC
  Blox7::PlatformSdl
  Blox7::Runtime
  blox7_window
  PkgConfig::UTF8PROC
  PRIVATE
    SDL3_ttf::SDL3_ttf
    nlohmann_json::nlohmann_json
)
target_compile_features(blox7_input_runtime PUBLIC cxx_std_17)
blox7_apply_compile_options(blox7_input_runtime)
