#include "assets/texture_set.h"

#include "assets/nitro_file.h"
#include "nds/texture_formats.h"

namespace bd::assets {
namespace {

Error corrupt(const std::string& what) { return Error{ErrorCode::Corrupt, "texture set: " + what}; }

}  // namespace

Result<TextureSet> TextureSet::parse(ByteSpan file) {
  auto blocks = nitro_blocks(file, "TEX0");
  if (!blocks) return corrupt(blocks.error().message);
  TextureSet set;
  set.file_ = std::make_shared<const std::vector<std::uint8_t>>(file.begin(), file.end());
  for (const std::size_t block : blocks.value()) {
    // Where the block's parts are, from its start, and their sizes in units
    // of 8 bytes: the texels of all formats but 5; format 5's texels, and
    // its table, half as large; the palettes.
    CheckedReader r(file);
    const std::uint64_t texels = block + std::uint64_t{r.u32(block + 0x14)};
    const std::uint64_t texels_size = std::uint64_t{r.u16(block + 0x0C)} * 8;
    const std::uint64_t texture_list = block + std::uint64_t{r.u16(block + 0x0E)};
    const std::uint64_t blocks_size = std::uint64_t{r.u16(block + 0x1C)} * 8;
    const std::uint64_t blocks_texels = block + std::uint64_t{r.u32(block + 0x24)};
    const std::uint64_t blocks_table = block + std::uint64_t{r.u32(block + 0x28)};
    const std::uint64_t colours_size = std::uint64_t{r.u16(block + 0x30)} * 8;
    const std::uint64_t palette_list = block + std::uint64_t{r.u32(block + 0x34)};
    const std::uint64_t colours = block + std::uint64_t{r.u32(block + 0x38)};
    if (r.failed()) return corrupt("its header runs past the end");

    auto textures = read_named_list(file, texture_list, 8);
    if (!textures) return corrupt("textures: " + textures.error().message);
    for (NamedEntry& entry : textures.value()) {
      const std::uint32_t word = r.u32(entry.at);
      Texture t;
      t.format = (word >> 26) & 7;
      if (t.format == 0) return corrupt("texture " + entry.name + " has no format");
      t.width = 8 << ((word >> 20) & 7);
      t.height = 8 << ((word >> 23) & 7);
      t.transparent_0 = (word >> 29 & 1) != 0;
      const std::uint64_t offset = std::uint64_t{word & 0xFFFF} * 8;
      const std::uint64_t size = static_cast<std::uint64_t>(t.width) * static_cast<std::uint64_t>(t.height) *
                                 nds::texture_formats::kBits[t.format] / 8;
      const bool in_blocks = t.format == 5;
      const std::uint64_t start = (in_blocks ? blocks_texels : texels) + offset;
      if (!in_range(in_blocks ? blocks_size : texels_size, offset, size) || !r.has(start, size) ||
          (in_blocks && !r.has(blocks_table + offset / 2, size / 2)))
        return corrupt("texture " + entry.name + " runs past the end");
      t.texels = static_cast<std::size_t>(start);
      if (in_blocks) t.table = static_cast<std::size_t>(blocks_table + offset / 2);
      t.name = std::move(entry.name);
      set.textures_.push_back(std::move(t));
    }

    auto palettes = read_named_list(file, palette_list, 4);
    if (!palettes) return corrupt("palettes: " + palettes.error().message);
    for (NamedEntry& entry : palettes.value()) {
      const std::uint64_t offset = std::uint64_t{r.u16(entry.at)} * 8;
      if (offset > colours_size || !r.has(colours, colours_size))
        return corrupt("palette " + entry.name + " lies past the end");
      Palette p;
      p.start = static_cast<std::size_t>(colours + offset);
      p.end = static_cast<std::size_t>(colours + colours_size);
      p.block = block;
      p.entry = entry.at;
      p.name = std::move(entry.name);
      set.palettes_.push_back(std::move(p));
    }
  }
  return set;
}

std::optional<std::size_t> TextureSet::find_texture(std::string_view name) const {
  for (std::size_t i = 0; i < textures_.size(); ++i)
    if (textures_[i].name == name) return i;
  return std::nullopt;
}

std::optional<std::size_t> TextureSet::find_palette(std::string_view name) const {
  for (std::size_t i = 0; i < palettes_.size(); ++i)
    if (palettes_[i].name == name) return i;
  return std::nullopt;
}

std::optional<std::size_t> TextureSet::likely_palette(std::size_t texture) const {
  if (texture >= textures_.size() || !textures_[texture].has_palette() || palettes_.empty()) return std::nullopt;
  const std::string& name = textures_[texture].name;
  if (const auto same = find_palette(name)) return same;
  // Names are cut at 16 characters.
  if (const auto with_ending = find_palette((name + "_pl").substr(0, 16))) return with_ending;
  if (palettes_.size() == textures_.size()) return texture;
  return 0;
}

Result<Picture> TextureSet::decode(std::size_t texture, std::optional<std::size_t> palette) const {
  if (texture >= textures_.size() || (palette && *palette >= palettes_.size()))
    return Error{ErrorCode::InvalidArgument, "no such texture or palette"};
  const Texture& t = textures_[texture];
  if (t.has_palette() && !palette) return Error{ErrorCode::NotFound, "texture " + t.name + " has no palette"};
  const std::vector<std::uint8_t>& file = *file_;
  const auto byte_before = [&file](std::uint64_t at, std::size_t end) {
    return at < end ? static_cast<int>(file[static_cast<std::size_t>(at)]) : -1;
  };
  const std::size_t colours = palette ? palettes_[*palette].start : 0, colours_end = palette ? palettes_[*palette].end : 0;
  const auto texel_at = [&](std::uint32_t at) { return byte_before(std::uint64_t{t.texels} + at, file.size()); };
  const auto table_at = [&](std::uint32_t at) { return byte_before(std::uint64_t{t.table} + at, file.size()); };
  const auto colour_at = [&](std::uint32_t at) { return byte_before(std::uint64_t{colours} + at, colours_end); };

  Picture picture;
  picture.width = t.width;
  picture.height = t.height;
  const auto width = static_cast<std::uint32_t>(t.width), height = static_cast<std::uint32_t>(t.height);
  picture.rgba.reserve(std::size_t{width} * height * 4);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const std::uint32_t colour = nds::texture_formats::eight_bits_each(
          nds::texture_formats::texel(t.format, width, x, y, t.transparent_0, texel_at, table_at, colour_at));
      for (unsigned i = 0; i < 4; ++i) picture.rgba.push_back(static_cast<std::uint8_t>(colour >> (8 * i)));
    }
  }
  return picture;
}

}  // namespace bd::assets
