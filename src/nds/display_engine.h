// One of the DS's two 2D display engines: what turns backgrounds, sprites,
// the 3D picture and the registers into a line of the screen.
//
// The console has two, one for each screen. Each draws up to four
// backgrounds and 128 sprites, a line at a time, and mixes them:
// - A background is a grid of tiles (16 or 256 colours a tile, scrolled), or
//   a grid of tiles or a bitmap seen through a matrix (turned, scaled), by
//   the mode the engine is in and the background's own control register.
//   Background 0 of the main engine can instead be the 3D picture.
// - A sprite is a rectangle of 8 to 64 pixels a side, of tiles (16 or 256
//   colours) or a bitmap, mirrored or seen through a matrix, placed anywhere.
//   Sprites are one layer; among them the lower number is on top, unless
//   priorities say otherwise. A sprite can ask to be blended with what is
//   below it, or be a window instead of being drawn.
// - Every background and sprite has a priority. For each pixel the two
//   topmost layers are kept, so that the top one can be blended with the
//   one below.
// - Two windows (rectangles), the window that sprites make, and the outside
//   of all, each say which layers show inside them and whether effects
//   apply.
// - Effects: alpha blending of the top layer with the one below, or
//   brightening or darkening the top layer. A 3D pixel is blended by its own
//   alpha.
// - What is shown is that picture, or white (display off), or, for the main
//   engine, a bank of video memory shown directly. Last, the master
//   brightness fades the whole screen towards white or black.
//
// Colours are six bits a part here, as the hardware mixes them: a 2D colour
// of five bits a part is doubled.
//
// The registers are GBATEK's; the drawing follows NooDS's 2D engine step by
// step.
//
// What is not here:
// - Mosaic, except its vertical part on tiled backgrounds and on sprites (as
//   in NooDS).
// - The alpha of bitmap sprites: they are drawn solid.
// - The display fed from main memory (display mode 3). Noted when asked for.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "nds/arm9_io.h"
#include "nds/frame_2d.h"
#include "nds/video_memory.h"
#include "nds/wide_aspect.h"
#include "nds/wide_hud.h"

namespace bd::nds {

class DisplayEngine {
 public:
  enum Which : unsigned { kMain = 0, kSub = 1 };
  static constexpr int kWidth = 256, kHeight = 192;

  // Registers, as offsets from the engine's base (0x04000000 for the main
  // engine, 0x04001000 for the second).
  static constexpr std::uint32_t kBases[2] = {0x04000000, 0x04001000};
  static constexpr std::uint32_t kControl = 0x00;          // 32 bits, readable.
  static constexpr std::uint32_t kBackgroundControl = 0x08;  // Four of 16 bits, readable.
  static constexpr std::uint32_t kScroll = 0x10;           // Four pairs of 16 bits: across, down.
  static constexpr std::uint32_t kMatrix = 0x20;           // For backgrounds 2 and 3, 16 bytes each:
                                                           // four 16-bit numbers and two reference points.
  static constexpr std::uint32_t kWindowAcross = 0x40;     // Two of 16 bits; then down, two of 16 bits.
  static constexpr std::uint32_t kWindowInside = 0x48;     // Readable.
  static constexpr std::uint32_t kWindowOutside = 0x4A;    // Readable.
  static constexpr std::uint32_t kMosaic = 0x4C;
  static constexpr std::uint32_t kBlendControl = 0x50;     // Readable.
  static constexpr std::uint32_t kBlendAlpha = 0x52;       // Readable.
  static constexpr std::uint32_t kBlendBrightness = 0x54;
  static constexpr std::uint32_t kMasterBrightness = 0x6C;  // Readable.

  // Bits of the control register.
  static constexpr std::uint32_t kBackground0Is3D = 1u << 3;
  static constexpr std::uint32_t kShowBackground0 = 1u << 8;  // And the next three for backgrounds 1 to 3.
  static constexpr std::uint32_t kShowSprites = 1u << 12;
  static constexpr std::uint32_t kWindow0 = 1u << 13, kWindow1 = 1u << 14, kSpriteWindow = 1u << 15;
  static constexpr unsigned kDisplayModeShift = 16;        // 0 off, 1 the picture, 2 a bank, 3 from main memory.
  static constexpr std::uint32_t kExtendedPalettes = 1u << 30;

