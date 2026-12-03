// Unit test: a stage piece's hit records read, built into collision data and
// written as the collision payload (bw/content_converter/hit_reader.hpp,
// bw/content/collision_payload.hpp), on bytes built here from the stated
// framing.
#include "bw/content/collision_payload.hpp"
#include "bw/content_converter/cpr_container.hpp"
#include "bw/content_converter/hit_reader.hpp"
#include "bw/testing/cpr_fixture.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace cc = bw::content_converter;
namespace fx = bw::testing::cpr;
using bw::testing::require;

// A shape as the record stores it: 12-byte vertices (flags layout 1).
struct ShapeSpec {
  std::string name;
  std::uint32_t flags{0x64U};
  std::vector<float> positions;
  // Three indices and the attribute, a triangle.
  std::vector<std::array<std::uint16_t, 4>> triangles;
};

constexpr std::size_t kBlockBytes = 0x60;

// The record (hit_reader.hpp, framing): the count at 0x24, the table at 0x30,
// then each block with its vertices and triangles after it.
fx::Bytes record_of(const std::vector<ShapeSpec>& shapes) {
  fx::Bytes bytes(0x30U + 4U * shapes.size(), std::byte{0});
  fx::put_u32(bytes, 0x24, static_cast<std::uint32_t>(shapes.size()));
  fx::put_u32(bytes, 0x28, 0x30);
  for (std::size_t s = 0; s < shapes.size(); ++s) {
    fx::pad_to(bytes, 16);
    const std::size_t block = bytes.size();
    fx::put_u32(bytes, 0x30U + 4U * s, static_cast<std::uint32_t>(block));
    bytes.resize(block + kBlockBytes, std::byte{0});
    const ShapeSpec& shape = shapes[s];
    fx::put_u32(bytes, block + 0x24, static_cast<std::uint32_t>(shape.positions.size() / 3U));
    fx::put_u32(bytes, block + 0x28, static_cast<std::uint32_t>(kBlockBytes));
    for (const float value : shape.positions) {
      fx::append_f32(bytes, value);
    }
    fx::put_u32(bytes, block + 0x2C, static_cast<std::uint32_t>(shape.triangles.size()));
    fx::put_u32(bytes, block + 0x30, static_cast<std::uint32_t>(bytes.size() - block));
    fx::put_u32(bytes, block + 0x34, shape.flags);
    for (std::size_t c = 0; c < shape.name.size(); ++c) {
      bytes[block + 0x40 + c] = static_cast<std::byte>(shape.name[c]);
    }
    for (const auto& triangle : shape.triangles) {
      for (const std::uint16_t word : triangle) {
        bytes.push_back(static_cast<std::byte>(word & 0xFFU));
        bytes.push_back(static_cast<std::byte>(word >> 8U));
      }
    }
  }
  return bytes;
}

const ShapeSpec kGround{"polymsh1",
                        0x64U,
                        {0, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0, 1},
                        {{0, 1, 2, 0x0500}, {2, 1, 3, 0x0700}}};
const ShapeSpec kWall{"np_wall", 0x66U, {5, 0, 0, 5, 2, 0, 5, 0, 2}, {{0, 1, 2, 0}}};

