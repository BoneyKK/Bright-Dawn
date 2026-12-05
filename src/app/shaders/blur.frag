// A kept capture blurred as compose.frag's blurred_smooth() blurs it (the
// field under a menu), made once for each capture (Hardware3D::blurred)
// in place of each frame for each pixel: a box of taps along one
// direction, each tap blended between the two nearest pixels of that
// direction; done across, then down, it is the same box of 2n + 1 by
// 2n + 1 taps.
#version 450

layout(location = 0) in vec2 v_place;
layout(location = 0) out vec4 o_colour;

layout(set = 2, binding = 0) uniform sampler2D u_picture;
layout(set = 3, binding = 0) uniform Blur {
  // xy: the step from one tap to the next, in the picture's pixels (one of
  // them 0); z: the taps at each side of the middle one.
  vec4 u_step;
};

void main() {
  const ivec2 size = textureSize(u_picture, 0);
  const ivec2 last = size - 1;
  const vec2 middle = floor(gl_FragCoord.xy);
  const int n = int(u_step.z + 0.5);
  vec4 sum = vec4(0.0);
  for (int k = -n; k <= n; ++k) {
    const vec2 p = middle + float(k) * u_step.xy;
    const ivec2 i = ivec2(floor(p));
    const vec2 f = p - vec2(i);
    const ivec2 next = u_step.x != 0.0 ? ivec2(1, 0) : ivec2(0, 1);
    const float t = u_step.x != 0.0 ? f.x : f.y;
    const vec4 a = texelFetch(u_picture, clamp(i, ivec2(0), last), 0);
    const vec4 b = texelFetch(u_picture, clamp(i + next, ivec2(0), last), 0);
    sum += mix(a, b, t);
  }
  o_colour = sum / float(2 * n + 1);
}
