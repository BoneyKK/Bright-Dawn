// Painted pictures put into texture files (assets/texture_paint.h), and the
// palettes that characters share. All files are made up here.
#include <algorithm>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "assets/colour_reduction.h"
#include "assets/shared_palette.h"
#include "assets/texture_paint.h"
#include "damage.h"
#include "export_rom.h"
#include "nitro_writer.h"
#include "test.h"

namespace {

using namespace bd::assets;
using bd_test::Bytes;
using bd_test::PaletteSpec;
using bd_test::TextureSpec;
using Colours = std::vector<std::uint16_t>;

constexpr std::uint16_t kRed = 31, kGreen = 31 << 5, kBlue = 31 << 10, kWhite = 0x7FFF;

Bytes set_of(const std::vector<TextureSpec>& textures, const std::vector<PaletteSpec>& palettes) {
  return bd_test::nitro_file("BTX0", {bd_test::tex0_block(textures, palettes)});
}
UsedPalettes used_by(const std::vector<std::pair<std::string, std::string>>& materials) {
  Model model;
  for (const auto& [texture, palette] : materials) {
    ModelMaterial m;
    m.texture = texture;
    m.palette = palette;
    model.materials.push_back(m);
  }
  UsedPalettes used;
  used.add({model});
  return used;
}
// Painters of files whose textures have palettes with their names.
TexturePainter painter_of(const Bytes& file, const UsedPalettes& used = {}, TexturePainter::Colours colours = TexturePainter::Colours::Own,
                          bool can_grow = true) {
  auto painter = TexturePainter::open(file, used, colours, can_grow);
  REQUIRE(painter.ok());
  return std::move(painter.value());
}
Picture shown(const Bytes& file, std::size_t picture, const UsedPalettes& used = {}) {
  auto set = TextureSet::parse(file);
  REQUIRE(set.ok());
  const NamedPicture named = named_pictures(set.value(), used).at(picture);
  auto decoded = set.value().decode(named.texture, named.palette);
  REQUIRE(decoded.ok());
  return decoded.value();
}
Picture shown(const TexturePainter& painter, std::size_t picture, const UsedPalettes& used = {}) {
  return shown(painter.file(), picture, used);
}
void put(Picture& p, int x, int y, std::uint16_t colour, std::uint8_t alpha = 255) {
  const std::size_t at = static_cast<std::size_t>(y * p.width + x) * 4;
  for (unsigned i = 0; i < 3; ++i) p.rgba[at + i] = widen5((colour >> (5 * i)) & 31);
  p.rgba[at + 3] = alpha;
}
// The colour of a pixel as the DS has it, or -1 where it is clear.
int at(const Picture& p, int x, int y) {
  const std::size_t i = static_cast<std::size_t>(y * p.width + x) * 4;
  return p.rgba[i + 3] == 0 ? -1 : (p.rgba[i] >> 3) | (p.rgba[i + 1] >> 3) << 5 | (p.rgba[i + 2] >> 3) << 10;
}
bool same(const Picture& a, const Picture& b) {
  if (a.width != b.width || a.height != b.height) return false;
  for (int y = 0; y < a.height; ++y)
    for (int x = 0; x < a.width; ++x)
      if (at(a, x, y) != at(b, x, y)) return false;
  return true;
}
std::string paint(TexturePainter& painter, std::size_t picture, const Picture& p) {
  auto note = painter.paint(picture, p);
  return note ? note.value() : "refused: " + note.error().message;
}

// 8 by 8 texels of each format, with texels of all kinds.
Bytes one_of_each() {
  std::vector<TextureSpec> textures;
  std::vector<PaletteSpec> palettes;
  for (unsigned format = 1; format <= 7; ++format) {
    static constexpr std::size_t kBytes[8] = {0, 64, 16, 32, 64, 16, 64, 128};
    static constexpr std::size_t kNumbers[8] = {0, 32, 4, 16, 256, 32, 8, 0};
    TextureSpec t;
    t.name = "t" + std::to_string(format);
    t.format = format;
    for (std::size_t i = 0; i < kBytes[format]; ++i) t.texels.push_back(static_cast<std::uint8_t>(i * 37 + format));
    if (format == 5)
      for (unsigned mode = 0; mode < 4; ++mode)
        t.table.insert(t.table.end(), {static_cast<std::uint8_t>(mode * 2), static_cast<std::uint8_t>(mode << 6)});
    t.transparent_0 = format == 3;
    textures.push_back(t);
    if (format == 7) continue;
    PaletteSpec p{"t" + std::to_string(format) + "_pl", {}};
    for (std::size_t i = 0; i < kNumbers[format]; ++i) p.colours.push_back(static_cast<std::uint16_t>((i * 1237 + format * 99) & 0x7FFF));
    palettes.push_back(p);
  }
  return set_of(textures, palettes);
}

}  // namespace