// (hit_reader.hpp, contracts 1 and 2): fields as stored in table order, the
// positions changed by the original's basis, (-z, -x, y); the
// records found by name whatever their case, one absent giving no shapes;
// one row per HitReadError, naming the shape and, from a container, the
// record.
void read_record() {
  cc::HitRecord record;
  require(cc::read_hit_record(record_of({kGround, kWall}), record).ok(), "the record reads");
  require(record.shapes.size() == 2U, "two shapes");
  const cc::HitShape& ground = record.shapes[0];
  require(ground.name == "polymsh1" && ground.flags == 0x64U, "name and flags");
  require(ground.positions == std::vector<float>{0, 0, 0, -1, 0, 0, 0, -1, 0, -1, -1, 0},
          "positions in the engine's frame");
  require(ground.indices == std::vector<std::uint32_t>{0, 1, 2, 2, 1, 3}, "indices as stored");
  require(ground.attributes == std::vector<std::uint16_t>{0x0500, 0x0700}, "attributes");
  require(record.shapes[1].name == "np_wall" && record.shapes[1].indices.size() == 3U,
          "the second shape");

  cc::CprContainer container;
  const fx::Bytes both = fx::build({{"USER", "CHIT.BIN", "", record_of({kWall}), {}, {}, {}},
                                    {"USER", "ehit.bin", "", record_of({kGround}), {}, {}, {}}});
  require(cc::parse_cpr(both, container) == cc::CprError::None, "the container parses");
  cc::HitRecord chit;
  cc::HitRecord ehit;
  require(cc::read_hit_container(container, chit, ehit).ok(), "both records read");
  require(chit.shapes.size() == 1U && chit.shapes[0].name == "np_wall", "chit.bin by name");
  require(ehit.shapes.size() == 1U && ehit.shapes[0].name == "polymsh1", "ehit.bin by name");
  const fx::Bytes only_ehit =
      fx::build({{"USER", "ehit.bin", "", record_of({kGround}), {}, {}, {}}});
  require(cc::parse_cpr(only_ehit, container) == cc::CprError::None, "parses");
  require(cc::read_hit_container(container, chit, ehit).ok() && chit.shapes.empty() &&
              ehit.shapes.size() == 1U,
          "an absent record has no shapes");

  // Each row breaks one rule of the second shape (or of the record).
  ShapeSpec layout = kWall;
  layout.flags = 0x68U; // layout 2
  ShapeSpec index = kWall;
  index.triangles[0][2] = 3;
  ShapeSpec name = kWall;
  name.name = std::string(32, 'n');
  fx::Bytes truncated = record_of({kGround});
  truncated.resize(0x20);
  fx::Bytes out_of_bounds = record_of({kGround, kWall});
  fx::put_u32(out_of_bounds, 0x34, static_cast<std::uint32_t>(out_of_bounds.size()));
  struct Row {
    fx::Bytes bytes;
    cc::HitReadError error;
    std::uint32_t shape;
  };
  const std::array rows{
      Row{truncated, cc::HitReadError::RecordTruncated, 0},
      Row{out_of_bounds, cc::HitReadError::ShapeOutOfBounds, 1},
      Row{record_of({kGround, layout}), cc::HitReadError::VertexLayoutUnread, 1},
      Row{record_of({kGround, index}), cc::HitReadError::IndexOutOfRange, 1},
      Row{record_of({kGround, name}), cc::HitReadError::NameInvalid, 1},
  };
  for (std::size_t r = 0; r < rows.size(); ++r) {
    const cc::HitReadFailure failure = cc::read_hit_record(rows[r].bytes, record);
    require(failure.error == rows[r].error && failure.shape == rows[r].shape, r, "record error");
  }
  const fx::Bytes bad_ehit = fx::build({{"USER", "chit.bin", "", record_of({kGround}), {}, {}, {}},
                                        {"USER", "ehit.bin", "", rows[3].bytes, {}, {}, {}}});
  require(cc::parse_cpr(bad_ehit, container) == cc::CprError::None, "parses");
  const cc::HitReadFailure from_container = cc::read_hit_container(container, chit, ehit);
  require(from_container.error == cc::HitReadError::IndexOutOfRange &&
              from_container.record == 1U && from_container.shape == 1U,
          "a container's failure names its record");
  const fx::Bytes neither =
      fx::build({{"USER", "other.bin", "", record_of({kGround}), {}, {}, {}}});
  require(cc::parse_cpr(neither, container) == cc::CprError::None, "parses");
  require(cc::read_hit_container(container, chit, ehit).error == cc::HitReadError::NoHitRecord,
          "NoHitRecord with neither record");
}

cc::HitShape shape(std::string name, std::uint32_t flags, std::vector<float> positions,
                   std::vector<std::uint32_t> indices, std::vector<std::uint16_t> attributes) {
  return cc::HitShape{std::move(name), flags, std::move(positions), std::move(indices),
                      std::move(attributes)};
}

