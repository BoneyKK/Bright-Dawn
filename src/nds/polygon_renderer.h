// The back half of the DS's 3D hardware: drawing the polygons of a frame.
//
// The front half (geometry_engine) hands over a frame: polygons with their
// corners placed on the screen. This draws them, 256 by 192 pixels, a line
// at a time, as the hardware does:
// - Each line starts as the clear colour and clear depth.
// - A polygon covers, on a line, the span between its left and its right
//   edge. What a pixel gets (depth, colour, texture coordinates) is taken
//   between the corners in proportion, with perspective: along the two edges
//   first, then across the span.
// - A pixel is drawn where it is nearer than what is there (or as near, for
//   polygons that ask for that). The depth is z, or w if the frame asks.
// - Its colour is the vertex colour, mixed with a texel where the polygon
//   has a texture: modulated, as a decal, or with the toon table (as a
//   replacement or as a highlight). All seven texture formats are read, from
//   the banks of video memory handed to the 3D engine.
// - Opaque polygons are drawn first, then translucent ones, blended over
//   what is there. A translucent pixel is not drawn over one of the same
//   polygon number.
// - Shadow polygons: a mask (polygon number 0) marks where it is hidden
//   behind what is drawn, and the shadow is drawn only there.
// - Polygons with alpha 0 are drawn as outlines.
// - When a line is done: edge marking (outlines between polygons of
//   different numbers), fog by depth, and anti-aliasing of polygon edges
//   against what is behind them.
//
// The registers are GBATEK's; the arithmetic is NooDS's renderer, followed
// step by step, with two additions from GBATEK that NooDS leaves out: the
// switch that turns textures off, and the alpha test.
//
// What is not here:
// - Sorting of translucent polygons. They are drawn in the order sent,
//   whatever the frame asked for.
// - The rear plane as a picture (a bitmap behind everything) and the hiding
//   of far polygons that cover a single dot. A frame that asks for the
//   first is noted.
// - Time. A frame is drawn whole when asked. The hardware draws line by
//   line, ahead of the display, and tells a program when it falls behind;
//   that never happens here.
// - Other resolutions than the hardware's. For those, build_scene hands the
//   frame to the graphics hardware instead (nds/hardware_scene.h).
//
// One choice that is not the hardware's: textures may be smoothed
// (TextureFilter::Bilinear), each pixel then mixed from the four texels
// nearest to it, where the DS takes the one it falls on, or from three of
// them, as the N64 does (TextureFilter::ThreePoint); never from texels past
// a side of the polygon that no other polygon goes on from (a seam,
// nds/texture_filter.h). That is for the
// 3D scenes only: polygons drawn without perspective (a game's HUD and
// menus, see GeometryEngine::Polygon::flat) are always drawn texel for
// texel. Textures whose texels are either there or not (all but the two
// formats with an alpha of their own) stay so, keeping their outlines
// sharp: a pixel is drawn where at least half of what it is mixed from is
// there, mixed from what is.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/workers.h"
#include "nds/arm9_io.h"
#include "nds/fine_textures.h"
#include "nds/geometry_engine.h"
#include "nds/hardware_scene.h"
#include "nds/polygon_outline.h"
#include "nds/video_memory.h"

namespace bd::nds {

class PolygonRenderer {
 public:
  static constexpr int kWidth = 256, kHeight = 192;

  static constexpr std::uint32_t kControl = 0x04000060;         // 16 bits, readable.
  static constexpr std::uint32_t kEdgeColours = 0x04000330;     // Eight of 16 bits.
  static constexpr std::uint32_t kAlphaTestReference = 0x04000340;
  static constexpr std::uint32_t kClearColour = 0x04000350;     // 32 bits.
  static constexpr std::uint32_t kClearDepth = 0x04000354;      // 16 bits.
  static constexpr std::uint32_t kClearImageOffset = 0x04000356;
  static constexpr std::uint32_t kFogColour = 0x04000358;       // 32 bits.
  static constexpr std::uint32_t kFogOffset = 0x0400035C;       // 16 bits.
  static constexpr std::uint32_t kFogTable = 0x04000360;        // 32 bytes.
  static constexpr std::uint32_t kToonTable = 0x04000380;       // 32 of 16 bits.

