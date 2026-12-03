# Physics: the scene, bodies, channels, descriptions, queries and hits
# (public/bw/physics). The header interface links the math and the
# allocator its declarations name, and the content headers for the
# collision payload its reader takes.
bw_header_interface(bw_physics_headers "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bw_physics_headers INTERFACE bw_math bw_memory_headers bw_content_headers)
# The development trace (BW_CAPTURE_TRACE, declared at the top level): the
# secondary rig's trace records (scene.hpp; bw/animation/secondary_motion.hpp
# through the animation headers) exist only with it, so every includer of
# these headers sees one value.
target_compile_definitions(bw_physics_headers INTERFACE
  BW_CAPTURE_TRACE=$<BOOL:${BW_CAPTURE_TRACE}>)

# The solver behind the scene (backend.hpp, private to this directory), with
# Jolt Physics: the only target that links the library, and the only
# directory that includes its headers. A static library of its own, so the
# library's definitions reach these sources alone.
add_library(bw_physics_jolt backends/jolt/solver.cpp backends/jolt/conditioned_joint.cpp)
target_include_directories(bw_physics_jolt PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bw_physics_jolt PUBLIC bw_physics_headers PRIVATE bw_contracts Jolt)
# The rig's joint derives from the library's constraint classes, which are
# built without type information; a class derived here is built the same way.
target_compile_options(bw_physics_jolt PRIVATE -fno-rtti)
# The joint's solve runs 64 times a step per joint, as the library's own
# constraints do, and is optimized in every configuration as the library is
# (cmake/ThirdParty.cmake): unoptimized it takes tens of milliseconds a frame.
set_source_files_properties(backends/jolt/conditioned_joint.cpp PROPERTIES COMPILE_OPTIONS -O2)

# The secondary payload's reader (secondary_asset.hpp) alone, without the
# solver library, so the converter's encoder can run it over what it writes.
add_library(bw_physics_secondary secondary_asset.cpp)
target_link_libraries(bw_physics_secondary PUBLIC bw_physics_headers)

# The module: the answers, the order of hits, the description check, the
# scene, the wind sources and the payload's reader. The backend is private:
# no public header names it.
add_library(bw_physics hit.cpp description.cpp scene.cpp collision_asset.cpp wind.cpp)
target_include_directories(bw_physics PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bw_physics PUBLIC bw_physics_headers bw_content_collision
  bw_physics_secondary PRIVATE bw_physics_jolt)
