// Two uses, by u_capture.x:
//
// A screen (0): the main engine's screen with the 3D scene put in where it
// is marked (nds::DisplayEngine::kMark3D, here the alpha byte), a pixel of
// it mixed as the mark says, then given the master brightness. A kept
// display capture (u_put) is put in too, under the scene, where the screen
// is marked as showing one (nds::DisplayEngine::kCapturedBelow): at its own
// resolution, through the map of each line (put_map: as the DS shows a
// bitmap background turned and made larger or smaller).
//
// A display capture (1), into a bank of 256 by 256 pixels (nds::
// CaptureRecipe): for each of its pixels that the capture writes, the first
// source (the main engine's picture with the scene put in, or the scene
// alone), the second (a bank), or the two blended; five bits a part, as the
// DS keeps them in video memory, and blended as nds::Display does. The
// first source can have a kept capture put in, as a screen has.
//
// Where the scene is put in: its pixels as the scene pass drew them, with
// fog as the DS does it (nds::HardwareScene::fog); but outlines and
// anti-aliased edges as raster.comp and finish.comp drew them, as the
// processor does. At the DS's resolution all its pixels are theirs. Above
// it, outlines as outline.frag found them, once for each scene, from the
// edges of the scene's opaque polygons (edges.frag): its colour mixed over
// the scene's pixel as far as it covers it, then fog.
//
// The scene is moved across by the 3D layer's scroll (background 0's,
// BG0HOFS) on each line (u_scroll_3d), as the DS moves its 3D picture:
// pixel for pixel at its resolution, scale times as many pixels above it.
// The DS's 3D picture is 256 pixels of a ring of 512: what moves past its
// edge leaves the 3D layer empty there, never repeated. A wide scene is
// moved as a whole: its sides come in over the screen's 256 columns, and
// the layer is empty only past the wide scene's own edges.
//
// Widescreen (u_wide.x is 1): the scene is wider than the screen's 256
// columns, which are in its middle; a screen is drawn as wide as the scene,
// and at its sides it is the scene alone on the lines that show it (u_wide_rows),
// with the effect the DS's screen gives the 3D at that line's end, and the
// master brightness; elsewhere black. Where the processor drew the 2D
// picture further at its sides (u_sides, nds::DisplayEngine::set_sides),
// those pixels are put together as the screen's are. Else, where the line's end shows a kept
// capture put in, the sides show it there too, under the scene. A kept
// capture is as wide as the scene, its bank's 256 columns in the middle: a
// capture of all of each line of a bank has sides made as a screen's are
// (the second source's sides too, if it is a kept capture); others' sides
// are black. Where the put map is for a capture the game has changed since
// (u_put_sides.x; as a menu blurs the field under it), the sides show the
// capture blurred as the game blurred it (u_put_sides.y: a box that many DS
// pixels each way), lighter or darker as the game made it (u_put_sides.z);
// the screen's 256 columns are as they are (u_put_sides.x is 1), or, with
// the modern effects (2), show it so too where they are marked: at the
// capture's own resolution, blurred smoothly (blurred_smooth()), not the
// 256 by 192 pixels of video memory.
#version 450

layout(location = 0) in vec2 v_place;
layout(location = 0) out vec4 o_colour;

