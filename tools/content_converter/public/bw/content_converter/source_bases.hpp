#ifndef BW_CONTENT_CONVERTER_SOURCE_BASES_HPP
#define BW_CONTENT_CONVERTER_SOURCE_BASES_HPP

#include "bw/math/frame/basis.hpp"

// Responsibility: the two bases the converter's inputs are stated in, each
// with its change into the engine's frame (bw/math/frame/basis.hpp). Each
// input datum is changed exactly once, by the basis of the file it was
// read from; no datum passes through both.
//
//   kExportBasis    the exported characters' binary glTF: right-handed,
//                   +y up, metres, a character's front along -z and her
//                   right along +x. Engine = (-z, x, y); determinant -1, so
//                   a rotation's vector part becomes (z, -x, -y) and a
//                   per-axis scale (z, x, y).
//   kOriginalBasis  the original game's own vectors, read from its files
//                   or written from them in an authored description, as
//                   the game stores them: left-handed, +y up, a
//                   character's front along -z and her left along +x.
//                   Engine = (-z, -x, y); determinant +1, a rotation, so a
//                   triangle's winding is kept. The export is this basis
//                   with x negated, which is why a value the export carries
//                   in the original's numbers (the stored tangent,
//                   character_import.hpp) takes this basis and not the
//                   export's.
namespace bw::content_converter {

inline constexpr math::AxisBasis kExportBasis{{2, 0, 1}, {-1, 1, 1}};
inline constexpr math::AxisBasis kOriginalBasis{{2, 0, 1}, {-1, -1, 1}};

static_assert(math::valid(kExportBasis) && math::determinant(kExportBasis) == -1);
static_assert(math::valid(kOriginalBasis) && math::determinant(kOriginalBasis) == 1);

} // namespace bw::content_converter

#endif
