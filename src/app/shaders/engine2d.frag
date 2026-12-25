// A 2D display engine's picture (nds/frame_2d.h): each pixel as
// nds::DisplayEngine::draw_line() makes it, step by step, from the line's
// registers, its copies of palette and sprite attribute memory, and video
// memory. 256 by 192; colours of six bits a part as eight (the top two bits
// again at the bottom), and the mark for the 3D scene (bits 24 to 31 of
// DisplayEngine's colours) as the alpha.
//
// Widescreen (u_engine.w is 1): the main engine's sides instead, kSide
// columns left of each line then kSide right of it, as compose.frag's
// u_sides holds them, as the processor draws them: every layer shown, each
// with its own scroll, priority, windows (as at the edge) and blending,
// and the sprites that reach past the screen's edge. A tiled background
// goes on as its map does at the same scroll (a map 256 across starts
// again), one through a matrix as its matrix takes it (repeated or not); a
// tiled one 256 across that is not scrolled across, or a matrix one 256
// across repeated, is fixed to the screen (a text box) and has nothing
// there, unless the columns the DS would wrap round to are plain as at the
// edge (bits from 8 of the line's word 23: nds::DisplayEngine::
// plain_beyond()). Where such a fixed one is the background nearest the
// top at the screen's edge, of those under the 3D layer or the text
// (nds::DisplayEngine::side_backgrounds()), it covers those under it: the
// backdrop shows (side_cover()). Never mirrored or stretched, nor an edge
// pixel repeated (nds::DisplayEngine::set_sides).
// Where that background is a bitmap in the place of a kept display capture
// (bit 0 or 1 of the line's word 23, for background 2 or 3: nds::Display::
// capture_at_sides()), the pixel is marked to show the capture (the lowest
// bit of red: nds::DisplayEngine::kCapturedBelow), and where nothing is
// drawn over it.
// With nds::Frame2D::kCaptureMiddle (the modern effects), the screen's
// 256 columns are marked so too, where that bitmap is on top.
//
// The widescreen HUD (nds::WideHud): after the lines, its moves for the
// frame (nds::HudPlan::to_words()): sprites drawn further across by entry,
// and areas of backgrounds moved across, on the screen and at the sides
// (where the moved ones are drawn too). All 0: drawn as without it.
#version 450

layout(location = 0) in vec2 v_place;
layout(location = 0) out vec4 o_colour;

// All nine banks one after another (nds::VideoMemory::kBankStarts).
layout(std430, set = 2, binding = 0) readonly buffer Video { uint video[]; };
// nds::VideoMemory::layout_2d(): where the engines' pages are in `video`.
layout(std430, set = 2, binding = 1) readonly buffer Layout { uint layout_2d[]; };
// The engine's lines: nds::Frame2D::kWords words each.
layout(std430, set = 2, binding = 2) readonly buffer Lines { uint lines[]; };
// Copies of the engine's palette and sprite attribute memory, 256 words each.
layout(std430, set = 2, binding = 3) readonly buffer Palettes { uint palettes[]; };
layout(std430, set = 2, binding = 4) readonly buffer Sprites { uint sprites[]; };
// nds::Video2D::changes, then nds::Video2D::changed: what changed in `video`
// while the lines were drawn.
layout(std430, set = 2, binding = 5) readonly buffer Changes { uint changes[]; };
layout(set = 3, binding = 0) uniform Engine {
  // x: 0 the main engine, 1 the second. y: 1 to leave the marks out. z: how
  // many changes there are. w: 1 for the sides.
  uvec4 u_engine;
};

const int kWidth = 256, kHeight = 192, kSide = 44;
const uint kWhite = 0x3FFFFu;
const uint kMark3D = 1u << 31;
const uint kMarkRim = 2u << 24;  // nds::DisplayEngine::kMarkRim
const uint kCaptureMiddle = 1u << 2;  // nds::Frame2D::kCaptureMiddle

// The line's registers.
uint w[24];
uint palette_at, sprites_at;
bool second_engine;
int line;
int x;

// --- Video memory, as nds::VideoMemory::peek() reads it.

uint layout_entry(uint address) {
  switch (address & 0x00E00000u) {
    case 0x00000000u: return layout_2d[(address & 0x7FFFFu) >> 14];
    case 0x00200000u: return layout_2d[32u + ((address & 0x1FFFFu) >> 14)];
    case 0x00400000u: return layout_2d[40u + ((address & 0x3FFFFu) >> 14)];
    case 0x00600000u: return layout_2d[56u + ((address & 0x1FFFFu) >> 14)];
    default: return layout_2d[64u + ((address & 0xFFFFFu) >> 14)];
  }
}

// The word of all the banks with byte `at` in it, as this line reads it: in
// `video`, or in the last change to its block seen on the line.
const uint kBlockSize = 256u, kBlocks = 0xA4000u / kBlockSize;
uint word_of(uint at) {
  const uint count = u_engine.z;
  if (count != 0u) {
    const uint block = at / kBlockSize, first = changes[2u * block], n = changes[2u * block + 1u];
    // The first of the block's changes seen from a later line.
    uint low = first, high = first + n;
    while (low < high) {
      const uint middle = (low + high) / 2u;
      if ((changes[2u * kBlocks + middle] & 0xFFu) <= uint(line)) low = middle + 1u;
      else high = middle;
    }
    if (low != first) {
      const uint which = changes[2u * kBlocks + low - 1u] >> 8;
      return changes[2u * kBlocks + count + which * (kBlockSize / 4u) + (at % kBlockSize) / 4u];
    }
  }
  return video[at >> 2];
}