layout(set = 2, binding = 0) uniform sampler2D u_screen;  // 256 by 192; alpha: the mark.
layout(set = 2, binding = 1) uniform sampler2D u_scene;   // Colour times alpha, and alpha.
// For a capture: the second source: a bank, or a kept capture where
// u_put_info.y is 1.
layout(set = 2, binding = 2) uniform sampler2D u_second;
layout(set = 2, binding = 3) uniform sampler2D u_fog_marks;  // The scene's depths, and alpha 1 where fog is taken.
// outline.frag's: for each pixel of the scene, the outline's colour, and
// how much of the pixel it covers (alpha). Only inside u_outline_bounds.
layout(set = 2, binding = 4) uniform sampler2D u_outlines;
// A kept capture put in where marked (u_put_info.x is 1).
layout(set = 2, binding = 5) uniform sampler2D u_put;
// Widescreen: the screen's pixels at its sides, as u_screen holds its own:
// for each line, kSide columns left of it, then kSide right of it (where
// u_put_info.w is 1).
layout(set = 2, binding = 6) uniform sampler2D u_sides;
const int kSide = 44;
// MSAA (u_outline.y): how much of each of the scene's pixels opaque
// polygons cover (alpha), and how much of it the scene covers at all
// (blue: translucent ones and a clear colour with an alpha too).
layout(set = 2, binding = 7) uniform sampler2D u_coverage;
// finish.comp's pixels: six bits each of red, green, blue and alpha, plus
// 1 << 24 where they are to be taken.
layout(std430, set = 2, binding = 8) readonly buffer Finished { uint finished[]; };
// For each line, where u_put shows (nds::CaptureLines), two each: in 256ths
// of a pixel, the place at its start (x, y) and the step across (z, w);
// then the step down within the line (x, y), the bank's row where the
// bitmap starts (z), and (w) 1 where shown, plus 2 where it repeats, plus
// its rows times 4.
layout(std430, set = 2, binding = 9) readonly buffer PutMap { vec4 put_map[]; };
layout(set = 3, binding = 0) uniform Compose {
  vec4 u_brightness;  // x: 1 towards white, 2 towards black, else none; y: how far, 0 to 1.
  // x: 0 a screen, 1 a capture. y: 1 for the modern effects (above 1x or
  // widescreen; see below), 0 as the DS does them.
  vec4 u_options;
  // For a capture: x: the source (0 to 2), plus 4 for the 3D alone; y: the
  // two weights, the second times 256; z: width, and height times 65536;
  // w: where it starts in its bank, and where the second source starts in
  // its bank times 65536.
  uvec4 u_capture;
  // finish.comp's pixels: x and y, how many across and down; w: 1 where they
  // are the scene's (u_scene is the scene, not a kept capture).
  uvec4 u_edge;
  // Fog: x: 1 where u_scene is the scene and the frame asks for fog, plus 2
  // for the alpha only; y: the offset; z: the step.
  uvec4 u_fog;
  vec4 u_fog_colour;   // With its alpha.
  vec4 u_clear_colour; // What a pixel with no alpha in u_scene holds.
  uvec4 u_fog_table[8];
  // Outlines (u_outlines): x, 1 where they are drawn. y: 1 where
  // u_coverage holds MSAA's coverage.
  uvec4 u_outline;
  // Where outlines can be, in u_outlines's pixels (the opaque polygons'
  // bounds): left, top, right and bottom, the last two past the last.
  // u_outlines holds nothing outside.
  uvec4 u_outline_bounds;
  // Widescreen: x, 1; y, where the screen's 256 columns start, and z, how
  // much of the width they are (0 to 1); w, 1 where the sides show the
  // scene.
  vec4 u_wide;
  uvec4 u_wide_rows[2];  // The lines whose sides show the scene: a bit each.
  // x: 1 where u_put is put in; y: 1 where u_second is a kept capture; z: 1
  // where there is no scene (what is marked as 3D shows the 2D picture); w:
  // 1 where u_sides holds the sides.
  uvec4 u_put_info;
  // x: 1 where u_put is put in at the sides only; y: blurred by a box that
  // many DS pixels each way; z: then with this added to each part, in
  // sixty-fourths plus 128, a byte each from red. w: 1 where u_put is
  // turned or made larger on some line (sampled smoothly when modern).
  uvec4 u_put_sides;
  // The 3D layer's scroll across on each line, in DS pixels (-256 to 255):
  // two a word, the even line's in the low 16 bits, with its sign.
  uvec4 u_scroll_3d[24];
};

uint fog_density(uint i) { return u_fog_table[i / 4u][i % 4u]; }

// The 24-bit depth a fog mark holds.
uint depth_of(vec4 mark) {
  uvec3 b = uvec3(mark.rgb * 255.0 + 0.5);
  return b.r << 16 | b.g << 8 | b.b;
}

