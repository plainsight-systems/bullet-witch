# The collision payload's decoder (bw/content/collision_payload.hpp, in the
# content module's public headers), a library of its own beside the content
# module's. The converter's encoder runs it over what it writes, and the
# physics reader views the payload it accepts.
add_library(bw_content_collision collision_payload.cpp)
target_link_libraries(bw_content_collision PUBLIC bw_content_headers)
