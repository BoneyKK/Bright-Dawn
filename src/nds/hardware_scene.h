// A frame's 3D scene made ready for the graphics hardware, which draws it
// at any resolution (app/hardware_3d.h). It is made where the program would
// draw the 3D picture itself (PolygonRenderer::build_scene), so the textures
// are read from video memory at the same moment.
//
// Made for speed, not to be exact: the polygons become triangles with a
// depth buffer, and polygons drawn as lines only are left out. The polygons are also
// handed over as the DS draws them (`raster`): at the DS's resolution every
// pixel is drawn from those, so that it comes out as the processor's.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace bd::nds {

// Edge marking (outlines), where a frame asks for it.
enum class EdgeMarking {
  Off,                // Never, even where a frame asks for it.
  OriginalThickness,  // One DS pixel wide, at any resolution. The default.
  OnePixel,           // One pixel of the resolution drawn at.
};

struct HardwareScene {
  // A corner of a triangle, as the graphics hardware reads it (44 bytes).
  struct Vertex {
    float position[4] = {};      // Clip space: x and y from -1 to 1 times w, depth 0 to 1 times w, w.
    float texel[2] = {};         // Texture coordinates, in texels.
    std::uint8_t colour[4] = {};  // Red, green, blue, alpha.
    // 0: the texture's index in `textures` (the drawing side puts the
    // texture's place in its atlas here: x, and y times 65536); 1: its
    // width, and height times 65536; 2: the flags below; 3: the polygon
    // number (0 to 63), with which corner of its triangle this is and which
    // of the triangle's sides are sides of the polygon (kCornerShift,
    // kSidesShift).
    std::uint32_t info[4] = {};
  };
  // info[3]: the corner (0 to 2) from this bit; and from kSidesShift, a bit
  // for each side of the triangle that is a side of its polygon (the first
  // for the side across from corner 0, and so on), not a cut between two
  // triangles of it. A pixel near such a side is on the polygon's edge, as
  // the DS marks the pixels of a polygon's edges for outlines.
  static constexpr std::uint32_t kNumberMask = 63;
  static constexpr std::uint32_t kCornerShift = 8;
  static constexpr std::uint32_t kSidesShift = 10;
  // info[3], for a smoothed or three-point polygon: how many of its sides
  // are seams (from kSeamCountShift, four bits), and the first of them in
  // `seams` (from kSeamFirstShift, up to kMostSeams).
  static constexpr std::uint32_t kSeamCountShift = 13;
  static constexpr std::uint32_t kSeamFirstShift = 17;
  static constexpr std::uint32_t kMostSeams = 1u << 15;
  // Flags (info[2]).
  static constexpr std::uint32_t kModeMask = 3;       // 0 modulated, 1 decal, 2 toon or highlight.
  static constexpr std::uint32_t kTextured = 1u << 2;
  static constexpr std::uint32_t kRepeatS = 1u << 3;
  static constexpr std::uint32_t kRepeatT = 1u << 4;
  static constexpr std::uint32_t kFlipS = 1u << 5;
  static constexpr std::uint32_t kFlipT = 1u << 6;
  static constexpr std::uint32_t kFog = 1u << 7;      // The polygon takes fog.
  // The texture's texels mixed, four at a time (PolygonRenderer::
  // TextureFilter::Bilinear), and whether it has an alpha of its own
  // (formats 1 and 6): those mixed by weight and alpha; others drawn where
  // at least half the weight is there, from what is (as
  // PolygonRenderer::smoothed_texel()).
  static constexpr std::uint32_t kSmooth = 1u << 8;
  static constexpr std::uint32_t kOwnAlpha = 1u << 9;
  // Drawn without perspective (a HUD, a menu): each texel is taken where the
  // DS takes it, at the top left corner of its pixel, not at a point inside
  // it (the last column of a picture that runs right to left in its
  // texture is then the DS's, not the texel past it).
  static constexpr std::uint32_t kFlat = 1u << 10;
  // With kSmooth: three texels mixed, not four (PolygonRenderer::
  // TextureFilter::ThreePoint).
  static constexpr std::uint32_t kThreePoint = 1u << 11;
  // Set by the drawing side (app/hardware_3d.h), not here: from this bit,
  // four bits, 1 plus which of the scene's textures that are a kept
  // display capture (Texture::capture) the texture is; 0 for none.
  static constexpr std::uint32_t kCapturedShift = 12;
  // Set by the drawing side too, for a texture drawn from a finer picture
  // (Texture::fine): in info[1], above the width, from kFinerShift three
  // bits, how many times as fine it is, less 1 (0 for none), and
  // kFinerOwnAlpha, Fine::own_alpha; and in info[2], from kFinePlaceShift,
  // its place in their atlas, x and y in eight bits each, in steps of
  // kFineStep pixels.
  static constexpr std::uint32_t kFinerShift = 12;
  static constexpr std::uint32_t kFinerOwnAlpha = 1u << 15;
  static constexpr std::uint32_t kFinePlaceShift = 16;
  static constexpr std::uint32_t kFineStep = 16;

