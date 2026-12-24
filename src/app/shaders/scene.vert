// The 3D scene's corners (nds::HardwareScene::Vertex), as they are, but for
// x times u_across.x: in a wide picture (app/hardware_3d.h) the DS's screen
// is the part in the middle. And for outlines, where in its triangle a
// pixel is (nds::HardwareScene::kCornerShift): 1 at the corner of each part,
// 0 on the side across from it, in proportion across the screen. And where
// on the DS's screen, in its pixels.
//
// u_across.y: 1 where the depth buffer holds 1 / w, the nearest the largest
// (app/hardware_3d.h): that goes in proportion across the screen, as the
// graphics hardware takes depths, and w does not. So the hardware has each
// pixel's depth before scene.frag runs, and leaves out those behind.
#version 450

layout(location = 0) in vec4 a_position;
layout(location = 1) in vec2 a_texel;
layout(location = 2) in vec4 a_colour;
layout(location = 3) in uvec4 a_info;

layout(location = 0) out vec2 v_texel;
layout(location = 1) out vec4 v_colour;
layout(location = 2) flat out uvec4 v_info;
layout(location = 3) out float v_w_depth;  // The depth, taken across with perspective.
layout(location = 4) noperspective out vec3 v_corner;
layout(location = 5) noperspective out vec2 v_place;  // Where on the DS's screen, in its pixels.
layout(location = 6) out vec2 v_texel_inside;  // As v_texel, but never past the polygon's edge (scene.frag).

layout(set = 1, binding = 0) uniform Scene { vec4 u_across; };

void main() {
  gl_Position = vec4(a_position.x * u_across.x, a_position.yzw);
  // w is in 4096ths, and at most 24 bits of them, as scene.frag has it.
  if (u_across.y > 0.5) gl_Position.z = max(1.0 / 4096.0, a_position.w / 16777215.0);
  v_texel = a_texel;
  v_texel_inside = a_texel;
  v_colour = a_colour;
  v_info = a_info;
  v_w_depth = a_position.z / a_position.w;
  v_place = vec2(a_position.x / a_position.w + 1.0, 1.0 - a_position.y / a_position.w) * vec2(128.0, 96.0);
  const uint corner = (a_info.w >> 8) & 3u;
  v_corner = vec3(corner == 0u ? 1.0 : 0.0, corner == 1u ? 1.0 : 0.0, corner == 2u ? 1.0 : 0.0);
}
