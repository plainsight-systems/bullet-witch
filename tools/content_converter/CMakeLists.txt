# content_converter: the importer of the exported characters, the reader of
# the stage collision records and the writer of the converted-originals cache
# (docs/architecture/content.md). Its public
# headers (public/bw/content_converter/*.hpp) name the engine's content,
# geometry, animation, texture, material and secondary asset headers, the math frame
# (source_bases.hpp) and the standard
# library; the header checks compile each alone through this target.
bw_header_interface(bw_content_converter_headers "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bw_content_converter_headers INTERFACE
  bw_content_headers bw_geometry_headers bw_animation_headers
  bw_texture_asset_headers bw_materials_headers bw_math_headers bw_physics_headers
  bw_postprocess_headers)

# The importer, the readers, the payload encoders and the texture pipeline.
# The payload encoders run each layout's own decoder over what they write, so
# the library links the consuming modules; the block encoders, the PNG decoder
# and the glTF and JSON parsers are the vendored targets, reached only from
# here and never from the runtime.
add_library(bw_content_converter
  cpr_container.cpp
  rat_index.cpp
  asset_data.cpp
  character_import.cpp
  character_import_parsers.cpp
  texture_reader.cpp
  material_mapping.cpp
  deformable_mesh.cpp
  clusters.cpp
  rig_text.cpp
  clip_set_text.cpp
  exported_rig.cpp
  curve_clip.cpp
  slice_manifest.cpp
  secondary_import.cpp
  stage_import.cpp)
target_link_libraries(bw_content_converter
  PUBLIC bw_content_converter_headers bw_content bw_geometry bw_texture_asset bw_materials
    bw_animation bw_math bw_physics_secondary
  PRIVATE bw_bc7enc bw_lodepng bw_cgltf bw_yyjson)
# The mip filter's float reductions are promised the same bytes on every
# host (texture_reader.hpp); contraction into fused multiply-adds is a
# per-target compiler choice, so it is off for the whole library.
target_compile_options(bw_content_converter PRIVATE -ffp-contract=off)

# The conversion driver over an install (conversion.hpp) as its own library,
# so the readers' library above keeps its sources; workers are std::thread.
# The authored descriptions (authored/, conversion.hpp "Authored
# descriptions") compiled in: embed_authored.cmake writes one source from
# the files, rerun when any of them changes.
file(GLOB_RECURSE bw_authored_descriptions CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/authored/*")
set(bw_authored_source "${CMAKE_CURRENT_BINARY_DIR}/authored_descriptions.cpp")
add_custom_command(OUTPUT "${bw_authored_source}"
  COMMAND "${CMAKE_COMMAND}" -DAUTHORED_DIR=${CMAKE_CURRENT_SOURCE_DIR}/authored
    -DOUTPUT=${bw_authored_source} -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_authored.cmake"
  DEPENDS ${bw_authored_descriptions} "${CMAKE_CURRENT_SOURCE_DIR}/embed_authored.cmake"
  COMMENT "Embedding the authored descriptions"
  VERBATIM)
# The development preview's floor (dev_viewer_assets.hpp) joins it: the
# --dev-viewer-assets run writes it through the same writers.
add_library(bw_conversion conversion.cpp dev_viewer_assets.cpp "${bw_authored_source}")
target_include_directories(bw_conversion PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bw_conversion PUBLIC bw_content_converter PRIVATE Threads::Threads)

# The command line tool: content_converter import-characters ... and
# content_converter convert ... (conversion.hpp).
add_executable(content_converter main.cpp)
target_link_libraries(content_converter PRIVATE bw_conversion)

# The reader of a stage piece's hit records and the collision payload's
# writer (hit_reader.hpp), in the readers' library; the encoder runs the
# payload's decoder over what it writes.
target_sources(bw_content_converter PRIVATE hit_reader.cpp)
target_link_libraries(bw_content_converter PUBLIC bw_content_collision)