// `scene`, the scene's pixel at `inside`, with fog, by the processor's sums
// (nds::PolygonRenderer).
vec4 fogged(vec4 scene, vec2 inside) {
  if ((u_fog.x & 1u) == 0u) return scene;
  ivec2 size = textureSize(u_fog_marks, 0);
  vec4 mark = texelFetch(u_fog_marks, clamp(ivec2(inside * vec2(size)), ivec2(0), size - 1), 0);
  if (mark.a < 0.5) return scene;
  int offset = int(depth_of(mark)) / 512 - int(u_fog.y);
  int step = int(u_fog.z);
  uint density = fog_density(0u);
  if (step == 0) {
    if (offset > 0) density = fog_density(31u);
  } else if (offset >= 0) {
    int n = offset / step - 1;
    if (n >= 31) {
      density = fog_density(31u);
    } else if (n >= 0) {
      int m = offset % step;
      density = (fog_density(uint(n) + 1u) * uint(m) + fog_density(uint(n)) * uint(step - m)) / uint(step);
    }
  }
  if (density == 127u) density = 128u;
  float k = float(density) / 128.0;
  vec3 c = scene.a > 0.0 ? scene.rgb / scene.a : u_clear_colour.rgb;
  float a = mix(scene.a, u_fog_colour.a, k);
  if ((u_fog.x & 2u) == 0u) c = mix(c, u_fog_colour.rgb, k);
  return vec4(c * a, a);
}

// Six bits as eight, as the DS's screens show them (the top two bits again
// at the bottom).
float eight_bits(uint six) { return float(six << 2 | six >> 4) / 255.0; }

// A colour as video memory keeps it: five bits a part (of the six, the top
// five).
uvec3 five_bits(vec3 c) { return uvec3(c * 255.0 + 0.5) >> 3u; }

// The 3D layer's scroll across on the line at `y` (0 to 1 down the
// screen), in DS pixels.
float scroll_3d(float y) {
  const int line = clamp(int(y * 192.0), 0, 191);
  const uint pair = u_scroll_3d[line / 8][(line / 2) % 4];
  return float(int(pair << (16u - 16u * uint(line & 1))) >> 16);
}

// `inside`, the scene's place for the screen's line at `y`, moved by that
// line's scroll; false where the 3D layer is empty there: past the scene's
// edge (the DS's 256 columns, or a wide scene's).
bool scrolled(inout vec2 inside, float y) {
  const float scroll = scroll_3d(y);
  if (scroll == 0.0) return true;
  // A DS pixel is a 256th of the screen's columns, which are all of the
  // scene or (wide) u_wide.z of it.
  inside.x += scroll / 256.0 * (u_wide.x > 0.5 ? u_wide.z : 1.0);
  return inside.x >= 0.0 && inside.x < 1.0;
}

// How much of the scene's pixel `scene` at `inside` is put over what is
// below it where the DS puts a pixel of the 3D in whole: with MSAA, as far
// as it is covered at an opaque polygon's edge (in part by opaque polygons),
// so that the edge is smooth over the 2D too; else all of it. What is
// translucent beside the edge is put in whole there, so it counts as covered.
float covers(vec2 inside, vec4 scene) {
  if (u_outline.y == 0u) return 1.0;
  const vec4 covered = texture(u_coverage, inside);
  return covered.a > 0.5 / 255.0 && covered.a < 254.5 / 255.0 ? min(max(scene.a, covered.b), 1.0) : 1.0;
}

// The scene's pixel at `inside`: finish.comp's where it is to be taken.
vec4 scene_at(vec2 inside) {
  if (u_edge.w != 0u) {
    const ivec2 size = ivec2(u_edge.xy);
    const ivec2 p = clamp(ivec2(inside * vec2(size)), ivec2(0), size - 1);
    const uint f = finished[uint(p.y) * u_edge.x + uint(p.x)];
    if ((f & (1u << 24)) != 0u) {
      const float a = float((f >> 18) & 63u) / 63.0;
      return vec4(eight_bits(f & 63u), eight_bits((f >> 6) & 63u), eight_bits((f >> 12) & 63u), 1.0) * a;
    }
  }
  if (u_outline.x != 0u) {
    // The outline (outline.frag), over the pixel as far as it covers it.
    const ivec2 size = textureSize(u_outlines, 0);
    const ivec2 p = clamp(ivec2(inside * vec2(size)), ivec2(0), size - 1);
    const ivec4 bounds = ivec4(u_outline_bounds);
    if (all(greaterThanEqual(p, bounds.xy)) && all(lessThan(p, bounds.zw))) {
      const vec4 outline = texelFetch(u_outlines, p, 0);
      if (outline.a > 0.0) {
        const vec4 scene = texture(u_scene, inside);
        const vec3 c = mix(scene.a > 0.0 ? scene.rgb / scene.a : u_clear_colour.rgb, outline.rgb, outline.a);
        const float a = mix(scene.a, 1.0, outline.a);
        return fogged(vec4(c * a, a), inside);
      }
    }
  }
  return fogged(texture(u_scene, inside), inside);
}

