#include "bw/content_converter/slice_manifest.hpp"

#include "character_import_parsers.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of slice_manifest.hpp.
namespace bw::content_converter {

namespace {

using parsers::JsonValue;

std::vector<std::string_view> words_of(std::string_view line) {
  std::vector<std::string_view> words;
  std::size_t at = 0;
  while (at < line.size()) {
    while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) {
      ++at;
    }
    const std::size_t start = at;
    while (at < line.size() && line[at] != ' ' && line[at] != '\t') {
      ++at;
    }
    if (at > start) {
      words.push_back(line.substr(start, at - start));
    }
  }
  return words;
}

bool path_valid(std::string_view path) {
  if (path.empty() || path.front() == '/' || path.find('\\') != std::string_view::npos) {
    return false;
  }
  std::size_t start = 0;
  while (start <= path.size()) {
    const std::size_t end = std::min(path.find('/', start), path.size());
    const std::string_view part = path.substr(start, end - start);
    if (part.empty() || part == "." || part == "..") {
      return false;
    }
    start = end + 1U;
  }
  return true;
}

std::string lower(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return out;
}

std::string directory_of(std::string_view path) {
  const std::size_t slash = path.rfind('/');
  return slash == std::string_view::npos ? std::string() : std::string(path.substr(0, slash + 1U));
}

} // namespace

std::string_view manifest_error_name(ManifestError error) noexcept {
  static constexpr std::array<std::string_view, 5> kNames{
      "None", "ManifestInvalid", "LocatorInvalid", "LocatorUnknown", "LocatorMissing"};
  const auto index = static_cast<std::size_t>(error);
  return index < kNames.size() ? kNames.at(index) : std::string_view("Unknown");
}

ManifestParse parse_slice_manifest(std::string_view text) {
  ManifestParse parse;
  SliceManifest& m = parse.manifest;
  std::size_t line_number = 0;
  std::size_t start = 0;
  const auto fail = [&](std::size_t line) {
    ManifestParse failed;
    failed.failure = {ManifestError::ManifestInvalid, "line " + std::to_string(line)};
    return failed;
  };
  while (start < text.size()) {
    const std::size_t end = std::min(text.find('\n', start), text.size());
    std::string_view line = text.substr(start, end - start);
    start = end + 1U;
    ++line_number;
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    const std::vector<std::string_view> w = words_of(line);
    if (w.empty() || w[0].starts_with('#')) {
      continue;
    }
    if (w[0] == "set") {
      if (w.size() != 2U || !m.set.empty()) {
        return fail(line_number);
      }
      m.set = std::string(w[1]);
      continue;
    }
    if (m.set.empty()) {
      return fail(line_number);
    }
    if (w[0] == "model") {
      if (w.size() != 8U || !path_valid(w[2]) || !path_valid(w[7]) ||
          std::any_of(m.models.begin(), m.models.end(),
                      [&](const ManifestModel& model) { return model.name == w[1]; })) {
        return fail(line_number);
      }
      for (std::size_t k = 3; k < 7U; ++k) {
        if (w[k].find('/') != std::string_view::npos || (w[k] == "-" && k != 6U)) {
          return fail(line_number);
        }
      }
      m.models.push_back({std::string(w[1]), std::string(w[2]), std::string(w[3]),
                          std::string(w[4]), std::string(w[5]),
                          w[6] == "-" ? std::string() : std::string(w[6]), std::string(w[7])});
    } else if (w[0] == "clips") {
      if ((w.size() != 3U && (w.size() != 4U || w[3] != "mask")) || !path_valid(w[2]) ||
          std::any_of(m.tables.begin(), m.tables.end(),
                      [&](const ManifestTable& t) { return t.path == w[2]; })) {
        return fail(line_number);
      }
      m.tables.push_back({std::string(w[1]), std::string(w[2]), w.size() == 4U});
    } else if (w[0] == "curves") {
      if (w.size() != 3U ||
          std::none_of(m.models.begin(), m.models.end(),
                       [&](const ManifestModel& model) { return model.name == w[2]; }) ||
          std::any_of(m.curves.begin(), m.curves.end(),
                      [&](const ManifestCurves& c) { return c.id == w[1]; })) {
        return fail(line_number);
      }
      m.curves.push_back({std::string(w[1]), std::string(w[2])});
    } else if (w[0] == "secondary") {
      const auto model = std::find_if(m.models.begin(), m.models.end(),
                                      [&](const ManifestModel& mm) { return mm.name == w[1]; });
      if (w.size() != 3U || model == m.models.end() || !model->secondary.empty() ||
          w[2].find('/') != std::string_view::npos || w[2] == "-") {
        return fail(line_number);
      }
      model->secondary = std::string(w[2]);
    } else if (w[0] == "locator") {
      if (w.size() != 2U || !m.locator.empty() || !path_valid(w[1])) {
        return fail(line_number);
      }
      m.locator = std::string(w[1]);
    } else if (w[0] == "generation" || w[0] == "materials") {
      std::string& field = w[0] == "generation" ? m.generation : m.stage_materials;
      if (w.size() != 2U || !field.empty() || !path_valid(w[1])) {
        return fail(line_number);
      }
      field = std::string(w[1]);
    } else if (w[0] == "subset") {
      if (w.size() != 1U || m.subset) {
        return fail(line_number);
      }
      m.subset = true;
    } else if (w[0] == "package") {
      if (w.size() != 2U || !w[1].starts_with("stage.") ||
          w[1].find('/') != std::string_view::npos ||
          std::find(m.packages.begin(), m.packages.end(), w[1]) != m.packages.end()) {
        return fail(line_number);
      }
      m.packages.emplace_back(w[1]);
    } else {
      return fail(line_number);
    }
  }
  const bool characters = !m.models.empty() && !m.locator.empty();
  const bool stages = !m.generation.empty() && !m.stage_materials.empty() && !m.packages.empty();
  const bool characters_partial = !characters && (!m.models.empty() || !m.locator.empty());
  const bool stages_partial = !stages && (!m.generation.empty() || !m.stage_materials.empty() ||
                                          !m.packages.empty() || m.subset);
  if (m.set.empty() || (!characters && !stages) || characters_partial || stages_partial) {
    return fail(line_number);
  }
  return parse;
}

LocatorRead read_clip_locator(std::span<const std::byte> json) {
  LocatorRead read;
  const auto fail = [](std::string where) {
    LocatorRead failed;
    failed.failure = {ManifestError::LocatorInvalid, std::move(where)};
    return failed;
  };
  const parsers::JsonDocument document(json);
  const JsonValue root = document.root();
  bool keys_ok = root.is_object();
  root.for_each_member([&](std::string_view key, const JsonValue& /*value*/) {
    keys_ok = keys_ok && (key == "schema_version" || key == "note" || key == "clips");
  });
  if (!document.ok() || !keys_ok ||
      root.member("schema_version").as_uint() != std::optional<std::uint64_t>{1U} ||
      !root.member("note").as_string() || !root.member("clips").is_array()) {
    return fail("locator");
  }
  const JsonValue clips = root.member("clips");
  for (std::size_t r = 0; r < clips.array_size(); ++r) {
    const JsonValue row = clips.element(r);
    const std::string where = "row " + std::to_string(r);
    bool row_ok = row.is_object();
    row.for_each_member([&](std::string_view key, const JsonValue& value) {
      row_ok = row_ok &&
               (key == "id" || key == "export" || key == "curves" || key == "source_sha256" ||
                key == "alias_of") &&
               value.as_string().has_value();
    });
    const std::optional<std::string_view> id = row.member("id").as_string();
    const std::optional<std::string_view> export_file = row.member("export").as_string();
    const std::optional<std::string_view> curves = row.member("curves").as_string();
    if (!row_ok || !id || id->empty() || export_file.has_value() == curves.has_value() ||
        !path_valid(export_file.value_or(curves.value_or("")))) {
      return fail(where);
    }
    read.rows.push_back({std::string(*id), std::string(export_file.value_or("")),
                         std::string(curves.value_or(""))});
  }
  return read;
}

ManifestFailure check_locator(const SliceManifest& manifest, std::span<const TableClips> tables,
                              std::span<const LocatorRow> rows) {
  std::map<std::string, const LocatorRow*, std::less<>> by_id;
  for (const LocatorRow& row : rows) {
    if (!by_id.emplace(row.id, &row).second) {
      return {ManifestError::LocatorUnknown, row.id};
    }
  }
  std::map<std::string, bool, std::less<>> wanted;
  for (std::size_t t = 0; t < manifest.tables.size() && t < tables.size(); ++t) {
    const ManifestTable& table = manifest.tables[t];
    for (std::size_t c = 0; c < tables[t].names.size(); ++c) {
      const std::string id = table.prefix + "." + lower(tables[t].names[c]);
      const auto found = by_id.find(id);
      if (found == by_id.end()) {
        return {ManifestError::LocatorMissing, id};
      }
      if (found->second->export_file != directory_of(table.path) + tables[t].files[c]) {
        return {ManifestError::LocatorUnknown, id};
      }
      wanted.emplace(id, true);
    }
  }
  for (const ManifestCurves& curves : manifest.curves) {
    const auto found = by_id.find(curves.id);
    if (found == by_id.end()) {
      return {ManifestError::LocatorMissing, curves.id};
    }
    if (found->second->curves_file.empty()) {
      return {ManifestError::LocatorUnknown, curves.id};
    }
    wanted.emplace(curves.id, true);
  }
  for (const LocatorRow& row : rows) {
    if (!wanted.contains(row.id)) {
      return {ManifestError::LocatorUnknown, row.id};
    }
  }
  return {};
}

} // namespace bw::content_converter
