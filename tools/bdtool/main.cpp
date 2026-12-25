// bdtool: inspects a user-supplied ROM. It validates the image, lists and
// classifies its contents, and extracts files into the per-user data
// directory. It never writes into the source tree unless told to.
#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "assets/export.h"
#include "core/checksum.h"
#include "core/version.h"
#include "mods/mod.h"
#include "mods/replacements.h"
#include "nds/bios_rom.h"
#include "platform/paths.h"
#include "rom/export_path.h"
#include "rom/file_format.h"
#include "rom/game_id.h"
#include "rom/narc.h"
#include "rom/pack.h"
#include "rom/program_code.h"
#include "rom/rom.h"

// In boot.cpp.
int cmd_boot(const std::filesystem::path& source, std::uint64_t instruction_limit, std::uint64_t frame_limit,
             const std::filesystem::path& wireframe, const std::filesystem::path& picture,
             const std::filesystem::path& screens);

namespace {

using bd::ByteSpan;
using bd::rom::Rom;

constexpr int kExitOk = 0;
constexpr int kExitFailure = 1;
constexpr int kExitUsage = 2;

void print_usage(std::FILE* out) {
  std::fputs(
      "bdtool " BD_VERSION " - ROM inspection tool for the Bright Dawn project\n"
      "\n"
      "Usage:\n"
      "  bdtool validate <rom>            Check that <rom> is a usable copy of\n"
      "                                   Golden Sun: Dark Dawn (exit status 0 if so)\n"
      "  bdtool info <rom>                Show header, program and overlay details\n"
      "  bdtool list <rom>                List every file in the ROM file system\n"
      "  bdtool survey <rom> [--top N]    Classify the ROM's contents by format,\n"
      "                                   looking inside archives and compressed files\n"
      "  bdtool extract <rom> [options] [PATH...]\n"
      "                                   Extract files (all files when no PATH is given)\n"
      "      --out DIR                    Destination (default: per-user data directory)\n"
      "      --code                       Also write decompressed program code and a\n"
      "                                   manifest of where each file loads\n"
      "      --code-only                  Only the program code and its manifest\n"
      "      --members                    An archive as a folder with its members in it,\n"
      "                                   as mods replace them\n"
      "  bdtool export <rom> PATH OUT     Write the textures (PNG), models with their\n"
      "                                   animations (glTF, .glb) and sampled sounds (WAV)\n"
      "                                   of the ROM's file or folder PATH (\"/\" for all)\n"
      "                                   into the folder OUT. They are the game's data:\n"
      "                                   for your own use only, never to be shared, put in\n"
      "                                   the repository or attached to an issue\n"
      "  bdtool mods <rom> [FOLDER]       Which of the game's files the mods in FOLDER\n"
      "                                   replace, and what of them is not used and why.\n"
      "                                   FOLDER is one mod or a folder of mods (default:\n"
      "                                   \"mods\" in the per-user data directory)\n"
      "  bdtool pack <lz10|lz11|lz40> <file> <new file>\n"
      "                                   Compress a file the way the game's files are\n"
      "  bdtool boot <rom or code directory> [--instructions N] [--frames F]\n"
      "                                   Run the game's start-up code in the interpreter\n"
      "                                   and report what it asks of the machine (a\n"
      "                                   development diagnostic; stops after N\n"
      "                                   instructions or F frames, default one\n"
      "                                   thousand million and 600, whichever\n"
      "                                   comes first; that can take a minute)\n"
      "      --wireframe FILE             Also write the outlines of the polygons of the\n"
      "                                   last 3D frame the game sent, as an SVG picture\n"
      "      --picture FILE               Also draw that frame's polygons and write the\n"
      "                                   3D layer alone, as a BMP picture\n"
      "      --screens FILE               Also write the two screens as last shown, the\n"
      "                                   top one above the bottom one, as a BMP picture\n"
      "\n"
      "You must supply your own legally obtained ROM. Nothing is downloaded.\n",
      out);
}

// Text from the ROM is untrusted; keep control characters off the terminal.
std::string printable(std::string_view text) {
  std::string out;
  for (char ch : text) {
    const auto c = static_cast<unsigned char>(ch);
    out += (c >= 0x20 && c < 0x7F) ? ch : '?';
  }
  return out;
}

std::string human_size(std::uint64_t bytes) {
  char text[32];
  if (bytes >= 1024ull * 1024) {
    std::snprintf(text, sizeof text, "%.2f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else if (bytes >= 1024) {
    std::snprintf(text, sizeof text, "%.1f KiB", static_cast<double>(bytes) / 1024.0);
  } else {
    std::snprintf(text, sizeof text, "%" PRIu64 " B", bytes);
  }
  return text;
}

int report(const bd::Error& error) {
  std::fprintf(stderr, "error: %s\n", error.message.c_str());
  return kExitFailure;
}

void print_warnings(const Rom& rom) {
  for (const std::string& warning : rom.warnings())
    std::fprintf(stderr, "warning: %s\n", warning.c_str());
}

// Notes on stderr when the ROM is some other DS game. Inspection commands
// still work on it, which is useful for testing the tool itself.
void note_if_other_game(const Rom& rom) {
  if (bd::rom::identify_title(rom.header()) == nullptr) {
    std::fprintf(stderr, "note: game code %s is not a known release of Golden Sun: Dark Dawn\n",
                 printable(rom.header().game_code).c_str());
  }
}

int cmd_validate(const std::filesystem::path& path) {
  auto rom = Rom::open(path);
  if (!rom) return report(rom.error());
  if (auto status = bd::rom::require_dark_dawn(rom.value().header()); !status)
    return report(status.error());
  print_warnings(rom.value());
  if (auto arm9 = rom.value().arm9_decompressed(); !arm9) return report(arm9.error());
  std::size_t wrong_size = 0;
  for (const auto& overlay : rom.value().arm9_overlays()) {
    auto image = rom.value().load_overlay(overlay);
    if (!image) return report(image.error());
    if (image.value().data.size() != overlay.ram_size) ++wrong_size;
  }
  if (wrong_size != 0) {
    std::fprintf(stderr,
                 "warning: %zu overlay(s) did not decode to the size the overlay table gives\n",
                 wrong_size);
  }
  const auto* title = bd::rom::identify_title(rom.value().header());
  std::printf("OK: Golden Sun: Dark Dawn (%s), game code %s, revision %u\n",
              bd::rom::to_string(title->region), rom.value().header().game_code.c_str(),
              static_cast<unsigned>(rom.value().header().rom_version));
  return kExitOk;
}

int cmd_info(const std::filesystem::path& path) {
  auto opened = Rom::open(path);
  if (!opened) return report(opened.error());
  const Rom& rom = opened.value();
  const auto& h = rom.header();
  print_warnings(rom);

  std::printf("File:           %s\n", path.string().c_str());
  std::printf("Size:           %zu bytes (%s), CRC32 %08" PRIX32 "\n", rom.bytes().size(),
              human_size(rom.bytes().size()).c_str(), bd::crc32(rom.bytes()));
  std::printf("Title:          %s\n", printable(h.title).c_str());
  if (const auto* title = bd::rom::identify_title(h)) {
    std::printf("Game code:      %s -> Golden Sun: Dark Dawn (%s)\n", h.game_code.c_str(),
                bd::rom::to_string(title->region));
  } else {
    std::printf("Game code:      %s -> NOT a known release of Golden Sun: Dark Dawn\n",
                printable(h.game_code).c_str());
  }
  std::printf("Maker code:     %s\n", printable(h.maker_code).c_str());
  std::printf("ROM revision:   %u\n", static_cast<unsigned>(h.rom_version));
  std::printf("Cartridge:      %s chip, %s used\n", human_size(h.chip_size()).c_str(),
              human_size(h.used_rom_size).c_str());

  std::printf("ARM9 program:   %u bytes at ROM 0x%08" PRIX32 ", loads at 0x%08" PRIX32
              ", entry 0x%08" PRIX32 "\n",
              static_cast<unsigned>(h.arm9.size), h.arm9.rom_offset, h.arm9.ram_address,
              h.arm9.entry_address);
  if (const auto& params = rom.module_params()) {
    std::printf("  SDK version:  %u.%u (revision %u, raw 0x%08" PRIX32 ")\n", params->sdk_major(),
                params->sdk_minor(), params->sdk_revision(), params->sdk_version);
    if (params->compressed_static_end != 0) {
      auto arm9 = rom.arm9_decompressed();
      if (!arm9) return report(arm9.error());
      std::printf("  Compressed:   yes, %zu bytes once decompressed\n", arm9.value().size());
    } else {
      std::printf("  Compressed:   no\n");
    }
  }
  const char* secure = rom.secure_area() == bd::rom::SecureArea::Decrypted   ? "decrypted"
                       : rom.secure_area() == bd::rom::SecureArea::Encrypted ? "encrypted"
                                                                             : "not present";
  std::printf("  Secure area:  %s\n", secure);
  std::printf("ARM7 program:   %u bytes at ROM 0x%08" PRIX32 ", loads at 0x%08" PRIX32 "\n",
              static_cast<unsigned>(h.arm7.size), h.arm7.rom_offset, h.arm7.ram_address);

  // Decode every overlay: this both reports how they are stored and checks
  // each result against the size the overlay table says is loaded.
  std::size_t raw = 0, blz = 0, lz40 = 0, size_matches = 0;
  std::uint64_t loaded_bytes = 0;
  std::uint64_t stored_bytes = 0;
  for (const auto& overlay : rom.arm9_overlays()) {
    auto image = rom.load_overlay(overlay);
    if (!image) return report(image.error());
    switch (image.value().encoding) {
      case bd::rom::OverlayEncoding::Raw: ++raw; break;
      case bd::rom::OverlayEncoding::Blz: ++blz; break;
      case bd::rom::OverlayEncoding::Lz40: ++lz40; break;
    }
    if (image.value().data.size() == overlay.ram_size) ++size_matches;
    loaded_bytes += overlay.ram_size;
    stored_bytes += rom.fs().ranges()[overlay.file_id].size;
  }
  std::printf("ARM9 overlays:  %zu, %s stored, %s when loaded\n", rom.arm9_overlays().size(),
              human_size(stored_bytes).c_str(), human_size(loaded_bytes).c_str());
  if (!rom.arm9_overlays().empty()) {
    std::printf("  Stored as:    %zu LZ40, %zu BLZ, %zu uncompressed\n", lz40, blz, raw);
    std::printf("  Size check:   %zu of %zu decode to exactly the size the overlay table gives\n",
                size_matches, rom.arm9_overlays().size());
  }
  std::printf("ARM7 overlays:  %zu\n", rom.arm7_overlays().size());
  std::printf("File system:    %zu named files in %zu directories, %zu file IDs in total\n",
              rom.fs().named_files().size(), rom.fs().directory_count(),
              rom.fs().ranges().size());
  return kExitOk;
}

int cmd_list(const std::filesystem::path& path) {
  auto opened = Rom::open(path);
  if (!opened) return report(opened.error());
  const Rom& rom = opened.value();
  print_warnings(rom);
  note_if_other_game(rom);
  for (const auto& file : rom.fs().named_files()) {
    const auto& range = rom.fs().ranges()[file.file_id];
    std::printf("%5u  %10u  %s\n", static_cast<unsigned>(file.file_id),
                static_cast<unsigned>(range.size), printable(file.path).c_str());
  }
  return kExitOk;
}

std::string extension_of(std::string_view path) {
  const std::size_t slash = path.rfind('/');
  const std::string_view leaf = slash == std::string_view::npos ? path : path.substr(slash + 1);
  const std::size_t dot = leaf.rfind('.');
  if (dot == std::string_view::npos || dot == 0 || dot + 1 == leaf.size()) return "(none)";
  std::string ext(leaf.substr(dot));
  for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return printable(ext);
}

struct Tally {
  std::size_t count = 0;
  std::uint64_t bytes = 0;
};

// Rows sorted by total size, largest first.
std::vector<std::pair<std::string, Tally>> by_size(const std::map<std::string, Tally>& tallies) {
  std::vector<std::pair<std::string, Tally>> rows(tallies.begin(), tallies.end());
  std::stable_sort(rows.begin(), rows.end(),
                   [](const auto& a, const auto& b) { return a.second.bytes > b.second.bytes; });
  return rows;
}

// Walks the ROM's files, descending through compression and into archives.
class Survey {
 public:
  struct Sized {
    std::uint32_t size;
    std::string path;
    std::string format;
  };

  void add_rom_file(const std::string& path, ByteSpan data) {
    const std::string label = visit(data, rom_formats_, 0);
    ++by_extension_[extension_of(path)].count;
    by_extension_[extension_of(path)].bytes += data.size();
    files_.push_back(Sized{static_cast<std::uint32_t>(data.size()), path, label});
    total_bytes_ += data.size();
  }

  void print(const Rom& rom, std::size_t top) {
    std::printf("Game code %s, revision %u: %zu named files, %s\n\n",
                printable(rom.header().game_code).c_str(),
                static_cast<unsigned>(rom.header().rom_version), files_.size(),
                human_size(total_bytes_).c_str());

    std::printf("Files in the ROM file system, by detected format\n");
    print_formats(rom_formats_);

    std::printf("\nMembers of archives, by detected format\n");
    std::printf("  (%zu archive(s) opened, %zu member(s)", archives_, members_);
    if (broken_archives_ != 0) std::printf("; %zu archive(s) could not be read", broken_archives_);
    if (too_deep_archives_ != 0)
      std::printf("; %zu archive(s) nested too deeply to open", too_deep_archives_);
    std::printf(")\n");
    if (!member_formats_.empty()) print_formats(member_formats_);

    std::printf("\nBy file extension\n");
    std::printf("  %-18s %7s %12s\n", "extension", "files", "size");
    print_top(by_extension_, 18, top);

    if (!unknown_leads_.empty()) {
      std::printf("\nLeading bytes of unrecognised data (after decompression, archives included)\n");
      std::printf("  %-28s %7s %12s\n", "first four bytes", "items", "size");
      print_top(unknown_leads_, 28, top);
    }

    std::stable_sort(files_.begin(), files_.end(),
                     [](const Sized& a, const Sized& b) { return a.size > b.size; });
    std::printf("\nLargest files\n");
    for (std::size_t i = 0; i < files_.size() && i < top; ++i) {
      std::printf("  %12s  %-24s %s\n", human_size(files_[i].size).c_str(),
                  files_[i].format.c_str(), printable(files_[i].path).c_str());
    }
  }

 private:
  // Archives nested deeper than this are reported but not opened.
  static constexpr int kMaxDepth = 8;
  static constexpr int kMaxLayers = 4;

  std::string visit(ByteSpan data, std::map<std::string, Tally>& tallies, int depth) {
    using bd::rom::FileFormat;
    // Peel off compression, which the game sometimes applies more than once,
    // until the content itself is reached.
    std::vector<std::uint8_t> unpacked;
    ByteSpan payload = data;
    std::string label;
    FileFormat format = FileFormat::Unknown;
    for (int layer = 0;; ++layer) {
      format = bd::rom::sniff(payload).format;
      if (!label.empty()) label += " > ";
      label += bd::rom::name(format);
      if (!bd::rom::is_compression(format) || layer == kMaxLayers) break;
      auto decoded = bd::rom::decompress(format, payload);
      if (!decoded) break;
      unpacked = std::move(decoded.value());
      payload = unpacked;
    }
    notes_[label] = bd::rom::description(format);
    ++tallies[label].count;
    tallies[label].bytes += data.size();

    if (format == FileFormat::Unknown) {
      // A value shared by many items is very likely the signature of a
      // game-specific format.
      char lead[40] = "(shorter than 4 bytes)";
      if (payload.size() >= 4) {
        char ascii[5];
        for (int i = 0; i < 4; ++i)
          ascii[i] = (payload[i] >= 0x20 && payload[i] < 0x7F) ? static_cast<char>(payload[i]) : '.';
        ascii[4] = '\0';
        std::snprintf(lead, sizeof lead, "%02X %02X %02X %02X  \"%s\"", payload[0], payload[1],
                      payload[2], payload[3], ascii);
      }
      ++unknown_leads_[lead].count;
      unknown_leads_[lead].bytes += payload.size();
    } else if (format == FileFormat::Narc) {
      const auto archive = bd::rom::Narc::parse(payload);
      if (depth >= kMaxDepth) {
        ++too_deep_archives_;
      } else if (!archive) {
        ++broken_archives_;
      } else {
        ++archives_;
        members_ += archive.value().file_count();
        for (std::size_t i = 0; i < archive.value().file_count(); ++i)
          visit(archive.value().file(i), member_formats_, depth + 1);
      }
    }
    return label;
  }

  void print_formats(const std::map<std::string, Tally>& tallies) {
    std::printf("  %-24s %7s %12s  %s\n", "format", "items", "size", "meaning");
    for (const auto& [label, tally] : by_size(tallies)) {
      std::printf("  %-24s %7zu %12s  %s\n", label.c_str(), tally.count,
                  human_size(tally.bytes).c_str(), notes_[label].c_str());
    }
  }

  static void print_top(const std::map<std::string, Tally>& tallies, int width, std::size_t top) {
    std::size_t shown = 0;
    for (const auto& [key, tally] : by_size(tallies)) {
      if (shown++ == top) break;
      std::printf("  %-*s %7zu %12s\n", width, key.c_str(), tally.count,
                  human_size(tally.bytes).c_str());
    }
  }

  std::map<std::string, Tally> rom_formats_;
  std::map<std::string, Tally> member_formats_;
  std::map<std::string, Tally> by_extension_;
  std::map<std::string, Tally> unknown_leads_;
  std::map<std::string, std::string> notes_;
  std::vector<Sized> files_;
  std::uint64_t total_bytes_ = 0;
  std::size_t archives_ = 0;
  std::size_t broken_archives_ = 0;
  std::size_t too_deep_archives_ = 0;
  std::size_t members_ = 0;
};

int cmd_survey(const std::filesystem::path& path, std::size_t top) {
  auto opened = Rom::open(path);
  if (!opened) return report(opened.error());
  const Rom& rom = opened.value();
  print_warnings(rom);
  note_if_other_game(rom);

  Survey survey;
  for (const auto& file : rom.fs().named_files())
    survey.add_rom_file(file.path, rom.file(file.file_id).value());
  survey.print(rom, top);

  // Overlays that occupy the same memory cannot be resident together; the
  // count of distinct load addresses hints at how the game swaps code.
  const auto& overlays = rom.arm9_overlays();
  if (!overlays.empty()) {
    std::map<std::uint32_t, std::size_t> by_address;
    for (const auto& overlay : overlays) ++by_address[overlay.ram_address];
    std::printf("\nARM9 overlays: %zu, at %zu distinct load addresses\n", overlays.size(),
                by_address.size());
    for (const auto& [address, count] : by_address)
      std::printf("  0x%08" PRIX32 "  %zu overlay(s)\n", address, count);
  }
  return kExitOk;
}

bd::Status write_file(const std::filesystem::path& path, ByteSpan data) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec) {
    return bd::Error{bd::ErrorCode::Io, "cannot create directory " +
                                            path.parent_path().string() + ": " + ec.message()};
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (data.size() > 0)
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
  out.close();
  if (!out) return bd::Error{bd::ErrorCode::Io, "cannot write " + path.string()};
  return {};
}

// Writes a file, or for an archive a folder with its members, the archives
// among them likewise: the layout in which mods replace them.
bd::Status write_members(const std::filesystem::path& path, ByteSpan data, std::size_t& written, int depth = 0) {
  std::vector<std::uint8_t> content;
  bd::rom::compression_layers(data, &content);
  const auto archive = bd::rom::Narc::parse(content);
  if (!archive || archive.value().file_count() == 0 || depth == bd::mods::kDeepestArchive) {
    ++written;
    return write_file(path, data);
  }
  const std::vector<std::string> names = bd::rom::member_paths(archive.value());
  for (std::size_t i = 0; i < names.size(); ++i)
    if (auto s = write_members(path / names[i], archive.value().file(i), written, depth + 1); !s) return s;
  return {};
}

int cmd_extract(const std::filesystem::path& path, std::filesystem::path out_dir, bool with_code, bool code_only,
                bool members, const std::vector<std::string>& wanted) {
  auto opened = Rom::open(path);
  if (!opened) return report(opened.error());
  const Rom& rom = opened.value();
  print_warnings(rom);
  note_if_other_game(rom);

  if (out_dir.empty()) {
    auto base = bd::platform::user_data_dir();
    if (!base) return report(base.error());
    const auto code = bd::rom::to_export_path(rom.header().game_code);
    if (!code) return report({bd::ErrorCode::Corrupt, "the game code cannot be used as a name"});
    out_dir = base.value() / "extracted" /
              (code->string() + "-rev" + std::to_string(rom.header().rom_version));
  }

  std::vector<const bd::rom::NamedFile*> selection;
  if (code_only) {
    if (!wanted.empty()) return report({bd::ErrorCode::InvalidArgument, "--code-only takes no file names"});
  } else if (wanted.empty()) {
    for (const auto& file : rom.fs().named_files()) selection.push_back(&file);
  } else {
    for (const std::string& name : wanted) {
      const auto* file = rom.fs().find(name);
      if (file == nullptr)
        return report({bd::ErrorCode::NotFound, "no such file in the ROM: " + name});
      selection.push_back(file);
    }
  }

  std::size_t written = 0;
  std::size_t skipped = 0;
  for (const auto* file : selection) {
    const auto relative = bd::rom::to_export_path(file->path);
    if (!relative) {
      std::fprintf(stderr, "warning: skipping file with an unsafe name: %s\n",
                   printable(file->path).c_str());
      ++skipped;
      continue;
    }
    const ByteSpan data = rom.file(file->file_id).value();
    if (members) {
      if (auto s = write_members(out_dir / "files" / *relative, data, written); !s) return report(s.error());
      continue;
    }
    if (auto s = write_file(out_dir / "files" / *relative, data); !s) return report(s.error());
    ++written;
  }

  if (with_code) {
    auto code = bd::rom::write_program_code(rom, out_dir / "code");
    if (!code) return report(code.error());
    written += code.value();
    auto bios = bd::nds::add_bios_code(out_dir / "code");
    if (!bios) return report(bios.error());
    written += bios.value();
  }

  std::printf("Wrote %zu file(s) to %s\n", written, out_dir.string().c_str());
  if (skipped != 0) {
    std::fprintf(stderr, "error: %zu file(s) were skipped\n", skipped);
    return kExitFailure;
  }
  return kExitOk;
}

int cmd_export(const std::filesystem::path& path, const std::string& wanted, const std::filesystem::path& out) {
  auto rom = Rom::open(path);
  if (!rom) return report(rom.error());
  print_warnings(rom.value());
  note_if_other_game(rom.value());
  auto result = bd::assets::export_files(rom.value(), wanted, out);
  if (!result) return report(result.error());
  const bd::assets::ExportCounts& c = result.value();
  std::printf("Wrote to %s:\n", out.string().c_str());
  std::printf("  %zu texture(s)\n  %zu model(s) with %zu animation(s)\n  %zu sampled sound(s) and %zu stream(s)\n", c.textures,
              c.models, c.animations, c.waves, c.streams);
  if (c.untextured != 0) std::printf("%zu model(s) have a texture that was not found.\n", c.untextured);
  if (c.lone_animations != 0) std::printf("%zu animation(s) were left out: no model beside them fits.\n", c.lone_animations);
  if (c.other != 0) std::printf("%zu file(s) are of kinds that are not exported.\n", c.other);
  std::printf("What else was left out is in \"%s\" there.\n"
              "These files are the game's data: for your own use only. Do not share them.\n",
              bd::assets::kExportNoteFile);
  if (c.failed == 0) return kExitOk;
  std::fprintf(stderr, "error: %zu file(s) could not be read:\n", c.failed);
  for (const std::string& problem : c.problems) std::fprintf(stderr, "  %s\n", printable(problem).c_str());
  return kExitFailure;
}

// Every mod counts as switched on here.
int cmd_mods(const std::filesystem::path& path, std::filesystem::path folder) {
  auto rom = Rom::open(path);
  if (!rom) return report(rom.error());
  note_if_other_game(rom.value());
  if (folder.empty()) {
    auto base = bd::platform::user_data_dir();
    if (!base) return report(base.error());
    folder = base.value() / "mods";
  }
  std::error_code ec;
  if (!std::filesystem::is_directory(folder, ec))
    return report({bd::ErrorCode::NotFound, "no such folder: " + folder.string()});
  bd::mods::ModList list;
  if (std::filesystem::exists(folder / "files", ec) || std::filesystem::exists(folder / "mod.ini", ec))
    list.mods.push_back(bd::mods::read_mod(folder));
  else
    list = bd::mods::find_mods(folder);
  std::size_t problems = list.problems.size();
  for (const std::string& p : list.problems) std::printf("NOT USED  %s\n", printable(p).c_str());
  for (const auto& mod : list.mods) {
    std::printf("Mod: %s, %zu file(s)\n", printable(mod.title()).c_str(), mod.files.size());
    for (const std::string& p : mod.problems) std::printf("  problem: %s\n", printable(p).c_str());
    problems += mod.problems.size();
  }
  const bd::mods::Replacements files(rom.value(), list.mods);
  for (const std::string& p : files.problems()) std::printf("problem: %s\n", printable(p).c_str());
  problems += files.problems().size();
  for (const auto& u : files.used()) {
    std::printf("%s: %" PRIu64 " bytes from %s in place of %" PRIu64 "%s\n", printable(u.path).c_str(), u.size,
                printable(list.mods[u.mod].name).c_str(), u.original_size,
                u.compressed.empty() ? "" : ("; compressed as the game's own is (" + u.compressed + ")").c_str());
    for (std::size_t other : u.not_used)
      std::printf("  %s has it too, and comes earlier: not used\n", printable(list.mods[other].name).c_str());
  }
  std::printf("%zu file(s) replaced, %zu problem(s)\n", files.replaced().size(), problems);
  return problems == 0 ? kExitOk : kExitFailure;
}

int cmd_pack(const std::string& kind, const std::filesystem::path& from, const std::filesystem::path& to) {
  using bd::rom::FileFormat;
  const FileFormat format = kind == "lz10" ? FileFormat::Lz10 : kind == "lz11" ? FileFormat::Lz11 : FileFormat::Lz40;
  std::error_code ec;
  const std::uint64_t size = std::filesystem::file_size(from, ec);
  if (ec) return report({bd::ErrorCode::Io, "cannot read " + from.string() + ": " + ec.message()});
  if (std::filesystem::exists(to, ec)) return report({bd::ErrorCode::Io, to.string() + " is there already"});
  // One byte over what can be packed is enough to be told so.
  std::vector<std::uint8_t> data(static_cast<std::size_t>(std::min<std::uint64_t>(size, bd::rom::kMostPacked + 1)));
  std::ifstream in(from, std::ios::binary);
  in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
  if (!in) return report({bd::ErrorCode::Io, "cannot read " + from.string()});
  const auto packed = bd::rom::pack(format, data);
  if (!packed) return report(packed.error());
  const auto back = bd::rom::decompress(format, packed.value());
  if (!back || back.value() != data) return report({bd::ErrorCode::Corrupt, "the packed file does not unpack to the same"});
  if (auto s = write_file(to, packed.value()); !s) return report(s.error());
  std::printf("%s: %zu bytes, %zu before\n", to.string().c_str(), packed.value().size(), data.size());
  return kExitOk;
}

int usage_error(const char* message) {
  std::fprintf(stderr, "error: %s\n\n", message);
  print_usage(stderr);
  return kExitUsage;
}

}  // namespace