uint byte_in_all(uint at) { return (word_of(at) >> ((at & 3u) * 8u)) & 0xFFu; }

uint read8(uint address) {
  uint e = layout_entry(address);
  return e == 0u ? 0u : byte_in_all(((e - 1u) << 13) + (address & 0x3FFFu));
}

// Aligned to its size, as the engines read it: in one page.
uint read16(uint address) {
  uint e = layout_entry(address);
  if (e == 0u) return 0u;
  uint at = ((e - 1u) << 13) + (address & 0x3FFFu);
  return (word_of(at) >> ((at & 2u) * 8u)) & 0xFFFFu;
}

// A byte of an extended palette (slot 0 to 3 backgrounds, 4 sprites), or -1
// where no bank is.
int extended_palette(uint slot, uint offset) {
  uint e = layout_2d[128u + (second_engine ? 5u : 0u) + slot];
  if (e == 0u) return -1;
  return int(byte_in_all(((e - 1u) << 13) + (offset & 0x1FFFu)));
}

uint extended_colour(uint slot, uint at) {
  return uint(extended_palette(slot, at)) | uint(extended_palette(slot, at + 1u)) << 8;
}

// --- Colours.

uint six_bits_each(uint c) { return ((c & 0x1Fu) << 1) | ((c & 0x3E0u) << 2) | ((c & 0x7C00u) << 3); }
uint part_of(uint c, uint shift) { return (c >> shift) & 0x3Fu; }

// 0 to 255 the backgrounds' palette, 256 to 511 the sprites'.
uint colour_of(uint index) {
  uint word = palettes[palette_at + (index >> 1)];
  return six_bits_each((word >> ((index & 1u) * 16u)) & 0xFFFFu);
}

uint sprite_word(uint at) {  // 16 bits at byte `at` of sprite attribute memory.
  return (sprites[sprites_at + (at >> 2)] >> ((at & 2u) * 8u)) & 0xFFFFu;
}

// --- The registers.

uint control() { return w[0]; }
uint background_control(uint n) { return (w[1 + n / 2u] >> ((n & 1u) * 16u)) & 0xFFFFu; }
uint scroll_x(uint n) { return w[3 + n] & 0xFFFFu; }
uint scroll_y(uint n) { return w[3 + n] >> 16; }
int signed16(uint v) { return int(v << 16) >> 16; }
int pa(uint n) { return signed16(w[7 + 2 * n]); }
int pb(uint n) { return signed16(w[7 + 2 * n] >> 16); }
int pc(uint n) { return signed16(w[8 + 2 * n]); }
int pd(uint n) { return signed16(w[8 + 2 * n] >> 16); }
int line_x(uint n) { return int(w[11 + 2 * n]); }
int line_y(uint n) { return int(w[12 + 2 * n]); }
uint window_inside() { return w[17] & 0xFFFFu; }
uint window_outside() { return w[17] >> 16; }
uint mosaic() { return w[18]; }
uint blend_control() { return w[19] & 0xFFFFu; }
uint blend_alpha() { return w[19] >> 16; }
uint blend_brightness() { return w[20] & 0xFFFFu; }
uint master_brightness() { return w[20] >> 16; }
// Widescreen: background `n`, fixed to the screen, goes on plain at this
// side (nds::DisplayEngine::plain_beyond(), word 23 from bit 8: the left
// side's a bit each from bit 8, the right's from bit 12).
bool plain_here(uint n) { return ((w[23] >> (8u + n + (x < 0 ? 0u : 4u))) & 1u) != 0u; }

// --- The layers' pixels at this pixel.

struct Dot {
  uint colour;
  int priority;
  uint layer;  // 0 to 3 a background, 4 sprites, 5 the backdrop.
  bool translucent;
};

Dot top, below;
bool sprite_window;
int window_x;  // x, or at a side the screen's edge.

// --- The widescreen HUD's moves (nds::HudPlan).

const int kHudAt = kHeight * 24;
const int kEmpty = -100000;  // nds::HudPlan::kEmpty
const int kHudMovedAt = 57;  // nds::HudPlan::kMovedSpritesAt
bool hud_sprites;  // Any sprite moved.
bool hud_on;
uint hud_areas;
int hud_x;  // x as the widescreen HUD takes it (side_base(): the screen's edge).

// nds::HudPlan::source_x().
int hud_source(uint layer, int at) {
  if (!hud_on) return at;
  for (uint pass = 0u; pass < 2u; ++pass) {
    for (uint i = 0u; i < hud_areas; ++i) {
      const uint w0 = lines[kHudAt + 33 + 3 * int(i)], w1 = lines[kHudAt + 34 + 3 * int(i)];
      const uint w2 = lines[kHudAt + 35 + 3 * int(i)];
      const int dx = int(w2 << 16) >> 16;
      if ((((w2 >> 16) & 0xFFu) & (1u << layer)) == 0u || line < (int(w1 << 16) >> 16) || line >= (int(w1) >> 16))
        continue;
      const int x0 = int(w0 << 16) >> 16, x1 = int(w0) >> 16;
      if (pass == 0u && at >= x0 + dx && at < x1 + dx) return at - dx;
      if (pass == 1u && at >= x0 && at < x1) return kEmpty;
    }
  }
  return at;
}