  // Bits of the control register.
  static constexpr std::uint32_t kTextures = 1u << 0;
  static constexpr std::uint32_t kHighlight = 1u << 1;      // The toon table is added rather than used instead.
  static constexpr std::uint32_t kAlphaTest = 1u << 2;
  static constexpr std::uint32_t kAlphaBlending = 1u << 3;
  static constexpr std::uint32_t kAntiAliasing = 1u << 4;
  static constexpr std::uint32_t kEdgeMarking = 1u << 5;
  static constexpr std::uint32_t kFogAlphaOnly = 1u << 6;
  static constexpr std::uint32_t kFog = 1u << 7;
  static constexpr unsigned kFogShift = 8;                  // Four bits.
  static constexpr std::uint32_t kLinesUnderflow = 1u << 12;  // Write a one to clear. Never set here.
  static constexpr std::uint32_t kRamOverflow = 1u << 13;     // Write a one to clear.
  static constexpr std::uint32_t kRearBitmap = 1u << 14;

  // A drawn pixel: six bits each of red, green, blue and alpha, red lowest.
  // Alpha 0 is a pixel nothing was drawn on (unless the clear colour has an
  // alpha of its own).
  using Image = std::vector<std::uint32_t>;  // kWidth * kHeight, line after line.

  enum class TextureFilter {
    Nearest,   // The texel a pixel falls on, as on the DS. The default.
    Bilinear,  // Mixed from the four nearest texels, in 3D scenes.
    ThreePoint,  // Mixed from three of them, as the N64 does, in 3D scenes.
  };
  using EdgeMarking = nds::EdgeMarking;

  void attach(Arm9Io& io);

  void set_texture_filter(TextureFilter filter) { texture_filter_ = filter; }
  void set_edge_marking(EdgeMarking marking) { edge_marking_ = marking; }
  EdgeMarking edge_marking() const { return edge_marking_; }
  // How many pixels wide outlines are at `scale` times the DS's
  // resolution; 0 for none.
  static int edge_width(EdgeMarking marking, int scale) {
    return marking == EdgeMarking::Off ? 0 : marking == EdgeMarking::OnePixel ? 1 : std::max(scale, 1);
  }
  // The rule of edge marking, at any resolution (the graphics hardware's
  // shader, shaders/compose.frag, follows it): the pixel at (x, y) of a
  // picture `width` by `height` is an edge if a pixel up to `reach` pixels
  // across or down from it has another polygon number and is further away.
  // Past the picture's edge is the clear plane. `at(x, y)` gives a pixel's
  // polygon number and depth.
  template <typename At>
  static bool is_edge(const At& at, int width, int height, int x, int y, int reach, std::uint8_t clear_number,
                      std::int32_t clear_depth) {
    const auto [number, depth] = at(x, y);
    for (int k = 1; k <= reach; ++k) {
      const int around[4][2] = {{x - k, y}, {x + k, y}, {x, y - k}, {x, y + k}};
      for (const auto& p : around) {
        const bool inside = p[0] >= 0 && p[0] < width && p[1] >= 0 && p[1] < height;
        const auto [other, further] = inside ? at(p[0], p[1]) : std::pair<std::uint8_t, std::int32_t>{clear_number, clear_depth};
        if (other != number && depth < further) return true;
      }
    }
    return false;
  }
  TextureFilter texture_filter() const { return texture_filter_; }
  // For the graphics hardware: places vertices at the geometry engine's
  // sixteenths of a pixel, not at whole pixels. Only worth it when the 3D
  // picture is drawn larger than the DS's; off by default. Polygons drawn
  // without perspective (GeometryEngine::Polygon::flat) stay at whole
  // pixels.
  void set_fine_positions(bool on) { fine_positions_ = on; }
  bool fine_positions() const { return fine_positions_; }

