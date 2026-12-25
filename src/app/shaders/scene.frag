// A pixel of the 3D scene: the vertex colour, mixed with a texel of the
// texture atlas (or four, mixed, with flag 256; three with 2048 too) as the polygon asks (modulated, as a decal, or with the toon
// table), written with its colour times its alpha; and, for fog, its depth
// (24 bits) and whether it takes fog (the pipelines keep the depth where the polygon keeps its depth, and
// the mark where every polygon drawn on the pixel takes fog); and the number
// of the opaque polygon drawn there, and whether the pixel is on its
// polygon's edge, for outlines above the DS's resolution (only the
// pipelines of opaque pixels write them).
//
// On the edge: as the DS marks a pixel of a polygon's edge (a pixel its
// sides cross on that line, nds::PolygonRenderer::Pixel::edge), where a
// side of the polygon is less than half a DS pixel away, across or down,
// whichever is the nearer way (as a side crosses the DS pixel whose middle
// is that near): not at the cuts between the triangles of one polygon, nor
// where two polygons go through each other.
//
// Above 1x, a texture that is a display capture the graphics hardware keeps
// (nds::HardwareScene::Texture::capture; the game reads a capture back as
// a texture) takes its colours from that capture, at its resolution, not
// from the DS's texels: each texel is the capture's pixels that its bank's
// pixel stands for, the part of it the point is in. Its alpha is the
// texel's, as are the texels the capture did not write.
//
// Above 1x too, a texture a mod has a finer picture for (nds::
// HardwareScene::Texture::fine) is read from that, some whole number of
// times as fine, with the same wrapping, seams and filter; where a pixel
// covers a texel or more, from the texture itself, which is the finer one's
// average (finer_texel()).
//
// Compiled three times, and each again with NO_COLOUR (tools/shaders/compile.py):
// - With WHOLE, for opaque polygons nothing of which is left out
//   (nds::HardwareScene::Run::whole): the graphics hardware tests and keeps
//   the depth first, and does not run this for a pixel behind what is drawn.
// - As it is, the depth is the graphics hardware's too, but whether a pixel
//   is drawn is known only at the end: some devices then test it only there.
// - With WRITES_DEPTH, it works out the depth itself, and is run for every
//   pixel: for polygons drawn where they are as near, within the DS's
//   margin, and where the depth buffer cannot hold depths by w
//   (app/hardware_3d.h).
// With NO_COLOUR, for the pass before MSAA's, which draws the colour: all
// but the colour is as without it, the alpha worked out by the same sums,
// as far as it says which pixels are drawn.
#version 450

layout(location = 0) in vec2 v_texel;
layout(location = 1) in vec4 v_colour;
layout(location = 2) flat in uvec4 v_info;
layout(location = 3) in float v_w_depth;
layout(location = 4) noperspective in vec3 v_corner;
layout(location = 5) noperspective in vec2 v_place;
// With MSAA, a pixel the polygon covers in part can have its middle, where
// v_texel is taken, past the polygon's edge: the texel there is another
// part's of the texture. This is taken where the polygon is.
layout(location = 6) centroid in vec2 v_texel_inside;

#ifdef NO_COLOUR
layout(location = 0) out vec4 o_fog;
layout(location = 1) out vec4 o_number;
#else
layout(location = 0) out vec4 o_colour;
layout(location = 1) out vec4 o_fog;
layout(location = 2) out vec4 o_number;  // r: the polygon number / 63; g: 1 on its edge; b: 1 (kept for any polygon); a: 1.
#endif

layout(set = 2, binding = 0) uniform sampler2D u_atlas;
// The kept capture textures are read from (app/hardware_3d.h): its bank
// laid out as 256 by 256 pixels, u_kept.x times as large, the bank's
// columns from u_kept.y on.
layout(set = 2, binding = 1) uniform sampler2D u_capture;
// The atlas of mods' finer pictures. For a texture that has one, v_info.y
// has from bit 12 (three bits) how many times as fine it is, less 1, and in
// bit 15 whether it has an alpha of its own; v_info.z has from bit 16 its
// place in steps of 16 pixels, eight bits each way.
layout(set = 2, binding = 2) uniform sampler2D u_finer;
// The sides of smoothed polygons that no other polygon goes on from
// (nds::HardwareScene::Seam): x, y the way into the polygon; z, w a corner
// of the side, in sixteenths of a texel. A polygon's are in v_info.w: how
// many from bit 13 (four bits), the first from bit 17.
layout(std430, set = 2, binding = 3) readonly buffer Seams { ivec4 seams[]; };
layout(set = 3, binding = 0) uniform Scene {
  vec4 u_toon[32];
  // x: the alpha under which nothing is drawn; y: 1 for highlight; z: which
  // pixels are drawn: 0 all, as they are; 1 all, as opaque ones; 2 those of
  // less than full alpha; 3 those of full alpha, as opaque ones (the DS
  // draws those of a translucent polygon so); w: 1 where depths are w
  // (nds::HardwareScene::depth_is_w).
  vec4 u_options;
  // x: how many pixels a DS pixel is wide; y: for a polygon drawn where it
  // is as near, how much further it may be (the DS's margin, 0 to 1); z: 1
  // where the depth buffer holds 1 / w (scene.vert); w: 1 for a polygon
  // drawn where it is as near with MSAA, over depths of the graphics
  // hardware's own.
  vec4 u_edge;
  // The textures read from u_capture, by v_info.z from bit 12 (four bits)
  // less 1: x, the pixel of its bank that texel (0, 0) is in; y, how many
  // of its texels, from the first, row after row, are the capture's.
  uvec4 u_captured[8];
  // x: how many of u_capture's pixels a pixel of its bank is, each way;
  // y: where the bank's columns start in it.
  vec4 u_kept;
};

// A texel coordinate inside a texture `size` texels wide: repeated (every
// other time mirrored, if asked) or held at the edge.
int wrapped(int c, int size, bool repeat, bool flip) {
  if (!repeat) return clamp(c, 0, size - 1);
  if (flip && (c & size) != 0) c = -1 - c;
  return c & (size - 1);
}

// Texel `st` of the texture at `place` in the atlas, `size` texels, wrapped
// as `flags` say: never a neighbour's in the atlas.
// With `finer` more than 1, of its finer picture (`place` and `size` are
// then that one's), which wraps as the texture does: its texels are so many
// each way.
vec4 atlas_texel(ivec2 st, ivec2 place, ivec2 size, uint flags, int finer) {
  if (finer > 1) {
    const ivec2 texel = ivec2(floor(vec2(st) / float(finer)));
    ivec2 sub = st - texel * finer;
    const ivec2 texels = size / finer;
    for (int a = 0; a < 2; ++a) {
      const bool repeat = (flags & (8u << uint(a))) != 0u, flip = (flags & (32u << uint(a))) != 0u;
      if (!repeat) {
        st[a] = clamp(st[a], 0, size[a] - 1);
      } else {
        int t = texel[a];
        if (flip && (t & texels[a]) != 0) {
          t = -1 - t;
          sub[a] = finer - 1 - sub[a];
        }
        st[a] = (t & (texels[a] - 1)) * finer + sub[a];
      }
    }
    return texelFetch(u_finer, place + st, 0);
  }
  st.x = wrapped(st.x, size.x, (flags & 8u) != 0u, (flags & 32u) != 0u);
  st.y = wrapped(st.y, size.y, (flags & 16u) != 0u, (flags & 64u) != 0u);
  return texelFetch(u_atlas, place + st, 0);
}

// Of a texture read from u_capture (`captured`, an entry of u_captured):
// the colour at `sub` (0 to u_kept.x - 1 each way) of texel `st`, before it
// is wrapped as `flags` say (in a mirrored repeat, `sub` is mirrored too;
// held at an edge, the edge's side of the texel); `otherwise` where the
// texel is not the capture's.
vec3 captured_colour(ivec2 st, ivec2 sub, ivec2 size, uint flags, uvec4 captured, vec3 otherwise) {
  const int k = int(u_kept.x + 0.5);
  for (int a = 0; a < 2; ++a) {
    const bool repeat = (flags & (8u << uint(a))) != 0u, flip = (flags & (32u << uint(a))) != 0u;
    if (!repeat) {
      if (st[a] < 0) sub[a] = 0;
      else if (st[a] >= size[a]) sub[a] = k - 1;
      st[a] = clamp(st[a], 0, size[a] - 1);
    } else {
      if (flip && (st[a] & size[a]) != 0) {
        st[a] = -1 - st[a];
        sub[a] = k - 1 - sub[a];
      }
      st[a] &= size[a] - 1;
    }
  }
  const uint i = uint(st.y * size.x + st.x);
  if (i >= captured.y) return otherwise;
  const uint p = (captured.x + i) & 0xFFFFu;
  return texelFetch(u_capture, ivec2(int(p & 255u) * k + sub.x + int(u_kept.y), int(p >> 8u) * k + sub.y), 0).rgb;
}

// The colour of a texture read from u_capture at `fine`, the texel
// coordinates of this pixel (not moved to its DS pixel's corner), where the
// DS takes texel `st`: the part of that texel the point is in. Smoothed
// (flag 256): blended between the four nearest of the capture's pixels.
vec3 captured_texel(vec2 fine, ivec2 st, ivec2 size, uint flags, uvec4 captured, vec3 otherwise) {
  const int k = int(u_kept.x + 0.5);
  if ((flags & 256u) == 0u) {
    const ivec2 sub = clamp(ivec2(floor(fract(fine) * float(k))), ivec2(0), ivec2(k - 1));
    return captured_colour(st, sub, size, flags, captured, otherwise);
  }
  const vec2 p = fine * float(k) - 0.5;
  const ivec2 first = ivec2(floor(p));
  const vec2 f = p - vec2(first);
  vec3 c[4];
  for (int n = 0; n < 4; ++n) {
    const ivec2 q = first + ivec2(n & 1, n >> 1);
    // Its texel, and where in it, rounding down.
    const ivec2 texel = ivec2(floor(vec2(q) / float(k)));
    c[n] = captured_colour(texel, q - texel * k, size, flags, captured, otherwise);
  }
  return mix(mix(c[0], c[1], f.x), mix(c[2], c[3], f.x), f.y);
}

// Whether texel `st`, before it is repeated or held, is the polygon's: not
// wholly past one of its seams (nds::texture_filter::polygons_texel). Of a
// picture `finer` times as fine, by its own smaller texels.
bool polygons_texel(ivec2 st, int finer) {
  const uint first = v_info.w >> 17, count = (v_info.w >> 13) & 15u;
  for (uint i = first; i < first + count; ++i) {
    const ivec4 seam = seams[i];
    if (finer > 1) {
      // In sixteenths of its texels: whole numbers, but too large for 32 bits.
      const vec2 away = vec2(16 * st + 8 - finer * seam.zw);
      if (dot(vec2(seam.xy), away) + 8.0 * float(abs(seam.x) + abs(seam.y)) <= 0.0) return false;
      continue;
    }
    const ivec2 d = clamp(16 * st + 8 - seam.zw, ivec2(-65536), ivec2(65536));
    if (seam.x * d.x + seam.y * d.y + 8 * (abs(seam.x) + abs(seam.y)) <= 0) return false;
  }
  return true;
}

// Mixed from the four texels whose middles are around the point, or three
// of them (flag 2048, the N64's: the corners of the half of their square
// the point is in, by its place in that triangle), leaving out those past a
// seam, as nds::PolygonRenderer::smoothed_texel() mixes them: with an alpha
// of their own (flag 512), by weight and alpha, so that what is not there
// does not darken what is; else drawn where at least half the weight is
// there, from what is.
vec4 smoothed_texel(vec2 at, ivec2 place, ivec2 size, uint flags, int finer) {
  vec2 st = at - 0.5;
  ivec2 first = ivec2(floor(st));
  vec2 f = st - vec2(first);
  float weights[4];
  if ((flags & 2048u) == 0u) {
    weights = float[4]((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
  } else if (f.x + f.y < 1.0) {
    weights = float[4](1.0 - f.x - f.y, f.x, f.y, 0.0);
  } else {
    weights = float[4](0.0, 1.0 - f.y, 1.0 - f.x, f.x + f.y - 1.0);
  }
  vec4 texels[4];
  float whole = 0.0;
  for (int i = 0; i < 4; ++i) {
    const ivec2 texel = first + ivec2(i & 1, i >> 1);
    if (weights[i] > 0.0 && !polygons_texel(texel, finer)) weights[i] = 0.0;
    texels[i] = weights[i] > 0.0 ? atlas_texel(texel, place, size, flags, finer) : vec4(0.0);
    whole += weights[i];
  }
  // None of them (a polygon too thin for a texel): the one it falls on.
  if (whole <= 0.0) return atlas_texel(ivec2(floor(at)), place, size, flags, finer);
  vec3 parts = vec3(0.0);
  float sum = 0.0;
  bool own_alpha = (flags & 512u) != 0u;
  for (int i = 0; i < 4; ++i) {
    float w = own_alpha ? weights[i] * texels[i].a : (texels[i].a > 0.0 ? weights[i] : 0.0);
    parts += w * texels[i].rgb;
    sum += w;
  }
  if (own_alpha) return sum > 0.0 ? vec4(parts / sum, sum / whole) : vec4(0.0);
  return sum >= 0.5 * whole ? vec4(parts / sum, 1.0) : vec4(0.0);
}

// The texel here of a texture's finer picture, `finer` times as fine, whose
// texture is `size` texels: `at` in the texture's texels, which change by
// `per_x` and `per_y` for a pixel across and down. A pixel that covers more
// than one of the picture's gets the average of points across it (as far as
// it is the polygon's): in the distance the picture then goes over into the
// texture, and does not flicker.
vec4 finer_texel(vec2 at, vec2 per_x, vec2 per_y, vec3 corner_x, vec3 corner_y, ivec2 size, uint flags, int finer) {
  const ivec2 place = ivec2(int((flags >> 16) & 255u), int(flags >> 24)) * 16;
  const bool smooth_ = (flags & 256u) != 0u, own_alpha = (v_info.y & 0x8000u) != 0u;
  // Mixed texels cover two each way by themselves.
  const float reach = float(finer) * (smooth_ ? 0.5 : 1.0);
  const int across = clamp(int(ceil(length(per_x) * reach - 0.01)), 1, 4);
  const int down = clamp(int(ceil(length(per_y) * reach - 0.01)), 1, 4);
  const uint sides = (v_info.w >> 10) & 7u;
  vec4 sum = vec4(0.0);
  float count = 0.0;
  for (int j = 0; j < down; ++j) {
    for (int i = 0; i < across; ++i) {
      const vec2 o = (vec2(i, j) + 0.5) / vec2(across, down) - 0.5;
      const vec3 corner = v_corner + o.x * corner_x + o.y * corner_y;
      if (across * down > 1 && (((sides & 1u) != 0u && corner.x < 0.0) || ((sides & 2u) != 0u && corner.y < 0.0) ||
                                ((sides & 4u) != 0u && corner.z < 0.0)))
        continue;
      const vec2 p = (at + o.x * per_x + o.y * per_y) * float(finer);
      const vec4 texel = smooth_ ? smoothed_texel(p, place, size * finer, flags, finer)
                                 : atlas_texel(ivec2(floor(p)), place, size * finer, flags, finer);
      sum += vec4(texel.rgb * texel.a, texel.a);
      count += 1.0;
    }
  }
  if (count == 0.0) return atlas_texel(ivec2(floor(at * float(finer))), place, size * finer, flags, finer);
  if (sum.a <= 0.0) return vec4(0.0);
  const float alpha = sum.a / count;
  return vec4(sum.rgb / sum.a, own_alpha ? alpha : alpha >= 0.5 - 1e-4 ? 1.0 : 0.0);
}

// 1 where a side of the polygon (v_info.w from bit 10, a bit for each side
// of the triangle) is less than half a DS pixel away, across or down: the
// distance to a side is the part of the corner across from it, over how
// fast that part changes the way it changes most.
float on_edge() {
  const vec3 step = max(abs(dFdx(v_corner)), abs(dFdy(v_corner)));
  const vec3 away = v_corner / max(step, vec3(1e-7));
  const uint sides = (v_info.w >> 10) & 7u;
  float nearest = 1e9;
  for (int k = 0; k < 3; ++k)
    if ((sides & (1u << uint(k))) != 0u) nearest = min(nearest, away[k]);
  return nearest < 0.5 * u_edge.x ? 1.0 : 0.0;
}

// The polygon's colour and alpha here; with NO_COLOUR, the alpha alone is
// right, and with WHOLE too, nothing is (all is drawn, whatever it is).
vec4 polygon_colour() {
#if defined(NO_COLOUR) && defined(WHOLE)
  return vec4(1.0);
#else
  const uint flags = v_info.z;
  const uint mode = flags & 3u;
  vec4 colour = v_colour;
  // Without perspective (nds::HardwareScene::kFlat), the texel coordinates
  // at the top left corner of this DS pixel, where the DS takes them: how
  // they change for a DS pixel across and down, back from here.
  const vec2 per_x = dFdx(v_texel), per_y = dFdy(v_texel);
  const float across = dFdx(v_place.x), down = dFdy(v_place.y);
  const vec3 corner_x = dFdx(v_corner), corner_y = dFdy(v_corner);
#ifdef NO_COLOUR
  // Only a texture that is not a decal has a say in the alpha.
  if ((flags & 4u) == 0u || mode == 1u) return v_colour;
#endif
  vec3 toon = u_toon[clamp(int(v_colour.r * 63.0 + 0.5) / 2, 0, 31)].rgb;  // By the red part.
  bool highlight = u_options.y > 0.5;
  if ((flags & 4u) != 0u) {
    ivec2 size = ivec2(int(v_info.y & 0xFFFu), int(v_info.y >> 16));
    ivec2 place = ivec2(int(v_info.x & 0xFFFFu), int(v_info.x >> 16));
    vec2 at = v_texel_inside;
    if ((flags & 1024u) != 0u && abs(across) > 1e-6 && abs(down) > 1e-6) {
      at = v_texel;
      const vec2 inside = fract(v_place);
      // The DS's coordinates are whole sixteenths of a texel: one that is
      // on a texel's first is not taken as the one before for want of
      // precision.
      at -= inside.x / across * per_x + inside.y / down * per_y;
      at += 1.0 / 1024.0;
    }
    const int finer = int((v_info.y >> 12) & 7u) + 1;
    vec4 texel;
    if (finer > 1 && max(length(per_x), length(per_y)) < 0.999) {
      vec2 inside_at = v_texel_inside;
      if ((flags & 1024u) != 0u && abs(across) > 1e-6 && abs(down) > 1e-6) {
        // The texel the DS takes for all of a DS pixel, spread over it: one
        // that runs right to left (or up) starts a DS pixel further on.
        inside_at -= min(per_x / across, vec2(0.0)) + min(per_y / down, vec2(0.0));
      }
      texel = finer_texel(inside_at, per_x, per_y, corner_x, corner_y, size, flags, finer);
    } else {
      texel = (flags & 256u) != 0u ? smoothed_texel(at, place, size, flags, 1)
                                   : atlas_texel(ivec2(floor(at)), place, size, flags, 1);
    }
#ifdef NO_COLOUR
    return vec4(0.0, 0.0, 0.0, texel.a * v_colour.a);
#endif
    const uint captured = (flags >> 12) & 15u;
    if (captured != 0u && texel.a > 0.0)
      texel.rgb = captured_texel(v_texel_inside, ivec2(floor(at)), size, flags, u_captured[captured - 1u], texel.rgb);
    if (mode == 0u) {
      colour = texel * v_colour;
    } else if (mode == 1u) {
      colour = vec4(mix(v_colour.rgb, texel.rgb, texel.a), v_colour.a);
    } else if (highlight) {
      colour = vec4(min(texel.rgb * v_colour.rgb + toon, 1.0), texel.a * v_colour.a);
    } else {
      colour = vec4(texel.rgb * toon, texel.a * v_colour.a);
    }
  } else if (mode == 2u) {
    colour.rgb = highlight ? min(v_colour.rgb + toon, 1.0) : toon;
  }
  return colour;
#endif
}

void main() {
  // Before anything is discarded, while the pixels around are there.
  const float edge = on_edge();
#ifdef WRITES_DEPTH
  const float slope = u_edge.w > 0.5 ? 0.5 * fwidth(gl_FragCoord.z) : 0.0;
#endif
  vec4 colour = polygon_colour();
#ifdef WHOLE
  colour.a = 1.0;
#else
  if (colour.a < u_options.x) discard;
  int which = int(u_options.z + 0.5);
  bool full = colour.a >= 1.0 - 0.5 / 63.0;
  if ((which == 2 && full) || (which == 3 && !full)) discard;
  if (which == 1 || which == 3) colour.a = 1.0;
#endif
#ifndef NO_COLOUR
  o_colour = vec4(colour.rgb * colour.a, colour.a);
#endif
  // Depth by z goes in proportion across the screen, as the graphics
  // hardware takes it; depth by w with perspective.
  float d = clamp(u_options.w > 0.5 ? v_w_depth : gl_FragCoord.z, 0.0, 1.0);
#ifdef WRITES_DEPTH
  // Tested (as near or nearer) less the margin; the depth kept is the same
  // within it. With MSAA, what is below has a depth for each point of the
  // pixel and this has one for all: less how far it goes to the farthest.
  // That is taken of the depth as the buffer holds it, z or 1 / w: it goes
  // in proportion across the screen, so it slopes the same everywhere. How
  // far w itself goes from a pixel to the next has no end at the horizon,
  // where it would bring a polygon in front of everything.
  const float kNearest = 1.0 / 16777216.0;
  const float kept = max(d - u_edge.y, 0.0);
  gl_FragDepth = u_edge.z > 0.5 ? min(kNearest / max(kept, kNearest) + slope, 1.0) : max(kept - slope, 0.0);
#endif
  uint depth = uint(d * 16777215.0 + 0.5);
  o_number = vec4(float(v_info.w & 63u) / 63.0, edge, 1.0, 1.0);
  o_fog = vec4(vec3(uvec3(depth >> 16, (depth >> 8) & 255u, depth & 255u)) / 255.0, (v_info.z & 128u) != 0u ? 1.0 : 0.0);
}