// nds::HudPlan::covers().
bool hud_covers(uint layer, int at) {
  for (uint i = 0u; i < hud_areas; ++i) {
    const uint w0 = lines[kHudAt + 33 + 3 * int(i)], w1 = lines[kHudAt + 34 + 3 * int(i)];
    const uint w2 = lines[kHudAt + 35 + 3 * int(i)];
    const int dx = int(w2 << 16) >> 16;
    if ((((w2 >> 16) & 0xFFu) & (1u << layer)) == 0u || line < (int(w1 << 16) >> 16) || line >= (int(w1) >> 16))
      continue;
    const int x0 = int(w0 << 16) >> 16, x1 = int(w0) >> 16;
    if ((at >= x0 && at < x1) || (at >= x0 + dx && at < x1 + dx)) return true;
  }
  return false;
}

// Whether the HUD moved a pixel of background `layer` here.
bool hud_moved_here(uint layer) {
  const int q = hud_source(layer, hud_x);
  return q != hud_x && q != kEmpty;
}

// Whether an area of background `layer` is on this line (nds::HudPlan::moves()).
bool hud_moves_line(uint layer) {
  if (!hud_on) return false;
  for (uint i = 0u; i < hud_areas; ++i) {
    const uint w1 = lines[kHudAt + 34 + 3 * int(i)], w2 = lines[kHudAt + 35 + 3 * int(i)];
    if ((((w2 >> 16) & 0xFFu) & (1u << layer)) != 0u && line >= (int(w1 << 16) >> 16) && line < (int(w1) >> 16))
      return true;
  }
  return false;
}

int hud_sprite_dx(uint i) {
  if (!hud_sprites) return 0;
  return int(lines[kHudAt + 1 + int(i / 4u)] << (24u - 8u * (i % 4u))) >> 24;
}

uint shown_inside() {
  if ((control() & (7u << 13)) == 0u) return 0x3Fu;
  for (uint n = 0u; n < 2u; ++n) {
    if ((control() & (1u << (13u + n))) == 0u || (w[16] & (1u << n)) == 0u) continue;
    int x1 = int((w[15] >> (16u * n)) & 0xFFu), x2 = int((w[15] >> (16u * n + 8u)) & 0xFFu);
    int left = min(x1, x2), right = max(x1, x2);
    bool flipped = (w[16] & (4u << n)) != 0u;
    if ((window_x >= left && window_x < right) != flipped) return (window_inside() >> (8u * n)) & 0x3Fu;
  }
  if ((control() & (1u << 15)) != 0u && sprite_window) return (window_outside() >> 8) & 0x3Fu;
  return window_outside() & 0x3Fu;
}

void place(uint background, uint colour) {
  if ((shown_inside() & (1u << background)) == 0u) return;
  Dot dot = Dot(colour, int(background_control(background) & 3u), background, false);
  if (dot.priority <= top.priority) {
    below = top;
    top = dot;
  } else if (dot.priority <= below.priority) {
    below = dot;
  }
}