  std::uint32_t control() const { return control_; }
  void write_control(std::uint32_t value, std::uint32_t mask);
  // The front half could not keep a vertex or a polygon: sets the flag a
  // program can read.
  void ram_overflowed() { control_ |= kRamOverflow; }

  // Finer pictures of textures, by mods (nds/fine_textures.h), for the
  // scenes made for the graphics hardware; null for none.
  void set_fine_textures(std::shared_ptr<const FineTextures> textures) {
    if (textures == fine_textures_) return;
    fine_textures_ = std::move(textures);
    decoded_.clear();
    decoded_bytes_ = 0;
  }

  // Draws a frame. Textures are read from `video` as it is now.
  const Image& draw(const GeometryEngine::Frame& frame, const VideoMemory& video);
  const Image& image() const { return image_; }
  // Makes the frame ready for the graphics hardware instead of drawing it.
  // Textures are read from `video` as it is now, and decoded only when their
  // contents were not seen before.
  // `wide`: `frame` is the geometry engine's wide frame (HardwareScene::wide).
  const HardwareScene& build_scene(const GeometryEngine::Frame& frame, const VideoMemory& video, bool wide = false) {
    return build_into(scene_, frame, video, wide);
  }
  // The same into `into`, for a scene drawn between two of the game's
  // (Display::scene_between): scene() and the frame log stay as they are.
  // Its serial is its own, never one of scene()'s.
  const HardwareScene& build_between(HardwareScene& into, const GeometryEngine::Frame& frame, const VideoMemory& video,
                                     bool wide = false) {
    return build_into(into, frame, video, wide);
  }
  // Called with each texture build_scene() decodes, the first time its
  // contents are seen (and again if it was let go of): its size and its
  // texels (red in the low byte, then green, blue, alpha), for the asset
  // dump. While it is set, the display makes a scene of every frame drawn
  // by the processor too, for its textures (nds/display.cpp).
  std::function<void(int width, int height, const std::vector<std::uint32_t>& rgba)> on_new_texture;
  // Called with each texture of a scene build_scene() makes (not
  // build_between()): its format (1 to 7), where it is in texture memory
  // and the texture, to mark it where it is a display capture
  // (HardwareScene::Texture::capture; nds/display.cpp).
  std::function<void(unsigned format, std::uint32_t address, HardwareScene::Texture& texture)> find_capture;
  const HardwareScene& scene() const { return scene_; }
  // How many threads draw() splits the lines between (the Worker threads
  // setting): 1, the calling thread alone. The picture is the same with any.
  void set_threads(unsigned threads) {
    threads = std::max(threads, 1u);
    if (threads == threads_) return;
    threads_ = threads;
    workers_.reset();
  }
  unsigned threads() const { return threads_; }
  // The registers and settings a scene is made with, to make scenes
  // between the game's on another thread with another renderer
  // (app/frame_packet.h): the same registers give the same scene.
  struct Registers {
    TextureFilter texture_filter = TextureFilter::Nearest;
    EdgeMarking edge_marking = EdgeMarking::OriginalThickness;
    bool fine_positions = false;
    std::uint32_t control = 0;
    std::array<std::uint16_t, 8> edge_colours{};
    std::uint32_t alpha_reference = 0;
    std::uint32_t clear_colour = 0, clear_depth = 0, clear_image_offset = 0;
    std::uint32_t fog_colour = 0, fog_offset = 0;
    std::array<std::uint8_t, 32> fog_table{};
    std::array<std::uint16_t, 32> toon_table{};
    std::shared_ptr<const FineTextures> fine_textures;
  };
  Registers registers() const {
    return {texture_filter_, edge_marking_,  fine_positions_, control_,     edge_colours_, alpha_reference_, clear_colour_,
            clear_depth_,    clear_image_offset_, fog_colour_, fog_offset_, fog_table_,    toon_table_,
            fine_textures_};
  }
  void set_registers(const Registers& r) {
    texture_filter_ = r.texture_filter;
    edge_marking_ = r.edge_marking;
    fine_positions_ = r.fine_positions;
    control_ = r.control;
    edge_colours_ = r.edge_colours;
    alpha_reference_ = r.alpha_reference;
    clear_colour_ = r.clear_colour;
    clear_depth_ = r.clear_depth;
    clear_image_offset_ = r.clear_image_offset;
    fog_colour_ = r.fog_colour;
    fog_offset_ = r.fog_offset;
    fog_table_ = r.fog_table;
    toon_table_ = r.toon_table;
    set_fine_textures(r.fine_textures);
  }
  // A renderer that only makes scenes between (build_between) keeps every
  // texture it decodes: this lets them go once many are kept.
  void forget_textures_if_many() {
    if (decoded_bytes_ <= (std::size_t{64} << 20)) return;
    decoded_.clear();
    decoded_bytes_ = 0;
  }

