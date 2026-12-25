// The 3D scenes drawn by the graphics hardware, through SDL's GPU API on the
// window's own Vulkan device (the "gpu" renderer, main.cpp), at a whole
// number of times the DS's resolution.
//
// Each picture is made in two passes:
// 1. The scene (nds::HardwareScene): triangles with a depth buffer, their
//    textures read from one atlas that keeps each texture until it is full.
//    Drawn again only when the scene or the resolution changes. At 1x
//    without widescreen, the scene's polygons are also drawn as the DS draws
//    them, by two compute shaders (shaders/raster.comp and finish.comp: the
//    processor's rules, two layers a pixel), and every pixel is taken from
//    there.
// 2. The main engine's screen (256 by 192, with the marks of
//    nds::DisplayEngine::kMark3D) enlarged, with the scene put in where it
//    is marked, mixed as the marks say, and the master brightness on it.
// The result is a texture of the renderer, drawn in place of the main
// engine's screen.
//
// The 2D picture of a screen is the processor's, uploaded, or is drawn
// here too, before step 2, from the lines the processor recorded
// (nds/frame_2d.h) by shaders/engine2d.frag, which draws each pixel as
// nds::DisplayEngine does. A screen with nothing put in is then step 2
// alone, without the marks.
//
// A display capture (nds::Display::frame_capture()) is made the same way,
// without the master brightness, as its recipe says (nds::CaptureRecipe):
// the main engine's picture with the scene or the scene alone, blended with
// a bank of video memory or with a capture made before, into a texture laid
// out as its bank. Five are kept, those the console keeps among them. A
// screen marked where it shows one (nds::DisplayEngine::kCapturedBelow) is
// drawn with it put in at its resolution, under the scene, as each line's
// map says (nds::CaptureLines): shown as its bank is, or as a bitmap
// background turned and made larger or smaller. A capture's first source
// can have one put in too. Above 1x, a texture of the scene that is a kept
// capture (nds::HardwareScene::Texture::capture: the game reads a capture
// back as a texture) is read from it at its resolution (shaders/scene.frag).
//
// A screen whose picture would come out as it is (the same scene as drawn,
// the same 2D, capture, brightness and so on: Made has all that goes into
// it) is not drawn again: the game makes a new 3D scene only every second
// frame, and menus stand still. What is compared is contents, not hopes:
// the inputs of the last picture are kept, and whatever cannot be compared
// is drawn.
//
// A screen with only 2D on it (no scene, no kept capture, nothing at its
// sides) has no more to show than the DS's 256 by 192 pixels: it is made that
// size (small()), and enlarged to the resolution of the others, each of its
// pixels a block, only where the window needs it so (whole()).
//
// Above 1x, a texture a mod has a finer picture for (nds::HardwareScene::
// Texture::fine) is read from that: a second atlas, made when the first such
// texture is drawn, keeps those (place_fine()). One it has no room for is
// drawn from its own texels, which are in the first atlas in any case.
//
// Widescreen (set_wide): the scene, from the geometry engine's wide frame
// (nds::HardwareScene::wide), is drawn wider than the DS's screen, as the
// aspect (nds::WideAspect, 16:9 or 16:10) makes it (picture_width()), the
// DS's 256 columns in the middle; a screen is that
// wide too, its 2D picture in the middle. At its sides: where the processor
// draws the 2D, its side columns (Picture::sides) over the scene; else the
// scene alone (with fog, outlines, the 3D's effect at the line's end and the
// master brightness) on the lines that show it, else black. A kept capture is as
// wide too: one of whole lines has sides as a screen's, and a screen that
// shows one at a line's end shows its sides there. The rasterizer (1x) is
// not used then.
//
// Made for speed, not to be exact: see nds/hardware_scene.h for what is
// left out. The program's own drawing (nds::PolygonRenderer) stays for
// where this cannot be used.
#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "nds/frame_2d.h"
#include "nds/hardware_scene.h"
#include "nds/wide_aspect.h"

namespace bd::app {

class Hardware3D {
 public:
  static constexpr int kLargestScale = 8;
  // The atlas of mods' finer pictures: 64 MiB, once there are any.
  static constexpr int kFineAtlasSize = 4096;
  // The captures the console keeps (nds::Display::kKept); one more is kept
  // here, the one being made.
  static constexpr std::size_t kConsoleKept = 4;
  // Above 1x, at most this many of a scene's textures are read from a kept
  // capture at its resolution (nds::HardwareScene::Texture::capture), all
  // from one capture; the others from the DS's pixels in the atlas.
  static constexpr std::uint32_t kMostCaptured = 8;

  Hardware3D() = default;
  Hardware3D(const Hardware3D&) = delete;
  Hardware3D& operator=(const Hardware3D&) = delete;
  ~Hardware3D();