  // A side of a smoothed polygon that no other polygon goes on from (a seam,
  // PolygonRenderer::find_seams), in its texture: the texels wholly on its
  // outer side are not the polygon's, and are left out of its mixed texels.
  // A texel (s, t) is the polygon's where
  //   nx * (16 s + 8 - s0) + ny * (16 t + 8 - t0) + 8 (|nx| + |ny|) > 0
  // for each of its seams: (s0, t0) is a corner of the side, in sixteenths
  // of a texel, and (nx, ny) points into the polygon, small enough that the
  // sum fits in 32 bits (each part of the difference is taken within
  // +-kSeamReach).
  struct Seam {
    std::int32_t nx = 0, ny = 0, s0 = 0, t0 = 0;
  };
  static constexpr std::int32_t kSeamReach = 1 << 16;
  static constexpr std::int32_t kSeamLargest = (1 << 13) - 1;
  std::vector<Seam> seams;

  // How a run of triangles is drawn.
  enum class Kind : std::uint8_t {
    Opaque,        // Over what is behind; keeps its depth.
    Translucent,   // Blended by its alpha; keeps its depth.
    Overlay,       // Blended by its alpha; leaves the depth as it was.
    // The pixels of full alpha of a translucent polygon, drawn as opaque ones
    // (as the DS draws them), before its other pixels are drawn as
    // Translucent or Overlay by the next run, of the same triangles. The
    // two runs can hold several such polygons that share no pixel
    // (nds/polygon_outline.h).
    Solid,
    // Shadow polygons, as the DS draws them, with a mark for each pixel (a
    // stencil buffer). Only Shadow draws a colour; none keeps its depth.
    ShadowClear,   // One triangle over the whole picture: no pixel is marked.
    ShadowMask,    // Marks the pixels where it is not nearer than what is there.
    ShadowGuard,   // A shadow's own triangles: unmarks the pixels of opaque polygons of its number.
    Shadow,        // Blended by its alpha where marked and nearer than what is there.
  };
  struct Run {
    std::uint32_t first = 0, count = 0;  // Vertices.
    Kind kind = Kind::Opaque;
    // Drawn where it is nearer than what is there, or also where as near.
    bool depth_equal = false;
    // Its polygon number (0 to 63). Each pixel keeps the number of the last
    // polygon drawn on it, and whether that one is translucent: a
    // translucent run is not drawn over translucent pixels of its number.
    std::uint8_t number = 0;
    // Opaque, and nothing of its polygons is left out: no texel of their
    // textures is see-through. The graphics hardware can then settle each
    // pixel's depth before its colour is worked out.
    bool whole = false;
  };

  // A mod's finer picture of a texture (nds/fine_textures.h).
  struct Fine {
    int factor = 1;  // This many times the texture's width and height.
    std::shared_ptr<const std::vector<std::uint32_t>> pixels;
    bool whole = false;      // Every pixel is of full alpha.
    // The texture has an alpha of its own (formats 1 and 6); others are
    // drawn or not, and so is each pixel of this: alpha 0 or 255.
    bool own_alpha = false;
  };

  // A texture as red, green, blue and alpha bytes, row after row. The key
  // names its contents: the same key is the same picture.
  struct Texture {
    std::uint64_t key = 0;
    int width = 0, height = 0;
    std::shared_ptr<const std::vector<std::uint32_t>> pixels;
    bool whole = false;  // Every texel is of full alpha (and every pixel of `fine`).
    // Where its texels are a display capture the graphics hardware keeps
    // (marked by nds::Display, as the game reads a capture back as a
    // texture): the capture's number, 0 for none; the pixel of its bank
    // (256 by 256, as CaptureRecipe lays a bank out) that texel (0, 0) is
    // in; and how many of its texels, from the first, row after row, are
    // the capture's, as it is still in video memory. The graphics hardware
    // can then read those from the capture at its own resolution.
    std::uint64_t capture = 0;
    std::uint32_t capture_start = 0, captured = 0;
    // Shown in its place above the DS's resolution, if there is one (and it
    // is no kept capture).
    std::shared_ptr<const Fine> fine;
  };

