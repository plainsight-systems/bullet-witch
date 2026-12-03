cmake_minimum_required(VERSION 3.25)
project(BulletWitchRebuild LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Preserve the documented executable paths across module-local definitions.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
include(cmake/Quality.cmake)
include(cmake/Modules.cmake)
include(cmake/ThirdParty.cmake)
find_package(Threads REQUIRED)
include(CTest)

# Build policy only: no universal source include path.
add_library(bw_contracts INTERFACE)
target_compile_options(bw_contracts INTERFACE
  -Wall -Wextra -Wpedantic -Werror -Wconversion -Wsign-conversion)

# The development trace: off for a game build, which then compiles none of
# its options, state, records or calls; on for a development or capture
# build. Declared before every directory so that each target that defines
# it (the host's options, the physics headers) gives every includer one
# value.
option(BW_CAPTURE_TRACE "Compile the development trace (game_host --trace, --replay; engine trace records)" OFF)

# The development components: the console variable registry
# (src/engine/development), the preview scene (src/engine/development/
# preview) and dev_viewer (tools/dev_viewer), with their header checks and
# tests. A Release or MinSizeRel build never holds them, whatever the
# option says: BW_DEVELOPMENT_ENABLED is the effective value every
# directory reads. A single-configuration build decides it here from
# CMAKE_BUILD_TYPE (an empty type is neither Release nor MinSizeRel). A
# multi-configuration build defines the targets and keeps them out of the
# Release and MinSizeRel configurations with bw_development_target; its
# tests are registered for the other configurations only. Independent of
# BW_CAPTURE_TRACE, which neither enables nor needs it.
option(BW_DEVELOPMENT "Build the development registry, preview scene and dev_viewer (never in Release or MinSizeRel)" ON)
get_property(BW_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
set(BW_DEVELOPMENT_CONFIGURATIONS Debug RelWithDebInfo)
# The same configurations for a generator expression: true in a
# configuration that holds the development components.
set(BW_DEVELOPMENT_CONFIG "$<CONFIG:Debug,RelWithDebInfo>")
if(NOT BW_DEVELOPMENT)
  set(BW_DEVELOPMENT_ENABLED OFF)
elseif(BW_MULTI_CONFIG)
  # The per-configuration exclusion below is what the Ninja Multi-Config
  # and Visual Studio generators offer; another multi-configuration
  # generator has none, and no configuration of it is guessed.
  if(NOT CMAKE_GENERATOR STREQUAL "Ninja Multi-Config" AND NOT CMAKE_GENERATOR MATCHES "^Visual Studio")
    message(FATAL_ERROR "BW_DEVELOPMENT needs a per-configuration target exclusion that the "
      "${CMAKE_GENERATOR} generator does not offer; configure with -DBW_DEVELOPMENT=OFF or a "
      "single-configuration generator")
  endif()
  set(BW_DEVELOPMENT_ENABLED ON)
else()
  string(TOUPPER "${CMAKE_BUILD_TYPE}" bw_build_type)
  if(bw_build_type STREQUAL "RELEASE" OR bw_build_type STREQUAL "MINSIZEREL")
    set(BW_DEVELOPMENT_ENABLED OFF)
  else()
    set(BW_DEVELOPMENT_ENABLED ON)
  endif()
endif()
message(STATUS "BW_DEVELOPMENT_ENABLED: ${BW_DEVELOPMENT_ENABLED}")
# Spliced into a development test's add_test: a multi-configuration build
# registers it for the configurations that hold the components only.
if(BW_MULTI_CONFIG)
  set(BW_DEVELOPMENT_TEST_CONFIGURATIONS CONFIGURATIONS ${BW_DEVELOPMENT_CONFIGURATIONS})
else()
  set(BW_DEVELOPMENT_TEST_CONFIGURATIONS)
endif()
# Keeps a development target out of a multi-configuration build's Release
# and MinSizeRel configurations; nothing in a single-configuration build,
# where the target exists only when BW_DEVELOPMENT_ENABLED.
function(bw_development_target target)
  if(NOT BW_MULTI_CONFIG)
    return()
  endif()
  if(CMAKE_GENERATOR STREQUAL "Ninja Multi-Config")
    set_target_properties(${target} PROPERTIES EXCLUDE_FROM_ALL "$<NOT:${BW_DEVELOPMENT_CONFIG}>")
  else()
    set_target_properties(${target} PROPERTIES EXCLUDE_FROM_DEFAULT_BUILD_RELEASE ON
      EXCLUDE_FROM_DEFAULT_BUILD_MINSIZEREL ON)
  endif()
endfunction()

add_subdirectory(src/platform)
add_subdirectory(src/engine/core/diagnostics)
add_subdirectory(src/engine/core/concurrency)
add_subdirectory(src/engine/core/tasks)
add_subdirectory(src/engine/core/memory)
add_subdirectory(src/engine/core/math)
add_subdirectory(src/engine/runtime)
add_subdirectory(src/engine/rendering/shaders)
add_subdirectory(src/engine/rendering/geometry)
add_subdirectory(src/engine/rendering/rhi)
add_subdirectory(src/engine/rendering/graph)
add_subdirectory(src/engine/rendering/postprocess)
add_subdirectory(src/engine/rendering)
add_subdirectory(src/engine/rendering/materials)
add_subdirectory(src/engine/rendering/scene)
add_subdirectory(src/engine/animation)
add_subdirectory(src/engine/content)
add_subdirectory(src/engine/content/collision)
add_subdirectory(src/engine/physics)
add_subdirectory(src/engine/camera)
add_subdirectory(src/engine/world)
add_subdirectory(src/engine/input)
add_subdirectory(src/engine/characters)
if(BW_DEVELOPMENT_ENABLED)
  add_subdirectory(src/engine/development)
endif()
add_subdirectory(src/game)
add_subdirectory(src/hosts/macos)
add_subdirectory(tools/runtime)
add_subdirectory(tools/content_converter)
add_subdirectory(tools/capture)
if(BW_DEVELOPMENT_ENABLED)
  add_subdirectory(tools/dev_viewer)
endif()
if(BW_SHADER_TOOLCHAIN)
  add_subdirectory(tools/shader_compiler)
  include(cmake/ShaderArtifacts.cmake)
endif()
add_subdirectory(tests)
include(cmake/HeaderChecks.cmake)
include(cmake/IncludeBoundaries.cmake)