// The sprites at this pixel: those that are a window (window_pass), or
// those that are drawn.
void draw_sprites(bool window_pass) {
  const uint memory = second_engine ? 0x06600000u : 0x06400000u;
  const ivec2 kSizes[12] = ivec2[12](ivec2(8, 8), ivec2(16, 16), ivec2(32, 32), ivec2(64, 64),
                                     ivec2(16, 8), ivec2(32, 8), ivec2(32, 16), ivec2(64, 32),
                                     ivec2(8, 16), ivec2(8, 32), ivec2(16, 32), ivec2(32, 64));
  const uint c = control();
  const bool side = u_engine.w != 0u;
  for (uint i = 0u; i < 128u; ++i) {
    const uint a0 = sprite_word(i * 8u);
    const uint kind = (a0 >> 10) & 3u;
    if (((a0 >> 8) & 3u) == 2u || (kind == 2u) != window_pass) continue;
    const uint shape = a0 >> 14;
    if (shape == 3u) continue;
    // The widescreen HUD can draw it further across; at a side, only those.
    const int hud_dx = hud_sprite_dx(i);
    const uint a1 = sprite_word(i * 8u + 2u);
    const ivec2 size = kSizes[shape * 4u + (a1 >> 14)];
    const int width = size.x, height = size.y;
    const bool matrix = (a0 & 0x100u) != 0u;
    const bool doubled = (a0 & 0x300u) == 0x300u;
    const int room_x = doubled ? width * 2 : width, room_y = doubled ? height * 2 : height;
    int y = int(a0 & 0xFFu);
    if (y >= kHeight) y -= 256;
    const int mosaic_down = int((mosaic() >> 12) & 0xFu) + 1;
    const int in_y = ((a0 & (1u << 12)) != 0u ? line - line % mosaic_down : line) - y;
    if (in_y < 0 || in_y >= room_y) continue;
    int sx = int(a1 & 0x1FFu);
    if (sx >= kWidth) sx -= 512;
    sx += hud_dx;
    // At a side, only those that reach the screen (or are moved there).
    if (side && hud_dx == 0 && (sx >= kWidth || sx + room_x <= 0)) continue;
    // Which pixel of its room is at this pixel.
    const bool mirrored = !matrix && (a1 & (1u << 12)) != 0u;
    const int j = mirrored ? sx + width - 1 - x : x - sx;
    if (j < 0 || j >= room_x) continue;
    const uint a2 = sprite_word(i * 8u + 4u);
    int px, py;
    if (matrix) {
      const uint set = ((a1 >> 9) & 0x1Fu) * 0x20u;
      const int mpa = signed16(sprite_word(set + 0x06u)), mpb = signed16(sprite_word(set + 0x0Eu));
      const int mpc = signed16(sprite_word(set + 0x16u)), mpd = signed16(sprite_word(set + 0x1Eu));
      px = ((mpa * (j - room_x / 2) + mpb * (in_y - room_y / 2)) >> 8) + width / 2;
      py = ((mpc * (j - room_x / 2) + mpd * (in_y - room_y / 2)) >> 8) + height / 2;
      if (px < 0 || px >= width || py < 0 || py >= height) continue;
    } else {
      px = j;
      py = (a1 & (1u << 13)) != 0u ? height - 1 - in_y : in_y;
    }

    const bool colours_256 = (a0 & (1u << 13)) != 0u;
    const bool extended = colours_256 && (c & (1u << 31)) != 0u;
    if (kind != 3u && extended && extended_palette(4u, 0u) < 0) continue;
    const bool one_dimensional = (c & (1u << 4)) != 0u;
    const uint tiles = memory + (a2 & 0x3FFu) * (one_dimensional ? 32u << ((c >> 20) & 3u) : 32u);
    const int sheet = one_dimensional ? width : (colours_256 ? 128 : 256);

    uint colour;
    if (kind == 3u) {
      uint bitmap;
      int bitmap_width;
      if ((c & (1u << 6)) != 0u) {
        bitmap = memory + (a2 & 0x3FFu) * ((c & (1u << 22)) != 0u ? 256u : 128u);
        bitmap_width = width;
      } else {
        const uint across = (c & (1u << 5)) != 0u ? 0x1Fu : 0x0Fu;
        bitmap = memory + (a2 & across) * 0x10u + (a2 & 0x3FFu & ~across) * 0x80u;
        bitmap_width = (c & (1u << 5)) != 0u ? 256 : 128;
      }
      const uint pixel = read16(bitmap + uint(py * bitmap_width + px) * 2u);
      if ((pixel & 0x8000u) == 0u) continue;
      colour = six_bits_each(pixel);
    } else if (colours_256) {
      const uint n = read8(tiles + uint(((py / 8) * sheet + py % 8) * 8 + (px / 8) * 64 + px % 8));
      if (n == 0u) continue;
      if (extended)
        colour = six_bits_each(extended_colour(4u, ((a2 & 0xF000u) >> 3) + n * 2u));
      else
        colour = colour_of(256u + n);
    } else {
      const uint byte_ = read8(tiles + uint(((py / 8) * sheet + py % 8) * 4 + (px / 8) * 32 + (px % 8) / 2));
      const uint n = (px & 1) != 0 ? byte_ >> 4 : byte_ & 0xFu;
      if (n == 0u) continue;
      colour = colour_of(256u + ((a2 >> 12) & 0xFu) * 16u + n);
    }

    if (kind == 2u) {
      sprite_window = true;
      continue;
    }
    if ((shown_inside() & 0x10u) == 0u) continue;
    const int priority = int((a2 >> 10) & 3u) - 1;
    if (top.layer == 5u || priority < top.priority) {
      top.colour = colour;
      top.priority = priority;
      top.layer = 4u;
      top.translucent = kind == 1u;
    }
  }
}

// nds::DisplayEngine::mark_3d(): where the 3D layer would be on top, or
// just below the top layer and blended with it (nds::DisplayEngine::
// kMark3DBelow, the 3D's weight at bit 18).
uint mark_3d() {
  const uint bc = blend_control();
  const uint effect = (bc >> 6) & 3u;
  const int priority = int(background_control(0u) & 3u);
  const uint inside = shown_inside();
  if ((inside & 1u) == 0u || priority > below.priority) return 0u;
  if (priority <= top.priority) {
    uint mark = kMark3D;
    if ((bc & (1u << (8u + top.layer))) != 0u)
      mark |= 1u << 24;
    else if (effect >= 2u && blend_brightness() != 0u && (bc & 1u) != 0u && (inside & 0x20u) != 0u)
      mark |= effect << 24 | blend_brightness() << 26;
    return mark;
  }
  if ((bc & (1u << 8)) != 0u &&
      (top.translucent || (effect == 1u && (bc & (1u << top.layer)) != 0u && (inside & 0x20u) != 0u)))
    return 1u << 24 | min(blend_alpha() & 0x1Fu, 16u) << 26 | min((blend_alpha() >> 8) & 0x1Fu, 16u) << 18;
  return 0u;
}

bool is_3d_below(uint mark) { return ((mark >> 24) & 0x83u) == 1u; }

// Whether background `n` is tiled, 256 across and not scrolled across:
// fixed to the screen (a text box), with nothing past its edges.
bool fixed_to_screen(uint n) {
  const uint mode = control() & 7u;
  const bool tiled = n < 2u || mode == 0u || (n == 2u && (mode == 1u || mode == 3u));
  return tiled && (background_control(n) & (1u << 14)) == 0u && (scroll_x(n) & 0x1FFu) == 0u;
}

