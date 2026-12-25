// The decoder of the game's 3D texture sets (assets/texture_set.h), on sets
// made up here (nitro_writer.h): the seven texture formats, their palettes,
// and damaged files.
#include <cstdint>
#include <string>
#include <vector>

#include "assets/texture_set.h"
#include "damage.h"
#include "nitro_writer.h"
#include "test.h"

namespace {

using bd::assets::Picture;
using bd::assets::TextureSet;
using bd_test::Bytes;

std::uint16_t colour(unsigned r, unsigned g, unsigned b) { return static_cast<std::uint16_t>(r | g << 5 | b << 10); }

// Five bits as eight, as the 3D engine shows them: doubled and one more
// (unless zero), then the top bits repeated.
unsigned shown(unsigned five) {
  const unsigned six = five == 0 ? 0 : five * 2 + 1;
  return six * 4 + six / 16;
}

struct Rgba {
  unsigned r, g, b, a;
  bool operator==(const Rgba&) const = default;
};
Rgba at(const Picture& p, int x, int y) {
  const std::size_t i = static_cast<std::size_t>(y * p.width + x) * 4;
  return {p.rgba.at(i), p.rgba.at(i + 1), p.rgba.at(i + 2), p.rgba.at(i + 3)};
}

const Rgba kClear = {0, 0, 0, 0};
const Rgba kRed = {255, 0, 0, 255}, kGreen = {0, 255, 0, 255}, kBlue = {0, 0, 255, 255}, kWhite = {255, 255, 255, 255};
const std::vector<std::uint16_t> kFour = {colour(31, 0, 0), colour(0, 31, 0), colour(0, 0, 31), colour(31, 31, 31)};

// One texture and one palette, decoded.
Picture decoded(const bd_test::TextureSpec& texture, const std::vector<std::uint16_t>& colours) {
  auto set = TextureSet::parse(bd_test::nitro_file("BTX0", {bd_test::tex0_block({texture}, {{"pal", colours}})}));
  REQUIRE(set.ok());
  REQUIRE(set.value().textures().size() == 1 && set.value().palettes().size() == 1);
  auto picture = set.value().decode(0, texture.format == 7 ? std::optional<std::size_t>() : 0);
  REQUIRE(picture.ok());
  CHECK(picture.value().width == 8 << texture.width_code && picture.value().height == 8 << texture.height_code);
  CHECK(picture.value().rgba.size() ==
        static_cast<std::size_t>(picture.value().width) * static_cast<std::size_t>(picture.value().height) * 4);
  return picture.value();
}

// A set with every format, for the damage test.
Bytes every_format() {
  std::vector<bd_test::TextureSpec> textures;
  const std::size_t bits[8] = {0, 8, 2, 4, 8, 2, 8, 16};
  for (unsigned format = 1; format <= 7; ++format)
    textures.push_back({"texture" + std::to_string(format), format, 0, format % 2, false,
                        bd_test::sample_data((64u << (format % 2)) * bits[format] / 8, format),
                        format == 5 ? bd_test::sample_data(16, 50) : Bytes{}});
  std::vector<std::uint16_t> many(256, 0x1234);
  return bd_test::nitro_file("BTX0", {bd_test::tex0_block(textures, {{"one", many}, {"two", kFour}})});
}

}  // namespace

TEST(texture_set_formats_with_colour_numbers) {
  // Four colours: the lowest two bits are the first texel.
  Bytes texels(16, 0);
  texels[0] = 0b11100100;
  texels[2] = 0b00000001;  // The second line.
  Picture p = decoded({"t", 2, 0, 0, false, texels, {}}, kFour);
  CHECK(at(p, 0, 0) == kRed && at(p, 1, 0) == kGreen && at(p, 2, 0) == kBlue && at(p, 3, 0) == kWhite);
  CHECK(at(p, 0, 1) == kGreen && at(p, 1, 1) == kRed);
  // Colour 0 transparent, when the texture says so.
  p = decoded({"t", 2, 0, 0, true, texels, {}}, kFour);
  CHECK(at(p, 0, 0) == kClear && at(p, 1, 0) == kGreen);

  // 16 colours: the low half of a byte first.
  texels.assign(32, 0);
  texels[0] = 0x31;
  p = decoded({"t", 3, 0, 0, false, texels, {}}, {0, colour(1, 2, 3), 0, colour(31, 0, 0)});
  CHECK((at(p, 0, 0) == Rgba{shown(1), shown(2), shown(3), 255}) && at(p, 1, 0) == kRed);

  // 256 colours, in a texture 16 wide and 8 high: a colour the palette does
  // not reach is transparent.
  texels.assign(128, 0);
  texels[16 + 9] = 2;
  texels[16 + 10] = 200;
  p = decoded({"t", 4, 1, 0, false, texels, {}}, kFour);
  CHECK(at(p, 9, 1) == kBlue && at(p, 10, 1) == kClear && at(p, 0, 0) == kRed);
}

TEST(texture_set_formats_with_an_alpha_of_their_own) {
  // 32 colours, the alpha in the top three bits: 7 is full, 4 is 18 of 31.
  Bytes texels(64, 0);
  texels[0] = 7 << 5 | 1;
  texels[1] = 4 << 5 | 2;
  Picture p = decoded({"t", 1, 0, 0, false, texels, {}}, kFour);
  CHECK(at(p, 0, 0) == kGreen);
  CHECK((at(p, 1, 0) == Rgba{0, 0, 255, shown(18)}));
  CHECK(at(p, 2, 0).a == 0);
  // 8 colours, the alpha in the top five.
  texels[0] = 31 << 3 | 3;
  texels[1] = 5 << 3 | 0;
  p = decoded({"t", 6, 0, 0, false, texels, {}}, kFour);
  CHECK(at(p, 0, 0) == kWhite);
  CHECK((at(p, 1, 0) == Rgba{255, 0, 0, shown(5)}));
}

