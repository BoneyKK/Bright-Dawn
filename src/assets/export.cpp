#include "assets/export.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <system_error>
#include <utility>

#include "assets/gltf.h"
#include "assets/model.h"
#include "assets/nitro_file.h"
#include "assets/skeletal_animation.h"
#include "assets/sound_files.h"
#include "assets/texture_set.h"
#include "gfx/png_file.h"
#include "rom/export_path.h"
#include "rom/file_format.h"
#include "rom/narc.h"
#include "rom/sdat.h"

namespace bd::assets {
namespace {

namespace fs = std::filesystem;
using rom::FileFormat;

// Bounds for a damaged or made-up ROM, whose archives could name the same
// bytes again and again. The game has about 28,000 files with those in
// archives, and archives in archives fourteen deep.
constexpr std::size_t kMostOpened = 1000000, kMostWritten = 500000, kMostNotes = 100000, kMostProblems = 20;
constexpr std::uint64_t kMostUnpacked = std::uint64_t{16} << 30;
constexpr int kMostDepth = 16, kMostLayers = 4;

constexpr const char* kNote =
    "These files were made from the game's data in your own copy of the game.\n"
    "They are for your own use only. Do not share them, and do not put them in\n"
    "the Bright Dawn repository or attach them to an issue.\n";

std::string lower(std::string text) {
  for (char& c : text)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return text;
}

// A name from a file of the game as a file name: without a folder, not one
// Windows keeps for itself, and not one given before (where upper and lower
// case are the same).
class FileNames {
 public:
  std::string next(const std::string& name) {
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

 private:
  std::set<std::string> used_;
};

std::string four_digits(std::size_t n) {
  char text[24];
  std::snprintf(text, sizeof text, "%04zu", n);
  return text;
}

// A file of the ROM, or in an archive of it.
struct Source {
  std::string label;  // Its path, for messages.
  fs::path folder;    // Where what is in it goes.
  bool wanted = true;  // Else only what it has for others is of use.
};

struct SetFile {
  Source source;
  TextureSet set;
};
struct ModelFile {
  Source source;
  std::vector<Model> models;
  std::optional<std::size_t> own_set;
};
struct AnimationFile {
  Source source;
  std::vector<SkeletalAnimation> animations;
};
struct Archive {
  Source source;
  ByteSpan data;  // As it is in the ROM or the archive around it.
};

// What lies together, in a folder or an archive.
struct Group {
  Group* around = nullptr;
  int depth = 0;
  std::vector<SetFile> sets;
  std::vector<ModelFile> models;
  std::vector<AnimationFile> animations;
  std::vector<Archive> archives;
  // The texture sets in those archives, once they were looked for.
  std::optional<std::vector<TextureSet>> archived_sets;
};

class Exporter {
 public:
  Exporter(const rom::Rom& rom, const fs::path& out) : rom_(rom), out_(out) {}
  Result<ExportCounts> run(std::string_view path);

 private:
  // The content of a file without its compression, and what it is.
  struct Content {
    FileFormat format = FileFormat::Unknown;
    ByteSpan data;
    std::vector<std::uint8_t> unpacked;
  };
  Result<Content> open(ByteSpan data);
  Status collect(Group& group, const Source& source, ByteSpan data);
  Status finish(Group& group);
  Status write_models(Group& group);
  Status write_textures(const Group& group);
  Status write_sounds(const Source& source, ByteSpan sdat);
  std::optional<Picture> find_texture(Group& group, const ModelFile& file, const std::string& texture,
                                      const std::string& palette);
  const std::vector<TextureSet>& archived_sets(Group& group);
  Status write(const fs::path& file, ByteSpan data);

  void note(const std::string& label, const std::string& text) {
    if (notes_.size() < kMostNotes) notes_.push_back(label + ": " + text);
  }
  void problem(const std::string& label, const std::string& text) {
    ++counts_.failed;
    if (counts_.problems.size() < kMostProblems) counts_.problems.push_back(label + ": " + text);
    note(label, text);
  }