  // Makes what it needs on the renderer's GPU device. False, with the
  // reason, where the renderer has none or it cannot be used. For tests,
  // without `float_depth`: as on a device that has no floating point depth
  // buffer.
  bool open(SDL_Renderer* renderer, std::string& error, bool float_depth = true);
  bool is_open() const { return device_ != nullptr; }

  // Widescreen (see above), at `aspect` (nds::kNotWide: off). Changing it
  // lets go of the pictures made and the captures kept.
  void set_wide(nds::WideAspect aspect) {
    if (!aspect.wide()) aspect = nds::kNotWide;
    if (aspect == aspect_) return;
    aspect_ = aspect;
    wide_ = aspect.wide();
    if (device_ != nullptr) release_targets();
  }
  bool wide() const { return wide_; }
  nds::WideAspect aspect() const { return aspect_; }

  // Modern anti-aliasing of the 3D scene where the DS's own smoothing of
  // polygon edges is not drawn (above 1x, and in widescreen; at 1x the
  // DS's, as the frame asks): MSAA, the scene's colour drawn again with
  // `samples` points a pixel (2, 4 or 8; 1 for none; the nearest the device
  // has if it has not that many), its depths and polygon numbers (for
  // outlines and fog) still from one point a pixel. Compose puts an edge
  // pixel over the 2D by how much opaque polygons cover it (coverage_). The
  // 2D is put over the scene afterwards, so it stays sharp. A change draws
  // the scene again. Where its targets cannot be made (too little graphics
  // memory), the scene is drawn without it until the targets are made anew
  // (another scale, aspect or number of points).
  void set_anti_aliasing(int samples);
  int msaa_samples() const { return msaa_missing_ ? 1 : msaa_samples_; }  // As in use: 1 for none.
  // For tests: as on a device with too little memory for MSAA's targets,
  // the next time they are made.
  void refuse_msaa_targets(bool refuse) { refuse_msaa_targets_ = refuse; }

  // At most `most` of its passes handed to the GPU and not yet done; 0 for
  // no limit (the default). With more, a pass waits for the oldest. The
  // pipelined main thread (docs/DEVELOPMENT.md, "The thread model") only
  // hands work over, faster than a slow GPU (llvmpipe) does it: without a
  // limit, the work waiting and what it holds grow without end.
  void set_most_in_flight(unsigned most);
  // How many pixels across the scene and the screens are at `scale`: 256
  // times it, or (wide) the aspect's width, an even number
  // (nds::WideAspect::picture_width: 342 at 1x at 16:9, 308 at 16:10).
  static int picture_width(int scale, nds::WideAspect aspect) { return aspect.picture_width(scale); }
  // A wide picture's side at `scale`, in whole DS pixels (rounded down): how
  // far the widescreen HUD moves an element (nds::WideHud): 43 at 16:9 and
  // 26 at 16:10, at every scale.
  static int side_shift(int scale, nds::WideAspect aspect) { return aspect.side_columns(scale); }