void draw_tiles(uint background) {
  const uint bg_control = background_control(background);
  const uint vram = second_engine ? 0x06200000u : 0x06000000u;
  uint map = vram + ((control() >> 11) & 0x70000u) + ((bg_control << 3) & 0x0F800u);
  const uint pixels = vram + ((control() >> 8) & 0x70000u) + ((bg_control << 12) & 0x3C000u);
  const int mosaic_down = int((mosaic() >> 4) & 0xFu) + 1;
  const int from_line = (bg_control & (1u << 6)) != 0u ? line - line % mosaic_down : line;
  const uint y = (uint(from_line) + scroll_y(background)) & 0x1FFu;
  map += (y & 0xF8u) << 3;
  if (y >= 256u && (bg_control & (1u << 15)) != 0u) map += (bg_control & (1u << 14)) != 0u ? 0x1000u : 0x800u;
  const bool colours_256 = (bg_control & (1u << 7)) != 0u;
  const uint slot = background + ((background < 2u && (bg_control & (1u << 13)) != 0u) ? 2u : 0u);
  const bool extended = colours_256 && (control() & (1u << 30)) != 0u && extended_palette(slot, 0u) >= 0;

  // Where the widescreen HUD moved one here, that one; where it moved one
  // away, none; else as without it (at a side, on the picture as moved).
  int hx = x;
  if (hud_on) {
    const int q = hud_source(background, hud_x);
    if (q == kEmpty) return;
    // At a side, a map 256 across starts again: what the HUD moved away
    // from the column it repeats is not shown again.
    if (q == hud_x && (x < 0 || x >= kWidth) && (bg_control & (1u << 14)) == 0u &&
        hud_covers(background, x & (kWidth - 1)))
      return;
    hx = q != hud_x ? q : x;
  }
  // At a side, one fixed to the screen only where the HUD moved it there,
  // or where it goes on plain (plain_here()).
  if ((x < 0 || x >= kWidth) && hx == x && fixed_to_screen(background) && !plain_here(background)) return;
  const uint x_in = (uint(hx) + scroll_x(background)) & 0x1FFu;
  uint entry_at = map + ((x_in & 0xF8u) >> 2);
  if (x_in >= 256u && (bg_control & (1u << 14)) != 0u) entry_at += 0x800u;
  const uint entry = read16(entry_at);
  const uint row = (entry & (1u << 11)) != 0u ? 7u - (y & 7u) : (y & 7u);
  const uint column = (entry & (1u << 10)) != 0u ? 7u - (x_in & 7u) : (x_in & 7u);
  uint number;
  if (colours_256) {
    number = read8(pixels + (entry & 0x3FFu) * 64u + row * 8u + column);
  } else {
    const uint b = read8(pixels + (entry & 0x3FFu) * 32u + row * 4u + column / 2u);
    number = (column & 1u) != 0u ? b >> 4 : b & 0xFu;
  }
  if (number == 0u) return;
  uint colour;
  if (extended)
    colour = six_bits_each(extended_colour(slot, ((entry >> 3) & 0x1E00u) + number * 2u));
  else if (colours_256)
    colour = colour_of(number);
  else
    colour = colour_of(((entry >> 12) & 0xFu) * 16u + number);
  place(background, colour);
}

// Where this pixel is on matrix background `background`.
ivec2 through_matrix(uint background) {
  const uint n = background - 2u;
  return ivec2((line_x(n) + pa(n) * x) >> 8, (line_y(n) + pc(n) * x) >> 8);
}

void draw_matrix_tiles(uint background) {
  const uint bg_control = background_control(background);
  const uint vram = second_engine ? 0x06200000u : 0x06000000u;
  const uint map = vram + ((bg_control << 3) & 0x0F800u) + ((control() >> 11) & 0x70000u);
  const uint pixels = vram + ((bg_control << 12) & 0x3C000u) + ((control() >> 8) & 0x70000u);
  const int size = 128 << ((bg_control >> 14) & 3u);
  ivec2 p = through_matrix(background);
  if ((bg_control & (1u << 13)) != 0u) {
    p &= ivec2(size - 1);
  } else if (p.x < 0 || p.x >= size || p.y < 0 || p.y >= size) {
    return;
  }
  const uint tile = read8(map + uint((p.y / 8) * (size / 8) + p.x / 8));
  const uint number = read8(pixels + tile * 64u + uint((p.y & 7) * 8 + (p.x & 7)));
  if (number != 0u) place(background, colour_of(number));
}