  // State, for tests and reports.
  std::uint32_t clear_colour() const { return clear_colour_; }
  std::uint32_t clear_depth() const { return clear_depth_; }
  std::uint32_t fog_colour() const { return fog_colour_; }
  std::uint32_t fog_offset() const { return fog_offset_; }
  std::uint32_t alpha_test_reference() const { return alpha_reference_; }
  // What a frame asked for that is not carried out, with how many frames.
  const std::map<std::string, std::uint64_t>& notes() const { return notes_; }

  // What a frame's 3D picture (or scene) was made from: its polygons, the
  // registers, and the memory textures are read from, as they were then.
  // Kept for each frame drawn or made a scene of while asked, for a dump of
  // one (nds/scene_dump.h): it holds the game's textures, so it is for
  // finding faults on the player's computer, never for the repository.
  struct Inputs {
    GeometryEngine::Frame frame;
    std::uint32_t control = 0, alpha_reference = 0, clear_colour = 0, clear_depth = 0, clear_image_offset = 0;
    std::uint32_t fog_colour = 0, fog_offset = 0;
    std::array<std::uint16_t, 8> edge_colours{};
    std::array<std::uint8_t, 32> fog_table{};
    std::array<std::uint16_t, 32> toon_table{};
    // VideoMemory::texture() and texture_palette() for every address: -1
    // where no bank is.
    std::vector<std::int16_t> textures, palettes;
  };
  void keep_inputs(bool on) { keep_inputs_ = on; }
  // Empty frame and memory until a frame is kept.
  const Inputs& kept_inputs() const { return inputs_; }

 private:
  // What is known of a pixel while a frame is drawn.
  struct Pixel {
    std::uint32_t colour = 0;
    std::int32_t depth = 0;
    std::uint8_t opaque_number = 0;       // The polygon number of the opaque pixel,
    std::uint8_t translucent_number = 0;  // and of the last translucent one drawn over it.
    bool translucent = false;
    bool fog = false;
    bool edge = false;
    std::uint8_t edge_alpha = 0x3F;       // How much of the pixel an edge covers, for anti-aliasing.
  };
  // A polygon with what the drawing needs worked out once a frame.
  struct Shape {
    const GeometryEngine::Polygon* polygon = nullptr;
    int top = 0, bottom = 0;       // Lines it is on: from top, before bottom.
    int w_shift = 0;               // Makes its largest w fit in 16 bits.
    std::uint8_t alpha = 0;        // Six bits.
    std::uint8_t mode = 0, number = 0;
    bool fog = false, depth_equal = false, new_depth = false;
    // The texture.
    unsigned format = 0;
    std::uint32_t texture_address = 0, palette_address = 0;
    int size_s = 0, size_t_ = 0;
    bool repeat_s = false, repeat_t = false, flip_s = false, flip_t = false, transparent_0 = false;
    bool smooth = false;           // Its texels mixed (TextureFilter::Bilinear or ThreePoint).
    bool three_point = false;      // Three of them (ThreePoint).
    std::uint32_t seam_first = 0, seam_count = 0;  // Its seams in seams_ (texture_filter::find_seams).
  };

