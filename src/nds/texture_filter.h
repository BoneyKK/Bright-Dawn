// How a smoothed texture is sampled (PolygonRenderer::TextureFilter
// Bilinear and ThreePoint), the same in the processor's renderer
// (nds/polygon_renderer.cpp) and both of the graphics hardware's
// (app/shaders/raster.comp, scene.frag).
//
// Weights: a point is taken in sixteenths of a texel, half a texel back (a
// texel's middle is half a texel into it), so that (s0, t0) is the texel up
// and to the left of it and (fs, ft) how far on it is, 0 to 15. Its four
// texels (s0, t0), (s0 + 1, t0), (s0, t0 + 1), (s0 + 1, t0 + 1) are weighed
// in 256ths:
// - bilinear: each by how near it is, across and down;
// - three-point (the N64's): the three corners of the half of the square
//   the point is in (the top left half where fs + ft < 16), each by the
//   point's place in that triangle; the fourth weighs nothing.
//
// Seams: a model is drawn from pictures that lie side by side in its
// textures, and a texture can be set to repeat although a model's polygons
// only use it once. Where a polygon's side is not continued by another
// polygon (with the same corners, texture and texture coordinates), the
// texels past that side are not the polygon's: another picture of the
// texture, or the far side of it, repeated. The DS never shows them on that
// polygon, as it takes the one texel a pixel falls on; a smoothed pixel
// near the side would mix them in, as a line of another colour (a seam).
// So such sides are kept for each polygon (HardwareScene::Seam), and a
// texel is left out of the mix if it is wholly past one of them; the
// others are weighed as they are, and the weights scaled up to the whole.
// Sides that other polygons continue (a model's faces in one picture, a
// floor of repeated tiles) leave the texels past them in, so the mix goes
// on smoothly across them.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "nds/geometry_engine.h"
#include "nds/hardware_scene.h"

namespace bd::nds::texture_filter {

// The weights of the four texels, in 256ths (see above).
std::array<std::uint32_t, 4> weights(bool three_point, unsigned fs, unsigned ft);

// Whether texel (s, t) (before it is repeated or held at the edge) is the
// polygon's: not wholly past one of its seams, `count` from `first`.
bool polygons_texel(const std::vector<HardwareScene::Seam>& seams, std::uint32_t first, std::uint32_t count, int s, int t);

// The seam for a side from (s0, t0) to (s1, t1) (sixteenths of a texel) of
// a polygon whose texture coordinates go round counterclockwise (in the
// texture, s to the right and t down) if `counterclockwise`.
HardwareScene::Seam seam_for(int s0, int t0, int s1, int t1, bool counterclockwise);

// A polygon's seams: `first` in the list, and how many (0 to 10).
struct Seams {
  std::uint32_t first = 0, count = 0;
};

// The seams of each polygon of `frame` for which `filtered` is true, added
// to `seams`; others have none. The corners of an uncut polygon of a strip
// are taken in the order around it (GeometryEngine::Polygon::strip_order).
std::vector<Seams> find_seams(const GeometryEngine::Frame& frame, const std::vector<bool>& filtered,
                              std::vector<HardwareScene::Seam>& seams);

}  // namespace bd::nds::texture_filter