void draw_extended(uint background) {
  const uint bg_control = background_control(background);
  const uint vram = second_engine ? 0x06200000u : 0x06000000u;
  const bool repeated = (bg_control & (1u << 13)) != 0u;
  ivec2 p = through_matrix(background);
  if ((bg_control & (1u << 7)) != 0u) {
    const ivec2 kBitmapSizes[4] = ivec2[4](ivec2(128, 128), ivec2(256, 256), ivec2(512, 256), ivec2(512, 512));
    const uint data = vram + ((bg_control << 6) & 0x7C000u);
    const ivec2 size = kBitmapSizes[(bg_control >> 14) & 3u];
    if (repeated) p &= size - 1;
    else if (p.x < 0 || p.x >= size.x || p.y < 0 || p.y >= size.y) return;
    if ((bg_control & (1u << 2)) != 0u) {
      const uint pixel = read16(data + uint(p.y * size.x + p.x) * 2u);
      if ((pixel & 0x8000u) != 0u) place(background, six_bits_each(pixel));
    } else {
      const uint number = read8(data + uint(p.y * size.x + p.x));
      if (number != 0u) place(background, colour_of(number));
    }
  } else {
    const uint map = vram + ((bg_control << 3) & 0x0F800u) + ((control() >> 11) & 0x70000u);
    const uint pixels = vram + ((bg_control << 12) & 0x3C000u) + ((control() >> 8) & 0x70000u);
    const int size = 128 << ((bg_control >> 14) & 3u);
    const bool extended = (control() & (1u << 30)) != 0u;
    if (repeated) p &= ivec2(size - 1);
    else if (p.x < 0 || p.x >= size || p.y < 0 || p.y >= size) return;
    const uint entry = read16(map + uint((p.y / 8) * (size / 8) + p.x / 8) * 2u);
    if (extended && extended_palette(background, 0u) < 0) return;
    const int row = ((entry & (1u << 11)) != 0u ? 7 - p.y : p.y) & 7;
    const int column = ((entry & (1u << 10)) != 0u ? 7 - p.x : p.x) & 7;
    const uint number = read8(pixels + (entry & 0x3FFu) * 64u + uint(row * 8 + column));
    if (number == 0u) return;
    if (extended)
      place(background, six_bits_each(extended_colour(background, ((entry >> 3) & 0x1E00u) + number * 2u)));
    else
      place(background, colour_of(number));
  }
}

void draw_large(uint background) {
  const uint bg_control = background_control(background);
  const uint vram = second_engine ? 0x06200000u : 0x06000000u;
  const ivec2 size = ((bg_control >> 14) & 3u) != 0u ? ivec2(1024, 512) : ivec2(512, 1024);
  ivec2 p = through_matrix(background);
  if ((bg_control & (1u << 13)) != 0u) p &= size - 1;
  else if (p.x < 0 || p.x >= size.x || p.y < 0 || p.y >= size.y) return;
  if (second_engine) p.y &= size.y / 4 - 1;
  const uint number = read8(vram + uint(p.y * size.x + p.x));
  if (number != 0u) place(background, colour_of(number));
}

uint mix_parts(uint a, uint weight_a, uint b, uint weight_b, uint over) {
  uint result = 0u;
  for (uint shift = 0u; shift < 18u; shift += 6u)
    result |= min((part_of(a, shift) * weight_a + part_of(b, shift) * weight_b) / over, 63u) << shift;
  return result;
}

void blend() {
  const uint bc = blend_control();
  const uint effect = (bc >> 6) & 3u;
  const bool first = (bc & (1u << top.layer)) != 0u;
  const bool second = (bc & (1u << (8u + below.layer))) != 0u;
  bool alpha = false;
  if (top.translucent) {
    if (second) alpha = true;
    else if (effect < 2u || !first) return;
  } else if (effect == 0u || !first || (effect == 1u && !second)) {
    return;
  }
  if (!alpha && (shown_inside() & 0x20u) == 0u) return;
  if (alpha || effect == 1u) {
    const uint weight_top = min(blend_alpha() & 0x1Fu, 16u), weight_below = min((blend_alpha() >> 8) & 0x1Fu, 16u);
    top.colour = mix_parts(top.colour, weight_top, below.colour, weight_below, 16u);
  } else if (blend_brightness() != 0u) {
    uint result = 0u;
    for (uint shift = 0u; shift < 18u; shift += 6u) {
      const uint part = part_of(top.colour, shift);
      result |= (effect == 2u ? part + (63u - part) * blend_brightness() / 16u : part - part * blend_brightness() / 16u)
                << shift;
    }
    top.colour = result;
  }
}

// nds::DisplayEngine::side_backgrounds(): a bit each.
uint side_backgrounds() {
  const uint c = control(), mode = c & 7u;
  if (mode == 7u) return 0u;
  uint shown = 0u;
  for (uint n = 0u; n < 4u; ++n)
    if ((c & (1u << (8u + n))) != 0u && !(mode == 6u && (n == 1u || n == 3u))) shown |= 1u << n;
  uint found = 0u;
  if ((shown & 1u) != 0u && (c & (1u << 3)) != 0u) {
    for (uint n = 1u; n < 4u; ++n)
      if ((shown & (1u << n)) != 0u && (background_control(n) & 3u) >= (background_control(0u) & 3u)) found |= 1u << n;
    return found;
  }
  uint nearest = 4u;
  for (uint n = 0u; n < 4u; ++n)
    if ((shown & (1u << n)) != 0u) nearest = min(nearest, background_control(n) & 3u);
  for (uint n = 0u; n < 4u; ++n)
    if ((shown & (1u << n)) != 0u && (background_control(n) & 3u) > nearest) found |= 1u << n;
  return found != 0u ? found : shown;
}

