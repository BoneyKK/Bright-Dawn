// FXAA (fast approximate anti-aliasing, after Timothy Lottes' FXAA 3.11,
// its quality preset of 12 steps) on the 3D scene alone, before the 2D is
// put over it (Hardware3D::smooth_scene): the 2D's pixel art stays sharp.
// Where a pixel's neighbours differ by enough in brightness, the edge
// through it is followed both ways to its ends, and the pixel is blended
// with the one across the edge as far as it is from the nearer end; a
// pixel alone (one thinner than the edge finder sees) is blended with its
// neighbours' average a little. The scene's colours are kept times their
// alpha, so the alpha (where the 2D below shows) is blended with them, and
// counts towards brightness: an edge of a dark model over nothing is found
// too.
#version 450

layout(location = 0) in vec2 v_place;
layout(location = 0) out vec4 o_colour;

layout(set = 2, binding = 0) uniform sampler2D u_scene;

ivec2 g_last;

vec4 texel(ivec2 i) { return texelFetch(u_scene, clamp(i, ivec2(0), g_last), 0); }

// Between the pixels at `p` (in pixels, a pixel's middle at .5).
vec4 at(vec2 p) {
  p -= 0.5;
  const ivec2 i = ivec2(floor(p));
  const vec2 f = p - vec2(i);
  return mix(mix(texel(i), texel(i + ivec2(1, 0)), f.x), mix(texel(i + ivec2(0, 1)), texel(i + ivec2(1, 1)), f.x), f.y);
}

float luma(vec4 c) { return 0.75 * dot(c.rgb, vec3(0.299, 0.587, 0.114)) + 0.25 * c.a; }

// An edge is where the brightness across a pixel's neighbours differs by
// at least kEdgeLeast of the brightest, and by kEdgeFloor; kSubpixel: how
// much a pixel alone is blended (FXAA's default is 0.75; less keeps the
// DS's small textures crisper).
const float kEdgeLeast = 0.125, kEdgeFloor = 0.0312, kSubpixel = 0.5;
const int kSteps = 12;
const float kStep[kSteps] = float[kSteps](1.0, 1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0);

void main() {
  g_last = textureSize(u_scene, 0) - 1;
  const ivec2 p = ivec2(floor(gl_FragCoord.xy));
  const vec4 centre = texel(p);
  const float m = luma(centre);
  const float up = luma(texel(p + ivec2(0, -1))), down = luma(texel(p + ivec2(0, 1)));
  const float left = luma(texel(p + ivec2(-1, 0))), right = luma(texel(p + ivec2(1, 0)));
  const float most = max(m, max(max(up, down), max(left, right)));
  const float least = min(m, min(min(up, down), min(left, right)));
  const float range = most - least;
  if (range < max(kEdgeFloor, most * kEdgeLeast)) {
    o_colour = centre;
    return;
  }
  const float up_left = luma(texel(p + ivec2(-1, -1))), up_right = luma(texel(p + ivec2(1, -1)));
  const float down_left = luma(texel(p + ivec2(-1, 1))), down_right = luma(texel(p + ivec2(1, 1)));
  const float up_down = up + down, left_right = left + right;
  const float left_corners = up_left + down_left, right_corners = up_right + down_right;
  const float up_corners = up_left + up_right, down_corners = down_left + down_right;

  // Which way the edge goes: along (a change from up to down) or down.
  const float along = abs(-2.0 * left + left_corners) + 2.0 * abs(-2.0 * m + up_down) + abs(-2.0 * right + right_corners);
  const float downward = abs(-2.0 * up + up_corners) + 2.0 * abs(-2.0 * m + left_right) + abs(-2.0 * down + down_corners);
  const bool horizontal = along >= downward;
  // The side across the edge where the brightness changes most.
  const float before = horizontal ? up : left, after = horizontal ? down : right;
  const float change_before = before - m, change_after = after - m;
  const bool towards_before = abs(change_before) >= abs(change_after);
  const float scaled = 0.25 * max(abs(change_before), abs(change_after));
  const float across = towards_before ? -1.0 : 1.0;
  const float edge_average = 0.5 * ((towards_before ? before : after) + m);

  // Along the edge, half a pixel over (between the two sides), both ways.
  const vec2 middle = vec2(p) + 0.5;
  vec2 start = middle;
  if (horizontal) start.y += across * 0.5;
  else start.x += across * 0.5;
  const vec2 step = horizontal ? vec2(1.0, 0.0) : vec2(0.0, 1.0);
  vec2 a = start - step, b = start + step;
  float end_a = luma(at(a)) - edge_average, end_b = luma(at(b)) - edge_average;
  bool reached_a = abs(end_a) >= scaled, reached_b = abs(end_b) >= scaled;
  if (!reached_a) a -= step;
  if (!reached_b) b += step;
  for (int i = 2; i < kSteps && !(reached_a && reached_b); ++i) {
    if (!reached_a) end_a = luma(at(a)) - edge_average;
    if (!reached_b) end_b = luma(at(b)) - edge_average;
    reached_a = abs(end_a) >= scaled;
    reached_b = abs(end_b) >= scaled;
    if (!reached_a) a -= step * kStep[i];
    if (!reached_b) b += step * kStep[i];
  }
  const float to_a = horizontal ? middle.x - a.x : middle.y - a.y;
  const float to_b = horizontal ? b.x - middle.x : b.y - middle.y;
  const bool nearer_a = to_a < to_b;
  const float shift = 0.5 - min(to_a, to_b) / (to_a + to_b);
  // Only where the end found is on this pixel's side of the edge.
  const bool right_way = ((nearer_a ? end_a : end_b) < 0.0) != (m < edge_average);
  float offset = right_way ? shift : 0.0;

  // A pixel alone: towards its neighbours' average.
  const float average = (2.0 * (up_down + left_right) + left_corners + right_corners) / 12.0;
  const float alone = clamp(abs(average - m) / range, 0.0, 1.0);
  const float smoothed = (-2.0 * alone + 3.0) * alone * alone;
  offset = max(offset, smoothed * smoothed * kSubpixel);

  vec2 to = middle;
  if (horizontal) to.y += offset * across;
  else to.x += offset * across;
  o_colour = at(to);
}
