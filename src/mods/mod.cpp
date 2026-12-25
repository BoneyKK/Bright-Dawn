#include "mods/mod.h"

#include <algorithm>
#include <cctype>
#include <exception>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace bd::mods {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMostProblems = 50;
// More than the game has files (13,237, and 15,755 in its archives), and
// deeper than any of them lies.
constexpr std::size_t kMostFiles = 40000;
constexpr int kDeepest = 32;
constexpr std::uint64_t kLargestIni = 64 * 1024;
constexpr std::size_t kLongestText = 200, kLongestDescription = 2000;

std::string utf8(const fs::path& path) {
  const std::u8string s = path.u8string();
  return std::string(s.begin(), s.end());
}
std::string utf8_generic(const fs::path& path) {
  const std::u8string s = path.generic_u8string();
  return std::string(s.begin(), s.end());
}

std::string_view trim(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) s.remove_suffix(1);
  return s;
}

std::string lower(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

// Someone else's text, for one line: no control characters, not too long,
// and not cut in the middle of a character.
std::string one_line(std::string_view text, std::size_t longest) {
  std::string out(text.substr(0, longest));
  if (text.size() > longest) {
    std::size_t end = longest;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u) --end;
    out.resize(end);
  }
  for (char& c : out)
    if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = ' ';
  return out;
}

// What systems leave in folders by themselves.
bool is_clutter(const std::string& name) {
  return name == ".DS_Store" || name == "Thumbs.db" || name == "desktop.ini";
}

void read_ini(Mod& mod) {
  const fs::path path = mod.path / "mod.ini";
  std::error_code ec;
  const fs::file_status status = fs::symlink_status(path, ec);
  if (!fs::exists(status)) return;
  if (!fs::is_regular_file(status)) {
    add_problem(mod.problems, "mod.ini is not read: it is not a file of its own");
    return;
  }
  const std::uintmax_t size = fs::file_size(path, ec);
  if (ec || size > kLargestIni) {
    add_problem(mod.problems, ec ? "mod.ini cannot be read" : "mod.ini is not read: it is larger than 64 KiB");
    return;
  }
  std::ifstream in(path, std::ios::binary);
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);  // As Windows's editor marks UTF-8.
  std::size_t at = 0;
  for (int number = 1; at < text.size(); ++number) {
    const std::size_t end = std::min(text.find('\n', at), text.size());
    const std::string_view line = trim(std::string_view(text).substr(at, end - at));
    at = end + 1;
    if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;
    const std::size_t equals = line.find('=');
    const std::string key = equals == std::string_view::npos ? "" : lower(trim(line.substr(0, equals)));
    const std::string_view value = equals == std::string_view::npos ? line : trim(line.substr(equals + 1));
    if (key == "name") {
      if (!value.empty()) mod.name = one_line(value, kLongestText);
    } else if (key == "author") {
      mod.author = one_line(value, kLongestText);
    } else if (key == "version") {
      mod.version = one_line(value, kLongestText);
    } else if (key == "description") {
      mod.description = one_line(value, kLongestDescription);
    } else {
      add_problem(mod.problems, "mod.ini: line " + std::to_string(number) +
                                    " is not used (known are name, author, version and description)");
    }
  }
}