  const rom::Rom& rom_;
  const fs::path& out_;
  ExportCounts counts_;
  std::vector<std::string> notes_;
  std::size_t opened_ = 0, written_ = 0;
  std::uint64_t unpacked_ = 0;
};

Status Exporter::write(const fs::path& file, ByteSpan data) {
  if (++written_ > kMostWritten) return Error{ErrorCode::Corrupt, "the ROM holds more than a real one"};
  const fs::path path = out_ / file;
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  if (ec) return Error{ErrorCode::Io, "cannot create folder " + path.parent_path().string() + ": " + ec.message()};
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
  stream.close();
  if (!stream) return Error{ErrorCode::Io, "cannot write " + path.string()};
  return {};
}

Result<Exporter::Content> Exporter::open(ByteSpan data) {
  if (++opened_ > kMostOpened) return Error{ErrorCode::Corrupt, "the ROM holds more than a real one"};
  Content content;
  content.data = data;
  for (int layer = 0;; ++layer) {
    content.format = rom::sniff(content.data).format;
    if (!rom::is_compression(content.format) || layer == kMostLayers) break;
    auto inner = rom::decompress(content.format, content.data);
    if (!inner) break;
    unpacked_ += inner.value().size();
    if (unpacked_ > kMostUnpacked) return Error{ErrorCode::Corrupt, "the ROM holds more than a real one"};
    content.unpacked = std::move(inner.value());
    content.data = content.unpacked;
  }
  // The game's .cbmdl files: a small table, then a model.
  if (content.format == FileFormat::Unknown) {
    for (std::size_t at = 4; at <= 0x40 && at < content.data.size(); at += 4) {
      if (!is_nitro_file(content.data.subspan(at), "BMD0")) continue;
      content.data = content.data.subspan(at);
      content.format = FileFormat::Nsbmd;
      break;
    }
  }
  return content;
}

// Reads a file and puts it with the others of its group; sounds go out at
// once.
Status Exporter::collect(Group& group, const Source& source, ByteSpan data) {
  auto opened = open(data);
  if (!opened) return opened.error();
  const Content& content = opened.value();
  switch (content.format) {
    case FileFormat::Narc:
      group.archives.push_back({source, data});
      return {};
    case FileFormat::Nsbtx:
    case FileFormat::Nsbmd: {
      std::optional<std::size_t> own;
      auto set = TextureSet::parse(content.data);
      if (!set) {
        if (source.wanted) problem(source.label, set.error().message);
      } else if (!set.value().textures().empty()) {
        own = group.sets.size();
        group.sets.push_back({source, std::move(set.value())});
      }
      if (content.format == FileFormat::Nsbtx) return {};
      auto models = read_models(content.data);
      if (models) group.models.push_back({source, std::move(models.value()), own});
      else if (source.wanted) problem(source.label, models.error().message);
      return {};
    }
    case FileFormat::Nsbca: {
      auto animations = read_skeletal_animations(content.data);
      if (animations) group.animations.push_back({source, std::move(animations.value())});
      else if (source.wanted) problem(source.label, animations.error().message);
      return {};
    }
    case FileFormat::Sdat: return source.wanted ? write_sounds(source, content.data) : Status();
    default:
      if (source.wanted) ++counts_.other;
      return {};
  }
}

// The texture sets right in the archives of a group.
const std::vector<TextureSet>& Exporter::archived_sets(Group& group) {
  if (group.archived_sets) return *group.archived_sets;
  std::vector<TextureSet>& sets = group.archived_sets.emplace();
  for (const Archive& archive : group.archives) {
    auto opened = open(archive.data);
    if (!opened) break;  // Past the bounds: the next file says so.
    auto narc = rom::Narc::parse(opened.value().data);
    if (!narc) continue;
    for (std::size_t i = 0; i < narc.value().file_count(); ++i) {
      auto inside = open(narc.value().file(i));
      if (!inside) return sets;
      if (inside.value().format != FileFormat::Nsbtx) continue;
      if (auto set = TextureSet::parse(inside.value().data)) sets.push_back(std::move(set.value()));
    }
  }
  return sets;
}

std::optional<Picture> Exporter::find_texture(Group& group, const ModelFile& file, const std::string& texture,
                                              const std::string& palette) {
  const auto from = [&](const TextureSet& set) -> std::optional<Picture> {
    const auto index = set.find_texture(texture);
    if (!index) return std::nullopt;
    auto colours = set.find_palette(palette);
    if (!colours) colours = set.likely_palette(*index);
    auto picture = set.decode(*index, colours);
    return picture ? std::optional(std::move(picture.value())) : std::nullopt;
  };
  if (file.own_set)
    if (auto picture = from(group.sets[*file.own_set].set)) return picture;
  for (const Group* g = &group; g != nullptr; g = g->around)
    for (const SetFile& set : g->sets)
      if (auto picture = from(set.set)) return picture;
  // The world map's parts and its textures lie in archives beside each
  // other, in one archive around them all. (Not looked for in a folder's
  // archives, which have nothing to do with each other.)
  if (group.around != nullptr && group.around->depth > 0)
    for (const TextureSet& set : archived_sets(*group.around))
      if (auto picture = from(set)) return picture;
  return std::nullopt;
}

Status Exporter::write_models(Group& group) {
  // The model each animation is for.
  std::map<const Model*, std::vector<std::pair<const AnimationFile*, const SkeletalAnimation*>>> moves;
  for (const AnimationFile& file : group.animations) {
    for (const SkeletalAnimation& animation : file.animations) {
      const Model *named = nullptr, *fits = nullptr;
      std::size_t fitting = 0;
      for (const ModelFile& models : group.models) {
        for (const Model& model : models.models) {
          if (model.nodes.size() != animation.nodes.size()) continue;
          ++fitting;
          fits = &model;
          if (named == nullptr && model.name == animation.name) named = &model;
        }
      }
      if (named == nullptr && fitting == 1) named = fits;
      if (named != nullptr) {
        moves[named].push_back({&file, &animation});
      } else if (file.source.wanted) {
        ++counts_.lone_animations;
        note(file.source.label, "no model was found for the animation " + animation.name + ".");
      }
    }
  }

  for (const ModelFile& file : group.models) {
    FileNames names;
    for (const Model& model : file.models) {
      const auto its = moves.find(&model);
      // Asked for: the model, or an animation of it.
      bool wanted = file.source.wanted;
      std::vector<const SkeletalAnimation*> animations;
      std::vector<SkeletalAnimation> renamed;
      if (its != moves.end()) {
        for (const auto& [from, animation] : its->second) wanted = wanted || from->source.wanted;
        // Many animations of a model can have the same name.
        FileNames animation_names;
        renamed.reserve(its->second.size());
        if (wanted) {
          for (const auto& [from, animation] : its->second) {
            const std::string name = animation_names.next(animation->name);
            if (name == animation->name) {
              animations.push_back(animation);
            } else {
              renamed.push_back(*animation);
              renamed.back().name = name;
              animations.push_back(&renamed.back());
            }
          }
        }
      }
      const std::string name = names.next(model.name);
      if (!wanted) continue;
      bool missing = false;
      auto gltf = write_gltf(model, [&](const std::string& texture, const std::string& palette) {
        auto picture = find_texture(group, file, texture, palette);
        missing = missing || !picture;
        return picture;
      }, animations);
      if (!gltf) {
        problem(file.source.label, gltf.error().message);
        continue;
      }
      const fs::path at = file.source.folder / (name + ".glb");
      if (auto s = write(at, gltf.value().bytes); !s) return s;
      ++counts_.models;
      counts_.animations += animations.size();
      if (missing) ++counts_.untextured;
      for (const std::string& text : model.notes) note(at.generic_string(), text);
      for (const std::string& text : gltf.value().notes) note(at.generic_string(), text);
    }
  }
  return {};
}

Status Exporter::write_textures(const Group& group) {
  // The palettes the models' materials use with each texture.
  std::map<std::string, std::vector<std::string>> used;
  for (const ModelFile& file : group.models) {
    for (const Model& model : file.models) {
      for (const ModelMaterial& material : model.materials) {
        if (material.texture.empty() || material.palette.empty()) continue;
        std::vector<std::string>& palettes = used[material.texture];
        if (std::find(palettes.begin(), palettes.end(), material.palette) == palettes.end()) palettes.push_back(material.palette);
      }
    }
  }
  for (const SetFile& file : group.sets) {
    if (!file.source.wanted) continue;
    FileNames names;
    for (std::size_t i = 0; i < file.set.textures().size(); ++i) {
      const TextureSet::Texture& texture = file.set.textures()[i];
      std::vector<std::optional<std::size_t>> palettes;
      if (texture.has_palette())
        if (const auto it = used.find(texture.name); it != used.end())
          for (const std::string& palette : it->second)
            if (const auto index = file.set.find_palette(palette)) palettes.push_back(index);
      if (palettes.empty()) palettes.push_back(file.set.likely_palette(i));
      for (std::size_t p = 0; p < palettes.size(); ++p) {
        auto picture = file.set.decode(i, palettes[p]);
        if (!picture) {
          problem(file.source.label, picture.error().message);
          continue;
        }
        const Picture& shown = picture.value();
        std::vector<std::uint32_t> pixels(shown.rgba.size() / 4);
        for (std::size_t n = 0; n < pixels.size(); ++n) pixels[n] = le32(shown.rgba, n * 4);
        // With other palettes, the picture is there once for each.
        const std::string name = names.next(p == 0 ? texture.name : texture.name + "." + file.set.palettes()[*palettes[p]].name);
        const std::vector<std::uint8_t> png = gfx::png_bytes(shown.width, shown.height, pixels.data());
        if (auto s = write(file.source.folder / (name + ".png"), png); !s) return s;
        ++counts_.textures;
      }
    }
  }
  return {};
}

Status Exporter::write_sounds(const Source& source, ByteSpan sdat) {
  auto archives = rom::sdat_files(sdat, rom::SdatFileKind::WaveArchive);
  auto streams = rom::sdat_files(sdat, rom::SdatFileKind::Stream);
  if (!archives || !streams) {
    problem(source.label, (!archives ? archives.error() : streams.error()).message);
    return {};
  }
  FileNames names;
  for (const rom::SdatFile& archive : archives.value()) {
    const std::string name = names.next(archive.name.empty() ? four_digits(archive.index) : archive.name);
    const std::string label = source.label + " " + name;
    auto offsets = wave_archive_offsets(archive.data);
    if (!offsets) {
      problem(label, offsets.error().message);
      continue;
    }
    for (std::size_t i = 0; i < offsets.value().size(); ++i) {
      if (offsets.value()[i] == 0) continue;
      auto sound = sound_at(archive.data, offsets.value()[i]);
      if (!sound) {
        problem(label + " " + std::to_string(i), sound.error().message);
        continue;
      }
      if (auto s = write(source.folder / "waves" / name / (four_digits(i) + ".wav"), wav_bytes(sound.value())); !s) return s;
      ++counts_.waves;
    }
  }
  names = {};
  for (const rom::SdatFile& stream : streams.value()) {
    const std::string name = names.next(stream.name.empty() ? four_digits(stream.index) : stream.name);
    auto sound = read_stream(stream.data);
    if (!sound) {
      problem(source.label + " " + name, sound.error().message);
      continue;
    }
    if (auto s = write(source.folder / "streams" / (name + ".wav"), wav_bytes(sound.value())); !s) return s;
    ++counts_.streams;
  }
  return {};
}

// Writes what a group has, then what is in its archives.
Status Exporter::finish(Group& group) {
  if (auto s = write_models(group); !s) return s;
  if (auto s = write_textures(group); !s) return s;
  group.models.clear();
  group.animations.clear();
  for (const Archive& archive : group.archives) {
    if (!archive.source.wanted) continue;
    if (group.depth + 1 >= kMostDepth) {
      problem(archive.source.label, "archives in archives, too deep");
      continue;
    }
    auto opened = open(archive.data);
    if (!opened) return opened.error();
    auto narc = rom::Narc::parse(opened.value().data);
    if (!narc) {
      problem(archive.source.label, narc.error().message);
      continue;
    }
    Group inside;
    inside.around = &group;
    inside.depth = group.depth + 1;
    for (std::size_t i = 0; i < narc.value().file_count(); ++i) {
      const std::string number = four_digits(i);
      const Source source{archive.source.label + ", file " + std::to_string(i), archive.source.folder / number, true};
      if (auto s = collect(inside, source, narc.value().file(i)); !s) return s;
    }
    if (auto s = finish(inside); !s) return s;
  }
  return {};
}

Result<ExportCounts> Exporter::run(std::string_view path) {
  std::string wanted(path);
  std::replace(wanted.begin(), wanted.end(), '\\', '/');
  while (wanted.starts_with("./")) wanted.erase(0, 2);
  while (!wanted.empty() && wanted.front() == '/') wanted.erase(0, 1);
  while (!wanted.empty() && wanted.back() == '/') wanted.pop_back();
  if (wanted == ".") wanted.clear();

  // The ROM's folders with something asked for, with all their files.
  std::map<std::string, std::vector<std::pair<const rom::NamedFile*, bool>>> folders;
  bool any = false;
  for (const rom::NamedFile& file : rom_.fs().named_files()) {
    const bool chosen = wanted.empty() || file.path == wanted || file.path.starts_with(wanted + "/");
    any = any || chosen;
    const std::size_t slash = file.path.rfind('/');
    folders[slash == std::string::npos ? std::string() : file.path.substr(0, slash)].push_back({&file, chosen});
  }
  if (!any) return Error{ErrorCode::NotFound, "no such file or folder in the ROM: " + wanted};

  for (const auto& [name, files] : folders) {
    if (std::none_of(files.begin(), files.end(), [](const auto& f) { return f.second; })) continue;
    Group group;
    for (const auto& [file, chosen] : files) {
      const auto folder = rom::to_export_path(file->path);
      if (!folder) {
        if (chosen) problem(file->path, "its name cannot be used here");
        continue;
      }
      auto data = rom_.file(file->file_id);
      if (!data) {
        if (chosen) problem(file->path, data.error().message);
        continue;
      }
      if (auto s = collect(group, {file->path, *folder, chosen}, data.value()); !s) return s.error();
    }
    if (auto s = finish(group); !s) return s.error();
  }

  std::string text = kNote;
  if (!notes_.empty()) text += "\nWhat was left out or could not be read:\n\n";
  for (const std::string& line : notes_) text += line + "\n";
  if (auto s = write(kExportNoteFile, {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()}); !s) return s.error();
  return std::move(counts_);
}

}  // namespace

Result<ExportCounts> export_files(const rom::Rom& rom, std::string_view path, const std::filesystem::path& out) {
  return Exporter(rom, out).run(path);
}

}  // namespace bd::assets