// The modern effects (u_options.y), above 1x or in widescreen; at 1x
// without it, all is as the DS does it. A kept capture turned or made
// larger (the swirl at a battle's start) is sampled smoothly between its
// pixels, not as blocks; a capture blended with an earlier one (the
// battles' motion trail, the swirl's) keeps eight bits a part, not the
// five of video memory, so that what it fades does not band; where a
// bitmap that shows a wide capture ends, the capture's sides go on
// (nds::Display::put_in).
bool modern() { return u_options.y > 0.5; }

// How far past either side of its bank a kept capture reaches, in DS
// pixels: as far as the scene in widescreen, else none.
float kept_reach() { return u_wide.x > 0.5 ? u_wide.y / u_wide.z * 256.0 : 0.0; }

// A kept capture's pixel at `bank` (in its bank's pixels; x can be past
// either side, where the capture is wide). Modern and `soft`: blended
// between the four nearest of its pixels. Only where it is turned or made
// larger (u_put_sides.w): put in pixel for pixel, it lands on its own
// pixels, and the four reads would cost much for nothing.
vec3 kept_colour(sampler2D kept, vec2 bank, bool soft) {
  vec2 uv = bank / 256.0;
  if (u_wide.x > 0.5) uv.x = u_wide.y + uv.x * u_wide.z;
  if (!soft || !modern()) return texture(kept, uv).rgb;
  const ivec2 size = textureSize(kept, 0);
  const vec2 p = uv * vec2(size) - 0.5;
  const ivec2 i = ivec2(floor(p));
  const vec2 f = p - vec2(i);
  const ivec2 last = size - 1;
  const vec3 a = texelFetch(kept, clamp(i, ivec2(0), last), 0).rgb;
  const vec3 b = texelFetch(kept, clamp(i + ivec2(1, 0), ivec2(0), last), 0).rgb;
  const vec3 c = texelFetch(kept, clamp(i + ivec2(0, 1), ivec2(0), last), 0).rgb;
  const vec3 d = texelFetch(kept, clamp(i + ivec2(1, 1), ivec2(0), last), 0).rgb;
  return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// The same, blurred by a box `r` DS pixels each way: a pixel every DS pixel
// across it (3 by 3 for the game's r = 1), at most 5 by 5.
vec3 blurred_kept(sampler2D kept, vec2 bank, float r) {
  const int n = min(int(r + 0.5), 2);
  const float step = r / float(n);
  vec3 sum = vec3(0.0);
  for (int j = -n; j <= n; ++j)
    for (int i = -n; i <= n; ++i) {
      vec2 p = bank + vec2(float(i), float(j)) * step;
      p.y = clamp(p.y, 0.0, 255.5);
      sum += kept_colour(kept, p, false);
    }
  return sum / float((2 * n + 1) * (2 * n + 1));
}

// The modern version: the same box (2r + 1 DS pixels across, as the
// game's), at the capture's own resolution: taps less than half a DS pixel
// apart for the game's usual box (r = 1), at most 9 by 9 of them, each
// blended between the four nearest pixels, so the field under a menu is
// soft and even, not in blocks of DS pixels.
vec3 blurred_smooth(sampler2D kept, vec2 bank, float r) {
  const float half_width = r + 0.5;
  const int n = min(int(ceil(2.0 * half_width)), 4);
  const float step = (half_width - 0.25) / float(n);
  vec3 sum = vec3(0.0);
  for (int j = -n; j <= n; ++j)
    for (int i = -n; i <= n; ++i) {
      vec2 p = bank + vec2(float(i), float(j)) * step;
      p.y = clamp(p.y, 0.0, 255.5);
      sum += kept_colour(kept, p, true);
    }
  return sum / float((2 * n + 1) * (2 * n + 1));
}

// Where in its bank u_put shows at `at` of the screen; false where it shows
// nothing. Past the bank's sides (`sides`), as far as the capture is wide;
// never past that (no pixel of its edge repeated).
bool put_at(vec2 at, bool sides, out vec2 bank) {
  const vec2 ds = at * vec2(256.0, 192.0);
  const int line = clamp(int(ds.y), 0, 191);
  const vec4 l = put_map[2 * line], s = put_map[2 * line + 1];
  const uint flags = uint(s.w + 0.5);
  if ((flags & 1u) == 0u) return false;
  const float rows = float(flags >> 2);
  const float down = ds.y - float(line);
  vec2 p = (l.xy + ds.x * l.zw + down * s.xy) / 256.0;
  if ((flags & 2u) != 0u) {
    p = vec2(mod(p.x, 256.0), mod(p.y, rows));
  } else {
    const float reach = sides ? kept_reach() : 0.0;
    if (p.y < 0.0 || p.y >= rows || p.x < -reach || p.x >= 256.0 + reach) return false;
  }
  bank = vec2(p.x, mod(s.z + p.y, 256.0));
  return true;
}

vec3 brightened(vec3 c, uint way, float factor) {
  if (way == 2u) return c + (1.0 - c) * factor;
  if (way == 3u) return c - c * factor;
  return c;
}

// The screen's pixel at `at` past its sides, from u_sides; false where
// there is none.
bool side_pixel(vec2 at, out vec4 pixel) {
  const int column = int(floor(at.x * 256.0)), line = clamp(int(at.y * 192.0), 0, 191);
  int i;
  if (column < 0 && column >= -kSide) i = column + kSide;
  else if (column >= 256 && column < 256 + kSide) i = kSide + column - 256;
  else return false;
  pixel = texelFetch(u_sides, ivec2(i, line), 0);
  return true;
}

// The rim light at `at`, past the screen's sides (x outside 0 to 1), where
// the side shows only the backdrop because a background fixed to the
// screen covers it there (nds::DisplayEngine::kMarkRim): as a video site's
// ambient light, a little of the screen's colour near that edge, blurred
// far past any detail (5 by 5 points over the kSpillAcross DS pixels next
// to the edge and kSpillDown up and down, each between its pixels), fading
// from kSpillNear at the screen's edge to nothing at the picture's
// (gfx::rim_fade, gfx::kRimNearLight).
const float kSpillAcross = 80.0, kSpillDown = 96.0, kSpillNear = 0.55;
vec3 rim_light(vec2 at) {
  const float past = at.x < 0.0 ? -at.x : at.x - 1.0;
  const float side = max(u_wide.y / u_wide.z, 1.0 / 256.0);
  const bool left = at.x < 0.0;
  vec3 sum = vec3(0.0);
  for (int i = 0; i < 5; ++i)
    for (int j = -2; j <= 2; ++j) {
      // Between the screen's pixels (as smooth as linear filtering).
      const float in_x = (float(i) + 0.5) * kSpillAcross / 5.0;
      const vec2 p = vec2(left ? in_x : 256.0 - in_x, at.y * 192.0 + float(j) * kSpillDown / 4.0) - 0.5;
      const ivec2 a = ivec2(floor(p));
      const vec2 f = p - vec2(a);
      const ivec2 most = ivec2(255, 191);
      const vec3 c00 = texelFetch(u_screen, clamp(a, ivec2(0), most), 0).rgb;
      const vec3 c10 = texelFetch(u_screen, clamp(a + ivec2(1, 0), ivec2(0), most), 0).rgb;
      const vec3 c01 = texelFetch(u_screen, clamp(a + ivec2(0, 1), ivec2(0), most), 0).rgb;
      const vec3 c11 = texelFetch(u_screen, clamp(a + ivec2(1, 1), ivec2(0), most), 0).rgb;
      sum += mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y);
    }
  const float rest = 1.0 - clamp(past / side, 0.0, 1.0);
  return sum / 25.0 * kSpillNear * rest * rest;
}

