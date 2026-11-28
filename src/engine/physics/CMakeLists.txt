# Physics: the scene, bodies, channels, descriptions, queries and hits
# (public/bw/physics). The header interface links the math and the
# allocator its declarations name, and the content headers for the
# collision payload its reader takes.
bw_header_interface(bw_physics_headers "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bw_physics_headers INTERFACE bw_math bw_memory_headers bw_content_headers)

# The solver behind the scene (backend.hpp, private to this directory), with
# Jolt Physics: the only target that links the library, and the only
# directory that includes its headers. A static library of its own, so the
# library's definitions reach these sources alone.
add_library(bw_physics_jolt backends/jolt/solver.cpp)
target_include_directories(bw_physics_jolt PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bw_physics_jolt PUBLIC bw_physics_headers PRIVATE bw_contracts Jolt)

# The module: the answers, the order of hits, the description check, the
# scene and the payload's reader. The backend is private: no public header
# names it.
add_library(bw_physics hit.cpp description.cpp scene.cpp collision_asset.cpp)
target_include_directories(bw_physics PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bw_physics PUBLIC bw_physics_headers bw_content_collision
  PRIVATE bw_physics_jolt)