TEST(texture_paint_changes_nothing_when_nothing_was_painted) {
  const Bytes file = one_of_each();
  TexturePainter painter = painter_of(file);
  REQUIRE(painter.pictures().size() == 7);
  for (std::size_t i = 0; i < 7; ++i) {
    Picture p = shown(file, i);
    // Paint programs may lose the colour of clear pixels.
    for (std::size_t n = 0; n < p.rgba.size(); n += 4)
      if (p.rgba[n + 3] == 0) p.rgba[n] = p.rgba[n + 1] = p.rgba[n + 2] = 77;
    CHECK(paint(painter, i, p).empty());
  }
  CHECK(painter.file() == file);
}

TEST(texture_paint_puts_a_spot_in_each_format) {
  const Bytes file = one_of_each();
  for (std::size_t i = 0; i < 7; ++i) {
    TexturePainter painter = painter_of(file);
    Picture p = shown(file, i);
    // A colour none of them has, on a whole block of format 5.
    for (int y = 0; y < 4; ++y)
      for (int x = 0; x < 4; ++x) put(p, x, y, 0x2A9F);
    (void)paint(painter, i, p);
    const Picture now = shown(painter, i);
    // Formats 2, 3 and 6 have few colours, and all are in use here: it is
    // near, and else the picture is what was painted. So are the others.
    const bool full = i == 1 || i == 2 || i == 5;
    CHECK(colour_distance15(static_cast<std::uint16_t>(at(now, 0, 0)), 0x2A9F) < 200);
    if (!full) CHECK(same(now, p));
    for (std::size_t other = 0; other < 7; ++other)
      if (other != i) CHECK(shown(painter, other).rgba == shown(file, other).rgba);
  }
}

TEST(texture_paint_alpha_by_the_formats_rules) {
  const Bytes file = one_of_each();
  TexturePainter painter = painter_of(file);
  // Formats 1 and 6 have steps between: 8, and 32.
  for (const std::size_t i : {0u, 5u}) {
    Picture p = shown(file, i);
    put(p, 1, 1, kWhite, 128);
    put(p, 2, 1, kWhite, 0);
    CHECK(paint(painter, i, p).find("half clear") == std::string::npos);
    const Picture now = shown(painter, i);
    CHECK(now.rgba[(8 + 1) * 4 + 3] > 110 && now.rgba[(8 + 1) * 4 + 3] < 160);
    CHECK(at(now, 2, 1) == -1);
  }
  // Format 3 here has clear and full only,
  Picture p = shown(file, 2);
  put(p, 0, 0, at(p, 1, 0) < 0 ? kWhite : static_cast<std::uint16_t>(at(p, 1, 0)), 200);
  put(p, 5, 5, 0, 40);
  put(p, 6, 5, 0, 0);
  CHECK(paint(painter, 2, p).find("half clear") != std::string::npos);
  CHECK(at(shown(painter, 2), 0, 0) >= 0 && at(shown(painter, 2), 5, 5) == -1 && at(shown(painter, 2), 6, 5) == -1);
  // and format 4 here nothing clear.
  p = shown(file, 3);
  put(p, 5, 5, kRed, 0);
  CHECK(paint(painter, 3, p).find("without clear parts, and 1 clear pixel is") != std::string::npos);
  CHECK(at(shown(painter, 3), 5, 5) == kRed);
  // Formats 5 and 7 have clear ones by themselves.
  for (const std::size_t i : {4u, 6u}) {
    p = shown(file, i);
    put(p, 5, 1, 0, 0);
    CHECK(paint(painter, i, p).empty());
    CHECK(same(shown(painter, i), p));
  }
}