  // The capture numbered `number`, made as `recipe` says, `scale` times as
  // large: its first source is `source` (256 * 192 colours with marks) with
  // `scene` put in, or `scene` alone. It takes the place of a capture not
  // in `keep` (those the console keeps, nds::Display::kept_numbers()), if
  // there is one. False if it could not be made.
  // `sides`: the source's sides (nds::Display::capture_sides()), or null.
  bool capture(const nds::HardwareScene& scene, const nds::CaptureRecipe& recipe,
               const std::vector<std::uint32_t>& source, std::uint64_t number, int scale,
               const std::array<std::uint64_t, kConsoleKept>& keep = {}, const std::vector<std::uint32_t>* sides = nullptr);
  // Frame rate (docs/DEVELOPMENT.md, "Frame rate"): a capture made for the
  // screen only, between two of the game's: as capture() would make it of
  // `scene` (a scene between two of the game's) and `source`, with the
  // weights `first` and `second` (0 to 1, for a picture's share of the
  // game's capture's time: scene_blend::feedback_per_picture()) and
  // `loss` of the DS's rounding loss. Its second source is the last capture
  // made so (`go_on`) or the game's. The game's captures are left as they
  // are. Its number, for draw(); 0 if it could not be made.
  std::uint64_t capture_between(const nds::HardwareScene& scene, const nds::CaptureRecipe& recipe,
                                const std::vector<std::uint32_t>& source, int scale, float first, float second,
                                float loss, bool go_on, const std::vector<std::uint32_t>* sides = nullptr);
  // A screen's 2D picture: the processor's (`pixels`: 256 * 192 colours
  // with marks), or the lines the graphics hardware draws it from.
  struct Picture {
    const std::vector<std::uint32_t>* pixels = nullptr;
    const nds::Frame2D* lines = nullptr;
    const nds::Video2D* video = nullptr;
    // Widescreen, with `pixels`: the 2D picture at its sides (nds::Display::
    // screen_sides()), or null.
    const std::vector<std::uint32_t>* sides = nullptr;
    // The 3D layer's scroll across on each line (nds::DisplayEngine::
    // scroll_3d()), by which the scene is moved; null for none.
    const std::array<std::int16_t, 192>* scroll_3d = nullptr;
  };
  // A screen (`which`: 0 the top, 1 the bottom) with `scene` (if any) and
  // the kept capture numbered `capture` (if not 0) put in, `scale` times as
  // large, and `brightness` (the master brightness register) on what is put
  // in. The capture goes under the scene, where the screen is marked nds::
  // DisplayEngine::kCapturedBelow, as `lines` map it. With neither, nothing
  // is put in. The texture to show; null if it could not be made (`failed`)
  // or, without the scene, that capture is not kept.
  // The texture is picture_width() by 192 * scale; or 256 by 192, where
  // small() then says so.
  // `amount`, where not negative: how far the brightness goes, in
  // sixteenths, in place of the register's (blended by time).
  SDL_Texture* draw(int which, const Picture& picture, const nds::HardwareScene* scene, std::uint64_t capture,
                    const nds::CaptureLines* lines, std::uint16_t brightness, int scale, bool& failed,
                    float amount = -1.0f);
  // Whether the last picture draw() made of screen `which` is of the DS's
  // size, the DS's screen alone: only 2D is on it.
  bool small(int which) const { return small_[static_cast<std::size_t>(which & 1)]; }
  // The last picture draw() made of screen `which` as large as the others,
  // enlarged (without smoothing) if it is small(): the very pixels compose
  // would have made at that size. Null if it cannot be made.
  SDL_Texture* whole(int which);
  // For tests and checks: how many of the last scene's textures were drawn
  // from mods' finer pictures.
  std::size_t fine_textures_drawn() const { return fine_drawn_; }
  // The scale the pictures are made at; 0 before the first.
  int scale() const { return scale_; }
  // Whether the last draw() of screen `which` gave the picture made before,
  // because all that goes into it was the same.
  bool reused(int which) const { return reused_[static_cast<std::size_t>(which & 1)]; }
  // The pictures made are not to be used again (the graphics device was
  // reset; tests that want one drawn anew).
  void forget_screens() {
    for (Made& m : made_) m.valid = false;
    smaller_from_ = {};
  }
  // To check the above (--check-2d): a picture that would be used again is
  // drawn anew and compared with it; one that differs is logged, and counted.
  void set_check_reuse(bool on) { check_reuse_ = on; }
  std::uint64_t reuses_checked() const { return reuses_checked_; }
  std::uint64_t reuses_wrong() const { return reuses_wrong_; }
  // The same with the processor's picture.
  SDL_Texture* draw(int which, const std::vector<std::uint32_t>& screen, const nds::HardwareScene* scene,
                    std::uint64_t capture, const nds::CaptureLines* lines, std::uint16_t brightness, int scale,
                    bool& failed) {
    Picture picture;
    picture.pixels = &screen;
    return draw(which, picture, scene, capture, lines, brightness, scale, failed);
  }
  // The last picture draw() made of screen `which`, its columns from
  // `from_x` (`from_w` of them) and all its lines, made `width` by `height`
  // pixels by averaging the part of it each covers (shaders/resolve.frag):
  // for a window that shows it smaller than it is made. Null if it cannot
  // be made.
  SDL_Texture* downscaled(int which, float from_x, float from_w, int width, int height);
  // For tests and checks: the last picture downscaled() made of screen
  // `which`, as read_screen() gives it, `width` by `height`.
  bool read_downscaled(int which, std::vector<std::uint32_t>& pixels);
  // For tests and checks: the last picture draw() made of screen `which`,
  // as red, green, blue and alpha bytes (red lowest), row after row,
  // picture_width() by 192 * scale. False if it cannot be read.
  bool read_screen(int which, std::vector<std::uint32_t>& pixels);
  // For tests and checks: the last 2D picture of a screen, drawn or
  // uploaded, as red, green, blue and the mark (bits 24 to 31 of nds::
  // DisplayEngine's colours) bytes, red lowest, 256 by 192.
  bool read_2d(std::vector<std::uint32_t>& pixels);
  // For tests and checks: what the last scene drawn holds for each pixel
  // but its colour, as large as its pictures: its depth and whether it takes
  // fog, and its opaque polygon's number and edge (shaders/scene.frag).
  bool read_marks(std::vector<std::uint32_t>& depths, std::vector<std::uint32_t>& numbers);
  // For tests and checks, widescreen: the main engine's sides as the last
  // picture with its lines drew them (engine2d.frag), as read_2d() has the
  // screen: of each line nds::DisplayEngine::kSideColumns left of the
  // screen, then as many right of it; or as given (Picture::sides).
  bool read_sides(std::vector<std::uint32_t>& pixels);
  // The captures kept are no longer the console's (it was started anew, and
  // numbers its captures from 1 again).
  void forget_captures() {
    for (Kept& k : kept_) k.number = 0;
    for (Kept& k : chain_) k.number = 0;
    capture_marks_.clear();
    // Its scenes and the versions of its video memory start again too.
    blurred_from_ = 0;
    scene_drawn_ = 0;
    video_versions_.clear();
    forget_screens();
  }
  // For tests and checks: the last scene as the compute shaders drew it, as
  // the processor would (six bits each of red, green, blue and alpha, plus
  // 1 << 24 where the screen takes it), row after row at the scale drawn.
  // False if the last scene was not drawn so.
  bool read_raster(std::vector<std::uint32_t>& pixels);
  // The pixels the opaque polygons of `scene` (those that keep a polygon
  // number) can cover in a picture `width` by `height`, a pixel more on
  // each side: left, top, right and bottom, the right and bottom ones past
  // the last. All 0 if there are none. Outlines are looked for only there.
  // `across`: x is drawn times it (a wide picture's, 256 * scale / width).
  static std::array<std::uint32_t, 4> opaque_bounds(const nds::HardwareScene& scene, std::uint32_t width,
                                                    std::uint32_t height, float across = 1.0f);
  // Where outlines are looked for at `scale`, where the DS's pixels
  // `shown` (left, top, right and bottom, as above) show the scene: the
  // opaque polygons' bounds, within a DS pixel of those. In a wide picture
  // (`aspect`) the sides show the scene on the lines it is shown on.
  static std::array<std::uint32_t, 4> outline_area(const nds::HardwareScene& scene,
                                                   const std::array<std::uint32_t, 4>& shown, int scale,
                                                   nds::WideAspect aspect = nds::kNotWide);

