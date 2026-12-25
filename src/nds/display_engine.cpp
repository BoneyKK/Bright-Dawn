#include "nds/display_engine.h"

#include <algorithm>
#include <functional>

namespace bd::nds {

namespace {

using i32 = std::int32_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr u32 kWhite = 0x3FFFF;

// A 2D colour, five bits a part, made six: doubled.
u32 six_bits_each(u32 colour) { return ((colour & 0x1F) << 1) | ((colour & 0x3E0) << 2) | ((colour & 0x7C00) << 3); }

u32 part_of(u32 colour, unsigned shift) { return (colour >> shift) & 0x3F; }

// The sizes of bitmap backgrounds, across and down, by the two size bits.
constexpr int kBitmapSizes[4][2] = {{128, 128}, {256, 256}, {512, 256}, {512, 512}};

}  // namespace

DisplayEngine::DisplayEngine(Which which, const VideoMemory& video, const std::uint8_t* palette,
                             const std::uint8_t* sprites)
    : which_(which),
      video_(video),
      palette_(palette),
      sprites_(sprites),
      vram_(which == kMain ? 0x06000000 : 0x06200000),
      screen_(static_cast<std::size_t>(kWidth) * kHeight, kWhite),
      unlit_(screen_) {}

void DisplayEngine::attach(Arm9Io& io) {
  const u32 base = kBases[which_];
  const auto merge16 = [](std::uint16_t& into, u32 value, u32 mask) {
    into = static_cast<std::uint16_t>((into & ~mask) | (value & mask));
  };

  // The second engine has no 3D, no display from a bank and no choice of
  // where its tiles are.
  const u32 control_bits = which_ == kMain ? 0xFFFFFFFF : 0xC0B1FFF7;
  io.add(base + kControl, 4, [this] { return control_; }, [this, control_bits](u32 value, u32 mask) {
    mask &= control_bits;
    control_ = (control_ & ~mask) | (value & mask);
  });
  for (u32 n = 0; n < 4; ++n) {
    io.add(base + kBackgroundControl + 2 * n, 2, [this, n] { return u32{background_control_[n]}; },
           [this, n, merge16](u32 value, u32 mask) { merge16(background_control_[n], value, mask); });
    io.add(base + kScroll + 4 * n, 2, nullptr,
           [this, n, merge16](u32 value, u32 mask) { merge16(scroll_x_[n], value, mask & 0x01FF); });
    io.add(base + kScroll + 4 * n + 2, 2, nullptr,
           [this, n, merge16](u32 value, u32 mask) { merge16(scroll_y_[n], value, mask & 0x01FF); });
  }
  for (u32 n = 0; n < 2; ++n) {
    const u32 at = base + kMatrix + 0x10 * n;
    const auto number = [](std::int16_t& into) {
      return [&into](u32 value, u32 mask) {
        into = static_cast<std::int16_t>(static_cast<std::uint16_t>((static_cast<std::uint16_t>(into) & ~mask) | (value & mask)));
      };
    };
    io.add(at + 0, 2, nullptr, number(pa_[n]));
    io.add(at + 2, 2, nullptr, number(pb_[n]));
    io.add(at + 4, 2, nullptr, number(pc_[n]));
    io.add(at + 6, 2, nullptr, number(pd_[n]));
    // A reference point is 28 bits, signed; writing it also sets where the
    // current line is.
    const auto point = [](i32& written, i32& on_line) {
      return [&written, &on_line](u32 value, u32 mask) {
        mask &= 0x0FFFFFFF;
        u32 bits = (static_cast<u32>(written) & 0x0FFFFFFF & ~mask) | (value & mask);
        if ((bits & 0x08000000) != 0) bits |= 0xF0000000;
        written = on_line = static_cast<i32>(bits);
      };
    };
    io.add(at + 8, 4, nullptr, point(reference_x_[n], line_x_[n]));
    io.add(at + 12, 4, nullptr, point(reference_y_[n], line_y_[n]));
  }
  for (u32 n = 0; n < 2; ++n) {
    // The right (or lower) edge in the low byte, the left (or upper) in the
    // high.
    io.add(base + kWindowAcross + 2 * n, 2, nullptr, [this, n](u32 value, u32 mask) {
      if ((mask & 0x00FF) != 0) window_x2_[n] = static_cast<std::uint8_t>(value);
      if ((mask & 0xFF00) != 0) window_x1_[n] = static_cast<std::uint8_t>(value >> 8);
      window_flipped_[n] = window_x1_[n] > window_x2_[n];
    });
    io.add(base + kWindowAcross + 4 + 2 * n, 2, nullptr, [this, n](u32 value, u32 mask) {
      if ((mask & 0x00FF) != 0) window_y2_[n] = static_cast<std::uint8_t>(value);
      if ((mask & 0xFF00) != 0) window_y1_[n] = static_cast<std::uint8_t>(value >> 8);
    });
  }
  io.add(base + kWindowInside, 2, [this] { return u32{window_inside_}; },
         [this, merge16](u32 value, u32 mask) { merge16(window_inside_, value, mask & 0x3F3F); });
  io.add(base + kWindowOutside, 2, [this] { return u32{window_outside_}; },
         [this, merge16](u32 value, u32 mask) { merge16(window_outside_, value, mask & 0x3F3F); });
  io.add(base + kMosaic, 2, nullptr, [this, merge16](u32 value, u32 mask) { merge16(mosaic_, value, mask); });
  io.add(base + kBlendControl, 2, [this] { return u32{blend_control_}; },
         [this, merge16](u32 value, u32 mask) { merge16(blend_control_, value, mask & 0x3FFF); });
  io.add(base + kBlendAlpha, 2, [this] { return u32{blend_alpha_}; },
         [this, merge16](u32 value, u32 mask) { merge16(blend_alpha_, value, mask & 0x1F1F); });
  io.add(base + kBlendBrightness, 2, nullptr, [this](u32 value, u32 mask) {
    if ((mask & 0xFF) != 0) blend_brightness_ = static_cast<std::uint8_t>(std::min<u32>(value & 0x1F, 16));
  });
  io.add(base + kMasterBrightness, 2, [this] { return u32{master_brightness_}; },
         [this, merge16](u32 value, u32 mask) { merge16(master_brightness_, value, mask & 0xC01F); });
}

void DisplayEngine::start_frame() {
  ++frames_;
  line_x_ = reference_x_;
  line_y_ = reference_y_;
}

void DisplayEngine::start_line(int line) {
  for (unsigned n = 0; n < 2; ++n) {
    if (line == window_y2_[n])
      window_on_line_[n] = false;
    else if (line == window_y1_[n])
      window_on_line_[n] = true;
  }
}

std::uint32_t DisplayEngine::colour_of(unsigned index) const {
  return six_bits_each(static_cast<u32>(palette_[index * 2] | palette_[index * 2 + 1] << 8));
}

unsigned DisplayEngine::shown_inside(int x) const {
  if ((control_ & (kWindow0 | kWindow1 | kSpriteWindow)) == 0) return 0x3F;
  // At the sides, as at the screen's edge.
  const int at = std::clamp(x + origin_, 0, kWidth - 1);
  for (unsigned n = 0; n < 2; ++n) {
    if ((control_ & (kWindow0 << n)) == 0 || !window_on_line_[n]) continue;
    const int left = std::min(window_x1_[n], window_x2_[n]), right = std::max(window_x1_[n], window_x2_[n]);
    if ((at >= left && at < right) != window_flipped_[n]) return (window_inside_ >> (8 * n)) & 0x3Fu;
  }
  if ((control_ & kSpriteWindow) != 0 && sprite_window_[static_cast<std::size_t>(x)]) return (window_outside_ >> 8) & 0x3Fu;
  return window_outside_ & 0x3Fu;
}

void DisplayEngine::place(unsigned background, int x, std::uint32_t colour, bool from_3d, std::uint8_t alpha) {
  if ((shown_inside(x) & (1u << background)) == 0) return;
  Dot dot;
  dot.colour = colour;
  dot.priority = static_cast<std::int8_t>(background_control_[background] & 3);
  dot.layer = static_cast<std::uint8_t>(background);
  dot.from_3d = from_3d;
  dot.alpha = alpha;
  // The two topmost layers are kept. Of equal priorities the one placed
  // later is on top, and backgrounds are placed from 3 down to 0.
  Dot& top = top_[static_cast<std::size_t>(x)];
  Dot& below = below_[static_cast<std::size_t>(x)];
  if (dot.priority <= top.priority) {
    below = top;
    top = dot;
  } else if (dot.priority <= below.priority) {
    below = dot;
  }
}

void DisplayEngine::draw_layers(int line, bool side) {
  marked_ = false;
  Dot backdrop;
  backdrop.colour = colour_of(0);
  top_.fill(backdrop);
  below_.fill(backdrop);
  sprite_window_.fill(false);
  // Sprites first: those that are a window, then those that are drawn.
  if ((control_ & kShowSprites) != 0) {
    if ((control_ & kSpriteWindow) != 0) draw_sprites(line, true);
    draw_sprites(line, false);
  }

  // Which kind each background is goes by the mode; they are placed from the
  // last to the first.
  const auto shown = [&](unsigned background) { return (control_ & (kShowBackground0 << background)) != 0; };
  const unsigned mode = control_ & 7;
  if (mode == 6) {
    if (shown(2)) draw_background(2, line);
  } else if (mode == 7) {
    if (!side) ++notes_["background mode 7, which is none"];
  } else {
    for (unsigned n = 4; n-- > 0;) {
      if (!shown(n)) continue;
      if (n == 0 && which_ == kMain && (control_ & kBackground0Is3D) != 0) {
        if (hardware_3d_) mark_3d();
        else if (!side) draw_3d(line);
      } else {
        draw_background(n, line);
      }
    }
  }

  blend(line);
  // The matrix backgrounds drawn: the next line starts one step down their
  // matrix.
  if (!side) {
    const unsigned matrix = matrix_backgrounds(control_);
    for (unsigned n = 0; n < 2; ++n) {
      if ((matrix & (1u << n)) == 0) continue;
      line_x_[n] += pb_[n];
      line_y_[n] += pd_[n];
    }
  }
}

void DisplayEngine::draw_background(unsigned n, int line) {
  if (origin_ != 0) {
    // At a side: none fixed to the screen (past its edge it would start
    // again), unless it goes on plain (plain_beyond()); and where one is at
    // the screen's edge (find_side_covers()), none under it either; but
    // what the widescreen HUD moved there.
    if (!(hud_ != nullptr && hud_->moves(n, line))) {
      if (fixed_at_sides(n) && !plain_here(n)) return;
      const int cover = side_cover_[origin_ < 0 ? 0 : 1];
      if (cover >= 0) {
        const u32 priority = background_control_[n] & 3, cover_priority = background_control_[cover] & 3;
        if (priority > cover_priority || (priority == cover_priority && static_cast<int>(n) > cover)) return;
      }
    }
  }
  const unsigned mode = control_ & 7;
  if (mode == 6) {
    if (n == 2) draw_large(2, line);
  } else if (n == 3) {
    if (mode == 0)
      draw_tiles(3, line);
    else if (mode <= 2)
      draw_matrix_tiles(3, line);
    else
      draw_extended(3, line);
  } else if (n == 2) {
    if (mode == 0 || mode == 1 || mode == 3)
      draw_tiles(2, line);
    else if (mode == 2 || mode == 4)
      draw_matrix_tiles(2, line);
    else
      draw_extended(2, line);
  } else {
    draw_tiles(n, line);
  }
}

bool DisplayEngine::fixed_at_sides(unsigned n) {
  const unsigned mode = control_ & 7;
  const u32 bg_control = background_control_[n];
  if (mode == 6 || mode == 7) return false;
  // Tiles, 256 across and not scrolled across (draw_tiles()).
  if (n < 2 || mode == 0 || (n == 2 && (mode == 1 || mode == 3)))
    return (bg_control & (1u << 14)) == 0 && (scroll_x_[n] & 0x1FF) == 0;
  // Through a matrix: 256 across, repeated, neither turned nor made larger
  // across, and with its left edge at the screen's (a picture of the
  // screen's size, which past its edge would start again); not one filled
  // from a wider picture (streamed_source()).
  const unsigned m = n - 2;
  const bool extended = (n == 3 && mode >= 3) || (n == 2 && mode == 5);
  const bool bitmap = extended && (bg_control & (1u << 7)) != 0;
  const int across = bitmap ? kBitmapSizes[(bg_control >> 14) & 3][0] : 128 << ((bg_control >> 14) & 3);
  if ((bg_control & (1u << 13)) == 0 || across != kWidth || pa_[m] != 0x100 || pc_[m] != 0 || line_x_[m] != 0)
    return false;
  return !(extended && !bitmap && streamed_source(m));
}

void DisplayEngine::find_side_covers(int line) {
  side_cover_[0] = side_cover_[1] = -1;
  const u32 words[3] = {control_, u32{background_control_[0]} | u32{background_control_[1]} << 16,
                        u32{background_control_[2]} | u32{background_control_[3]} << 16};
  const unsigned candidates = side_backgrounds(words);
  if (candidates == 0) return;
  // Each background that can go on at the sides, nearest the top first (of
  // equal priority, the smaller number), drawn alone across the screen: at
  // each edge, the first with a pixel there.
  const int keep_origin = origin_, keep_columns = columns_;
  origin_ = 0;
  columns_ = kWidth;
  bool found[2] = {false, false};
  for (u32 priority = 0; priority < 4; ++priority)
    for (unsigned n = 0; n < 4; ++n) {
      if ((candidates & (1u << n)) == 0 || (background_control_[n] & 3) != priority || (found[0] && found[1])) continue;
      top_.fill(Dot{});
      below_.fill(Dot{});
      draw_background(n, line);
      for (int side = 0; side < 2; ++side) {
        const int edge = side == 0 ? 0 : kWidth - 1;
        if (found[side] || top_[static_cast<std::size_t>(edge)].layer != n) continue;
        found[side] = true;
        const unsigned plain = side == 0 ? kPlainLeft : kPlainRight;
        if (fixed_at_sides(n) && ((plain_ >> n) & plain) == 0) side_cover_[side] = static_cast<int>(n);
      }
    }
  origin_ = keep_origin;
  columns_ = keep_columns;
}

bool DisplayEngine::fixed_pixel(unsigned n, int line, int x, std::uint32_t& colour) {
  const unsigned mode = control_ & 7;
  if (n < 2 || mode == 0 || (n == 2 && (mode == 1 || mode == 3))) return tile_pixel(n, line, x, colour);
  // Through a matrix that neither turns it nor makes it larger, repeated,
  // 256 across, its left edge at the screen's (fixed_at_sides()): the
  // picture's column x, on the row the line starts on.
  const unsigned m = n - 2;
  const u32 bg_control = background_control_[n];
  const bool extended = (n == 3 && mode >= 3) || (n == 2 && mode == 5);
  const bool second = which_ == kSub;
  if (extended && (bg_control & (1u << 7)) != 0) {
    const int size_y = kBitmapSizes[(bg_control >> 14) & 3][1];
    const u32 data = vram_ + ((bg_control << 6) & 0x7C000);
    const u32 y = static_cast<u32>((line_y_[m] >> 8) & (size_y - 1));
    if ((bg_control & (1u << 2)) != 0) {
      const u32 pixel = read(data + (y * kWidth + static_cast<u32>(x)) * 2, 2);
      colour = six_bits_each(pixel);
      return (pixel & 0x8000) != 0;
    }
    const u32 number = read(data + y * kWidth + static_cast<u32>(x), 1);
    colour = colour_of(number);
    return number != 0;
  }
  const u32 map = vram_ + ((bg_control << 3) & 0x0F800) + ((control_ >> 11) & 0x70000);
  const u32 pixels = vram_ + ((bg_control << 12) & 0x3C000) + ((control_ >> 8) & 0x70000);
  const int size = 128 << ((bg_control >> 14) & 3);
  const u32 y = static_cast<u32>((line_y_[m] >> 8) & (size - 1));
  const u32 column = static_cast<u32>(x);
  if (!extended) {
    const u32 tile = read(map + (y / 8) * static_cast<u32>(size / 8) + column / 8, 1);
    const u32 number = read(pixels + tile * 64 + (y & 7) * 8 + (column & 7), 1);
    colour = colour_of(number);
    return number != 0;
  }
  const u32 entry = read(map + ((y / 8) * static_cast<u32>(size / 8) + column / 8) * 2, 2);
  const bool palettes = (control_ & kExtendedPalettes) != 0;
  if (palettes && video_.extended_palette(second, n, 0) < 0) return false;
  const u32 row = (entry & (1u << 11)) != 0 ? 7 - (y & 7) : (y & 7);
  const u32 across = (entry & (1u << 10)) != 0 ? 7 - (column & 7) : (column & 7);
  const u32 number = read(pixels + (entry & 0x3FF) * 64 + row * 8 + across, 1);
  if (palettes) {
    const u32 at = ((entry >> 3) & 0x1E00) + number * 2;
    colour = six_bits_each(static_cast<u32>(video_.extended_palette(second, n, at) |
                                             video_.extended_palette(second, n, at + 1) << 8));
  } else {
    colour = colour_of(number);
  }
  return number != 0;
}

unsigned DisplayEngine::plain_beyond(int line) {
  const unsigned mode = control_ & 7;
  if (mode >= 6 || line < 0 || line >= kHeight) return 0;
  unsigned plain = 0;
  for (unsigned n = 0; n < 4; ++n) {
    if ((control_ & (kShowBackground0 << n)) == 0 || (n == 0 && which_ == kMain && (control_ & kBackground0Is3D) != 0) ||
        !fixed_at_sides(n))
      continue;
    // At the left side the picture's last kSideColumns go on, at the right
    // its first: plain where they are all see-through as the screen's edge
    // pixel beside them is, or all solid and each part within kPlainSlack
    // of its.
    for (int side = 0; side < 2; ++side) {
      const int edge = side == 0 ? 0 : kWidth - 1;
      const int first = side == 0 ? kWidth - kSideColumns : 0;
      u32 want = 0, colour = 0;
      const bool solid = fixed_pixel(n, line, edge, want);
      bool same = true;
      for (int x = first; x < first + kSideColumns && same; ++x) {
        same = fixed_pixel(n, line, x, colour) == solid;
        for (unsigned shift = 0; shift < 18 && same && solid; shift += 6)
          same = std::max(part_of(colour, shift), part_of(want, shift)) - std::min(part_of(colour, shift), part_of(want, shift)) <=
                 kPlainSlack;
      }
      if (same) plain |= (side == 0 ? kPlainLeft : kPlainRight) << n;
    }
  }
  return plain;
}

void DisplayEngine::draw_line(int line) {
  keep_scroll_3d(line);
  // The sides first: the matrix backgrounds step on to the next line with
  // the screen's.
  if (sides_ && line >= 0 && line < kHeight) {
    const std::size_t size = static_cast<std::size_t>(kHeight) * 2 * kSideColumns;
    if (side_mixed_.size() != size) {
      side_mixed_.assign(size, 0);
      side_shown_.assign(size, 0);
      side_layers_.assign(size, 5);
    }
    const unsigned direction = master_brightness_ >> 14;
    const u32 factor = std::min<u32>(master_brightness_ & 0x1F, 16);
    plain_ = plain_beyond(line);
    find_side_covers(line);
    for (int side = 0; side < 2; ++side) {
      origin_ = side == 0 ? -kSideColumns : kWidth;
      columns_ = kSideColumns;
      draw_layers(line, true);
      const std::size_t first = (static_cast<std::size_t>(line) * 2 + static_cast<std::size_t>(side)) * kSideColumns;
      // Only the backdrop where a fixed background covers this side: the
      // rim light there (with the marks, as those of the 3D).
      const bool covered = hardware_3d_ && side_cover_[side] >= 0 && ((control_ >> kDisplayModeShift) & 3) == 1;
      for (std::size_t x = 0; x < static_cast<std::size_t>(kSideColumns); ++x) {
        u32 mark = marked_ ? marks_[x] : 0;
        if (covered && top_[x].layer == 5) mark = with_rim(mark);
        u32 shown = top_[x].colour;
        if ((direction == 1 || direction == 2) && factor != 0 && !is_3d_below(mark)) {
          u32 result = 0;
          for (unsigned shift = 0; shift < 18; shift += 6) {
            const u32 part = part_of(shown, shift);
            result |= (direction == 1 ? part + (63 - part) * factor / 16 : part - part * factor / 16) << shift;
          }
          shown = result;
        }
        side_mixed_[first + x] = top_[x].colour | mark;
        side_shown_[first + x] = shown | mark;
        side_layers_[first + x] = top_[x].layer;
      }
    }
    origin_ = 0;
    columns_ = kWidth;
  }
  for (auto& lines : bitmap_lines_) lines[static_cast<std::size_t>(line)].on = false;
  draw_layers(line, false);
  for (std::size_t x = 0; x < static_cast<std::size_t>(kWidth); ++x) mixed_[x] = top_[x].colour;
  if ((sides_ || keep_layers_) && line >= 0 && line < kHeight) {
    layers_.resize(static_cast<std::size_t>(kWidth) * kHeight, 5);
    for (std::size_t x = 0; x < static_cast<std::size_t>(kWidth); ++x)
      layers_[static_cast<std::size_t>(line) * kWidth + x] = top_[x].layer;
  } else if (!sides_ && !keep_layers_ && !layers_.empty()) {
    layers_.clear();
  }

  u32* shown_line = &screen_[static_cast<std::size_t>(line) * kWidth];
  switch ((control_ >> kDisplayModeShift) & 3) {
    case 0:  // Off: white.
      std::fill_n(shown_line, kWidth, kWhite);
      break;
    case 1:
      std::copy(mixed_.begin(), mixed_.end(), shown_line);
      break;
    case 2: {
      // A bank of video memory as a picture of 16 bits a pixel. The bank has
      // to be placed as plain memory.
      const u32 from = 0x06800000 + ((control_ >> 1) & 0x60000) + static_cast<u32>(line) * kWidth * 2;
      for (u32 x = 0; x < static_cast<u32>(kWidth); ++x) shown_line[x] = six_bits_each(read(from + x * 2, 2));
      break;
    }
    default:
      ++notes_["the display fed from main memory"];
      std::fill_n(shown_line, kWidth, u32{0});
      break;
  }

  std::copy_n(shown_line, kWidth, &unlit_[static_cast<std::size_t>(line) * kWidth]);
  // The master brightness: every part a number of sixteenths of the way to
  // white (1) or to black (2).
  const unsigned direction = master_brightness_ >> 14;
  const u32 factor = std::min<u32>(master_brightness_ & 0x1F, 16);
  if ((direction == 1 || direction == 2) && factor != 0) {
    for (int x = 0; x < kWidth; ++x) {
      // Given by the graphics hardware, after the 3D is blended in.
      if (marked_ && is_3d_below(marks_[static_cast<std::size_t>(x)])) continue;
      u32 result = 0;
      for (unsigned shift = 0; shift < 18; shift += 6) {
        const u32 part = part_of(shown_line[x], shift);
        result |= (direction == 1 ? part + (63 - part) * factor / 16 : part - part * factor / 16) << shift;
      }
      shown_line[x] = result;
    }
  }
  if (marked_ && ((control_ >> kDisplayModeShift) & 3) == 1)
    for (std::size_t x = 0; x < static_cast<std::size_t>(kWidth); ++x) shown_line[x] |= marks_[x];
}

unsigned DisplayEngine::matrix_backgrounds(std::uint32_t control) {
  const unsigned mode = control & 7;
  const auto shown = [&](unsigned background) { return (control & (kShowBackground0 << background)) != 0; };
  unsigned matrix = 0;
  if (shown(2) && (mode == 2 || mode == 4 || mode == 5 || mode == 6)) matrix |= 1;
  if (shown(3) && mode >= 1 && mode <= 5) matrix |= 2;
  return matrix;
}

DisplayEngine::BitmapLine DisplayEngine::bitmap_line_of(const u32* words, unsigned n) {
  n &= 1;
  BitmapLine b;
  const u32 control = words[0], mode = control & 7, bg_control = (words[2] >> (16 * n)) & 0xFFFF;
  const bool extended = n == 0 ? mode == 5 : mode >= 3 && mode <= 5;
  if (!extended || (control & (kShowBackground0 << (2 + n))) == 0 || (bg_control & (1u << 7)) == 0 ||
      (bg_control & (1u << 2)) == 0)
    return b;
  b.on = true;
  b.repeated = (bg_control & (1u << 13)) != 0;
  b.data = 0x06000000 + ((bg_control << 6) & 0x7C000);
  b.x0 = static_cast<i32>(words[11 + 2 * n]);
  b.y0 = static_cast<i32>(words[12 + 2 * n]);
  b.pa = static_cast<std::int16_t>(words[7 + 2 * n] & 0xFFFF);
  b.pb = static_cast<std::int16_t>(words[7 + 2 * n] >> 16);
  b.pc = static_cast<std::int16_t>(words[8 + 2 * n] & 0xFFFF);
  b.pd = static_cast<std::int16_t>(words[8 + 2 * n] >> 16);
  b.width = static_cast<std::uint16_t>(kBitmapSizes[(bg_control >> 14) & 3][0]);
  b.height = static_cast<std::uint16_t>(kBitmapSizes[(bg_control >> 14) & 3][1]);
  return b;
}

unsigned DisplayEngine::side_backgrounds(const u32* words) {
  const u32 control = words[0], mode = control & 7;
  if (mode == 7) return 0;
  const auto priority = [&](unsigned n) { return (words[1 + n / 2] >> (16 * (n & 1))) & 3; };
  unsigned shown = 0;
  for (unsigned n = 0; n < 4; ++n)
    if ((control & (kShowBackground0 << n)) != 0 && !(mode == 6 && (n == 1 || n == 3))) shown |= 1u << n;
  unsigned found = 0;
  if ((shown & 1) != 0 && (control & (1u << 3)) != 0) {
    // Under the 3D layer (of equal priority, the larger number is lower).
    for (unsigned n = 1; n < 4; ++n)
      if ((shown & (1u << n)) != 0 && priority(n) >= priority(0)) found |= 1u << n;
    return found;
  }
  u32 top = 4;
  for (unsigned n = 0; n < 4; ++n)
    if ((shown & (1u << n)) != 0) top = std::min(top, priority(n));
  for (unsigned n = 0; n < 4; ++n)
    if ((shown & (1u << n)) != 0 && priority(n) > top) found |= 1u << n;
  return found != 0 ? found : shown;
}

void DisplayEngine::record_line(int line, Frame2D& frame, std::uint32_t palette_copy, std::uint32_t sprite_copy,
                                bool move_on) {
  keep_scroll_3d(line);
  u32* w = &frame.lines[static_cast<std::size_t>(line) * Frame2D::kWords];
  const auto pair = [](u32 low, u32 high) { return (low & 0xFFFF) | (high & 0xFFFF) << 16; };
  w[0] = control_;
  w[1] = pair(background_control_[0], background_control_[1]);
  w[2] = pair(background_control_[2], background_control_[3]);
  for (unsigned n = 0; n < 4; ++n) w[3 + n] = pair(scroll_x_[n], scroll_y_[n]);
  for (unsigned n = 0; n < 2; ++n) {
    w[7 + 2 * n] = pair(static_cast<std::uint16_t>(pa_[n]), static_cast<std::uint16_t>(pb_[n]));
    w[8 + 2 * n] = pair(static_cast<std::uint16_t>(pc_[n]), static_cast<std::uint16_t>(pd_[n]));
    w[11 + 2 * n] = static_cast<u32>(line_x_[n]);
    w[12 + 2 * n] = static_cast<u32>(line_y_[n]);
  }
  w[15] = u32{window_x1_[0]} | u32{window_x2_[0]} << 8 | u32{window_x1_[1]} << 16 | u32{window_x2_[1]} << 24;
  w[16] = (window_on_line_[0] ? 1u : 0u) | (window_on_line_[1] ? 2u : 0u) | (window_flipped_[0] ? 4u : 0u) |
          (window_flipped_[1] ? 8u : 0u) | (hardware_3d_ ? 1u << 16 : 0u);
  w[17] = pair(window_inside_, window_outside_);
  w[18] = mosaic_;
  w[19] = pair(blend_control_, blend_alpha_);
  w[20] = pair(blend_brightness_, master_brightness_);
  w[21] = palette_copy;
  w[22] = sprite_copy;
  // Widescreen: the backgrounds fixed to the screen that go on plain at the
  // sides (plain_beyond()).
  w[23] = sides_ ? plain_beyond(line) << kPlainShift : 0;
  if (!move_on) return;
  // As draw_line(): the matrix backgrounds drawn move on a line, and what
  // is not carried out is noted.
  const unsigned matrix = matrix_backgrounds(control_);
  for (unsigned n = 0; n < 2; ++n) {
    if ((matrix & (1u << n)) == 0) continue;
    line_x_[n] += pb_[n];
    line_y_[n] += pd_[n];
  }
  if ((control_ & 7) == 7) ++notes_["background mode 7, which is none"];
  if (((control_ >> kDisplayModeShift) & 3) == 3) ++notes_["the display fed from main memory"];
  marked_ = false;
}

void DisplayEngine::draw_sprites(int line, bool window_pass) {
  const u32 memory = which_ == kMain ? 0x06400000 : 0x06600000;
  const bool second = which_ == kSub;
  // Width and height by shape (square, wide, tall) and size.
  static constexpr std::uint8_t kSizes[3][4][2] = {{{8, 8}, {16, 16}, {32, 32}, {64, 64}},
                                                   {{16, 8}, {32, 8}, {32, 16}, {64, 32}},
                                                   {{8, 16}, {8, 32}, {16, 32}, {32, 64}}};
  const auto word = [&](u32 at) { return static_cast<u32>(sprites_[at] | sprites_[at + 1] << 8); };

  for (u32 i = 0; i < 128; ++i) {
    // Three words of attributes a sprite.
    const u32 a0 = word(i * 8), a1 = word(i * 8 + 2), a2 = word(i * 8 + 4);
    // Normal, translucent, a window, or a bitmap. Switched off is "no
    // matrix" with the bit that otherwise doubles the size.
    const unsigned kind = (a0 >> 10) & 3;
    if (((a0 >> 8) & 3) == 2 || (kind == 2) != window_pass) continue;
    const unsigned shape = a0 >> 14;
    if (shape == 3) continue;  // No such shape.
    const int width = kSizes[shape][a1 >> 14][0], height = kSizes[shape][a1 >> 14][1];
    const bool matrix = (a0 & 0x100) != 0;
    // With a matrix the sprite can be given twice the room to be drawn in.
    const bool doubled = (a0 & 0x300) == 0x300;
    const int room_x = doubled ? width * 2 : width, room_y = doubled ? height * 2 : height;

    int y = static_cast<int>(a0 & 0xFF);
    if (y >= kHeight) y -= 256;
    const int mosaic_down = ((mosaic_ >> 12) & 0xF) + 1;
    const int in_y = ((a0 & (1u << 12)) != 0 ? line - line % mosaic_down : line) - y;
    if (in_y < 0 || in_y >= room_y) continue;
    int x = static_cast<int>(a1 & 0x1FF);
    if (x >= kWidth) x -= 512;
    // The widescreen HUD can draw it further across.
    const int hud_dx = hud_ != nullptr ? hud_->sprite_dx[i] : 0;
    x += hud_dx;
    // At the sides, only those that reach the screen (or are moved there).
    if (origin_ != 0 && hud_dx == 0 && (x >= kWidth || x + room_x <= 0)) continue;
    const std::int8_t priority = static_cast<std::int8_t>(static_cast<int>((a2 >> 10) & 3) - 1);

    // The matrix: one of 32 sets of four numbers, kept in the gaps between
    // the sprites' attributes.
    const u32 set = ((a1 >> 9) & 0x1F) * 0x20;
    const auto number = [&](u32 at) { return static_cast<int>(static_cast<std::int16_t>(word(set + at))); };
    const int pa = number(0x06), pb = number(0x0E), pc = number(0x16), pd = number(0x1E);

    const bool colours_256 = (a0 & (1u << 13)) != 0;
    const bool extended = colours_256 && (control_ & (1u << 31)) != 0;
    // With extended palettes on and no bank for them, the sprite is not drawn.
    if (kind != 3 && extended && video_.extended_palette(second, 4, 0) < 0) continue;

    // Where the sprite's pixels are. Tiles: numbered in steps of 32 bytes
    // and laid out as a sheet 32 tiles wide, or (one-dimensional) in steps
    // the control register sets, one after the other. Bitmaps likewise.
    const bool one_dimensional = (control_ & (1u << 4)) != 0;
    const u32 tiles = memory + (a2 & 0x3FF) * (one_dimensional ? 32u << ((control_ >> 20) & 3) : 32u);
    const int sheet = one_dimensional ? width : (colours_256 ? 128 : 256);
    u32 bitmap;
    int bitmap_width;
    if ((control_ & (1u << 6)) != 0) {
      bitmap = memory + (a2 & 0x3FF) * ((control_ & (1u << 22)) != 0 ? 256u : 128u);
      bitmap_width = width;
    } else {
      const u32 across = (control_ & (1u << 5)) != 0 ? 0x1F : 0x0F;
      bitmap = memory + (a2 & across) * 0x10 + (a2 & 0x3FF & ~across) * 0x80;
      bitmap_width = (control_ & (1u << 5)) != 0 ? 256 : 128;
    }

    for (int j = 0; j < room_x; ++j) {
      // Which pixel of the sprite is at pixel `j` of its room.
      int at_x, px, py;
      if (matrix) {
        at_x = x + j;
        px = ((pa * (j - room_x / 2) + pb * (in_y - room_y / 2)) >> 8) + width / 2;
        py = ((pc * (j - room_x / 2) + pd * (in_y - room_y / 2)) >> 8) + height / 2;
        if (px < 0 || px >= width || py < 0 || py >= height) continue;
      } else {
        at_x = (a1 & (1u << 12)) != 0 ? x + width - j - 1 : x + j;
        px = j;
        py = (a1 & (1u << 13)) != 0 ? height - 1 - in_y : in_y;
      }
      at_x -= origin_;
      if (at_x < 0 || at_x >= columns_) continue;

      u32 colour;
      if (kind == 3) {
        // 16 bits a pixel; the top bit says whether there is one.
        const u32 pixel = read(bitmap + static_cast<u32>(py * bitmap_width + px) * 2, 2);
        if ((pixel & 0x8000) == 0) continue;
        colour = six_bits_each(pixel);
      } else if (colours_256) {
        const u32 n = read(tiles + static_cast<u32>(((py / 8) * sheet + py % 8) * 8 + (px / 8) * 64 + px % 8), 1);
        if (n == 0) continue;
        if (extended) {
          // Sixteen palettes of 256 colours.
          const u32 at = ((a2 & 0xF000) >> 3) + n * 2;
          colour = six_bits_each(static_cast<u32>(video_.extended_palette(second, 4, at) |
                                                   video_.extended_palette(second, 4, at + 1) << 8));
        } else {
          colour = colour_of(256 + n);
        }
      } else {
        const u32 byte = read(tiles + static_cast<u32>(((py / 8) * sheet + py % 8) * 4 + (px / 8) * 32 + (px % 8) / 2), 1);
        const u32 n = (px & 1) != 0 ? byte >> 4 : byte & 0xF;
        if (n == 0) continue;
        // Sixteen palettes of 16 colours.
        colour = colour_of(256 + ((a2 >> 12) & 0xF) * 16 + n);
      }

      const std::size_t at = static_cast<std::size_t>(at_x);
      if (kind == 2) {
        sprite_window_[at] = true;
        continue;
      }
      if ((shown_inside(at_x) & 0x10) == 0) continue;
      // Sprites are one layer: a later one replaces an earlier one only with
      // a higher priority.
      Dot& top = top_[at];
      if (top.layer == 5 || priority < top.priority) {
        top.colour = colour;
        top.priority = priority;
        top.layer = 4;
        top.translucent = kind == 1;
      }
    }
  }
}

void DisplayEngine::keep_scroll_3d(int line) {
  if (line < 0 || line >= kHeight) return;
  const bool is_3d = which_ == kMain && (control_ & kBackground0Is3D) != 0;
  scroll_3d_[static_cast<std::size_t>(line)] = static_cast<std::int16_t>(is_3d ? signed_scroll(scroll_x_[0]) : 0);
}

void DisplayEngine::draw_3d(int line) {
  if (picture_3d_ == nullptr || picture_3d_->size() < static_cast<std::size_t>(kWidth) * kHeight) return;
  const u32* pixels = &(*picture_3d_)[static_cast<std::size_t>(line) * kWidth];
  // Moved across by the scroll (scroll_3d()): empty past the picture's edge.
  const int scroll = scroll_3d_[static_cast<std::size_t>(line)];
  const int first = std::max(0, -scroll), end = std::min(kWidth, kWidth - scroll);
  for (int x = first; x < end; ++x) {
    const u32 pixel = pixels[x + scroll];
    const std::uint8_t alpha = static_cast<std::uint8_t>(part_of(pixel, 18));
    if (alpha != 0) place(0, x, pixel & 0x3FFFF, true, alpha);
  }
}

void DisplayEngine::mark_3d() {
  // Where the 3D layer would be on top, and how a pixel of it would be mixed
  // with what is then below it, as blend() does; and where it would be just
  // below the top layer, blended with it.
  const unsigned effect = (blend_control_ >> 6) & 3;
  const auto priority = static_cast<std::int8_t>(background_control_[0] & 3);
  marks_.fill(0);
  for (int x = 0; x < columns_; ++x) {
    const unsigned inside = shown_inside(x);
    const Dot& top = top_[static_cast<std::size_t>(x)];
    if ((inside & 1) == 0 || priority > below_[static_cast<std::size_t>(x)].priority) continue;
    u32 mark = 0;
    if (priority <= top.priority) {
      mark = kMark3D;
      if ((blend_control_ & (1u << (8 + top.layer))) != 0)
        mark |= 1u << kMarkEffectShift;
      // (Brighter or darker by 0 is neither: marked so, there would be no
      // rim light under it, with_rim().)
      else if (effect >= 2 && blend_brightness_ != 0 && (blend_control_ & 1) != 0 && (inside & 0x20) != 0)
        mark |= effect << kMarkEffectShift | u32{blend_brightness_} << kMarkFactorShift;
    } else if ((blend_control_ & (1u << 8)) != 0 &&
               (top.translucent || (effect == 1 && (blend_control_ & (1u << top.layer)) != 0 && (inside & 0x20) != 0))) {
      const u32 weight_top = std::min<u32>(blend_alpha_ & 0x1F, 16), weight_3d = std::min<u32>((blend_alpha_ >> 8) & 0x1F, 16);
      mark = kMark3DBelow | weight_top << kMarkFactorShift | weight_3d << kMarkBelowWeightShift;
    } else {
      continue;
    }
    marks_[static_cast<std::size_t>(x)] = mark;
    marked_ = true;
  }
}

std::uint32_t DisplayEngine::for_hardware(std::uint32_t pixel, bool marks) {
  const auto eight = [](u32 six) { return (six & 0x3F) << 2 | (six & 0x3F) >> 4; };
  u32 r = eight(pixel), g = eight(pixel >> 6), b = eight(pixel >> 12);
  if (!marks) return r | g << 8 | b << 16;
  // Red's lowest bit is the mark alone: set or cleared (a light red's own
  // lowest bit is 1, which would put a kept capture in where the pixel is).
  r = (r & 0xFE) | ((pixel & kCapturedBelow) != 0 ? 1 : 0);
  if (is_3d_below(pixel)) {
    const u32 weight = (pixel >> kMarkBelowWeightShift) & 0x1F;
    r = (r & 0xFD) | (weight >> 4) << 1;
    g = (g & 0xFC) | ((weight >> 2) & 3);
    b = (b & 0xFC) | (weight & 3);
  }
  return r | g << 8 | b << 16 | (pixel >> 24) << 24;
}

void DisplayEngine::matrix_start(unsigned n, std::int32_t& at_x, std::int32_t& at_y, std::int32_t& step_x,
                                 std::int32_t& step_y) const {
  // From column origin_ on (at a side, past the screen's edge), one step
  // before the first, as the loops step first.
  step_x = pa_[n];
  step_y = pc_[n];
  at_x = line_x_[n] + pa_[n] * origin_ - step_x;
  at_y = line_y_[n] + pc_[n] * origin_ - step_y;
}

bool DisplayEngine::streamed_source(unsigned n) {
  const unsigned background = n + 2;
  const u32 bg_control = background_control_[background];
  if (main_memory_ == nullptr || main_size_ < static_cast<std::size_t>(kStreamedWidth) * kStreamedHeight ||
      pa_[n] <= 0 || pc_[n] != 0)
    return false;
  Streamed& streamed = streamed_[n];
  if (streamed.checked == frames_) return streamed.found;
  // Newly shown (a battle begins): looked for often at first, as the game
  // may still be putting the picture in place.
  if (streamed.checked == 0 || frames_ - streamed.checked > kSearchWait) streamed.wait = 0, streamed.next_search = frames_;
  streamed.checked = frames_;
  const u32 map = vram_ + ((bg_control << 3) & 0x0F800) + ((control_ >> 11) & 0x70000);
  const u32 pixels = vram_ + ((bg_control << 12) & 0x3C000) + ((control_ >> 8) & 0x70000);
  // Of the screen's column `x` on this line: where it is across (not
  // repeated), its map entry, and the line in its tile.
  struct Spot {
    int across;
    u32 entry;
    int row;
  };
  const auto spot = [&](int x) {
    const int across = (line_x_[n] + pa_[n] * x) >> 8;
    const int y = ((line_y_[n] + pc_[n] * x) >> 8) & 0xFF;
    const int column = across & 0xFF;
    return Spot{across, read(map + static_cast<u32>((y / 8) * 32 + column / 8) * 2, 2), y & 7};
  };
  // The picture's tile layout, unturned.
  const auto laid_out = [](const Spot& at) {
    return (at.entry & 0xC00) == 0 && (at.entry & 0x3FF) / 16 == static_cast<u32>((at.across & 0xFF) / 8);
  };
  const auto in_picture = [](const Spot& at, int line) {
    return static_cast<std::size_t>(((at.entry & 15) * 8 + static_cast<u32>(line)) * kStreamedWidth +
                                    (static_cast<u32>(at.across) & (kStreamedWidth - 1)));
  };
  const std::size_t size = static_cast<std::size_t>(kStreamedWidth) * kStreamedHeight;
  // Whether the screen's columns are the picture's at `base`; `detailed`,
  // if they are not all one colour (which much else is too).
  bool detailed = false;
  const auto matches = [&](std::size_t base) {
    if (base + size > main_size_) return false;
    detailed = false;
    u32 before = 0;
    for (int x = 4; x < kWidth; x += 31) {
      const Spot at = spot(x);
      if (!laid_out(at)) return false;
      const u32 number = read(pixels + (at.entry & 0x3FF) * 64 + static_cast<u32>(at.row * 8 + (at.across & 7)), 1);
      if (main_memory_[base + in_picture(at, at.row)] != number) return false;
      detailed = detailed || (x != 4 && number != before);
      before = number;
    }
    return true;
  };
  if (streamed.found && matches(streamed.base)) return true;
  streamed.found = false;
  // At a cut of the camera the background moves a frame before its new
  // columns are in video memory. The picture is still where it was: tried
  // again there each frame, not only when it may be looked for.
  if (streamed.known && matches(streamed.base) && detailed) return streamed.found = true;
  if (frames_ < streamed.next_search) return false;
  streamed.wait = std::min(streamed.wait == 0 ? 4u : streamed.wait * 2, kSearchWait);
  streamed.next_search = frames_ + streamed.wait;
  // Looked for by a tile of the screen's whose pixels are not all the same:
  // its eight lines, a picture's width apart.
  const std::uint8_t* const memory = main_memory_;
  for (int x = 0, tried = 0; x < kWidth && tried < 4; x += 8) {
    Spot at = spot(x);
    at.across &= ~7;
    if (!laid_out(at)) return false;
    std::array<std::uint8_t, 64> tile{};
    for (u32 i = 0; i < 64; ++i) tile[i] = static_cast<std::uint8_t>(read(pixels + (at.entry & 0x3FF) * 64 + i, 1));
    if (std::all_of(tile.begin(), tile.end(), [&](std::uint8_t b) { return b == tile[0]; })) continue;
    ++tried;
    const std::boyer_moore_horspool_searcher first_line(tile.begin(), tile.begin() + 8);
    const std::size_t offset = in_picture(at, 0);
    for (const std::uint8_t* from = memory + offset;;) {
      const std::uint8_t* found = std::search(from, memory + main_size_, first_line);
      if (found == memory + main_size_) break;
      from = found + 1;
      const std::size_t base = static_cast<std::size_t>(found - memory) - offset;
      bool whole = static_cast<std::size_t>(found - memory) + 7 * kStreamedWidth + 8 <= main_size_;
      for (int line = 1; whole && line < 8; ++line)
        whole = std::equal(tile.begin() + line * 8, tile.begin() + line * 8 + 8, found + line * kStreamedWidth);
      if (whole && matches(base)) {
        streamed.found = streamed.known = true;
        streamed.base = base;
        return true;
      }
    }
  }
  return false;
}

bool DisplayEngine::tile_pixel(unsigned background, int line, int x, std::uint32_t& colour) {
  // As draw_tiles(), for one pixel.
  const u32 bg_control = background_control_[background];
  u32 map = vram_ + ((control_ >> 11) & 0x70000) + ((bg_control << 3) & 0x0F800);
  const u32 pixels = vram_ + ((control_ >> 8) & 0x70000) + ((bg_control << 12) & 0x3C000);
  const int mosaic_down = ((mosaic_ >> 4) & 0xF) + 1;
  const int from_line = (bg_control & (1u << 6)) != 0 ? line - line % mosaic_down : line;
  const u32 y = (static_cast<u32>(from_line) + scroll_y_[background]) & 0x1FF;
  map += (y & 0xF8) << 3;
  if (y >= 256 && (bg_control & (1u << 15)) != 0) map += (bg_control & (1u << 14)) != 0 ? 0x1000 : 0x800;
  const u32 x_in = (static_cast<u32>(x) + scroll_x_[background]) & 0x1FF;
  u32 entry_at = map + ((x_in & 0xF8) >> 2);
  if (x_in >= 256 && (bg_control & (1u << 14)) != 0) entry_at += 0x800;
  const u32 entry = read(entry_at, 2);
  const bool colours_256 = (bg_control & (1u << 7)) != 0;
  const u32 row = (entry & (1u << 11)) != 0 ? 7 - (y & 7) : (y & 7);
  const u32 column = (entry & (1u << 10)) != 0 ? 7 - (x_in & 7) : (x_in & 7);
  u32 number;
  if (colours_256) {
    number = read(pixels + (entry & 0x3FF) * 64 + row * 8 + column, 1);
  } else {
    const u32 byte = read(pixels + (entry & 0x3FF) * 32 + row * 4 + column / 2, 1);
    number = (column & 1) != 0 ? byte >> 4 : byte & 0xF;
  }
  if (number == 0) return false;
  const unsigned slot = background + ((background < 2 && (bg_control & (1u << 13)) != 0) ? 2 : 0);
  const bool second = which_ == kSub;
  if (colours_256 && (control_ & kExtendedPalettes) != 0 && video_.extended_palette(second, slot, 0) >= 0) {
    const u32 at = ((entry >> 3) & 0x1E00) + number * 2;
    colour = six_bits_each(static_cast<u32>(video_.extended_palette(second, slot, at) |
                                             video_.extended_palette(second, slot, at + 1) << 8));
  } else if (colours_256) {
    colour = colour_of(number);
  } else {
    colour = colour_of(((entry >> 12) & 0xF) * 16 + number);
  }
  return true;
}

bool DisplayEngine::has_pixels(unsigned layer, int x0, int y0, int x1, int y1) {
  u32 colour = 0;
  for (int y = std::max(y0, 0); y < std::min(y1, kHeight); ++y)
    for (int x = std::max(x0, 0); x < std::min(x1, kWidth); ++x)
      if (tile_pixel(layer, y, x, colour)) return true;
  return false;
}

void DisplayEngine::draw_tiles_moved(unsigned background, int line) {
  // Pixel by pixel: where the HUD moved one here, that one; where it moved
  // one away, none; else as draw_tiles() has it (at a side, on the picture
  // as moved).
  const u32 bg_control = background_control_[background];
  u32 colour = 0;
  for (int i = 0; i < columns_; ++i) {
    const int x = origin_ + i;
    int from = hud_->source_x(background, line, x);
    if (from == HudPlan::kEmpty) continue;
    if (from == x && origin_ != 0) {
      // As draw_tiles() at a side: none for a background fixed to the
      // screen (unless it goes on plain); else its map goes on, and what the
      // HUD moved away from the column it repeats is not shown again.
      const bool wide_map = (bg_control & (1u << 14)) != 0;
      if (!wide_map && (scroll_x_[background] & 0x1FF) == 0 && !plain_here(background)) continue;
      if (!wide_map && hud_->covers(background, line, x & (kWidth - 1))) continue;
    }
    if (tile_pixel(background, line, from, colour)) place(background, i, colour);
  }
}

void DisplayEngine::draw_tiles(unsigned background, int line) {
  const u32 bg_control = background_control_[background];
  if (hud_ != nullptr && hud_->moves(background, line)) {
    draw_tiles_moved(background, line);
    return;
  }
  if (origin_ != 0) {
    // A side: the background's own map goes on past the screen's edge, as
    // the DS would show it on a wider screen (a map 256 across starts
    // again). One 256 across that is not scrolled across is taken to be
    // fixed to the screen (a text box): it has nothing past its edge, unless
    // it goes on plain (plain_beyond()).
    if ((bg_control & (1u << 14)) == 0 && (scroll_x_[background] & 0x1FF) == 0 && !plain_here(background)) return;
    u32 colour = 0;
    for (int i = 0; i < columns_; ++i)
      if (tile_pixel(background, line, origin_ + i, colour)) place(background, i, colour);
    return;
  }
  // The map of tile numbers and the tiles' pixels, each at a place the
  // background's control register names (the main engine's control register
  // can move both on in steps of 64 KiB).
  u32 map = vram_ + ((control_ >> 11) & 0x70000) + ((bg_control << 3) & 0x0F800);
  const u32 pixels = vram_ + ((control_ >> 8) & 0x70000) + ((bg_control << 12) & 0x3C000);

  // The line of the background that is on this line of the screen. A map is
  // 32 tiles across; a background 512 high has a second map after the first
  // (after the first two, if it is 512 wide too).
  const int mosaic_down = ((mosaic_ >> 4) & 0xF) + 1;
  const int from_line = (bg_control & (1u << 6)) != 0 ? line - line % mosaic_down : line;
  const u32 y = (static_cast<u32>(from_line) + scroll_y_[background]) & 0x1FF;
  map += (y & 0xF8) << 3;
  if (y >= 256 && (bg_control & (1u << 15)) != 0) map += (bg_control & (1u << 14)) != 0 ? 0x1000 : 0x800;

  const bool colours_256 = (bg_control & (1u << 7)) != 0;
  // With 256 colours a tile can use an extended palette: sixteen palettes of
  // 256 colours in the slot of its background (or, for backgrounds 0 and 1,
  // two slots on, if the background asks).
  const unsigned slot = background + ((background < 2 && (bg_control & (1u << 13)) != 0) ? 2 : 0);
  const bool second = which_ == kSub;
  const bool extended =
      colours_256 && (control_ & kExtendedPalettes) != 0 && video_.extended_palette(second, slot, 0) >= 0;

  const int width = kWidth + (scroll_x_[background] & 7);
  for (int i = 0; i < width; i += 8) {
    const u32 x_in = (static_cast<u32>(i) + scroll_x_[background]) & 0x1FF;
    u32 entry_at = map + ((x_in & 0xF8) >> 2);
    // A background 512 wide has a second map to the right of the first.
    if (x_in >= 256 && (bg_control & (1u << 14)) != 0) entry_at += 0x800;
    // A map entry: the tile's number, whether it is mirrored across and
    // upside down, and its palette.
    const u32 entry = read(entry_at, 2);
    const u32 row = (entry & (1u << 11)) != 0 ? 7 - (y & 7) : (y & 7);
    const bool mirrored = (entry & (1u << 10)) != 0;
    const unsigned bits = colours_256 ? 8 : 4;
    const u32 row_at = pixels + (entry & 0x3FF) * (colours_256 ? 64 : 32) + row * bits;
    u64 numbers = read(row_at, 4);
    if (colours_256) numbers |= static_cast<u64>(read(row_at + 4, 4)) << 32;
    int x = i - static_cast<int>(x_in & 7) + (mirrored ? 7 : 0);
    for (; numbers != 0; numbers >>= bits, x += mirrored ? -1 : 1) {
      const u32 number = static_cast<u32>(numbers) & ((1u << bits) - 1);
      // Colour 0 is see-through.
      if (number == 0 || x < 0 || x >= kWidth) continue;
      u32 colour;
      if (extended) {
        const u32 at = ((entry >> 3) & 0x1E00) + number * 2;
        colour = six_bits_each(static_cast<u32>(video_.extended_palette(second, slot, at) |
                                                 video_.extended_palette(second, slot, at + 1) << 8));
      } else if (colours_256) {
        colour = colour_of(number);
      } else {
        colour = colour_of(((entry >> 12) & 0xF) * 16 + number);
      }
      place(background, x, colour);
    }
  }
}

void DisplayEngine::draw_matrix_tiles(unsigned background, int line) {
  (void)line;
  const unsigned n = background - 2;
  const u32 bg_control = background_control_[background];
  const u32 map = vram_ + ((bg_control << 3) & 0x0F800) + ((control_ >> 11) & 0x70000);
  const u32 pixels = vram_ + ((bg_control << 12) & 0x3C000) + ((control_ >> 8) & 0x70000);
  // Square, 128 to 1024 pixels; a map entry is a byte, a tile 256 colours.
  const int size = 128 << ((bg_control >> 14) & 3);
  i32 at_x, at_y, step_x, step_y;
  matrix_start(n, at_x, at_y, step_x, step_y);
  for (int i = 0; i < columns_; ++i) {
    int x = (at_x += step_x) >> 8;
    int y = (at_y += step_y) >> 8;
    // Outside the background: repeated, or nothing.
    if ((bg_control & (1u << 13)) != 0) {
      x &= size - 1;
      y &= size - 1;
    } else if (x < 0 || x >= size || y < 0 || y >= size) {
      continue;
    }
    const u32 tile = read(map + static_cast<u32>((y / 8) * (size / 8) + x / 8), 1);
    const u32 number = read(pixels + tile * 64 + static_cast<u32>((y & 7) * 8 + (x & 7)), 1);
    if (number != 0) place(background, i, colour_of(number));
  }
}

void DisplayEngine::draw_extended(unsigned background, int line) {
  const unsigned n = background - 2;
  const u32 bg_control = background_control_[background];
  const bool repeated = (bg_control & (1u << 13)) != 0;
  const bool bitmap = (bg_control & (1u << 7)) != 0;
  const int across = bitmap ? kBitmapSizes[(bg_control >> 14) & 3][0] : 128 << ((bg_control >> 14) & 3);
  // At a side, one filled from a wider picture shows it (streamed_source);
  // any other goes on through its matrix, repeated or not.
  const bool streamed = origin_ != 0 && !bitmap && repeated && across == kWidth && streamed_source(n);
  i32 at_x, at_y, step_x, step_y;
  matrix_start(n, at_x, at_y, step_x, step_y);
  // Where on the background pixel `i` of the line is; false if nowhere.
  const auto next = [&](int size_x, int size_y, int& x, int& y) {
    x = (at_x += step_x) >> 8;
    y = (at_y += step_y) >> 8;
    if (repeated) {
      x &= size_x - 1;
      y &= size_y - 1;
      return true;
    }
    return x >= 0 && x < size_x && y >= 0 && y < size_y;
  };

  if ((bg_control & (1u << 7)) != 0) {
    // A bitmap: 16 bits a pixel with the colour as such, or a byte a pixel
    // with a palette.
    const u32 data = vram_ + ((bg_control << 6) & 0x7C000);
    const int size_x = kBitmapSizes[(bg_control >> 14) & 3][0], size_y = kBitmapSizes[(bg_control >> 14) & 3][1];
    const bool direct = (bg_control & (1u << 2)) != 0;
    if (direct && origin_ == 0 && line >= 0 && line < kHeight)
      bitmap_lines_[n][static_cast<std::size_t>(line)] = {
          true,     repeated, data,     line_x_[n], line_y_[n], pa_[n], pb_[n], pc_[n], pd_[n],
          static_cast<std::uint16_t>(size_x), static_cast<std::uint16_t>(size_y)};
    // Past its sides, a capture's own sides (set_capture_sides).
    const CaptureSides& wide = capture_sides_[n];
    const bool goes_on = sides_ && direct && !repeated && size_x == kWidth && wide.pixels != nullptr &&
                         wide.data == data && wide.pixels->size() == static_cast<std::size_t>(256) * 2 * kSideColumns;
    for (int i = 0; i < columns_; ++i) {
      int x, y;
      if (!next(size_x, size_y, x, y)) {
        if (!goes_on) continue;
        // The column of the capture's sides, and its row.
        int column = -1, row = 0;
        const int at = wide.by_screen ? origin_ + i : x;
        if (wide.by_screen || (y >= 0 && y < size_y)) {
          if (at < 0 && at >= -kSideColumns) column = at + kSideColumns;
          else if (at >= kWidth && at < kWidth + kSideColumns) column = kSideColumns + at - kWidth;
          row = (wide.row + (wide.by_screen ? line : y)) & 255;
        }
        if (column < 0) continue;
        const u32 pixel = (*wide.pixels)[static_cast<std::size_t>(row * 2 * kSideColumns + column)];
        if (pixel != kNotCaptured) place(background, i, pixel);
        continue;
      }
      if (direct) {
        // The top bit says whether there is a pixel.
        const u32 pixel = read(data + static_cast<u32>(y * size_x + x) * 2, 2);
        if ((pixel & 0x8000) != 0) place(background, i, six_bits_each(pixel));
      } else {
        const u32 number = read(data + static_cast<u32>(y * size_x + x), 1);
        if (number != 0) place(background, i, colour_of(number));
      }
    }
  } else {
    // Tiles through a matrix, with map entries of 16 bits as tiled
    // backgrounds have: mirroring, and palettes if extended palettes are on.
    const u32 map = vram_ + ((bg_control << 3) & 0x0F800) + ((control_ >> 11) & 0x70000);
    const u32 pixels = vram_ + ((bg_control << 12) & 0x3C000) + ((control_ >> 8) & 0x70000);
    const int size = 128 << ((bg_control >> 14) & 3);
    const bool second = which_ == kSub;
    const bool extended = (control_ & kExtendedPalettes) != 0;
    const bool slot_there = video_.extended_palette(second, background, 0) >= 0;
    for (int i = 0; i < columns_; ++i) {
      const int picture_x = (at_x + step_x) >> 8;
      int x, y;
      if (!next(size, size, x, y)) continue;
      const u32 entry = read(map + static_cast<u32>((y / 8) * (size / 8) + x / 8) * 2, 2);
      if (extended && !slot_there) continue;
      u32 number;
      if (streamed) {
        number = main_memory_[streamed_[n].base +
                              ((entry & 15) * 8 + static_cast<u32>(y & 7)) * kStreamedWidth +
                              (static_cast<u32>(picture_x) & (kStreamedWidth - 1))];
      } else {
        const int row = ((entry & (1u << 11)) != 0 ? 7 - y : y) & 7;
        const int column = ((entry & (1u << 10)) != 0 ? 7 - x : x) & 7;
        number = read(pixels + (entry & 0x3FF) * 64 + static_cast<u32>(row * 8 + column), 1);
      }
      if (number == 0) continue;
      if (extended) {
        const u32 at = ((entry >> 3) & 0x1E00) + number * 2;
        place(background, i,
              six_bits_each(static_cast<u32>(video_.extended_palette(second, background, at) |
                                             video_.extended_palette(second, background, at + 1) << 8)));
      } else {
        place(background, i, colour_of(number));
      }
    }
  }
}

void DisplayEngine::draw_large(unsigned background, int line) {
  (void)line;
  const unsigned n = background - 2;
  const u32 bg_control = background_control_[background];
  // One bitmap of a byte a pixel that takes all the background memory: 512
  // by 1024, or 1024 by 512.
  const int size_x = ((bg_control >> 14) & 3) != 0 ? 1024 : 512;
  const int size_y = ((bg_control >> 14) & 3) != 0 ? 512 : 1024;
  i32 at_x, at_y, step_x, step_y;
  matrix_start(n, at_x, at_y, step_x, step_y);
  for (int i = 0; i < columns_; ++i) {
    int x = (at_x += step_x) >> 8;
    int y = (at_y += step_y) >> 8;
    if ((bg_control & (1u << 13)) != 0) {
      x &= size_x - 1;
      y &= size_y - 1;
    } else if (x < 0 || x >= size_x || y < 0 || y >= size_y) {
      continue;
    }
    // The second engine has a quarter of the memory: the bitmap repeats.
    if (which_ == kSub) y &= size_y / 4 - 1;
    const u32 number = read(vram_ + static_cast<u32>(y * size_x + x), 1);
    if (number != 0) place(background, i, colour_of(number));
  }
}

void DisplayEngine::blend(int line) {
  (void)line;
  // The blend control: which layers can be the top one of an effect (bits 0
  // to 5), which effect (bits 6 and 7), which layers can be the one below
  // (bits 8 to 13).
  const unsigned effect = (blend_control_ >> 6) & 3;
  const auto first = [&](const Dot& dot) { return (blend_control_ & (1u << dot.layer)) != 0; };
  const auto second = [&](const Dot& dot) { return (blend_control_ & (1u << (8 + dot.layer))) != 0; };
  const auto mix = [](u32 a, u32 weight_a, u32 b, u32 weight_b, u32 over) {
    u32 result = 0;
    for (unsigned shift = 0; shift < 18; shift += 6)
      result |= std::min<u32>((part_of(a, shift) * weight_a + part_of(b, shift) * weight_b) / over, 63) << shift;
    return result;
  };

  for (int x = 0; x < columns_; ++x) {
    // Blended with the 3D layer by the graphics hardware.
    if (marked_ && is_3d_below(marks_[static_cast<std::size_t>(x)])) continue;
    Dot& top = top_[static_cast<std::size_t>(x)];
    const Dot& below = below_[static_cast<std::size_t>(x)];
    bool alpha = false;
    if (top.from_3d) {
      if (second(below)) {
        // A 3D pixel over a layer that can be blended with: by the 3D
        // pixel's own alpha, whatever the effect chosen. A solid one stays.
        const u32 weight = u32{top.alpha} + 1;
        if (weight != 64) top.colour = mix(top.colour, weight, below.colour, 64 - weight, 64);
        continue;
      }
      if (effect < 2 || !first(top)) continue;
    } else if (top.translucent) {
      // A sprite that asks to be blended is, if what is below allows it.
      if (second(below))
        alpha = true;
      else if (effect < 2 || !first(top))
        continue;
    } else if (effect == 0 || !first(top) || (effect == 1 && !second(below))) {
      continue;
    }

    // A window can switch effects off inside it.
    if (!alpha && (shown_inside(x) & 0x20) == 0) continue;

    if (alpha || effect == 1) {
      // Sixteenths of the top layer plus sixteenths of the one below.
      const u32 weight_top = std::min<u32>(blend_alpha_ & 0x1F, 16), weight_below = std::min<u32>((blend_alpha_ >> 8) & 0x1F, 16);
      top.colour = mix(top.colour, weight_top, below.colour, weight_below, 16);
    } else if (blend_brightness_ != 0) {
      u32 result = 0;
      for (unsigned shift = 0; shift < 18; shift += 6) {
        const u32 part = part_of(top.colour, shift);
        result |= (effect == 2 ? part + (63 - part) * blend_brightness_ / 16 : part - part * blend_brightness_ / 16) << shift;
      }
      top.colour = result;
    }
  }
}

}  // namespace bd::nds