TEST(texture_paint_size_and_wrong_pictures) {
  TexturePainter painter = painter_of(one_of_each());
  const Bytes before = painter.file();
  Picture large{16, 16, Bytes(16 * 16 * 4, 255)};
  CHECK(paint(painter, 0, large) == "refused: it is 16 x 16, and the game's is 8 x 8: a texture keeps its size");
  CHECK(!painter.paint(7, large).ok());
  CHECK(!painter.paint(0, {8, 8, Bytes(12)}).ok());
  CHECK(painter.file() == before);
  CHECK(!TexturePainter::open(Bytes(100, 1), {}).ok());
}

TEST(texture_paint_other_colours_one_for_one) {
  // All of a texture in other colours: only the palette changes.
  const Bytes texels(16, 0x1B);  // Colours 3, 2, 1, 0.
  const Bytes file = set_of({{.name = "a", .format = 2, .texels = texels, .table = {}}}, {{"a_pl", {1, 2, 3, 4}}});
  TexturePainter painter = painter_of(file);
  Picture p = shown(file, 0);
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x) put(p, x, y, static_cast<std::uint16_t>(at(p, x, y) * 1000));
  CHECK(paint(painter, 0, p).empty());
  CHECK(same(shown(painter, 0), p));
  CHECK(painter.file().size() == file.size());
}

TEST(texture_paint_leaves_a_shared_palette_to_the_others) {
  // Two textures with one palette by its name: `b` uses two of its colours.
  const TextureSpec a{.name = "a", .format = 2, .texels = Bytes(16, 0x55), .table = {}};
  const TextureSpec b{.name = "b", .format = 2, .texels = Bytes(16, 0xE4), .table = {}};
  const TextureSpec c{.name = "c", .format = 2, .texels = Bytes(16, 0x44), .table = {}};
  const UsedPalettes both = used_by({{"a", "one"}, {"b", "one"}, {"c", "one"}});
  Picture p;
  {
    // `b` has all four: only the nearest is left for a new colour.
    const Bytes file = set_of({a, b}, {{"one", {0, kRed, kGreen, kWhite}}});
    TexturePainter painter = painter_of(file, both);
    p = shown(file, 0, both);
    put(p, 0, 0, 30);                      // Nearly red.
    put(p, 1, 0, kGreen);                  // There already.
    put(p, 2, 0, kBlue);
    CHECK(paint(painter, 0, p).find("used by other textures too") != std::string::npos);
    CHECK(shown(painter, 1, both).rgba == shown(file, 1, both).rgba);
    CHECK(at(shown(painter, 0, both), 0, 0) == kRed && at(shown(painter, 0, both), 1, 0) == kGreen);
    CHECK(painter.file().size() == file.size());
  }
  {
    // `c` has two: there is room for a new one.
    const Bytes file = set_of({a, c}, {{"one", {0, kRed, kGreen, kWhite}}});
    TexturePainter painter = painter_of(file, both);
    CHECK(paint(painter, 0, [&] { p = shown(file, 0, both); put(p, 2, 0, kBlue); return p; }()).empty());
    CHECK(same(shown(painter, 0, both), p));
    CHECK(shown(painter, 1, both).rgba == shown(file, 1, both).rgba);
  }
}