// Background `n` (not the 3D layer) at this pixel, as the mode draws it.
void draw_layer(uint n) {
  const uint mode = control() & 7u;
  if (mode == 6u) {
    if (n == 2u) draw_large(2u);
  } else if (n == 3u) {
    if (mode == 0u) draw_tiles(3u);
    else if (mode <= 2u) draw_matrix_tiles(3u);
    else draw_extended(3u);
  } else if (n == 2u) {
    if (mode == 0u || mode == 1u || mode == 3u) draw_tiles(2u);
    else if (mode == 2u || mode == 4u) draw_matrix_tiles(2u);
    else draw_extended(2u);
  } else {
    draw_tiles(n);
  }
}

// nds::DisplayEngine::fixed_at_sides(): a picture fixed to the screen, tiles
// 256 across not scrolled across (fixed_to_screen()), or 256 across through
// a matrix that neither turns it nor makes it larger across, repeated, with
// its left edge at the screen's.
bool fixed_at_sides(uint n) {
  const uint mode = control() & 7u;
  if (mode >= 6u) return false;
  if (n < 2u || mode == 0u || (n == 2u && (mode == 1u || mode == 3u))) return fixed_to_screen(n);
  const uint bg_control = background_control(n);
  const bool bitmap = ((n == 3u && mode >= 3u) || (n == 2u && mode == 5u)) && (bg_control & (1u << 7)) != 0u;
  const int across = bitmap ? ((bg_control >> 14) & 3u) >= 2u ? 512 : 128 << ((bg_control >> 14) & 3u)
                            : 128 << ((bg_control >> 14) & 3u);
  const uint m = n - 2u;
  return (bg_control & (1u << 13)) != 0u && across == kWidth && pa(m) == 0x100 && pc(m) == 0 && line_x(m) == 0;
}

// At a side: of side_backgrounds(), the one nearest the top with a pixel at
// the screen's edge on this line, on this side; -1 for none. One fixed to
// the screen (fixed_at_sides()) that does not go on plain (plain_here())
// covers those under it (side_cover()).
int side_base() {
  const uint candidates = side_backgrounds();
  const int keep = x;
  const Dot kept_top = top, kept_below = below;
  int found = -1;
  uint found_priority = 4u;
  for (uint n = 0u; n < 4u; ++n) {
    // Of equal priority, the smaller number is nearer the top.
    const uint priority = background_control(n) & 3u;
    if ((candidates & (1u << n)) == 0u || priority >= found_priority) continue;
    top = Dot(0u, 4, 5u, false);
    below = top;
    x = keep < 0 ? 0 : kWidth - 1;
    // The edge's pixel, as the widescreen HUD has the picture.
    const int keep_hud = hud_x;
    hud_x = x;
    draw_layer(n);
    hud_x = keep_hud;
    if (top.layer == n) {
      found = int(n);
      found_priority = priority;
    }
  }
  x = keep;
  top = kept_top;
  below = kept_below;
  return found;
}

// At a side (nds::DisplayEngine::find_side_covers()): side_base() if it
// is fixed to the screen and does not go on plain, which covers those under
// it on the DS: neither it nor they go on there, and the backdrop shows;
// else -1.
int side_cover(int base) {
  return base >= 0 && fixed_at_sides(uint(base)) && !plain_here(uint(base)) ? base : -1;
}

// At a side, whether background `n` goes on there (as nds::DisplayEngine::
// draw_background() has it): not under the cover, and not fixed to the
// screen unless it goes on plain; but what the widescreen HUD moves on the
// line (where it moved it, draw_tiles() says).
bool goes_on_at_side(uint n, int cover) {
  if (hud_moves_line(n)) return true;
  if (fixed_at_sides(n) && !plain_here(n)) return false;
  if (cover < 0) return true;
  const uint priority = background_control(n) & 3u, cover_priority = background_control(uint(cover)) & 3u;
  return !(priority > cover_priority || (priority == cover_priority && int(n) > cover));
}

uint eight_bits(uint six) { return (six & 0x3Fu) << 2 | (six & 0x3Fu) >> 4; }