  static constexpr std::uint32_t kSpriteMemorySize = 0x400;

  // `palette` is this engine's kibibyte of palette memory: 256 colours for
  // backgrounds, then 256 for sprites. `sprites` is its kibibyte of sprite
  // attributes: eight bytes a sprite. They and `video` must outlive the
  // engine.
  DisplayEngine(Which which, const VideoMemory& video, const std::uint8_t* palette, const std::uint8_t* sprites);

  void attach(Arm9Io& io);

  // The 3D picture for background 0 (main engine): kWidth * kHeight pixels
  // of six bits a part with alpha from bit 18, or null for none.
  void set_3d_picture(const std::vector<std::uint32_t>* picture) { picture_3d_ = picture; }
  // The 3D picture is drawn by the graphics hardware (nds/hardware_scene.h):
  // the screen is mixed as if the 3D layer were empty, and each pixel where
  // the 3D layer is on top is marked with how a 3D pixel is mixed there
  // (the marks below, over the colour). The other layers are mixed with it
  // as if it were not there.
  void set_hardware_3d(bool on) { hardware_3d_ = on; }
  static constexpr std::uint32_t kMark3D = 1u << 31;
  static constexpr unsigned kMarkEffectShift = 24;  // Two bits: 0 as it is, 1 blended by its alpha, 2 brighter, 3 darker.
  static constexpr unsigned kMarkFactorShift = 26;  // Five bits: sixteenths, for brighter and darker.
  // Not made here: on a screen with the 3D scene, a pixel whose colour
  // without the 3D layer is a display capture's of the graphics hardware
  // (nds::Display::find_capture), which has its own copy at its resolution.
  static constexpr std::uint32_t kCapturedBelow = 1u << 23;
  // Where a layer on top is blended with the 3D layer just below it (the
  // 3D as the second target): this mark (no kMark3D), the weight of the
  // layer on top in sixteenths at kMarkFactorShift, the 3D's at
  // kMarkBelowWeightShift (five bits). The colour is the top layer's, not
  // blended and without the master brightness.
  static constexpr std::uint32_t kMark3DBelow = 1u << kMarkEffectShift;
  static constexpr unsigned kMarkBelowWeightShift = 18;
  static bool is_3d_below(std::uint32_t pixel) { return (pixel >> kMarkEffectShift & 0x83) == 1; }
  // Widescreen: a pixel at a side where a background fixed to the screen
  // that does not go on plain is at the screen's edge (find_side_covers()),
  // so that only the backdrop shows: this mark (no kMark3D; its effect 2),
  // where the graphics hardware puts the rim light (shaders/compose.frag:
  // the screen's colours near that edge, blurred, mirrored out and darker
  // towards the picture's edge) in place of the backdrop. Only with the
  // marks (set_hardware_3d).
  // Where the 3D layer is over that backdrop (as it or blended by its
  // alpha, effect 0 or 1), its factor is kRimFactor (a real one is at most
  // 16): the rim light where the scene has no pixel.
  static constexpr std::uint32_t kMarkRim = 2u << kMarkEffectShift;
  static constexpr std::uint32_t kRimFactor = 31;
  static bool is_rim(std::uint32_t pixel) {
    const std::uint32_t mark = pixel >> kMarkEffectShift;
    return (mark & 0x83) == 2 || ((mark & 0x82) == 0x80 && (mark >> 2 & 31) == kRimFactor);
  }
  // `mark` with the rim light under it, where it can be: none, or the 3D
  // layer's of effect 0 or 1 (else as it is).
  static std::uint32_t with_rim(std::uint32_t mark) {
    if (mark == 0) return kMarkRim;
    if ((mark & kMark3D) != 0 && (mark >> kMarkEffectShift & 2) == 0)
      return (mark & ~(31u << kMarkFactorShift)) | kRimFactor << kMarkFactorShift;
    return mark;
  }
  // A pixel of the screen as the graphics hardware takes it (red in the
  // lowest byte): six bits a part made eight, the marks as the alpha, and
  // the low bits that the marks need: kCapturedBelow as red's lowest bit,
  // the 3D's weight of kMark3DBelow in red's second bit (its top bit) and
  // the two lowest of green and blue.
  static std::uint32_t for_hardware(std::uint32_t pixel, bool marks);
  std::uint16_t master_brightness() const { return master_brightness_; }
  // The 3D layer is moved across by background 0's scroll (BG0HOFS), line
  // by line; its scroll down does nothing. As on the DS (GBATEK; melonDS's
  // GPU3D::GetLine), the 3D picture is 256 pixels of a ring of 512: a
  // pixel x of the screen shows the picture's x + scroll where that is 0
  // to 255, else the layer is empty there (never repeated). For each line
  // drawn or recorded: the scroll, -256 to 255, where background 0 is the
  // 3D layer (main engine), else 0. The graphics hardware moves its scene
  // so (shaders/compose.frag), scale times as many of its pixels.
  using Scroll3D = std::array<std::int16_t, 192>;
  const Scroll3D& scroll_3d() const { return scroll_3d_; }
  // A scroll register's nine bits as a number with a sign.
  static int signed_scroll(std::uint16_t scroll) {
    const int nine = scroll & 0x1FF;
    return nine >= 256 ? nine - 512 : nine;
  }