TEST(texture_set_format_of_direct_colours) {
  Bytes texels(128, 0);
  texels[0] = 0x1F;
  texels[1] = 0x80;  // Red, there.
  texels[2] = 0x1F;
  texels[3] = 0x00;  // Red, but not there.
  const Picture p = decoded({"t", 7, 0, 0, false, texels, {}}, kFour);
  CHECK(at(p, 0, 0) == kRed && at(p, 1, 0).a == 0);
}

TEST(texture_set_format_in_blocks_with_its_table) {
  // Four blocks of 4 by 4, each with colour numbers 0 1 2 3 in its first
  // line, and one of the four ways of making colours 2 and 3 each.
  Bytes texels(16, 0), table;
  for (unsigned block = 0; block < 4; ++block) {
    texels[block * 4] = 0b11100100;
    // The table counts the palette in steps of two colours.
    const unsigned entry = block << 14 | (block == 3 ? 1u : 0u);
    table.push_back(static_cast<std::uint8_t>(entry));
    table.push_back(static_cast<std::uint8_t>(entry >> 8));
  }
  const Picture p = decoded({"t", 5, 0, 0, false, texels, table}, kFour);
  // 0: three colours, and transparent.
  CHECK(at(p, 0, 0) == kRed && at(p, 1, 0) == kGreen && at(p, 2, 0) == kBlue && at(p, 3, 0) == kClear);
  // 1: two colours, half way between them, transparent.
  CHECK(at(p, 4, 0) == kRed && at(p, 5, 0) == kGreen);
  CHECK(at(p, 6, 0).r == at(p, 6, 0).g && at(p, 6, 0).r > 120 && at(p, 6, 0).r < 130 && at(p, 6, 0).a == 255);
  CHECK(at(p, 7, 0) == kClear);
  // 2: four colours.
  CHECK(at(p, 2, 4) == kBlue && at(p, 3, 4) == kWhite);
  // 3: from the third colour on, blue and white: two between, 3 and 5
  // eighths of the way.
  CHECK(at(p, 4, 4) == kBlue && at(p, 5, 4) == kWhite);
  CHECK(at(p, 6, 4).b == 255 && at(p, 6, 4).r > 90 && at(p, 6, 4).r < 100);
  CHECK(at(p, 7, 4).b == 255 && at(p, 7, 4).r > 155 && at(p, 7, 4).r < 165);
}

TEST(texture_set_lists_and_pairs_its_textures_and_palettes) {
  const Bytes texels(16, 0);
  const auto parse = [&](const std::vector<bd_test::PaletteSpec>& palettes) {
    auto set = TextureSet::parse(bd_test::nitro_file(
        "BTX0", {bd_test::tex0_block({{"stone", 2, 0, 0, false, texels, {}}, {"a_long_name_here", 2, 0, 0, true, texels, {}},
                                      {"plain", 7, 0, 0, false, Bytes(128, 0), {}}},
                                     palettes)}));
    REQUIRE(set.ok());
    return set.value();
  };
  TextureSet set = parse({{"x", kFour}, {"a_long_name_here", kFour}, {"stone_pl", {colour(0, 31, 0)}}});
  REQUIRE(set.textures().size() == 3 && set.palettes().size() == 3);
  CHECK(set.find_texture("a_long_name_here") == 1u && !set.find_texture("nothing"));
  CHECK(set.textures()[1].transparent_0 && !set.textures()[0].transparent_0);
  CHECK(set.likely_palette(0) == 2u && set.likely_palette(1) == 1u && !set.likely_palette(2));
  auto stone = set.decode(0, 2);
  REQUIRE(stone.ok());
  CHECK(at(stone.value(), 0, 0) == kGreen);
  // By place when there are as many of each, else the first.
  CHECK(parse({{"x", kFour}, {"y", kFour}, {"z", kFour}}).likely_palette(1) == 1u);
  CHECK(parse({{"x", kFour}, {"y", kFour}}).likely_palette(1) == 0u);
  // Without a palette, a texture that needs one is an error.
  CHECK(!set.decode(0, std::nullopt).ok() && set.decode(2, std::nullopt).ok());
  CHECK(!set.decode(3, 0).ok() && !set.decode(0, 3).ok());
}

TEST(texture_set_reports_damage) {
  CHECK(!TextureSet::parse({}).ok());
  const Bytes good = every_format();
  REQUIRE(TextureSet::parse(good).ok());
  // A set without textures is an empty one.
  auto none = TextureSet::parse(bd_test::nitro_file("BTX0", {}));
  CHECK(none.ok() && none.value().textures().empty());
  for (const std::size_t kept : {8u, 20u, 60u, 200u, 600u}) CHECK(!TextureSet::parse(bd::ByteSpan(good).first(kept)).ok());
  {
    Bytes bad = good;
    bad[20 + 0x0C] = 1;  // The size of the texels, too small for them.
    bad[20 + 0x0D] = 0;
    CHECK(!TextureSet::parse(bad).ok());
  }
  {
    Bytes bad = good;
    bad[20 + 0x34 + 2] = 0x40;  // The palettes' list, far past the end.
    CHECK(!TextureSet::parse(bad).ok());
  }
}

TEST(texture_set_survives_random_damage) {
  bd_test::for_damaged_copies(every_format(), 3000, 1, [](const Bytes& damaged) {
    auto set = TextureSet::parse(damaged);
    if (!set) return;
    for (std::size_t t = 0; t < set.value().textures().size() && t < 8; ++t)
      if (set.value().textures()[t].width <= 128 && set.value().textures()[t].height <= 128)
        (void)set.value().decode(t, set.value().likely_palette(t));
  });
}