  void make_shapes(const GeometryEngine::Frame& frame);
  // The index in scene_.textures of a shape's texture, decoded if new.
  std::uint32_t scene_texture(const Shape& shape);
  void draw_line(int line);
  void draw_polygon(int line, const Shape& shape);
  void finish_line(int line);
  std::uint32_t texel(const Shape& shape, int s, int t) const;
  // The four texels around a point given in sixteenths of a texel, mixed
  // (or three of them), leaving out those past the shape's seams.
  std::uint32_t smoothed_texel(const Shape& shape, int s16, int t16) const;
  Pixel& at(int layer, int line, int x) { return layers_[layer][static_cast<std::size_t>(line * kWidth + x)]; }

  TextureFilter texture_filter_ = TextureFilter::Nearest;
  EdgeMarking edge_marking_ = EdgeMarking::OriginalThickness;
  bool fine_positions_ = false;
  std::uint32_t control_ = 0;
  std::array<std::uint16_t, 8> edge_colours_{};
  std::uint32_t alpha_reference_ = 0;
  std::uint32_t clear_colour_ = 0, clear_depth_ = 0, clear_image_offset_ = 0;
  std::uint32_t fog_colour_ = 0, fog_offset_ = 0;
  std::array<std::uint8_t, 32> fog_table_{};
  std::array<std::uint16_t, 32> toon_table_{};

  // While drawing.
  const GeometryEngine::Frame* frame_ = nullptr;
  const VideoMemory* video_ = nullptr;
  bool w_buffer_ = false;
  std::vector<Shape> shapes_;
  std::vector<HardwareScene::Seam> seams_;  // Of the smoothed shapes.
  // Two layers: what is in front, and at the edges of polygons what is
  // behind, for anti-aliasing.
  std::array<std::vector<Pixel>, 2> layers_;
  std::vector<std::uint8_t> stencil_;
  std::array<bool, kHeight> stencil_cleared_{};
  Image image_;
  std::map<std::string, std::uint64_t> notes_;
  bool keep_inputs_ = false;
  Inputs inputs_;
  void keep(const GeometryEngine::Frame& frame, const VideoMemory& video);
  // The lines are drawn at once on several threads: each line's drawing
  // writes only that line, and reads only what no line's drawing changes
  // (finish_line reads the lines next to its own, so all are drawn first).
  std::unique_ptr<core::Workers> workers_;
  unsigned threads_ = core::Workers::default_threads() + 1;

  // For the graphics hardware: the last scene, and the textures decoded so
  // far by their contents, each with the scene that last used it.
  struct Decoded {
    std::shared_ptr<const std::vector<std::uint32_t>> pixels;
    int width = 0, height = 0;
    std::uint64_t last_used = 0;
    bool whole = false;  // HardwareScene::Texture::whole.
    std::shared_ptr<const HardwareScene::Fine> fine;
  };
  const HardwareScene& build_into(HardwareScene& scene, const GeometryEngine::Frame& frame, const VideoMemory& video,
                                  bool wide);
  HardwareScene scene_;
  HardwareScene* building_ = &scene_;  // The scene build_into() makes.
  std::uint64_t between_serials_ = 0;
  std::unordered_map<std::uint64_t, Decoded> decoded_;
  std::size_t decoded_bytes_ = 0;
  std::shared_ptr<const FineTextures> fine_textures_;
  std::unordered_map<std::uint64_t, std::uint32_t> scene_textures_;  // This scene's, by texture and palette words.
  // The polygons in the last pair of runs of a translucent polygon of full
  // alpha (its runs from pair_runs_), which more such polygons can join.
  static constexpr std::size_t kMostInPair = 128;
  std::vector<PolygonOutline> pair_;
  std::size_t pair_runs_ = 0;
};

}  // namespace bd::nds