 public:
  // The compose shader's uniforms, as std140 lays them out.
  struct ComposeUniforms {
    float brightness[4];  // 1 towards white, 2 towards black; how far (0 to 1).
    float options[4];  // 1 for a capture; 1 for the modern effects (modern_effects()).
    std::uint32_t capture[4];  // How a capture is made (shaders/compose.frag).
    std::uint32_t edge[4];     // The rasterizer's pixels: width, height, 0, 1 where they are the scene's.
    std::uint32_t fog[4];      // Fog: 1 with the scene (+2 alpha only), offset, step.
    float fog_colour[4];
    float clear_colour[4];     // The clear colour, as a pixel with no alpha holds it.
    std::uint32_t fog_table[8][4];
    // Outlines from the scene's polygon numbers and depths (above the DS's
    // resolution, shaders/outline.frag): 1 where they are drawn; then 1
    // where the coverage of MSAA is given (Hardware3D::coverage_).
    std::uint32_t outline[4];
    std::uint32_t outline_bounds[4];  // Where outlines can be: opaque_bounds().
    // Widescreen: 1; where the DS's screen starts and how much of the width
    // it is (0 to 1 each); 1 where the sides show the scene.
    float wide[4];
    std::uint32_t wide_rows[8];  // The lines whose sides show the scene: a bit each, from bit 0 of the first.
    // 1 where a kept capture is put in; 1 where the second source is a kept
    // capture; 1 where there is no scene; 1 where the sides are given.
    std::uint32_t put_info[4];
    // 1 where the kept capture is put in at the sides only; the blur there
    // (CaptureLines::blur); the difference added to each part there
    // (CaptureLines::offset, plus 128, a byte each from red); 1 where the
    // kept capture is turned or made larger on some line (turned()).
    std::uint32_t put_sides[4];
    // The 3D layer's scroll across on each line, two a word (the even
    // line's in the low 16 bits), with its sign (set_scroll_3d()).
    std::uint32_t scroll_3d[24][4];
    void set_scroll_3d(const std::array<std::int16_t, 192>& scroll);
  };

 private:
  struct Place {
    std::uint16_t x = 0, y = 0;
  };

  // Hands `commands` to the GPU, within set_most_in_flight()'s limit.
  bool submit(SDL_GPUCommandBuffer* commands);
  void wait_in_flight(std::size_t most);
  unsigned most_in_flight_ = 0;
  std::deque<SDL_GPUFence*> in_flight_;

  struct Kept {
    SDL_GPUTexture* texture = nullptr;
    std::uint64_t number = 0;  // 0 for none.
    std::uint64_t contents = 0;  // Another number each time it is made.
  };

