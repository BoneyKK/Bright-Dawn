// The game's title screen, and its logo shown on the touch screen too
// (Settings, Display: Title logo on the touch screen).
//
// The title shows its 3D on both screens in turn: each frame the game puts
// the main engine on the other screen, draws that screen's scene, captures
// it and shows the capture; the second engine shows the other screen's last
// capture (Display::shown_capture). The top screen's scene is the sky, its
// clouds and the logo: polygons drawn without perspective (flat), each as
// large as the screen, with a texture each, the logo and its shadow. The
// touch screen's scene is the land, with its text ("Touch the Touch
// Screen", the copyright) as flat polygons at its foot.
//
// Nothing here reads the game's code or memory: the title is known by what
// the screens show (TitleCheck), and the logo is put together from the top
// screen's scene as the graphics hardware draws it (find_title_logo), to be
// drawn again over the touch screen's picture (place_title_logo) by the
// window (app/game_screen).
#pragma once

#include <cstdint>
#include <vector>

#include "nds/hardware_scene.h"

namespace bd::nds {

// The logo as the top screen's scene draws it, on the DS's 256 by 192
// pixels: each pixel's colour with its alpha multiplied in (red, green,
// blue and alpha bytes, red lowest), and the box where it has any (x0, y0
// up to x1, y1, past the last).
struct TitleLogo {
  static constexpr int kWidth = 256, kHeight = 192;
  std::vector<std::uint32_t> pixels;
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  bool empty() const { return x1 <= x0 || y1 <= y0; }
};

// Whether `scene` has the title's logo: after a polygon with perspective
// that covers the whole screen (the sky), textured flat polygons that each
// cover it whole, by their polygon number. If so, `logo` is those put
// together in the order drawn: each texel as the polygon shades it
// (modulated, as a decal, or by the toon table), taken at the top left
// corner of its DS pixel; a later one not drawn where an earlier one keeps
// its depth (as the DS's depth test, at the same depth); translucent pixels
// blended over what is there.
bool find_title_logo(const HardwareScene& scene, TitleLogo& logo);

// The first line of the screen's own text and buttons in `scene` (the
// touch screen's): the top of its flat polygons, or kHeight where there
// are none.
int text_top(const HardwareScene& scene);

// The text's top as the logo's place needs it: the title's text ("Touch the
// Touch Screen") blinks, and in the moments without it the logo must not move
// into its room. A higher top counts at once; a lower one only after kHold
// scenes in a row without a higher (half a second; the text is away for 3).
class SteadyTextTop {
 public:
  static constexpr int kHold = 15;
  int scene(int top);
  int top() const { return top_; }
  void reset() { *this = SteadyTextTop{}; }

 private:
  int top_ = TitleLogo::kHeight;
  int lower_ = TitleLogo::kHeight;  // The highest top since the lower ones began.
  int scenes_ = kHold;              // Lower ones in a row; at first, any top counts.
};

// Where the logo goes on the touch screen, in DS pixels: its box's top left
// corner (x, y) and how many times its size (at most 1). Across, in the
// middle; down, in the middle of what is above `text_top` (the screen's own
// text), kMargin from it and from the top. Smaller only where it does not
// fit at its size.
struct LogoPlace {
  static constexpr int kMargin = 4;
  double x = 0, y = 0, scale = 1;
};
LogoPlace place_title_logo(const TitleLogo& logo, int text_top);

// Whether the title is shown, frame by frame: the 3D on both screens in
// turn for kTurns frames in a row (the main engine on the other screen
// than in the frame before), and the logo in the top screen's scene in one
// of the last two frames. The scene drawn in a frame is captured and shown
// in the next on the screen the main engine leaves, so the top screen's is
// the one whose capture the top screen shows next.
class TitleCheck {
 public:
  static constexpr int kTurns = 8;

  // A frame of the game: the screen the main engine is on (0 the top, 1 the
  // touch screen); the capture made in it (0 for none) and whether its
  // scene has the logo; and the capture the top screen shows (0 for none).
  void frame(int main_screen, std::uint64_t capture, bool scene_has_logo, std::uint64_t top_shows);
  bool title() const { return turning() && logo_frames_ > 0; }
  // Whether the 3D has gone to both screens in turn for kTurns frames.
  bool turning() const { return turns_ >= kTurns; }
  // Whether the logo last found is the top screen's (frame() was told its
  // capture is shown there).
  bool logo_on_top() const { return logo_frames_ > 0; }
  void reset() { *this = TitleCheck{}; }

 private:
  // The top screen shows each of its captures for two frames (the second
  // time by the second engine), so the logo counts for three.
  static constexpr int kLogoFrames = 3;
  int last_main_ = -1;
  int turns_ = 0;
  std::uint64_t logo_captures_[2] = {};  // The captures of the last two scenes with the logo.
  int logo_frames_ = 0;                  // Frames the top screen's logo still counts.
};

}  // namespace bd::nds