TEST(texture_paint_gives_a_palette_of_its_own) {
  // Two names for the same colours, as in the game's character files.
  const TextureSpec a{.name = "a", .format = 2, .texels = Bytes(16, 0xE4), .table = {}};
  TextureSpec b = a;
  b.name = "b";
  Bytes file = set_of({a, b}, {{"a_pl", {0, kRed, kGreen, kWhite}}, {"b_pl", {}}});
  const std::size_t second = TextureSet::parse(file).value().palettes()[1].entry;
  file[second] = file[second + 1] = 0;
  const auto four = [&](Picture p) {
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x) put(p, x, y, static_cast<std::uint16_t>(kBlue + x / 2));
    return p;
  };
  const Picture p = four(shown(file, 0));
  TexturePainter painter = painter_of(file);
  CHECK(paint(painter, 0, p).empty());
  CHECK(same(shown(painter, 0), p));
  CHECK(shown(painter, 1).rgba == shown(file, 1).rgba);
  CHECK(painter.file().size() == file.size() + 24);
  // The other then has the old place for itself.
  CHECK(paint(painter, 1, p).empty());
  CHECK(same(shown(painter, 0), p) && same(shown(painter, 1), p));
  CHECK(painter.file().size() == file.size() + 24);
  // Where the file cannot grow, the colours that are there have to do.
  TexturePainter fixed = painter_of(file, {}, TexturePainter::Colours::Own, false);
  CHECK(!paint(fixed, 0, p).empty());
  CHECK(fixed.file().size() == file.size());
  CHECK(shown(fixed, 1).rgba == shown(file, 1).rgba);
}

TEST(texture_paint_a_texture_with_two_palettes) {
  const TextureSpec a{.name = "a", .format = 2, .texels = Bytes(16, 0xE4), .table = {}};
  const Bytes file = set_of({a}, {{"day", {0, kRed, kGreen, kWhite}}, {"night", {0, 1, 2, 3}}});
  const UsedPalettes used = used_by({{"a", "day"}, {"a", "night"}});
  TexturePainter painter = painter_of(file, used);
  REQUIRE(painter.pictures().size() == 2);
  CHECK(painter.pictures()[0].name == "a" && painter.pictures()[1].name == "a.night");
  // One for one it is the palette alone.
  Picture night = shown(file, 1, used);
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x) put(night, x, y, static_cast<std::uint16_t>(at(night, x, y) + 100));
  CHECK(paint(painter, 1, night).empty());
  CHECK(same(shown(painter, 1, used), night) && shown(painter, 0, used).rgba == shown(file, 0, used).rgba);
  // A new spot keeps to the colours, and shows in both.
  Picture day = shown(file, 0, used);
  put(day, 0, 0, 30);
  CHECK(paint(painter, 0, day).find("the other pictures change with it") != std::string::npos);
  CHECK(at(shown(painter, 0, used), 0, 0) == kRed && at(shown(painter, 1, used), 0, 0) == 101);
}

TEST(texture_paint_colours_from_elsewhere) {
  // 256 colours, of which the texels have number 0 and 1.
  Bytes texels(64, 1);
  texels[0] = 0;
  const Bytes file = set_of({{.name = "a", .format = 4, .texels = texels, .table = {}}}, {{"a_pl", {kWhite, kRed, kGreen, kBlue}}});
  Picture p = shown(file, 0);
  put(p, 3, 0, kWhite);
  {
    // Number 0 is white in the file only: another number for it.
    TexturePainter painter = painter_of(file, {}, TexturePainter::Colours::ButFirst);
    CHECK(paint(painter, 0, p).empty());
    const TextureSet set = TextureSet::parse(painter.file()).value();
    CHECK(painter.file()[set.textures()[0].texels] == 0 && painter.file()[set.textures()[0].texels + 3] > 1);
    CHECK(palettes_differ(file, painter.file()));
  }
  {
    TexturePainter painter = painter_of(file, {}, TexturePainter::Colours::CannotSet);
    CHECK(paint(painter, 0, p).find("a palette that it has for many models") != std::string::npos);
    CHECK(!palettes_differ(file, painter.file()));
  }
}

