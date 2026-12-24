// Reads JSON, for the tests that look at a glTF file's. Throws when it is not
// JSON, or something asked for is not there, which fails the test.
#pragma once

#include <cstdlib>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace bd_test {

struct Json {
  enum class Kind { Null, Bool, Number, String, List, Object } kind = Kind::Null;
  double number = 0;
  std::string string;
  std::vector<Json> list;
  std::map<std::string, Json> object;

  const Json& operator[](const std::string& key) const { return object.at(key); }
  const Json& operator[](std::size_t i) const { return list.at(i); }
  bool has(const std::string& key) const { return object.count(key) != 0; }
  std::size_t size() const { return list.size(); }
  std::size_t index() const { return static_cast<std::size_t>(number); }

  static Json parse(const std::string& text) {
    std::size_t at = 0;
    Json value = read(text, at);
    skip(text, at);
    if (at != text.size()) throw std::runtime_error("JSON goes on after its end");
    return value;
  }

 private:
  static void skip(const std::string& t, std::size_t& at) {
    while (at < t.size() && (t[at] == ' ' || t[at] == '\n' || t[at] == '\t' || t[at] == '\r')) ++at;
  }
  static void expect(const std::string& t, std::size_t& at, char c) {
    skip(t, at);
    if (at >= t.size() || t[at] != c) throw std::runtime_error(std::string("JSON: expected ") + c);
    ++at;
  }
  static bool next_is(const std::string& t, std::size_t& at, char c) {
    skip(t, at);
    return at < t.size() && t[at] == c;
  }
  static std::string read_string(const std::string& t, std::size_t& at) {
    expect(t, at, '"');
    std::string out;
    while (at < t.size() && t[at] != '"') {
      if (t[at] == '\\') ++at;
      out += t.at(at++);
    }
    expect(t, at, '"');
    return out;
  }
  static Json read(const std::string& t, std::size_t& at) {
    Json v;
    if (next_is(t, at, '{')) {
      v.kind = Kind::Object;
      expect(t, at, '{');
      while (!next_is(t, at, '}')) {
        if (!v.object.empty()) expect(t, at, ',');
        const std::string key = read_string(t, at);
        expect(t, at, ':');
        if (!v.object.emplace(key, read(t, at)).second) throw std::runtime_error("JSON: a key twice: " + key);
      }
      expect(t, at, '}');
    } else if (next_is(t, at, '[')) {
      v.kind = Kind::List;
      expect(t, at, '[');
      while (!next_is(t, at, ']')) {
        if (!v.list.empty()) expect(t, at, ',');
        v.list.push_back(read(t, at));
      }
      expect(t, at, ']');
    } else if (next_is(t, at, '"')) {
      v.kind = Kind::String;
      v.string = read_string(t, at);
    } else if (t.compare(at, 4, "true") == 0 || t.compare(at, 5, "false") == 0) {
      v.kind = Kind::Bool;
      v.number = t[at] == 't' ? 1 : 0;
      at += t[at] == 't' ? 4 : 5;
    } else {
      v.kind = Kind::Number;
      const char* start = t.c_str() + at;
      char* end = nullptr;
      v.number = std::strtod(start, &end);
      if (end == start) throw std::runtime_error("JSON: not a value");
      at += static_cast<std::size_t>(end - start);
    }
    return v;
  }
};

}  // namespace bd_test