  std::uint64_t serial = 0;  // One more for each scene made.
  // Made from the geometry engine's wide frame (GeometryEngine::set_wide):
  // x of the DS's screen still runs from -w to w, and polygons drawn with
  // perspective reach on to -4/3 w and 4/3 w. The graphics hardware draws it
  // a third wider than the DS's screen, the DS's screen in the middle.
  bool wide = false;
  std::vector<Vertex> vertices;
  std::vector<Run> runs;
  std::vector<Texture> textures;

  // What is behind every polygon: the clear colour (0 to 1 each, with its
  // alpha) at the clear depth (0 to 1).
  std::array<float, 4> clear_colour{};
  float clear_depth = 1;
  // Depths are w, not z: the DS then takes w across a polygon with
  // perspective (as 1 / w goes in proportion across the screen), where z
  // goes in proportion itself.
  bool depth_is_w = false;
  // The toon table: red, green, blue, 0 to 1, for each of 32 shades.
  std::array<std::array<float, 4>, 32> toon{};
  bool highlight = false;    // The table is added rather than used instead.
  // Pixels whose alpha is under this are not drawn (0 to 1).
  float alpha_threshold = 0;
  // Edge marking, as the DS does it: a pixel at the edge of an opaque
  // polygon next to one of another polygon number that is further away
  // (past the screen's edge, the clear plane, with clear_number) takes the
  // colour of its number's group (number / 8), each 0 to 1. One DS pixel
  // wide, or one pixel of the resolution drawn at with edge_one_pixel.
  // With anti-aliasing, an edge pixel is half its colour and half what is
  // behind it, and the edges of polygons are mixed with what is behind them
  // by how much of the pixel they cover. At the DS's resolution both are
  // drawn from `raster`. Above it, outlines are drawn solid from the
  // triangles' own pixels (their polygon numbers and depths), and
  // anti-aliasing is left out.
  bool edge_marking = false;
  bool edge_one_pixel = false;
  bool anti_aliasing = false;
  std::uint8_t clear_number = 0;
  std::array<std::array<float, 4>, 8> edge_colours{};
  // Fog, as the DS does it: a pixel whose polygons all take fog (the clear
  // plane's with clear_fog) is mixed with fog_colour (0 to 1 each, with its
  // alpha) by a density of its depth (24 bits) / 0x200 - fog_offset: the
  // 32 entries of fog_table (0 to 127, 127 counting as 128) are
  // fog_step apart (0x400 >> the shift), the first at one step, with the
  // values between them in proportion. Only the alpha with fog_alpha_only.
  bool fog = false;
  bool fog_alpha_only = false;
  bool clear_fog = false;
  std::array<float, 4> fog_colour{};
  std::uint32_t fog_offset = 0, fog_step = 0;
  std::array<std::uint8_t, 32> fog_table{};

  // The polygons as the DS draws them, with what the drawing needs as the
  // DS has it, for the graphics hardware's own rasterizer
  // (app/shaders/raster.comp), which draws them as the processor does
  // (nds::PolygonRenderer), at any resolution: two layers a pixel, the
  // DS's spans, its edges and how much of a pixel they cover. It is used at
  // the DS's resolution, where every pixel of the scene is taken from it.
  struct Raster {
    // A corner (24 bytes, as the shader reads it).
    struct Corner {
      std::int32_t x = 0, y = 0;   // In sixteenths of a DS pixel.
      std::uint32_t z = 0;         // The depth, as the geometry engine gives it.
      std::int32_t w = 0;
      std::uint32_t st = 0;        // The texture coordinates, s, and t times 65536 (16 bits each).
      std::uint32_t colour = 0;    // Six bits each of red, green and blue.
    };
    // A polygon (32 bytes), its corners in `corners` around it from `first`.
    struct Polygon {
      std::uint32_t first = 0;
      std::uint32_t size = 0;        // 3 to 10.
      std::uint32_t attributes = 0;  // The polygon attribute word.
      std::uint32_t texture = 0;     // The texture parameter word.
      // With kTextured: the texture's index in `textures` (the drawing side
      // puts its place in the atlas here: x, and y times 65536).
      std::uint32_t texture_index = 0;
      std::uint32_t flags = 0;
      std::int32_t w_shift = 0;      // Makes its largest w fit in 16 bits (right; left if negative).
      // Its top and bottom corner's y, in sixteenths of a pixel: top, and
      // bottom times 65536.
      std::uint32_t lines = 0;
    };
    static constexpr std::uint32_t kClockwise = 1;
    static constexpr std::uint32_t kTextured = 2;
    static constexpr std::uint32_t kSmooth = 4;    // As HardwareScene::kSmooth.
    static constexpr std::uint32_t kOwnAlpha = 8;  // As HardwareScene::kOwnAlpha.
    static constexpr std::uint32_t kThreePoint = 16;  // As HardwareScene::kThreePoint.
    // Its seams in `seams`: how many (four bits), and the first.
    static constexpr std::uint32_t kSeamCountShift = 8;
    static constexpr std::uint32_t kSeamFirstShift = 12;