void read_files(Mod& mod) {
  const fs::path root = mod.path / "files";
  std::error_code ec;
  const fs::file_status status = fs::symlink_status(root, ec);
  if (!fs::exists(status)) {
    add_problem(mod.problems, "it has no folder \"files\", so it replaces nothing");
    return;
  }
  // Where the folder really is: a folder below it that is really elsewhere
  // (Windows has kinds of links that do not say they are) is not entered.
  const fs::path real_root = fs::canonical(root, ec);
  const fs::path real_mod = fs::canonical(mod.path, ec);
  if (ec || !fs::is_directory(status) || real_root.parent_path() != real_mod) {
    add_problem(mod.problems, "\"files\" is not a folder of its own, so it replaces nothing");
    return;
  }
  fs::recursive_directory_iterator it(root, ec);
  while (!ec && it != fs::recursive_directory_iterator()) {
    const fs::directory_entry& entry = *it;
    const fs::path relative = entry.path().lexically_relative(root);
    const std::string name = one_line(utf8_generic(relative), 1000);
    std::error_code problem;
    const fs::file_status kind = entry.symlink_status(problem);
    if (problem) {
      add_problem(mod.problems, name + " is not used: it cannot be read");
      it.disable_recursion_pending();
    } else if (fs::is_symlink(kind)) {
      add_problem(mod.problems, name + " is not used: it is a link, and links are not followed");
      it.disable_recursion_pending();
    } else if (fs::is_directory(kind)) {
      const fs::path real = fs::canonical(entry.path(), problem);
      if (problem || real != real_root / relative) {
        add_problem(mod.problems, name + " is not used: it is a link, and links are not followed");
        it.disable_recursion_pending();
      } else if (it.depth() >= kDeepest) {
        add_problem(mod.problems, name + " is not used: it lies too deep");
        it.disable_recursion_pending();
      }
    } else if (!fs::is_regular_file(kind)) {
      add_problem(mod.problems, name + " is not used: it is not a file");
    } else if (!is_clutter(utf8(entry.path().filename()))) {
      const std::uintmax_t size = entry.file_size(problem);
      if (problem) {
        add_problem(mod.problems, name + " is not used: it cannot be read");
      } else if (mod.files.size() == kMostFiles) {
        add_problem(mod.problems, "it has more files than the game: those after the first " +
                                      std::to_string(kMostFiles) + " are not used");
        break;
      } else {
        mod.files.push_back(ModFile{utf8_generic(relative), entry.path(), size});
      }
    }
    it.increment(ec);
  }
  if (ec) add_problem(mod.problems, "its files cannot all be read: " + ec.message());
  std::sort(mod.files.begin(), mod.files.end(), [](const ModFile& a, const ModFile& b) { return a.path < b.path; });
  if (mod.files.empty() && mod.problems.empty()) add_problem(mod.problems, "its folder \"files\" is empty");
}

}  // namespace

std::string Mod::title() const {
  std::string text = name;
  if (!version.empty()) text += " " + version;
  if (!author.empty()) text += " by " + author;
  if (text != folder) text += " (" + folder + ")";
  return text;
}

void add_problem(std::vector<std::string>& problems, std::string line) {
  if (problems.size() < kMostProblems) problems.push_back(std::move(line));
  else if (problems.size() == kMostProblems) problems.push_back("there is more that is not listed");
}

Mod read_mod(const fs::path& folder) {
  Mod mod;
  mod.path = folder;
  try {
    // A path that ends in a slash has no last part.
    const fs::path named = folder.has_filename() ? folder : folder.parent_path();
    mod.folder = utf8(named.filename());
    mod.name = one_line(mod.folder, kLongestText);
    read_ini(mod);
    read_files(mod);
  } catch (const std::exception& e) {
    // A name this system cannot turn into text, for one.
    mod.files.clear();
    add_problem(mod.problems, std::string("it cannot be read: ") + e.what());
  }
  return mod;
}

ModList find_mods(const fs::path& folder) {
  ModList list;
  std::error_code ec;
  if (folder.empty() || !fs::is_directory(folder, ec)) return list;
  try {
    fs::directory_iterator it(folder, ec);
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
      const std::string name = utf8(it->path().filename());
      if (is_clutter(name)) continue;
      std::error_code problem;
      const fs::file_status kind = it->symlink_status(problem);
      const std::string shown = one_line(name, kLongestText);
      if (problem || fs::is_symlink(kind)) {
        add_problem(list.problems, shown + (problem ? " cannot be read" : " is not used: it is a link, and links are not followed"));
      } else if (!fs::is_directory(kind)) {
        const std::string ending = lower(utf8(it->path().extension()));
        const bool packed = ending == ".zip" || ending == ".7z" || ending == ".rar";
        add_problem(list.problems, shown + (packed ? " is not used: unpack it into a folder of its own"
                                                   : " is not used: a mod is a folder"));
      } else if (shown != name) {
        add_problem(list.problems, shown + " is not used: its name is too long or has control characters");
      } else {
        list.mods.push_back(read_mod(it->path()));
      }
    }
  } catch (const std::exception& e) {
    add_problem(list.problems, std::string("the folder cannot be read: ") + e.what());
  }
  if (ec) add_problem(list.problems, "the folder cannot be read: " + ec.message());
  std::sort(list.mods.begin(), list.mods.end(), [](const Mod& a, const Mod& b) {
    const std::string x = lower(a.folder), y = lower(b.folder);
    return x != y ? x < y : a.folder < b.folder;
  });
  return list;
}

bool is_on(std::string_view switched_off, std::string_view folder) {
  return switched_off.find("/" + std::string(folder) + "/") == std::string_view::npos;
}

std::string with_switch(std::string_view switched_off, std::string_view folder, bool on) {
  std::string text(switched_off);
  if (is_on(switched_off, folder) == on) return text;
  if (!on) return (text.empty() ? "/" : text) + std::string(folder) + "/";
  text.erase(text.find("/" + std::string(folder) + "/"), folder.size() + 1);
  return text == "/" ? "" : text;
}

}  // namespace bd::mods
