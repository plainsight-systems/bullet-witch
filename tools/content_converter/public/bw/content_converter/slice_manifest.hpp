#ifndef BW_CONTENT_CONVERTER_SLICE_MANIFEST_HPP
#define BW_CONTENT_CONVERTER_SLICE_MANIFEST_HPP
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: the closed manifest of a slice import (conversion.hpp,
// import-slice) and its check against the export's clip locator. A
// manifest names every model, clip table and curve clip a set needs; the
// locator (`out/completion/<phase>/bindings.json`) names the file of each
// clip. Pure: text and bytes in, the resolved list or a named failure out.
//
// Manifest grammar, one statement a line, words separated by spaces; a
// blank line or one whose first word starts with '#' is skipped:
//   set NAME                     the set; first, once
//   model NAME DIR GLB MATERIALS RIG SOCKETS BONES
//                                a model `model.<NAME>.mesh`: its export
//                                directory under the export root, its
//                                model, material and rig files in DIR, its
//                                sockets file in DIR or `-` for none, and
//                                the clip table (a path under the root)
//                                whose bone list orders its skeleton
//   clips PREFIX TABLE [mask]    a clip table (a path under the root): each
//                                of its clips is `<PREFIX>.<name in lower
//                                case>`; `mask` checks each clip's mask
//                                against the rig of the table's model
//   curves ID MODEL              a curve clip, bound to a model above
//   secondary MODEL FILE         the secondary motion rig of a model above,
//                                a file in its DIR (secondary_import.hpp);
//                                once a model
//   locator PATH                 the clip locator; once
//   generation PATH              the stage export's generation record (its
//                                artifact list names every stage file
//                                with its size); once
//   materials PATH               the stage materials file; once
//   package ID                   a stage package `stage.<namespace>.
//                                <variant>`, the directory of its sidecar
//                                and instances beside the materials file
//   subset                       the packages are some of the
//                                generation's: only they and what they
//                                draw, preload and collide with are
//                                cooked (a test's small stage); once
// Paths use '/', are relative and hold no "." or ".." part. A model, a
// table, a package or an id named twice, a curves or secondary line
// naming no model, a model's second secondary line, a statement out of
// this grammar, a manifest with no set, one with neither its characters
// (a model and the locator) nor its stages (the generation, the materials
// file and a package), or one with part of either, is ManifestInvalid
// with its line. A stage set's packages are checked against the
// generation's by conversion.hpp's import-slice: all of them, or, with
// `subset`, each named one published.
//
// Locator: {schema_version: 1, note: string, clips: [row]}, a row {id,
// export} for a motion clip or {id, curves} for a curve clip, optionally
// `source_sha256` and `alias_of` (strings), nothing else (LocatorInvalid
// with the row). check_locator: every clip of the manifest's tables and
// every curves line has exactly one row of its id, a motion clip's `export`
// the table's directory and the clip's file, a curve clip's row a
// `curves` path; a row of another id, or of another kind, is a dependency
// the manifest does not hold (LocatorUnknown naming the id); a clip with
// no row is LocatorMissing naming its id.
//
// Core guidelines read: I.1, Con.5, E.27, R.1.
namespace bw::content_converter {

struct ManifestModel {
  std::string name{};
  std::string directory{};
  std::string model{};
  std::string materials{};
  std::string rig{};
  // Empty for `-`.
  std::string sockets{};
  std::string bones{};
  // Empty when the manifest names no secondary rig for the model.
  std::string secondary{};
};
struct ManifestTable {
  std::string prefix{};
  std::string path{};
  bool mask{};
};
struct ManifestCurves {
  std::string id{};
  std::string model{};
};
struct SliceManifest {
  std::string set{};
  std::vector<ManifestModel> models{};
  std::vector<ManifestTable> tables{};
  std::vector<ManifestCurves> curves{};
  std::string locator{};
  // The stages: empty for a set without them.
  std::string generation{};
  std::string stage_materials{};
  std::vector<std::string> packages{};
  bool subset{};
};

enum class ManifestError : std::uint8_t {
  None,
  ManifestInvalid,
  LocatorInvalid,
  LocatorUnknown,
  LocatorMissing,
};
[[nodiscard]] std::string_view manifest_error_name(ManifestError error) noexcept;

struct ManifestFailure {
  ManifestError error{ManifestError::None};
  // The manifest line, or the locator row's place or id.
  std::string where{};
  [[nodiscard]] bool ok() const noexcept { return error == ManifestError::None; }
};

struct ManifestParse {
  SliceManifest manifest{};
  ManifestFailure failure{};
};
[[nodiscard]] ManifestParse parse_slice_manifest(std::string_view text);

struct LocatorRow {
  std::string id{};
  // Exactly one of the two.
  std::string export_file{};
  std::string curves_file{};
};
struct LocatorRead {
  std::vector<LocatorRow> rows{};
  ManifestFailure failure{};
};
[[nodiscard]] LocatorRead read_clip_locator(std::span<const std::byte> json);

// One table's clip ids and files, as the conversion read them, for the
// check: `files[k]` is clip `names[k]`'s file.
struct TableClips {
  std::vector<std::string> names{};
  std::vector<std::string> files{};
};
[[nodiscard]] ManifestFailure check_locator(const SliceManifest& manifest,
                                            std::span<const TableClips> tables,
                                            std::span<const LocatorRow> rows);

} // namespace bw::content_converter

#endif