  // All that went into the last picture of a screen, to tell whether the
  // next would be the same (update_made()). Contents that are large are
  // named by a number that changes with them, where there is one.
  struct Made {
    bool valid = false;  // The picture is there, and made of this.
    // As draw() works them out: whether there is a scene or a capture, the
    // brightness, the effects.
    ComposeUniforms uniforms{};
    bool marks = false, small = false;
    // The scene in scene_target_ and what was made of it (0 for none), and
    // where its outlines are.
    std::uint64_t scene = 0;
    bool outlined = false;
    std::array<std::uint32_t, 4> outline_bounds{};
    std::array<std::int16_t, 192> scroll_3d{};
    // The capture put in (Kept::contents), and its map.
    std::uint64_t put = 0;
    std::array<float, 192 * 8> put_map{};
    // The 2D: the processor's pixels, or the engine's lines with the parts
    // of video memory that engine reads.
    bool by_lines = false, second_engine = false, with_sides = false;
    std::vector<std::uint32_t> pixels, sides;
    std::array<std::uint32_t, nds::Frame2D::kHeight * nds::Frame2D::kWords> lines{};
    std::array<std::uint32_t, nds::Frame2D::kHudWords> hud{};
    std::vector<std::uint8_t> palettes, sprites;
    std::array<std::uint32_t, nds::VideoMemory::kLayoutEntries> layout{};
    std::array<std::uint32_t, nds::VideoMemory::kAllPages> versions{};
    // nds::Video2D::changes in those pages: the block (from bit 8) and the
    // line, and what the block then holds.
    std::vector<std::uint32_t> changed_blocks;
    std::vector<std::uint8_t> changed_contents;
  };
  // Makes `made` say what is given; false if it was so already, in all
  // parts, so that the picture made then is the one to be made now.
  bool update_made(Made& made, const Picture& picture, const nds::HardwareScene* scene, const Kept* put,
                   const ComposeUniforms& uniforms, bool marks, bool small) const;
  // A render pass into `colours`, counted for the frame log: `pixels` in
  // each of them.
  static SDL_GPURenderPass* begin_pass(SDL_GPUCommandBuffer* commands, const SDL_GPUColorTargetInfo* colours,
                                       std::uint32_t count, const SDL_GPUDepthStencilTargetInfo* depth,
                                       std::uint64_t pixels);

  bool ready(int scale);
  // Whether the effects made from kept captures are drawn in their modern
  // way (shaders/compose.frag, modern()): above 1x or in widescreen. At 1x
  // without widescreen, as the DS draws them.
  bool modern_effects() const { return scale_ > 1 || wide_; }
  // The kept capture numbered `number`; null for none.
  const Kept* kept(std::uint64_t number) const;
  // `capture` blurred by a box `blur` DS pixels each way, as compose.frag's
  // blurred_smooth() would each frame (shaders/blur.frag): made once for each
  // capture and blur, then kept; null if it cannot be made.
  SDL_GPUTexture* blurred(const Kept& capture, std::uint32_t blur);
  // capture() into `into`, with `second` as its second source if given;
  // with `weights` (first, second, loss) in place of the recipe's.
  bool capture_into(const nds::HardwareScene& scene, const nds::CaptureRecipe& recipe,
                    const std::vector<std::uint32_t>& source, Kept& into, const Kept* second,
                    const std::array<float, 3>* weights, const std::vector<std::uint32_t>* sides);
  // `lines` into put_map_ (each line's map of the capture put in, for the
  // compose shader: x0, y0, pa, pc; then pb, pd, the bank's row, and 1 if
  // shown + 2 if it repeats + its rows times 4).
  void put_lines(const nds::CaptureLines& lines);
  // Whether a kept capture put in by `lines` is turned or made larger on
  // any line shown: only then do the modern effects sample it smoothly.
  static bool turned(const nds::CaptureLines& lines);
  // Puts the scene (drawn first if it is new) and `put` (a kept capture)
  // into `screen` where it is marked, into `target`; or makes a capture
  // there, with `second` as its second source (`bank` uploaded to bank_
  // first, if given), as `uniforms` say.
  // Without `marks`, the 2D picture's marks are left out (nothing is put
  // in). `small`: `target` is 256 by 192, for the DS's screen alone.
  bool run(const nds::HardwareScene* scene, const Picture& picture, SDL_GPUTexture* put, SDL_GPUTexture* second,
           const std::vector<std::uint32_t>* bank, SDL_GPUTexture* target, const ComposeUniforms& uniforms,
           bool marks = true, bool small = false);
  // Draws the scene's polygons as the DS does (shaders/raster.comp), then
  // finishes them (shaders/finish.comp), into finished_.
  void rasterize_scene(SDL_GPUCommandBuffer* commands, const nds::HardwareScene& scene);
  // Above 1x: the edges of the scene's opaque polygons within `area`
  // (outline_area()), and the outlines drawn from them into outlines_, for
  // the compose pass to put in.
  void find_edges(SDL_GPUCommandBuffer* commands, const nds::HardwareScene& scene,
                  const std::array<std::uint32_t, 4>& area);
  bool make_targets(int scale);
  // `texture` as one of the renderer's, `width` by `height`; null if it
  // cannot be made.
  SDL_Texture* as_shown(SDL_GPUTexture* texture, int width, int height) const;
  void release_targets();
  void release_msaa_targets();
  // A place in the atlas for a texture, or false when it is full.
  bool allocate(int width, int height, Place& place);
  // The places in fine_atlas_ of the finer pictures of the scene's
  // textures, by the textures' indices, in steps of nds::HardwareScene::
  // kFineStep; those not there yet are to go up (fine_pending_, from
  // fine_transfer_).
  static constexpr std::uint32_t kNoFine = ~std::uint32_t{0};
  void place_fine(const nds::HardwareScene& scene, const std::vector<bool>& placed, std::vector<std::uint32_t>& places);
  void forget_fine();  // fine_atlas_ starts again, empty.
  bool ensure_transfer(std::uint32_t bytes);
  bool ensure_vertex_buffer(std::uint32_t bytes);
  // A storage buffer of at least `bytes`: for the rasterizer, or (`graphics`)
  // for a fragment shader, or (`both`) for either.
  bool ensure_storage(SDL_GPUBuffer*& buffer, std::uint32_t& size, std::uint32_t bytes, bool graphics = false,
                      bool both = false);
  // The scene pipelines drawing with `samples` points a pixel into `out`: by
  // nds::HardwareScene::Kind, times two (nearer only, or as near too), then
  // one for opaque runs nothing of which is left out (Run::whole; nearer
  // only), and the same again from kScenePipelines / 2 on for scenes with
  // depths by w. Without `colour`, they draw into the fog marks and the
  // numbers alone. False if one could not be made.
  static constexpr int kScenePipelines = 34, kWholePipeline = 16;
  bool make_scene_pipelines(SDL_GPUSampleCount samples, SDL_GPUGraphicsPipeline* (&out)[kScenePipelines], bool colour = true);
  // Whether depths by w are kept as 1 / w, the nearest the largest: they go
  // in proportion across the screen, so the graphics hardware has them
  // before the scene shader runs and need not run it for a pixel behind
  // what is drawn. Only floating point holds them exactly enough.
  bool keeps_inverse_w() const {
    return depth_format_ == SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT || depth_format_ == SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
  }
  // Copies `bytes` from `texture` (its whole, `width` by `height`) or from
  // `buffer` into `out`, waiting for the graphics hardware.
  bool download(SDL_GPUTexture* texture, int width, int height, SDL_GPUBuffer* buffer, std::uint32_t bytes, void* out);

  SDL_Renderer* renderer_ = nullptr;
  SDL_GPUDevice* device_ = nullptr;
  SDL_GPUGraphicsPipeline* scene_pipelines_[kScenePipelines] = {};  // make_scene_pipelines
  // The depth buffer has a stencil buffer, for polygon numbers and shadows
  // (without it, shadow polygons are left out).
  bool stencil_ = false;
  SDL_GPUGraphicsPipeline* compose_pipeline_ = nullptr;
  SDL_GPUComputePipeline* raster_pipeline_ = nullptr;  // shaders/raster.comp
  SDL_GPUComputePipeline* finish_pipeline_ = nullptr;  // shaders/finish.comp
  SDL_GPUGraphicsPipeline* engine2d_pipeline_ = nullptr;  // shaders/engine2d.frag
  SDL_GPUGraphicsPipeline* edges_pipeline_ = nullptr;     // shaders/edges.frag
  SDL_GPUGraphicsPipeline* nearby_pipeline_ = nullptr;    // shaders/nearby.frag
  SDL_GPUGraphicsPipeline* outline_pipeline_ = nullptr;   // shaders/outline.frag
  SDL_GPUGraphicsPipeline* resolve_pipeline_ = nullptr;   // shaders/resolve.frag
  SDL_GPUGraphicsPipeline* blur_pipeline_ = nullptr;      // shaders/blur.frag
  // Kept for the MSAA pipelines, made when asked for (set_anti_aliasing).
  // The last three do not work out the colour.
  SDL_GPUShader* scene_vertex_shader_ = nullptr;
  SDL_GPUShader* scene_fragment_shader_ = nullptr;
  SDL_GPUShader* scene_depth_shader_ = nullptr;  // The same, working out the depth itself.
  SDL_GPUShader* scene_whole_shader_ = nullptr;  // The same, leaving no pixel out.
  SDL_GPUShader* marks_fragment_shader_ = nullptr;
  SDL_GPUShader* marks_depth_shader_ = nullptr;
  SDL_GPUShader* marks_whole_shader_ = nullptr;
  SDL_GPUGraphicsPipeline* msaa_pipelines_[kScenePipelines] = {};  // As scene_pipelines_, with msaa_samples_ points.
  // For the pass before those: as scene_pipelines_, without the colour,
  // which theirs is taken for.
  SDL_GPUGraphicsPipeline* marks_pipelines_[kScenePipelines] = {};
  int msaa_samples_ = 1;
  bool msaa_missing_ = false;  // Its targets could not be made at this scale and aspect.
  bool refuse_msaa_targets_ = false;
  SDL_GPUTexture* msaa_colour_ = nullptr;   // MSAA: the scene's colour, depths, numbers and depth
  SDL_GPUTexture* msaa_fog_ = nullptr;      // buffer with msaa_samples_ points a pixel; only the
  SDL_GPUTexture* msaa_numbers_ = nullptr;  // colour is kept (resolved into scene_target_).
  SDL_GPUTexture* msaa_depth_ = nullptr;
  // MSAA: how much of each pixel opaque polygons cover (alpha), and how much
  // the scene covers at all (blue), from msaa_numbers_. Compose puts a pixel
  // the opaque ones cover in part over what is below it by as much as the
  // scene covers, where the DS rule would put it in whole.
  SDL_GPUTexture* coverage_ = nullptr;
  bool covered_now_ = false;  // coverage_ is the scene in scene_target_'s.
  SDL_GPUSampler* nearest_ = nullptr;
  SDL_GPUTextureFormat depth_format_ = SDL_GPU_TEXTUREFORMAT_INVALID;
  SDL_GPUTexture* atlas_ = nullptr;
  SDL_GPUTexture* screen_ = nullptr;
  SDL_GPUTexture* bank_ = nullptr;  // A bank of video memory, 256 by 256, for a capture's second source.
  SDL_GPUTexture* sides_ = nullptr;  // Picture::sides, as screen_ holds the screen's pixels.
  SDL_GPUTransferBuffer* transfer_ = nullptr;
  std::uint32_t transfer_size_ = 0;
  SDL_GPUBuffer* vertices_ = nullptr;
  std::uint32_t vertices_size_ = 0;
  // The rasterizer's corners and polygons (nds::HardwareScene::Raster).
  SDL_GPUBuffer* corners_ = nullptr;
  std::uint32_t corners_size_ = 0;
  SDL_GPUBuffer* polygons_ = nullptr;
  std::uint32_t polygons_size_ = 0;
  // The seams of smoothed polygons (nds::HardwareScene::Seam), for the
  // rasterizer and the triangles.
  SDL_GPUBuffer* seams_ = nullptr;
  std::uint32_t seams_size_ = 0;
  // For the 2D pictures: video memory, where the engines' pages are in it,
  // and an engine's lines, palette copies and sprite attribute copies.
  SDL_GPUBuffer* video_ = nullptr;
  std::uint32_t video_size_ = 0;
  std::vector<std::uint32_t> video_versions_;  // nds::Video2D::versions of what video_ holds.
  SDL_GPUBuffer* layout_ = nullptr;
  std::uint32_t layout_size_ = 0;
  SDL_GPUBuffer* lines_ = nullptr;
  std::uint32_t lines_size_ = 0;
  SDL_GPUBuffer* palettes_ = nullptr;
  std::uint32_t palettes_size_ = 0;
  SDL_GPUBuffer* sprite_copies_ = nullptr;
  std::uint32_t sprite_copies_size_ = 0;
  SDL_GPUBuffer* changes_ = nullptr;  // nds::Video2D::changes, then nds::Video2D::changed.
  std::uint32_t changes_size_ = 0;
  std::array<float, 192 * 8> put_map_{};  // put_lines()'s, for the next run(),
  SDL_GPUBuffer* put_map_buffer_ = nullptr;  // and where the shader reads it.
  std::uint32_t put_map_size_ = 0;

  nds::WideAspect aspect_ = nds::kNotWide;
  bool wide_ = false;  // aspect_.wide()
  // At the scale in use, and how wide the pictures are (picture_width()).
  int scale_ = 0;
  int width_ = 0;
  SDL_GPUTexture* scene_target_ = nullptr;
  SDL_GPUTexture* fog_marks_ = nullptr;  // The scene's depths, and where fog is taken.
  SDL_GPUTexture* numbers_ = nullptr;    // The numbers of the opaque polygons drawn (scene.frag).
  // Above 1x, for outlines: the edges of the opaque polygons, a bit for
  // each pixel, 16 across to each of its own (shaders/edges.frag).
  SDL_GPUTexture* edges_ = nullptr;
  SDL_GPUTexture* nearby_ = nullptr;  // Where edges are near: a pixel for each 16 by 16 (shaders/nearby.frag).
  // The outlines, as wide as asked, in the edge colours: once for each scene
  // (shaders/outline.frag), and put into each picture of it by compose.frag.
  SDL_GPUTexture* outlines_ = nullptr;
  bool outlined_ = false;  // edges_ and outlines_ are for the scene in scene_target_,
  std::array<std::uint32_t, 4> outline_bounds_{};  // where it is (all 0 for nowhere).
  SDL_GPUBuffer* layers_ = nullptr;      // The rasterizer's two layers, 16 bytes a pixel.
  SDL_GPUBuffer* finished_ = nullptr;    // And its pixels when finished, 4 bytes each.
  bool rasterized_ = false;              // The scene in scene_target_ is in finished_ too.
  SDL_GPUTexture* depth_ = nullptr;
  std::array<SDL_GPUTexture*, 2> outputs_{};  // For the top and the bottom screen,
  std::array<SDL_Texture*, 2> shown_{};       // as textures of the renderer.
  // The same at the DS's size, for those that are small(); and whether
  // outputs_ has that picture too, enlarged (whole()), over what shade of
  // grey at the sides.
  std::array<SDL_GPUTexture*, 2> small_outputs_{};
  std::array<SDL_Texture*, 2> small_shown_{};
  std::array<bool, 2> small_{}, enlarged_{};
  std::array<float, 2> small_sides_{};
  std::array<Made, 2> made_{};                // What they were made of,
  std::array<bool, 2> reused_{};              // and whether draw() last gave them again.
  std::array<std::uint64_t, 2> picture_{};    // Another number for each picture made, for downscaled().
  std::uint64_t contents_ = 0;                // The last number given to a picture or a kept capture.
  bool check_reuse_ = false;
  std::uint64_t reuses_checked_ = 0, reuses_wrong_ = 0;
  std::array<Kept, kConsoleKept + 1> kept_{};
  // Frame rate: the captures made between the game's (capture_between()),
  // the last at chain_at_, and the numbers they are given: apart from the
  // console's.
  std::array<Kept, 2> chain_{};
  std::size_t chain_at_ = 0;
  std::uint64_t chain_numbers_ = 0;
  static constexpr std::uint64_t kChainNumbers = std::uint64_t{1} << 62;
  // downscaled()'s pictures, for the top and the bottom screen, and their sizes.
  std::array<SDL_GPUTexture*, 2> smaller_{};
  std::array<SDL_Texture*, 2> smaller_shown_{};
  std::array<std::array<int, 2>, 2> smaller_size_{};
  // And which picture (0 for none) and which of its columns they are of.
  struct Smaller {
    std::uint64_t picture = 0;
    float from_x = 0, from_w = 0;
    bool operator==(const Smaller&) const = default;
  };
  std::array<Smaller, 2> smaller_from_{};
  // blurred()'s picture, of the capture numbered blurred_from_ (0 for none)
  // by blurred_by_; and its picture blurred across only.
  SDL_GPUTexture* blurred_ = nullptr;
  SDL_GPUTexture* blurred_across_ = nullptr;
  std::uint64_t blurred_from_ = 0;
  std::uint32_t blurred_by_ = 0;