void main() {
  const bool side = u_engine.w != 0u;
  line = min(int(v_place.y * float(kHeight)), kHeight - 1);
  if (side) {
    const int column = min(int(v_place.x * float(2 * kSide)), 2 * kSide - 1);
    x = column < kSide ? column - kSide : kWidth + column - kSide;
  } else {
    x = min(int(v_place.x * float(kWidth)), kWidth - 1);
  }
  window_x = clamp(x, 0, kWidth - 1);
  hud_x = x;
  hud_on = (lines[kHudAt] >> 31) != 0u;
  hud_areas = min(lines[kHudAt] & 0xFu, 8u);
  hud_sprites = hud_on && (lines[kHudAt + kHudMovedAt] | lines[kHudAt + kHudMovedAt + 1] | lines[kHudAt + kHudMovedAt + 2] |
                           lines[kHudAt + kHudMovedAt + 3]) != 0u;
  for (int i = 0; i < 24; ++i) w[i] = lines[uint(line) * 24u + uint(i)];
  palette_at = w[21] * 256u;
  sprites_at = w[22] * 256u;
  second_engine = u_engine.x != 0u;

  top = Dot(colour_of(0u), 4, 5u, false);
  below = top;
  sprite_window = false;
  const uint c = control();
  if ((c & (1u << 12)) != 0u) {
    if ((c & (1u << 15)) != 0u) draw_sprites(true);
    draw_sprites(false);
  }
  uint mark = 0u;
  const uint mode = c & 7u;
  bool shown0 = (c & (1u << 8)) != 0u, shown1 = (c & (1u << 9)) != 0u;
  bool shown2 = (c & (1u << 10)) != 0u, shown3 = (c & (1u << 11)) != 0u;
  const int base = side ? side_base() : -1;
  if (side) {
    // Each background that goes on there, and the 3D layer.
    const int cover = side_cover(base);
    shown0 = shown0 && ((!second_engine && (c & (1u << 3)) != 0u) || goes_on_at_side(0u, cover));
    shown1 = shown1 && goes_on_at_side(1u, cover);
    shown2 = shown2 && goes_on_at_side(2u, cover);
    shown3 = shown3 && goes_on_at_side(3u, cover);
  }
  if (mode == 6u) {
    if (shown2) draw_large(2u);
  } else if (mode != 7u) {
    if (shown3) {
      if (mode == 0u) draw_tiles(3u);
      else if (mode <= 2u) draw_matrix_tiles(3u);
      else draw_extended(3u);
    }
    if (shown2) {
      if (mode == 0u || mode == 1u || mode == 3u) draw_tiles(2u);
      else if (mode == 2u || mode == 4u) draw_matrix_tiles(2u);
      else draw_extended(2u);
    }
    if (shown1) draw_tiles(1u);
    if (shown0) {
      // The main engine's 3D layer: marked, for the graphics hardware's
      // scene (the processor's picture is not drawn here).
      if (!second_engine && (c & (1u << 3)) != 0u) mark = mark_3d();
      else draw_tiles(0u);
    }
  }
  if (!is_3d_below(mark)) blend();

  uint shown;
  const uint display_mode = (c >> 16) & 3u;
  if (display_mode == 0u) {
    shown = kWhite;
  } else if (display_mode == 1u) {
    shown = top.colour;
  } else if (display_mode == 2u && !side) {
    shown = six_bits_each(read16(0x06800000u + ((c >> 1) & 0x60000u) + uint(line * kWidth + x) * 2u));
  } else {
    shown = 0u;
  }
  const uint direction = master_brightness() >> 14;
  const uint factor = min(master_brightness() & 0x1Fu, 16u);
  if ((direction == 1u || direction == 2u) && factor != 0u && !(display_mode == 1u && is_3d_below(mark))) {
    uint result = 0u;
    for (uint shift = 0u; shift < 18u; shift += 6u) {
      const uint part = part_of(shown, shift);
      result |= (direction == 1u ? part + (63u - part) * factor / 16u : part - part * factor / 16u) << shift;
    }
    shown = result;
  }
  if (display_mode != 1u || u_engine.y != 0u) mark = 0u;
  // At a side, only the backdrop where a background fixed to the screen
  // covers it (side_cover()): marked for the rim light, also under the 3D
  // layer (nds::DisplayEngine::with_rim(); compose.frag puts it in).
  if (side && u_engine.y == 0u && display_mode == 1u && top.layer == 5u && side_cover(base) >= 0) {
    if (mark == 0u) mark = kMarkRim;
    else if ((mark & kMark3D) != 0u && ((mark >> 24) & 2u) == 0u) mark = (mark & ~(31u << 26)) | 31u << 26;
  }
  uvec4 bytes = uvec4(eight_bits(shown), eight_bits(shown >> 6), eight_bits(shown >> 12), mark >> 24);
  if (is_3d_below(mark)) {
    // nds::DisplayEngine::for_hardware(): the 3D's weight in the low bits.
    const uint weight = (mark >> 18) & 31u;
    bytes.rgb = (bytes.rgb & uvec3(0xFDu, 0xFCu, 0xFCu)) | uvec3((weight >> 4) << 1, (weight >> 2) & 3u, weight & 3u);
  }
  if (side) {
    // Marked to show the kept capture, or not.
    const bool on_capture = display_mode == 1u && base >= 2 && ((w[23] >> uint(base - 2)) & 1u) != 0u;
    // The capture stands for its bitmap here: where the bitmap is above the
    // 3D layer (a smaller priority), the 3D is under it, as on the screen,
    // not over it (a menu's background on a line where the 3D layer is on).
    const bool covers_3d = on_capture && (mark & kMark3D) != 0u &&
                           (background_control(uint(base)) & 3u) < (background_control(0u) & 3u);
    const bool captured = on_capture && (top.layer == uint(base) || top.layer == 5u || covers_3d);
    bytes.r = (bytes.r & 0xFEu) | (captured ? 1u : 0u);
    if (covers_3d) bytes.a = 0u;
  } else if (!second_engine && (w[23] & kCaptureMiddle) != 0u) {
    // The screen's 256 columns too (nds::Frame2D::kCaptureMiddle): where the
    // bitmap in the capture's place is on top.
    const bool captured = display_mode == 1u && (((w[23] & 1u) != 0u && top.layer == 2u) ||
                                                 ((w[23] & 2u) != 0u && top.layer == 3u));
    bytes.r = (bytes.r & 0xFEu) | (captured ? 1u : 0u);
  } else if (u_engine.y == 0u) {
    // With the marks, red's lowest bit is the mark alone (as in
    // DisplayEngine::for_hardware()): a light red's own is not taken for it.
    bytes.r &= 0xFEu;
  }
  o_colour = vec4(bytes) / 255.0;
}