TEST(texture_paint_reduces_colours_well) {
  // 64 colours for 15 numbers beside the clear one.
  const Bytes file = set_of({{.name = "a", .format = 3, .transparent_0 = true, .texels = Bytes(32, 0), .table = {}}},
                            {{"a_pl", Colours(16, 0)}});
  Picture p = shown(file, 0);
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x) put(p, x, y, static_cast<std::uint16_t>((x * 4) | (y * 4) << 5));
  TexturePainter painter = painter_of(file);
  CHECK(paint(painter, 0, p).find("it has 64 colours, reduced to the 15") != std::string::npos);
  const Picture now = shown(painter, 0);
  int worst = 0;
  std::set<int> colours;
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x) {
      const int c = at(now, x, y);
      REQUIRE(c >= 0);
      colours.insert(c);
      worst = std::max({worst, std::abs((c & 31) - x * 4), std::abs((c >> 5 & 31) - y * 4)});
    }
  CHECK(colours.size() == 15);
  CHECK(worst <= 7);  // Of 28; two of the eight steps.
}

TEST(texture_paint_blocks_take_what_room_there_is) {
  // Format 5: a smooth picture on 32 by 32 texels, whose file has colours for
  // one block only.
  const Bytes file = set_of({{.name = "a", .format = 5, .width_code = 2, .height_code = 2, .texels = Bytes(256, 0x55), .table = Bytes(128, 0)}},
                            {{"a_pl", {0, 0, 0, 0}}});
  Picture p = shown(file, 0);
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < 32; ++x) put(p, x, y, static_cast<std::uint16_t>(x | (31 - y) << 5), x + y < 8 ? 0 : 255);
  const auto error = [&](const Picture& now) {
    int sum = 0;
    for (int y = 0; y < 32; ++y)
      for (int x = 0; x < 32; ++x) {
        CHECK((at(now, x, y) == -1) == (at(p, x, y) == -1));
        if (at(p, x, y) >= 0 && at(now, x, y) >= 0) sum += std::abs((at(now, x, y) & 31) - x) + std::abs((at(now, x, y) >> 5 & 31) - 31 + y);
      }
    return sum;
  };
  TexturePainter painter = painter_of(file);
  (void)paint(painter, 0, p);
  CHECK(painter.file().size() > file.size() && painter.file().size() <= file.size() + kMostNewPaletteBytes);
  CHECK(error(shown(painter, 0)) < 1024 * 2);  // Under two of 31 steps a pixel.
  // Without growing there is next to no room; it says so, and holds.
  TexturePainter fixed = painter_of(file, {}, TexturePainter::Colours::Own, false);
  CHECK(paint(fixed, 0, p).find("there is no room for the colours of") != std::string::npos);
  CHECK(error(shown(fixed, 0)) < 1024 * 20);
}

TEST(texture_paint_with_any_damage) {
  const Bytes file = one_of_each();
  int painted = 0;
  bd_test::for_damaged_copies(file, 1500, 11, [&](const Bytes& damaged) {
    auto painter = TexturePainter::open(damaged, {});
    if (!painter) return;
    for (std::size_t i = 0; i < std::min<std::size_t>(painter.value().pictures().size(), 8); ++i) {
      const TextureSet set = TextureSet::parse(damaged).value();
      const auto& t = set.textures()[painter.value().pictures()[i].texture];
      if (t.width * t.height > 4096) continue;
      Picture p{t.width, t.height, Bytes(static_cast<std::size_t>(t.width * t.height) * 4, 200)};
      for (std::size_t n = 0; n < p.rgba.size(); ++n) p.rgba[n] = static_cast<std::uint8_t>(n * 31);
      if (painter.value().paint(i, p).ok()) ++painted;
    }
    CHECK(TextureSet::parse(painter.value().file()).ok());
    (void)with_small_palette(damaged, 0, 16);
    (void)palettes_differ(damaged, file);
  });
  CHECK(painted > 1000);
}