  // A frame begins: the reference points of the matrix backgrounds start
  // over.
  void start_frame();
  // A line begins (0 to 262): the windows' upper and lower edges take effect.
  void start_line(int line);
  // Draws a visible line (0 to 191).
  void draw_line(int line);
  // In place of draw_line(), for the graphics hardware (nds/frame_2d.h):
  // records into `frame` what the line would be drawn with, naming the
  // copies of palette and sprite attribute memory it reads, and moves on
  // as draw_line() does. screen() and the rest are then not drawn. Before
  // draw_line() for the same line (for checks), with `move_on` false.
  void record_line(int line, Frame2D& frame, std::uint32_t palette_copy, std::uint32_t sprite_copy,
                   bool move_on = true);
  // Which backgrounds go through a matrix on a line drawn with `control`:
  // bit 0 for background 2, bit 1 for background 3.
  static unsigned matrix_backgrounds(std::uint32_t control);

  // A line's background 2 or 3 drawn as a bitmap of colours as such (16
  // bits a pixel), through its matrix: where its pixels are, from what
  // place (in 1/256ths of a pixel) and with what matrix. For nds::Display,
  // to find a display capture shown so. `on` is false where it was not.
  struct BitmapLine {
    bool on = false;
    bool repeated = false;
    std::uint32_t data = 0;
    std::int32_t x0 = 0, y0 = 0;
    std::int16_t pa = 0, pb = 0, pc = 0, pd = 0;
    std::uint16_t width = 0, height = 0;
  };
  const BitmapLine& bitmap_line(unsigned background, int line) const {
    return bitmap_lines_[background & 1][static_cast<std::size_t>(line)];
  }
  // The same for a line of the main engine the graphics hardware draws, from
  // its registers as record_line() keeps them (Frame2D words); `n` 0 for
  // background 2, 1 for background 3.
  static BitmapLine bitmap_line_of(const std::uint32_t* words, unsigned n);
  // Widescreen: of the main engine's backgrounds, those that can cover the
  // ones under them at a side (a bit each), from a line's Frame2D words.
  // Those under the 3D layer, where it is on; else those under the ones
  // nearest the top (the text and icons), or all if all are as near. Of
  // them, at each side, the one nearest the top with a pixel at the
  // screen's edge covers all under it there if it is fixed to the screen
  // and does not go on plain (find_side_covers(); engine2d.frag the same);
  // the other layers and the sprites go on as they are.
  static unsigned side_backgrounds(const std::uint32_t* words);
  // Of a line (plain_beyond(), private): a background fixed to the screen
  // that goes on plain at the left side (kPlainLeft << n) or the right
  // (kPlainRight << n). For the graphics hardware in its Frame2D word 23,
  // from bit kPlainShift.
  static constexpr unsigned kPlainLeft = 1, kPlainRight = 16, kPlainShift = 8;
  std::uint16_t background_control(unsigned n) const { return background_control_[n & 3]; }