// (hit_reader.hpp, contracts 3 to 5): the category by prefix, case ignored; the
// class by prefix and by the flags' two bits; one part a category among the
// queried shapes in ascending order, each mesh its record's shapes joined in
// table order with indices raised past the vertices joined before and the
// attribute's high byte as the surface; the shapes left out counted by
// class; NoQueriedShape.
void classes_and_build() {
  struct Category {
    std::string_view name;
    std::uint32_t category;
  };
  constexpr std::array categories{
      Category{"pw_a", 0x1200}, Category{"pc_a", 0x3200}, Category{"np_a", 0x200},
      Category{"ne_a", 0x2100}, Category{"nc_a", 0x2200}, Category{"cc_a", 0x2200},
      Category{"NC_a", 0x2200}, Category{"hi_a", 0},      Category{"polymsh", 0}};
  for (std::size_t r = 0; r < categories.size(); ++r) {
    require(cc::shape_category(categories[r].name) == categories[r].category, r, "category");
  }
  struct Class {
    std::string_view name;
    std::uint32_t flags;
    cc::ShapeClass shape_class;
  };
  constexpr std::array classes{Class{"wa_water", 0x64, cc::ShapeClass::Region},
                               Class{"de_x", 0x64, cc::ShapeClass::Region},
                               Class{"PP_kabe", 0x64, cc::ShapeClass::OtherSet},
                               Class{"hp_x", 0x64, cc::ShapeClass::OtherSet},
                               Class{"cube", 0x24, cc::ShapeClass::OtherSet},
                               Class{"cube", 0x64, cc::ShapeClass::Queried},
                               Class{"cube", 0x04, cc::ShapeClass::Queried},
                               Class{"cube", 0x44, cc::ShapeClass::Queried}};
  for (std::size_t r = 0; r < classes.size(); ++r) {
    require(cc::shape_class(classes[r].name, classes[r].flags) == classes[r].shape_class, r,
            "class");
  }

  const std::vector<float> tri{0, 0, 0, 0, 0, 1, 1, 0, 0};
  cc::HitRecord chit;
  chit.shapes = {
      shape("nc_box", 0x64, tri, {0, 1, 2}, {0}), shape("cube", 0x64, tri, {0, 1, 2}, {0x0100}),
      shape("cube", 0x24, tri, {0, 1, 2}, {0}), shape("wa_water", 0x04, tri, {0, 1, 2}, {0}),
      shape("hi_floor", 0x66, tri, {2, 1, 0}, {0x0200})};
  cc::HitRecord ehit;
  ehit.shapes = {shape("polymsh9", 0x64, tri, {0, 1, 2}, {0x0500})};
  cc::CollisionAssetData data;
  cc::SkippedShapes skipped;
  require(cc::build_collision(chit, ehit, data, skipped) == cc::CollisionBuildError::None,
          "the build");
  require(skipped.region == 1U && skipped.other_set == 1U, "the left-out shapes by class");
  require(data.parts.size() == 2U && data.parts[0].category == 0U &&
              data.parts[1].category == 0x2200U,
          "one part a category, ascending");
  const cc::CollisionPartData& ground = data.parts[0];
  require(ground.use == 0U && ground.double_sided == 0U, "use and sidedness");
  std::vector<float> joined = tri;
  joined.insert(joined.end(), tri.begin(), tri.end());
  require(ground.simple.positions == joined, "positions appended as stored");
  require(ground.simple.indices == std::vector<std::uint32_t>{0, 1, 2, 5, 4, 3},
          "indices raised past the vertices joined before");
  require(ground.simple.surfaces == std::vector<std::uint8_t>{1, 2}, "surfaces, high byte");
  require(ground.complex.indices == std::vector<std::uint32_t>{0, 1, 2} &&
              ground.complex.surfaces == std::vector<std::uint8_t>{5},
          "the complex mesh from ehit.bin");
  require(data.parts[1].simple.indices.size() == 3U && data.parts[1].complex.indices.empty(),
          "the camera-passes part");
  cc::HitRecord regions;
  regions.shapes = {shape("wa_water", 0x04, tri, {0, 1, 2}, {0})};
  require(cc::build_collision(regions, cc::HitRecord{}, data, skipped) ==
              cc::CollisionBuildError::NoQueriedShape,
          "NoQueriedShape");
}

cc::CollisionAssetData two_parts() {
  cc::CollisionAssetData data;
  data.parts.resize(2);
  data.parts[0].category = 0;
  data.parts[0].simple = {{0, 0, 0, 0, 0, 1, 1, 0, 0}, {0, 1, 2}, {3}};
  data.parts[0].complex = {{0, 1, 0, 0, 1, 1, 1, 1, 0, 2, 1, 2}, {0, 1, 2, 2, 1, 3}, {}};
  data.parts[1].category = 0x2200;
  data.parts[1].use = 1;
  data.parts[1].double_sided = 1;
  data.parts[1].simple = {{4, 0, 0, 4, 1, 0, 4, 0, 1}, {0, 2, 1}, {9}};
  return data;
}