int main(int argc, char** argv) {
  const std::vector<std::string> args(argv + 1, argv + argc);
  if (args.empty()) {
    print_usage(stderr);
    return kExitUsage;
  }
  const std::string& command = args[0];
  if (command == "-h" || command == "--help" || command == "help") {
    print_usage(stdout);
    return kExitOk;
  }
  if (command == "--version") {
    std::puts("bdtool " BD_VERSION);
    return kExitOk;
  }
  if (command != "validate" && command != "info" && command != "list" && command != "survey" &&
      command != "extract" && command != "export" && command != "mods" && command != "pack" && command != "boot") {
    return usage_error(("unknown command: " + command).c_str());
  }

  std::filesystem::path out_dir, wireframe, picture, screens;
  bool with_code = false, code_only = false, members = false;
  std::size_t top = 20;
  // Ten seconds of console time, which a busy program fills with a few
  // hundred million instructions.
  std::uint64_t instructions = 1000000000, frames = 600;
  std::vector<std::string> positional;
  for (std::size_t i = 1; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (arg == "--out" && command == "extract") {
      if (++i == args.size() || args[i].empty()) return usage_error("--out needs a directory");
      out_dir = args[i];
    } else if (arg == "--code" && command == "extract") {
      with_code = true;
    } else if (arg == "--code-only" && command == "extract") {
      with_code = true;
      code_only = true;
    } else if (arg == "--members" && command == "extract") {
      members = true;
    } else if (arg == "--top" && command == "survey") {
      if (++i == args.size()) return usage_error("--top needs a number");
      char* end = nullptr;
      const unsigned long value = std::strtoul(args[i].c_str(), &end, 10);
      if (end == args[i].c_str() || *end != '\0' || value == 0 || value > 100000)
        return usage_error("--top needs a positive number");
      top = value;
    } else if (arg == "--instructions" && command == "boot") {
      if (++i == args.size()) return usage_error("--instructions needs a number");
      char* end = nullptr;
      const unsigned long long value = std::strtoull(args[i].c_str(), &end, 10);
      if (end == args[i].c_str() || *end != '\0' || value == 0)
        return usage_error("--instructions needs a positive number");
      instructions = value;
    } else if (arg == "--wireframe" && command == "boot") {
      if (++i == args.size() || args[i].empty()) return usage_error("--wireframe needs a file name");
      wireframe = args[i];
    } else if (arg == "--screens" && command == "boot") {
      if (++i == args.size() || args[i].empty()) return usage_error("--screens needs a file name");
      screens = args[i];
    } else if (arg == "--picture" && command == "boot") {
      if (++i == args.size() || args[i].empty()) return usage_error("--picture needs a file name");
      picture = args[i];
    } else if (arg == "--frames" && command == "boot") {
      if (++i == args.size()) return usage_error("--frames needs a number");
      char* end = nullptr;
      const unsigned long long value = std::strtoull(args[i].c_str(), &end, 10);
      if (end == args[i].c_str() || *end != '\0' || value == 0)
        return usage_error("--frames needs a positive number");
      frames = value;
    } else if (arg.size() > 1 && arg[0] == '-') {
      return usage_error(("unknown option for '" + command + "': " + arg).c_str());
    } else {
      positional.push_back(arg);
    }
  }
  if (command == "pack") {
    if (positional.size() != 3) return usage_error("'pack' takes lz10, lz11 or lz40, a file and the new file's name");
    if (positional[0] != "lz10" && positional[0] != "lz11" && positional[0] != "lz40")
      return usage_error(("unknown compression: " + positional[0]).c_str());
    return cmd_pack(positional[0], positional[1], positional[2]);
  }
  if (positional.empty()) return usage_error("no ROM file given");
  if (command == "mods") {
    if (positional.size() > 2) return usage_error("'mods' takes a ROM file and a folder");
  } else if (command == "export") {
    if (positional.size() != 3) return usage_error("'export' takes a ROM file, a path in the ROM and a folder to write to");
  } else if (command != "extract" && positional.size() > 1)
    return usage_error(("'" + command + "' takes exactly one ROM file").c_str());

  const std::filesystem::path rom_path = positional[0];
  // Output from these commands gets pasted into reports; say which build made it.
  if (command == "validate" || command == "info" || command == "survey" || command == "mods")
    std::printf("bdtool %s\n", BD_VERSION);
  if (command == "boot") return cmd_boot(rom_path, instructions, frames, wireframe, picture, screens);
  if (command == "validate") return cmd_validate(rom_path);
  if (command == "info") return cmd_info(rom_path);
  if (command == "list") return cmd_list(rom_path);
  if (command == "survey") return cmd_survey(rom_path, top);
  if (command == "export") return cmd_export(rom_path, positional[1], positional[2]);
  if (command == "mods") return cmd_mods(rom_path, positional.size() > 1 ? positional[1] : std::string());
  return cmd_extract(rom_path, out_dir, with_code, code_only, members,
                     std::vector<std::string>(positional.begin() + 1, positional.end()));
}