  // Widescreen: each line is drawn kSideColumns further on each side too,
  // as the layers go on there: a background through its matrix (repeated or
  // not), or its map (a map 256 across starts again), or the wider picture
  // it is filled from (set_main_memory); a tiled one 256 across that is not
  // scrolled across is fixed to the screen (a text box, say) and has nothing
  // there, unless what the DS would wrap round to there is plain as at the
  // edge (plain_beyond(): a margin, a gradient); sprites that reach past
  // the screen's edge. Never mirrored or stretched, nor an edge pixel
  // repeated. With
  // the marks of the 3D (set_hardware_3d), the windows as at the edge, and
  // the effects; without the processor's 3D picture. As many as the widest
  // aspect's side (16:9: 43 at 1x) and one more; a narrower one (16:10: 26)
  // shows only those nearest the screen.
  static constexpr int kSideColumns = 44;
  static_assert(kWide16x9.side_columns(1) < kSideColumns && kWide16x10.side_columns(1) < kSideColumns,
                "the sides drawn reach as far as each aspect's picture");
  void set_sides(bool on) { sides_ = on; }
  // Keeps the top layer of each pixel (layers()) without the sides too: for
  // a kept capture under a menu drawn anew (Display::capture_at_sides).
  void set_keep_layers(bool on) { keep_layers_ = on; }
  // The widescreen HUD's moves for this frame (WideHud), or null: sprites
  // drawn further across by entry, areas of backgrounds moved, on the
  // screen and at the sides. Null draws as without it.
  void set_hud(const HudPlan* plan) { hud_ = plan; }
  // Widescreen: a bitmap of background 2 or 3 (`background`) that shows a
  // display capture, where it does not repeat, goes on past its 256
  // columns with the capture's own sides: `pixels` (256 rows of
  // kSideColumns left then kSideColumns right, six bits a part,
  // kNotCaptured where there are none), where the bitmap starts at `data`.
  // Its row `row` on the bitmap's first row; or, `by_screen` (the bitmap
  // shows the capture as the screen had it), on the screen's first line,
  // at the screen's sides only. Null pixels: none. Without the sides,
  // nothing.
  struct CaptureSides {
    std::uint32_t data = 0;
    int row = 0;
    bool by_screen = false;
    const std::vector<std::uint32_t>* pixels = nullptr;
  };
  static constexpr std::uint32_t kNotCaptured = 0xFFFFFFFF;
  void set_capture_sides(unsigned background, const CaptureSides& sides) { capture_sides_[background & 1] = sides; }
  // Whether background `layer` (tiled) has a pixel in x0..x1, y0..y1 of the
  // screen (not including x1 and y1), with the registers as they are now.
  bool has_pixels(unsigned layer, int x0, int y0, int x1, int y1);
  bool sides() const { return sides_; }
  // Of each line, the kSideColumns left of the screen then those right of
  // it (kHeight * 2 * kSideColumns): the colours mixed, with the marks
  // (before the display mode and the master brightness, as mixed_line());
  // with the master brightness; and the top layer of each (Dot::layer).
  const std::vector<std::uint32_t>& side_mixed() const { return side_mixed_; }
  const std::vector<std::uint32_t>& side_shown() const { return side_shown_; }
  const std::vector<std::uint8_t>& side_layers() const { return side_layers_; }
  // Widescreen, or set_keep_layers(): the top layer of each pixel of the
  // screen (kWidth * kHeight, Dot::layer), for where a kept capture can go
  // on past its bitmap's edges (Display::put_in) or is drawn anew
  // (Display::capture_at_sides); empty without either.
  const std::vector<std::uint8_t>& layers() const { return layers_; }
  // Main memory, for the sides: a background that the game fills from a
  // wider picture there as it scrolls (a battle's backdrop, 512 across)
  // shows that picture at the sides, not a copy of the screen. Null: none.
  void set_main_memory(const std::uint8_t* memory, std::size_t size) {
    main_memory_ = memory;
    main_size_ = size;
  }

  // The screen as shown: kWidth * kHeight colours of six bits a part.
  const std::vector<std::uint32_t>& screen() const { return screen_; }
  // The line last drawn before the display mode and the master brightness:
  // what the display capture takes.
  const std::array<std::uint32_t, kWidth>& mixed_line() const { return mixed_; }
  // The marks of the line last drawn (see set_hardware_3d), or null if it
  // has none.
  const std::array<std::uint32_t, kWidth>* line_marks() const { return marked_ ? &marks_ : nullptr; }
  // The screen as shown, before the master brightness.
  const std::vector<std::uint32_t>& unlit_screen() const { return unlit_; }

  std::uint32_t control() const { return control_; }
  // What was asked for that is not carried out, with how many lines.
  const std::map<std::string, std::uint64_t>& notes() const { return notes_; }

 private:
  // One layer's pixel.
  struct Dot {
    std::uint32_t colour = 0;   // Six bits a part.
    std::int8_t priority = 4;   // A sprite's is one less than written: it is above a background of the same.
    std::uint8_t layer = 5;     // 0 to 3 a background, 4 sprites, 5 the backdrop.
    bool from_3d = false;
    std::uint8_t alpha = 0;     // Of a 3D pixel: six bits.
    bool translucent = false;   // A sprite that asks to be blended.
  };

  std::uint32_t read(std::uint32_t address, unsigned size) const { return video_.peek(address, size); }
  // A colour of the standard palettes, six bits a part: 0 to 255 the
  // backgrounds', 256 to 511 the sprites'.
  std::uint32_t colour_of(unsigned index) const;
  unsigned shown_inside(int x) const;             // The six bits of whichever window `x` is in.
  // The layers of a line into top_ and below_ (and marks_), blended, from
  // column origin_ on, columns_ of them; `side`: a side's (see set_sides).
  void draw_layers(int line, bool side);
  // Pixel `x` (of the screen; any) of tiled background `background` on
  // `line`: false where it has none.
  bool tile_pixel(unsigned background, int line, int x, std::uint32_t& colour);
  // Where matrix background `n` starts (one step before the first pixel)
  // for the columns being drawn, and its step across (at a side, past the
  // screen's edge: see set_sides).
  void matrix_start(unsigned n, std::int32_t& at_x, std::int32_t& at_y, std::int32_t& step_x,
                    std::int32_t& step_y) const;
  // The wider picture that matrix background `n` (tiles, 256 across, that
  // repeat) is filled from (see set_main_memory): a picture of
  // kStreamedWidth by kStreamedHeight, a byte a pixel, whose columns of 8
  // the game puts in as columns of 16 tiles (column c's tiles 16c to
  // 16c + 15, top down), 32 of them in a ring, so that the background's x
  // (not repeated) is the picture's, modulo its width; at any scale (a
  // battle's camera moves in), but not turned. Whether there is one
  // (checked against the screen once a frame; looked for when it fails).
  bool streamed_source(unsigned n);
  // Background `n` drawn on this line, as the mode has it (not the 3D
  // layer). At a side, under find_side_covers()'s rule.
  void draw_background(unsigned n, int line);
  // Whether background `n` is a picture fixed to the screen: tiles 256
  // across not scrolled across, or 256 across through a matrix that neither
  // turns it nor makes it larger across, repeated, with its left edge at
  // the screen's. Past the screen's edge such a one starts again (a text box,
  // a menu's picture), which the DS never shows.
  bool fixed_at_sides(unsigned n);
  // Widescreen, for each side of `line`: of side_backgrounds(), the one
  // nearest the top with a pixel at the screen's edge (side_cover_, -1 if
  // none or it is not fixed). Where it is fixed to the screen
  // (fixed_at_sides()) and does not go on plain (plain_beyond()), it covers
  // all under it on the DS: at the side neither it (not its edge pixels
  // drawn out, not its picture again) nor any under it goes on, and the
  // backdrop shows. Else the layers go on as they are.
  void find_side_covers(int line);
  int side_cover_[2] = {-1, -1};
  // Widescreen: of the backgrounds shown that are fixed to the screen
  // (fixed_at_sides()), those that go on at a side all the same on `line`,
  // a bit each (kPlainLeft << n, kPlainRight << n): where the columns its
  // picture shows past the screen's edge as it starts again (the
  // kSideColumns at its other edge) are all see-through, as its pixel at
  // the screen's edge beside them is, or all solid and of that pixel's
  // colour, give or take kPlainSlack a part. A wider DS would show those
  // columns there too, and they go on from the edge without a seam: a
  // plain margin, or a picture of one colour across (the status screen's
  // gradient, which goes down the screen, with a faint glow in the
  // middle). They are the picture's own pixels, not an edge pixel drawn
  // out; a picture with more at its edges (a text box, a frame) has
  // nothing there.
  unsigned plain_beyond(int line);
  // Two steps of the DS's five bits a part (six bits here).
  static constexpr std::uint32_t kPlainSlack = 4;
  // Background `n`'s pixel at column x (0 to 255) of the picture fixed to
  // the screen, on this line: false where it is see-through.
  bool fixed_pixel(unsigned n, int line, int x, std::uint32_t& colour);
  unsigned plain_ = 0;  // plain_beyond() of the line being drawn.
  // Background `n` goes on plain at the side being drawn.
  bool plain_here(unsigned n) const { return ((plain_ >> n) & (origin_ < 0 ? kPlainLeft : kPlainRight)) != 0; }
  static constexpr int kStreamedWidth = 512, kStreamedHeight = 128;
  // At most this many frames from one search for it to the next.
  static constexpr unsigned kSearchWait = 60;
  void place(unsigned background, int x, std::uint32_t colour, bool from_3d = false, std::uint8_t alpha = 0);
  void draw_sprites(int line, bool window_pass);
  void draw_3d(int line);
  void mark_3d();
  void draw_tiles(unsigned background, int line);
  void draw_matrix_tiles(unsigned background, int line);
  void draw_extended(unsigned background, int line);
  void draw_large(unsigned background, int line);
  void blend(int line);

  const Which which_;
  const VideoMemory& video_;
  const std::uint8_t* const palette_;
  const std::uint8_t* const sprites_;
  const std::vector<std::uint32_t>* picture_3d_ = nullptr;
  bool hardware_3d_ = false;
  Scroll3D scroll_3d_{};
  // scroll_3d_ for `line` (0 to 191), from the registers as they are now.
  void keep_scroll_3d(int line);
  bool marked_ = false;                       // The line has marks.
  std::array<std::uint32_t, 256> marks_{};
  const std::uint32_t vram_;  // Where this engine's backgrounds are in video memory.

  std::uint32_t control_ = 0;
  std::array<std::uint16_t, 4> background_control_{}, scroll_x_{}, scroll_y_{};
  // For backgrounds 2 and 3: the matrix, the reference point as written and
  // as it stands on the current line.
  std::array<std::int16_t, 2> pa_{}, pb_{}, pc_{}, pd_{};
  std::array<std::int32_t, 2> reference_x_{}, reference_y_{}, line_x_{}, line_y_{};
  // The windows: left and right edge (in order), whether the inside is the
  // outside (edges written the other way round), top and bottom edge, and
  // whether the current line is between them.
  std::array<std::uint8_t, 2> window_x1_{}, window_x2_{}, window_y1_{}, window_y2_{};
  std::array<bool, 2> window_flipped_{}, window_on_line_{};
  std::uint16_t window_inside_ = 0, window_outside_ = 0, mosaic_ = 0;
  std::uint16_t blend_control_ = 0, blend_alpha_ = 0, master_brightness_ = 0;
  std::uint8_t blend_brightness_ = 0;

  std::array<std::array<BitmapLine, kHeight>, 2> bitmap_lines_{};  // Of backgrounds 2 and 3.
  // The columns being drawn: from origin_ (of the screen), columns_ of them
  // (into top_ and the rest from their start).
  int origin_ = 0, columns_ = kWidth;
  const HudPlan* hud_ = nullptr;
  std::array<CaptureSides, 2> capture_sides_{};  // Of backgrounds 2 and 3.
  // draw_tiles() where the HUD moves an area of the background on the line.
  void draw_tiles_moved(unsigned background, int line);
  bool sides_ = false;
  bool keep_layers_ = false;
  std::vector<std::uint32_t> side_mixed_, side_shown_;
  std::vector<std::uint8_t> side_layers_;
  std::vector<std::uint8_t> layers_;
  const std::uint8_t* main_memory_ = nullptr;
  std::size_t main_size_ = 0;
  unsigned frames_ = 0;  // Frames begun, for streamed_.
  struct Streamed {
    bool found = false;
    bool known = false;         // It was found before, at `base`.
    std::size_t base = 0;       // In main memory, its top left pixel.
    unsigned checked = 0;       // The frame it was checked on (frames count from 1).
    unsigned next_search = 0;   // The frame it may be looked for again,
    unsigned wait = 0;          // and how many frames after the last search that was.
  };
  std::array<Streamed, 2> streamed_{};
  std::array<Dot, kWidth> top_{}, below_{};
  std::array<bool, kWidth> sprite_window_{};
  std::array<std::uint32_t, kWidth> mixed_{};
  std::vector<std::uint32_t> screen_;
  std::vector<std::uint32_t> unlit_;
  std::map<std::string, std::uint64_t> notes_;
};

}  // namespace bd::nds