// A kept capture's pixel at `bank` where it stands for a bitmap the game
// changed (u_put_sides): blurred and lightened as the game did, smoothly
// above the DS's resolution when modern (mode 2).
vec3 kept_below(vec2 bank) {
  const bool changed = u_put_sides.x != 0u;
  vec3 c;
  if (changed && u_put_sides.x == 2u)
    c = u_put_sides.y != 0u ? blurred_smooth(u_put, bank, float(u_put_sides.y)) : kept_colour(u_put, bank, true);
  else
    c = changed && u_put_sides.y != 0u ? blurred_kept(u_put, bank, float(u_put_sides.y)) : kept_colour(u_put, bank, u_put_sides.w != 0u);
  if (changed) {
    const uvec3 o = (uvec3(u_put_sides.z) >> uvec3(0u, 8u, 16u)) & 0xFFu;
    c = clamp(c + (vec3(o) - 128.0) / 63.0, 0.0, 1.0);
  }
  return c;
}

// The screen at `at` (its pixel `screen`; past its sides if `side`) with
// what u_scene holds at `inside` put in.
vec3 composed_from(vec4 screen, vec2 at, vec2 inside, bool lit, bool side) {
  // Each part's top six bits (the lowest bit of red is a mark).
  const uvec4 bytes = uvec4(screen * 255.0 + 0.5);
  const uvec3 six = bytes.rgb >> 2u;
  vec3 below = vec3(six << 2u | six >> 4u) / 255.0;
  // Under the 3D layer, a kept capture's pixel (nds::DisplayEngine::
  // kCapturedBelow).
  vec2 bank;
  // Modern, in widescreen: past the edge of a bitmap that shows it too.
  const bool past = side || (modern() && u_wide.x > 0.5);
  if ((bytes.r & 1u) != 0u && u_put_info.x != 0u && (side || u_put_sides.x != 1u) && put_at(at, past, bank)) {
    below = kept_below(bank);
    if (lit) below = brightened(below, uint(u_brightness.x + 0.5) + 1u, u_brightness.y);
  }
  uint mark = bytes.a;
  if (u_put_info.z != 0u) return below;
  const bool has_3d = scrolled(inside, at.y);
  if ((mark & 128u) == 0u && (mark & 3u) == 1u) {
    // A layer on top blended with the 3D just below it (nds::DisplayEngine::
    // kMark3DBelow): its weight in the mark, the 3D's in the low bits, as
    // DisplayEngine::blend() does, then the master brightness. Where the
    // scene has no pixel, the layer as it is.
    vec4 scene = has_3d ? scene_at(inside) : vec4(0.0);
    vec3 c = below;
    if (scene.a >= 0.5 / 63.0) {
      const uint weight_top = (mark >> 2) & 31u;
      const uint weight_3d = ((bytes.r >> 1) & 1u) << 4 | (bytes.g & 3u) << 2 | (bytes.b & 3u);
      if (modern()) {
        // The layer on top as it is here (a kept capture put in at its
        // resolution, above), not its DS pixel.
        c = min((below * float(weight_top) + scene.rgb / scene.a * float(weight_3d)) / 16.0, vec3(1.0));
      } else {
        const uvec3 under = uvec3(scene.rgb / scene.a * 255.0 + 0.5) >> 2u;
        const uvec3 mixed = min((six * weight_top + under * weight_3d) / 16u, uvec3(63u));
        c = vec3(mixed << 2u | mixed >> 4u) / 255.0;
      }
      c = mix(below, c, covers(inside, scene));
    }
    return lit ? brightened(c, uint(u_brightness.x + 0.5) + 1u, u_brightness.y) : c;
  }
  if ((mark & 128u) == 0u) return below;
  vec4 scene = has_3d ? scene_at(inside) : vec4(0.0);
  if (scene.a < 0.5 / 63.0) return below;
  vec3 c = scene.rgb / scene.a;
  uint effect = mark & 3u;
  c = brightened(c, effect, float((mark >> 2) & 31u) / 16.0);
  if (lit) c = brightened(c, uint(u_brightness.x + 0.5) + 1u, u_brightness.y);
  return mix(below, c, effect == 1u ? scene.a : covers(inside, scene));
}