// (hit_reader.hpp, contract 6; collision_payload.hpp, contracts 1 to 4): the
// sections in order, 16-aligned, zero-padded and equal for equal data; the
// decoder giving every field back; one row per CollisionPayloadError, each
// breaking one rule; data the decoder refuses not written.
void payload_round_trip() {
  const cc::CollisionAssetData data = two_parts();
  bw::content::CollisionPayloadFailure failure{};
  const std::vector<std::byte> bytes = cc::encode_collision_payload(data, failure);
  require(failure.ok() && !bytes.empty(), "the payload is written");
  require(cc::encode_collision_payload(data, failure) == bytes, "equal data, equal bytes");
  // Each section ends where its data ends and is padded with zero bytes to
  // the next one's 16-byte boundary, the last to the payload's end.
  const std::array<std::uint32_t, 8> words{fx::get_u32(bytes, 0),  fx::get_u32(bytes, 4),
                                           fx::get_u32(bytes, 8),  fx::get_u32(bytes, 12),
                                           fx::get_u32(bytes, 16), fx::get_u32(bytes, 20),
                                           fx::get_u32(bytes, 24), fx::get_u32(bytes, 28)};
  const std::array<std::size_t, 4> ends{
      words[4] + std::size_t{words[0]} * sizeof(bw::content::CollisionPartRecord),
      words[5] + std::size_t{words[1]} * 12U, words[6] + std::size_t{words[2]} * 4U,
      words[7] + std::size_t{words[3]}};
  const std::array<std::size_t, 4> next{words[5], words[6], words[7], bytes.size()};
  for (std::size_t section = 0; section < ends.size(); ++section) {
    require(next[section] % 16U == 0U, section, "the next boundary is 16-aligned");
    for (std::size_t at = ends[section]; at < next[section]; ++at) {
      require(bytes[at] == std::byte{0}, section, "a padding byte is zero");
    }
  }
  bw::content::CollisionPayloadView view;
  require(bw::content::decode_collision_payload(bytes, view).ok(), "the decoder accepts it");
  require(view.part_count() == 2U, "two parts");
  for (std::uint32_t p = 0; p < 2U; ++p) {
    const bw::content::CollisionPartRecord record = view.part(p);
    const cc::CollisionPartData& part = data.parts[p];
    require(record.category == part.category && record.use == part.use &&
                record.double_sided == part.double_sided,
            p, "the part's words");
    for (const auto& [range, mesh] :
         {std::pair{record.simple, &part.simple}, std::pair{record.complex, &part.complex}}) {
      const std::span<const float> positions = view.positions(range);
      const std::span<const std::uint32_t> indices = view.indices(range);
      const std::span<const std::uint8_t> surfaces = view.surfaces(range);
      require(std::vector<float>(positions.begin(), positions.end()) == mesh->positions, p,
              "positions");
      require(std::vector<std::uint32_t>(indices.begin(), indices.end()) == mesh->indices, p,
              "indices");
      require(std::vector<std::uint8_t>(surfaces.begin(), surfaces.end()) == mesh->surfaces, p,
              "surfaces");
    }
  }

  // The header's words and part 0's record (collision_payload.hpp, layout).
  constexpr std::size_t kPartCount = 0;
  constexpr std::size_t kPartsOffset = 16;
  constexpr std::size_t kPositionsOffset = 20;
  constexpr std::size_t kSurfacesOffset = 28;
  const std::size_t part0 = fx::get_u32(bytes, kPartsOffset);
  const std::size_t part1 = part0 + sizeof(bw::content::CollisionPartRecord);
  const auto patched = [&](std::size_t at, std::uint32_t value) {
    std::vector<std::byte> copy = bytes;
    fx::put_u32(copy, at, value);
    return copy;
  };
  std::vector<std::byte> shifted(bytes.size() + 4U);
  std::copy(bytes.begin(), bytes.end(), shifted.begin() + 1);
  struct Row {
    std::vector<std::byte> bytes;
    std::span<const std::byte> view;
    bw::content::CollisionPayloadError error;
    std::uint32_t part;
  };
  using E = bw::content::CollisionPayloadError;
  std::array rows{
      Row{{},
          std::span<const std::byte>(shifted).subspan(1, bytes.size()),
          E::PayloadMisaligned,
          0},
      Row{{}, std::span<const std::byte>(bytes).first(16), E::HeaderTruncated, 0},
      // Four bytes on stays past the parts and before the indices.
      Row{patched(kPositionsOffset, fx::get_u32(bytes, kPositionsOffset) + 4U),
          {},
          E::SectionMisaligned,
          0},
      Row{patched(kSurfacesOffset, static_cast<std::uint32_t>(bytes.size() + 16U)),
          {},
          E::SectionOutOfBounds,
          0},
      Row{patched(kPartCount, 0), {}, E::PartCountInvalid, 0},
      Row{patched(part1 + 16U + 4U, 1000), {}, E::RangeOutOfBounds, 1},
      Row{patched(part0 + 4U, 3), {}, E::FieldInvalid, 0},
  };
  for (std::size_t r = 0; r < rows.size(); ++r) {
    const std::span<const std::byte> input =
        rows[r].bytes.empty() ? rows[r].view : std::span<const std::byte>(rows[r].bytes);
    const bw::content::CollisionPayloadFailure decoded =
        bw::content::decode_collision_payload(input, view);
    // The part is promised for RangeOutOfBounds and FieldInvalid only.
    const bool names_part =
        rows[r].error == E::RangeOutOfBounds || rows[r].error == E::FieldInvalid;
    require(decoded.error == rows[r].error && (!names_part || decoded.part == rows[r].part), r,
            "decode error");
  }
  cc::CollisionAssetData refused = data;
  refused.parts[0].simple.surfaces = {1, 2};
  require(cc::encode_collision_payload(refused, failure).empty() &&
              failure.error == E::FieldInvalid && failure.part == 0U,
          "a malformed mesh is refused as FieldInvalid and not written");
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"read_record", &read_record},
    Scenario{"classes_and_build", &classes_and_build},
    Scenario{"payload_round_trip", &payload_round_trip},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }
