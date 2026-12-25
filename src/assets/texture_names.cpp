#include "assets/texture_names.h"

#include <algorithm>

#include "assets/nitro_file.h"
#include "rom/export_path.h"

namespace bd::assets {
namespace {

std::string lower(std::string text) {
  for (char& c : text)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return text;
}

}  // namespace

std::string FileNames::next(const std::string& name) {
  std::string safe = name;
  std::replace(safe.begin(), safe.end(), '/', '_');
  const auto path = rom::to_export_path(safe.empty() ? "unnamed" : safe);
  safe = path ? path->string() : "_";
  std::string base = lower(safe.substr(0, safe.find('.')));
  static const std::set<std::string> kReserved = {"con", "prn", "aux", "nul"};
  const bool numbered = base.size() == 4 && (base.starts_with("com") || base.starts_with("lpt")) && base[3] >= '0' && base[3] <= '9';
  if (kReserved.contains(base) || numbered) safe = "_" + safe;
  std::string unique = safe;
  for (int n = 2; !used_.insert(lower(unique)).second; ++n) unique = safe + " (" + std::to_string(n) + ")";
  return unique;
}

void UsedPalettes::add(const std::vector<Model>& models) {
  for (const Model& model : models) {
    for (const ModelMaterial& material : model.materials) {
      if (material.texture.empty() || material.palette.empty()) continue;
      std::vector<std::string>& palettes = by_texture_[material.texture];
      if (std::find(palettes.begin(), palettes.end(), material.palette) == palettes.end()) palettes.push_back(material.palette);
    }
  }
}

const std::vector<std::string>* UsedPalettes::of(const std::string& texture) const {
  const auto it = by_texture_.find(texture);
  return it == by_texture_.end() ? nullptr : &it->second;
}

std::vector<NamedPicture> named_pictures(const TextureSet& set, const UsedPalettes& used) {
  std::vector<NamedPicture> pictures;
  FileNames names;
  for (std::size_t i = 0; i < set.textures().size(); ++i) {
    const TextureSet::Texture& texture = set.textures()[i];
    std::vector<std::optional<std::size_t>> palettes;
    if (const auto* its = used.of(texture.name); its != nullptr && texture.has_palette())
      for (const std::string& palette : *its)
        if (const auto index = set.find_palette(palette)) palettes.push_back(index);
    if (palettes.empty()) palettes.push_back(set.likely_palette(i));
    // With other palettes, the picture is there once for each.
    for (std::size_t p = 0; p < palettes.size(); ++p)
      pictures.push_back({names.next(p == 0 ? texture.name : texture.name + "." + set.palettes()[*palettes[p]].name), i, palettes[p]});
  }
  return pictures;
}

std::optional<std::size_t> find_3d_file(ByteSpan content) {
  if (is_nitro_file(content, "BTX0") || is_nitro_file(content, "BMD0")) return 0;
  for (std::size_t at = 4; at <= 0x40 && at < content.size(); at += 4)
    if (is_nitro_file(content.subspan(at), "BMD0")) return at;
  return std::nullopt;
}

}  // namespace bd::assets