vec3 composed(vec2 at, vec2 inside, bool lit) { return composed_from(texture(u_screen, at), at, inside, lit, false); }

// A wide screen's side, at `at` of the screen (x outside 0 to 1) and
// `inside` the scene; with the master brightness if `lit`.
vec3 side(vec2 at, vec2 inside, bool lit) {
  vec3 c = vec3(0.0);
  const vec2 end = vec2(clamp(at.x, 0.5 / 256.0, 255.5 / 256.0), at.y);
  // A kept capture put in at the line's end, past it.
  vec2 bank;
  const bool kept = u_put_info.x != 0u && (uint(texture(u_screen, end).r * 255.0 + 0.5) & 1u) != 0u && put_at(at, true, bank);
  if (kept) c = kept_below(bank);
  const uint line = min(uint(at.y * 192.0), 191u);
  const uint word = line / 32u;
  // Where the capture stands for a bitmap over the 3D at the line's end
  // (no 3D mark there), the 3D is under that bitmap, not over it.
  const bool covered = kept && uint(texture(u_screen, end).a * 255.0 + 0.5) == 0u;
  vec2 moved = inside;
  if (!covered && u_wide.w > 0.5 && ((u_wide_rows[word / 4u][word % 4u] >> (line % 32u)) & 1u) != 0u &&
      scrolled(moved, at.y)) {
    const vec4 scene = scene_at(moved);
    if (scene.a >= 0.5 / 63.0) {
      vec3 s = scene.rgb / scene.a;
      // The effect of the screen's pixel at that end of the line, where it
      // shows the 3D.
      const uint mark = uint(texture(u_screen, end).a * 255.0 + 0.5);
      const uint effect = (mark & 128u) != 0u ? mark & 3u : 0u;
      s = brightened(s, effect, float((mark >> 2) & 31u) / 16.0);
      c = mix(c, s, effect == 1u ? scene.a : covers(moved, scene));
    }
  }
  return lit ? brightened(c, uint(u_brightness.x + 0.5) + 1u, u_brightness.y) : c;
}

