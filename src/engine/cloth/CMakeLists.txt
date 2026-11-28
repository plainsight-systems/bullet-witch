# Cloth: the cloth and bodies payloads and their readers, and one
# character's cloth stepped (public/bw/cloth/). The header interface
# carries the layouts and the contract; the module library adds the payload
# decoders. The cloth decoder validates its bodies id with the content
# module's asset id rule (a constexpr header function), so the library links
# the content headers privately.
bw_header_interface(bw_cloth_headers "${CMAKE_CURRENT_SOURCE_DIR}")
add_library(bw_cloth
  cloth_asset.cpp
  bodies_asset.cpp
  simulation.cpp)
target_link_libraries(bw_cloth PUBLIC bw_cloth_headers PRIVATE bw_content_headers)