    // In the order drawn: the opaque polygons, then the translucent ones.
    std::vector<Corner> corners;
    std::vector<Polygon> polygons;
    std::uint32_t control = 0;          // The DS's 3D control register.
    std::uint32_t alpha_reference = 0;  // For the alpha test, five bits.
    bool depth_is_w = false;
    // The clear plane as a pixel: six bits each of red, green, blue and
    // alpha; its depth (24 bits); whether it is translucent and takes fog.
    std::uint32_t clear_colour = 0, clear_depth = 0;
    bool clear_translucent = false;
    // Six bits each: the toon table (red, green, blue), the edge colours
    // (with alpha 63) and the fog colour (with its alpha).
    std::array<std::uint32_t, 32> toon{};
    std::array<std::uint32_t, 8> edge_colours{};
    std::uint32_t fog_colour = 0;
  };
  Raster raster;
};

// Where a screen (or a capture's first source) shows a display capture kept
// by the graphics hardware, line by line: as a background bitmap does,
// through its matrix. For a point (x, line + f) of the DS's screen, f from
// 0 to 1 within the line, the place in the bitmap, in 1/256ths of a pixel,
// is (x0 + pa * x + pb * f, y0 + pc * x + pd * f); the bitmap is 256 pixels
// across, from row `row` of the bank, `rows` down, and repeats if
// `repeated`. A screen that shows the bank as it is (display mode 2) has
// x0 = 0, y0 = 256 * line, pa = pd = 256 and pb = pc = 0.
struct CaptureLines {
  struct Line {
    bool on = false;
    bool repeated = false;
    std::int32_t x0 = 0, y0 = 0;
    std::int16_t pa = 256, pb = 0, pc = 0, pd = 256;
    std::uint16_t row = 0, rows = 256;
  };
  std::array<Line, 192> lines{};
  // Widescreen: put in only at the sides of the screen, where the side
  // pixels are marked; the screen's 256 columns show video memory as it is
  // (a capture the game changed since, as a menu blurs the field under it).
  bool sides_only = false;
  // Modern: the screen's 256 columns too, where marked: the capture at its
  // own resolution, changed as at the sides (Display::capture_at_sides).
  bool middle = false;
  // And blurred there as the game blurred it: a box this many DS pixels
  // each way from each pixel (0 for none).
  std::uint8_t blur = 0;
  // And this added to each part, in sixty-fourths: red, green, blue.
  std::array<std::int8_t, 3> offset{};
};

// How the graphics hardware makes a display capture (nds::Display), as the
// DS does, at its own resolution: what is taken, and where it goes in its
// bank of video memory. A bank is kept as 256 by 256 pixels, as the main
// engine's display mode 2 shows one: pixel n of the bank at (n % 256,
// n / 256).
struct CaptureRecipe {
  unsigned source = 0;   // 0 the first source, 1 the second, 2 the two blended.
  bool only_3d = false;  // The first source is the 3D scene alone, not the main engine's picture with it.
  unsigned weight_first = 16, weight_second = 0;  // For 2: sixteenths of each.
  unsigned width = 256, height = 192;
  // In pixels: where the capture starts in its bank, and where the second
  // source starts in its bank. Both wrap at the end of the bank.
  std::uint32_t write_start = 0, read_start = 0;
  // The second source's bank: the capture made by the graphics hardware
  // that it holds (its number), or 0, and as it is in video memory (256 *
  // 256 colours of six bits a part; empty if it holds such a capture or the
  // second source is not used).
  std::uint64_t second_capture = 0;
  std::vector<std::uint32_t> second_pixels;
  // A kept capture the first source shows, where it is marked
  // nds::DisplayEngine::kCapturedBelow (its number, or 0), and where.
  std::uint64_t put_capture = 0;
  CaptureLines put_lines;
  // The 3D layer's scroll across on each line (DisplayEngine::scroll_3d()):
  // the scene is moved so in the first source, and alone.
  std::array<std::int16_t, 192> scroll_3d{};
};

}  // namespace bd::nds