void main() {
  o_colour = vec4(0.0, 0.0, 0.0, 1.0);
  if (u_capture.x == 0u && u_options.x < 0.5) {
    if (u_wide.x > 0.5) {
      // The screen's 256 columns in the middle.
      const vec2 at = vec2((v_place.x - u_wide.y) / u_wide.z, v_place.y);
      vec4 pixel;
      if (at.x >= 0.0 && at.x < 1.0) o_colour.rgb = composed(at, v_place, true);
      else if (u_put_info.w != 0u && side_pixel(at, pixel)) {
        const uvec4 bytes = uvec4(pixel * 255.0 + 0.5);
        // The rim light, where only the backdrop is (no kept capture shown):
        // under the 3D layer (its factor kRimFactor, effect 0 or 1) where
        // the scene has no pixel.
        const bool rim_under_3d = (bytes.a & 0x82u) == 0x80u && ((bytes.a >> 2) & 31u) == 31u;
        vec2 moved = v_place;
        const bool no_scene = !rim_under_3d || !scrolled(moved, at.y) || scene_at(moved).a < 0.5 / 63.0;
        if (((bytes.a & 0x83u) == 2u || (rim_under_3d && no_scene)) && (bytes.r & 1u) == 0u)
          o_colour.rgb = brightened(rim_light(at), uint(u_brightness.x + 0.5) + 1u, u_brightness.y);
        else
          o_colour.rgb = composed_from(pixel, at, v_place, true, true);
      }
      else o_colour.rgb = side(at, v_place, true);
      return;
    }
    o_colour.rgb = composed(v_place, v_place, true);
    return;
  }
  // The bank's pixel, and where in it (0 to 1 each way); in a wide capture,
  // the bank's columns are in the middle.
  vec2 bank = v_place * 256.0;
  if (u_wide.x > 0.5) bank.x = (v_place.x - u_wide.y) / u_wide.z * 256.0;
  const bool in_bank = bank.x >= 0.0 && bank.x < 256.0;
  vec2 pixel = clamp(floor(bank), vec2(0.0), vec2(255.0));
  vec2 within = bank - pixel;
  uint width = u_capture.z & 0xFFFFu, height = u_capture.z >> 16;
  uint n = uint(pixel.y) * 256u + uint(pixel.x);
  uint i = (n - (u_capture.w & 0xFFFFu)) & 0xFFFFu;
  if (!in_bank) {
    // A side: only for a capture of whole lines from the start of a line.
    if (width != 256u || (u_capture.w & 0xFFu) != 0u || i / width >= height) return;
  } else if (i / width >= height) {
    discard;
  }
  vec2 at = (vec2(float(i % width), float(i / width)) + within) / vec2(256.0, 192.0);
  // In a wide scene, its middle.
  const vec2 inside = u_wide.x > 0.5 ? vec2(u_wide.y + at.x * u_wide.z, at.y) : at;
  vec3 first;
  if ((u_capture.x & 4u) != 0u) {
    // The 3D alone, as the DS's capture takes it: moved by the scroll too,
    // and black where the scene has no pixel.
    vec2 moved = inside;
    vec4 scene = scrolled(moved, at.y) ? scene_at(moved) : vec4(0.0);
    first = scene.a < 0.5 / 63.0 ? vec3(0.0) : scene.rgb / scene.a * covers(moved, scene);
  } else if (!in_bank) {
    vec4 pixel;
    first = u_put_info.w != 0u && side_pixel(at, pixel) ? composed_from(pixel, at, inside, false, true)
                                                         : side(at, inside, false);
  } else {
    first = composed(at, inside, false);
  }
  uint j = ((u_capture.w >> 16) + i) & 0xFFFFu;
  const vec2 from = vec2(float(j % 256u), float(j / 256u)) + within;
  vec3 second = vec3(0.0);
  if (u_put_info.y != 0u) second = kept_colour(u_second, from, false);
  else if (in_bank) second = texture(u_second, from / 256.0).rgb;
  uint source = u_capture.x & 3u;
  // Bit 31 of y: a capture between two of the game's (the frame rate set
  // above the game's), with weights by time in u_options.z and w and the
  // share of the rounding loss in u_brightness.z.
  const bool by_time = (u_capture.y & 0x80000000u) != 0u;
  if (modern() || by_time) {
    // Eight bits a part; blended in sixteenths, as the DS's weights are.
    // The DS rounds each blend down to its five bits: a fifteen
    // thirty-seconds of a step lost on average (kBlendLoss), which keeps a
    // fed-back capture a little darker and makes the swirl whiten more
    // slowly. That loss is taken off, so that they look as on the DS.
    const float kBlendLoss = 15.0 / 32.0 / 31.0;
    const float weight_first = by_time ? u_options.z : float(min(u_capture.y & 31u, 16u)) / 16.0;
    const float weight_second = by_time ? u_options.w : float(min((u_capture.y >> 8) & 31u, 16u)) / 16.0;
    const float loss = by_time ? kBlendLoss * u_brightness.z : kBlendLoss;
    o_colour.rgb = source == 0u   ? first
                   : source == 1u ? second
                                  : clamp(first * weight_first + second * weight_second - loss, 0.0, 1.0);
    return;
  }
  uvec3 kept;
  if (source == 0u) {
    kept = five_bits(first);
  } else if (source == 1u) {
    kept = five_bits(second);
  } else {
    // Sixteenths of each.
    uint weight_first = min(u_capture.y & 31u, 16u), weight_second = min((u_capture.y >> 8) & 31u, 16u);
    kept = min((five_bits(first) * weight_first + five_bits(second) * weight_second) / 16u, uvec3(31u));
  }
  o_colour.rgb = vec3(eight_bits(kept.r << 1), eight_bits(kept.g << 1), eight_bits(kept.b << 1));
}