TEST(colour_reduction) {
  CHECK(reduce_colours({}, 4).colours.empty());
  CHECK(reduce_colours({{5, 1}, {6, 1}}, 2).error == 0);
  // What is there in any case takes no room.
  const ReducedColours beside = reduce_colours({{5, 1}, {6, 1}, {kWhite, 9}}, 1, {5, 6});
  CHECK(beside.colours == Colours({kWhite}) && beside.error == 0);
  // The mean of many counts them.
  const ReducedColours one = reduce_colours({{0, 1}, {31, 99}}, 1);
  CHECK(one.colours.size() == 1 && one.colours[0] >= 30 && one.error > 0);
  CHECK(reduce_colours({{0, 1}, {31, 99}}, 0, {31}).colours.empty());
  CHECK(colour_distance15(kGreen, 0) > colour_distance15(kBlue, 0));
}

namespace {

// A character's description: these parts after its name.
Bytes description(const std::function<void(bd_test::ByteWriter&)>& parts) {
  bd_test::ByteWriter w;
  w.text("MDLR").u8(0).u32(4).text("hero").u8(0);
  parts(w);
  return w.text("REND").u8(0).bytes;
}
Bytes with_palette(std::uint32_t number) {
  return description([&](bd_test::ByteWriter& w) {
    w.text("ANMC").u8(0).u32(4).u32(0x54544C50);  // Data that looks like the part is none.
    w.text("PLTT").u8(0).u32(4).u32(number);
    w.text("COLL").u32(4).u32(9);
    w.text("BBOX").append(Bytes(25, 0));
  });
}

}  // namespace

TEST(shared_palette_of_a_character) {
  CHECK(shared_palette(with_palette(0)) == 1u && shared_palette(with_palette(1)) == 2u && shared_palette(with_palette(3)) == 3u);
  CHECK(!shared_palette(with_palette(2)));
  CHECK(with_own_palette(with_palette(3)) == with_palette(2));
  const Bytes none = description([](bd_test::ByteWriter&) {});
  CHECK(shared_palette(none) == 2u);
  REQUIRE(with_own_palette(none).has_value());
  CHECK(!shared_palette(*with_own_palette(none)));
  // Not one of them, or cut short.
  CHECK(shared_palette(Bytes(40, 0)) == 2u && !with_own_palette(Bytes(40, 0)));
  CHECK(!with_own_palette({}));
  bd_test::for_damaged_copies(with_palette(1), 2000, 3, [](const Bytes& damaged) {
    (void)shared_palette(damaged);
    if (const auto own = with_own_palette(damaged)) CHECK(!shared_palette(*own));
  });
}

TEST(small_palette_for_a_character) {
  Bytes texels(64, 0);
  for (std::size_t i = 0; i < 64; ++i) texels[i] = static_cast<std::uint8_t>(i * 4);
  PaletteSpec colours{"a_pl", {}};
  for (unsigned i = 0; i < 256; ++i) colours.colours.push_back(static_cast<std::uint16_t>(i == 0 ? kWhite : i * 100));
  const Bytes file = set_of({{.name = "a", .format = 4, .texels = texels, .table = {}}}, {colours});
  const auto small = with_small_palette(file, 5, 128);
  REQUIRE(small.has_value());
  CHECK(small->size() == file.size() - 512 + 128);  // 64 colours.
  Picture expected = shown(file, 0);
  put(expected, 0, 0, 5);
  CHECK(same(shown(*small, 0), expected));
  const auto tiny = with_small_palette(file, 5, 8);
  REQUIRE(tiny.has_value());
  CHECK(tiny->size() == file.size() - 512 + 16);
  // Another kind of file is left alone.
  CHECK(!with_small_palette(one_of_each(), 0, 128));
  CHECK(!with_small_palette(set_of({}, {}), 0, 128));
}