  // The textures of the game's last scene drawn that are a kept capture
  // (nds::HardwareScene::Texture::capture), by key: for the scenes made
  // between the game's (Frame rate), which are not marked.
  struct CaptureMark {
    std::uint64_t capture = 0;
    std::uint32_t start = 0, captured = 0;
  };
  std::unordered_map<std::uint64_t, CaptureMark> capture_marks_;

  // The atlas: textures by key, placed on shelves from the top down.
  std::unordered_map<std::uint64_t, Place> placed_;
  int shelf_y_ = 0, shelf_x_ = 0, shelf_height_ = 0;
  bool atlas_full_noted_ = false;
  int log_compose_column_ = 0;  // The frame log's column for the next compose.
  std::uint64_t scene_drawn_ = 0;  // The serial of the scene in scene_target_; 0 for none.
  std::uint64_t scene_passes_ = 0;  // Scenes drawn: another number for each time scene_target_ is.
  std::vector<std::uint32_t> pending_;  // Indices of the scene's textures to upload.

  // The atlas of finer pictures (place_fine()), made when needed.
  struct FinePlaced {
    std::shared_ptr<const nds::HardwareScene::Fine> fine;  // Held, so that its address stays its own.
    int pixel_width = 0;
    int width = 0, height = 0;                             // The room it takes.
    Place place;
    std::uint32_t bytes() const { return static_cast<std::uint32_t>(fine->pixels->size() * 4); }
  };
  SDL_GPUTexture* fine_atlas_ = nullptr;
  bool no_fine_atlas_ = false;  // There is no memory for it.
  bool fine_full_noted_ = false;
  std::unordered_map<const nds::HardwareScene::Fine*, FinePlaced> fine_placed_;
  int fine_shelf_y_ = 0, fine_shelf_x_ = 0, fine_shelf_height_ = 0;
  std::uint64_t fine_next_start_ = 0;  // The scene_passes_ from which it may start again for less.
  std::vector<const FinePlaced*> fine_pending_;
  SDL_GPUTransferBuffer* fine_transfer_ = nullptr;
  std::size_t fine_drawn_ = 0;
};

}  // namespace bd::app
