#include "gfx/png_reader.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

#include "core/checksum.h"

namespace bd::gfx {
namespace {

using Bytes = std::vector<std::uint8_t>;

Error bad(const std::string& what) { return Error{ErrorCode::Corrupt, what}; }
Error damaged() { return bad("the PNG file is damaged"); }

std::uint32_t be32(ByteSpan data, std::size_t at) {
  return std::uint32_t{data[at]} << 24 | std::uint32_t{data[at + 1]} << 16 | std::uint32_t{data[at + 2]} << 8 | data[at + 3];
}

// Bits from the lowest of each byte up. Past the end come zeros, and `ended`
// is set.
class BitReader {
 public:
  explicit BitReader(ByteSpan data) : data_(data) {}

  unsigned bits(unsigned count) {
    unsigned value = 0;
    for (unsigned i = 0; i < count; ++i) value |= bit() << i;
    return value;
  }
  unsigned bit() {
    if (at_ / 8 >= data_.size()) {
      ended_ = true;
      return 0;
    }
    const unsigned b = (data_[at_ / 8] >> (at_ % 8)) & 1u;
    ++at_;
    return b;
  }
  // To the next whole byte, and that many of them.
  void align() { at_ = (at_ + 7) / 8 * 8; }
  std::size_t next_byte() const { return (at_ + 7) / 8; }
  bool take(std::size_t count, Bytes& out) {
    align();
    if (!in_range(data_.size(), at_ / 8, count)) return false;
    const auto from = data_.begin() + static_cast<std::ptrdiff_t>(at_ / 8);
    out.insert(out.end(), from, from + static_cast<std::ptrdiff_t>(count));
    at_ += count * 8;
    return true;
  }
  bool ended() const { return ended_; }

 private:
  ByteSpan data_;
  std::size_t at_ = 0;
  bool ended_ = false;
};

// A Huffman code, given by the length of each symbol's code.
class Code {
 public:
  // False when the lengths cannot be those of a code. One with codes left
  // over is taken only when it has no more than one symbol, as RFC 1951 has it.
  bool set(const std::uint8_t* lengths, std::size_t count) {
    counts_ = {};
    for (std::size_t i = 0; i < count; ++i) ++counts_[lengths[i]];
    const std::size_t used = count - counts_[0];
    counts_[0] = 0;
    int left = 1;
    for (std::size_t n = 1; n < counts_.size(); ++n) {
      left = left * 2 - counts_[n];
      if (left < 0) return false;
    }
    if (left > 0 && used > 1) return false;
    std::array<std::size_t, 16> next{};
    for (std::size_t n = 1; n + 1 < next.size(); ++n) next[n + 1] = next[n] + static_cast<std::size_t>(counts_[n]);
    symbols_.assign(used, 0);
    for (std::size_t i = 0; i < count; ++i)
      if (lengths[i] != 0) symbols_[next[lengths[i]]++] = static_cast<std::uint16_t>(i);
    return true;
  }
  // The next symbol, or -1.
  int read(BitReader& in) const {
    int code = 0, first = 0, index = 0;
    for (std::size_t n = 1; n < counts_.size(); ++n) {
      code |= static_cast<int>(in.bit());
      const int count = counts_[n];
      if (code - first < count) return symbols_[static_cast<std::size_t>(index + code - first)];
      index += count;
      first = (first + count) * 2;
      code *= 2;
    }
    return -1;
  }

 private:
  std::array<int, 16> counts_{};
  std::vector<std::uint16_t> symbols_;
};

bool read_codes(BitReader& in, Code& literals, Code& distances) {
  const std::size_t literal_count = in.bits(5) + 257, distance_count = in.bits(5) + 1, length_count = in.bits(4) + 4;
  if (literal_count > 286 || distance_count > 30) return false;
  static constexpr std::uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
  std::array<std::uint8_t, 19> first{};
  for (std::size_t i = 0; i < length_count; ++i) first[kOrder[i]] = static_cast<std::uint8_t>(in.bits(3));
  Code lengths_code;
  if (!lengths_code.set(first.data(), first.size())) return false;
  std::array<std::uint8_t, 286 + 30> lengths{};
  for (std::size_t i = 0; i < literal_count + distance_count;) {
    const int symbol = lengths_code.read(in);
    if (symbol < 0 || in.ended()) return false;
    if (symbol < 16) {
      lengths[i++] = static_cast<std::uint8_t>(symbol);
      continue;
    }
    if (symbol == 16 && i == 0) return false;
    const std::uint8_t value = symbol == 16 ? lengths[i - 1] : std::uint8_t{0};
    const std::size_t repeat = symbol == 16 ? 3 + in.bits(2) : symbol == 17 ? 3 + in.bits(3) : 11 + in.bits(7);
    if (repeat > literal_count + distance_count - i) return false;
    for (std::size_t n = 0; n < repeat; ++n) lengths[i++] = value;
  }
  // Without a code for the end, the data could have none.
  return lengths[256] != 0 && literals.set(lengths.data(), literal_count) &&
         distances.set(lengths.data() + literal_count, distance_count);
}

// Unpacks zlib data that holds exactly `size` bytes.
bool inflate(ByteSpan data, std::size_t size, Bytes& out) {
  if (data.size() < 6 || (data[0] & 0x0F) != 8 || (data[0] >> 4) > 7 || (data[1] & 0x20) != 0 ||
      (data[0] * 256u + data[1]) % 31 != 0)
    return false;
  const ByteSpan body = data.subspan(2);
  BitReader in(body);
  out.reserve(size);
  for (bool last = false; !last;) {
    last = in.bit() != 0;
    const unsigned kind = in.bits(2);
    if (in.ended() || kind == 3) return false;
    if (kind == 0) {
      in.align();
      const unsigned count = in.bits(16), check = in.bits(16);
      if (in.ended() || (count ^ check) != 0xFFFF || count > size - out.size() || !in.take(count, out)) return false;
      continue;
    }
    Code literals, distances;
    if (kind == 1) {
      std::array<std::uint8_t, 288> lengths{};
      for (std::size_t i = 0; i < lengths.size(); ++i) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
      if (!literals.set(lengths.data(), lengths.size())) return false;
      lengths.fill(5);
      if (!distances.set(lengths.data(), 32)) return false;
    } else if (!read_codes(in, literals, distances)) {
      return false;
    }
    for (;;) {
      const int symbol = literals.read(in);
      if (symbol < 0 || in.ended()) return false;
      if (symbol == 256) break;
      if (symbol < 256) {
        if (out.size() >= size) return false;
        out.push_back(static_cast<std::uint8_t>(symbol));
        continue;
      }
      // Lengths: 3 to 10 have symbols of their own; then four symbols for
      // each number of further bits; the last is 258.
      const unsigned l = static_cast<unsigned>(symbol) - 257;
      if (l > 28) return false;
      const unsigned more = l < 8 || l == 28 ? 0 : l / 4 - 1;
      const std::size_t length = l == 28 ? 258 : l < 8 ? 3 + l : 3 + ((4 + l % 4) << more) + in.bits(more);
      const int d = distances.read(in);
      if (d < 0 || d > 29) return false;
      const unsigned far = d < 4 ? 0 : static_cast<unsigned>(d) / 2 - 1;
      const std::size_t distance = d < 4 ? 1 + static_cast<std::size_t>(d) : 1 + ((2 + static_cast<std::size_t>(d) % 2) << far) + in.bits(far);
      if (in.ended() || distance > out.size() || length > size - out.size()) return false;
      for (std::size_t i = 0; i < length; ++i) out.push_back(out[out.size() - distance]);
    }
  }
  if (out.size() != size || !in_range(body.size(), in.next_byte(), 4)) return false;
  std::uint32_t a = 1, b = 0;
  for (const std::uint8_t byte : out) {
    a = (a + byte) % 65521;
    b = (b + a) % 65521;
  }
  return be32(body, in.next_byte()) == (b << 16 | a);
}

// Undoes the filter of each line, a byte and then the line.
bool unfilter(Bytes& lines, std::size_t line_bytes, std::size_t pixel_bytes) {
  for (std::size_t start = 0; start < lines.size(); start += line_bytes + 1) {
    const unsigned filter = lines[start];
    if (filter > 4) return false;
    for (std::size_t i = 0; i < line_bytes; ++i) {
      const std::size_t at = start + 1 + i;
      const int left = i >= pixel_bytes ? lines[at - pixel_bytes] : 0;
      const int up = start != 0 ? lines[at - line_bytes - 1] : 0;
      const int corner = i >= pixel_bytes && start != 0 ? lines[at - line_bytes - 1 - pixel_bytes] : 0;
      int guess = 0;
      if (filter == 1) guess = left;
      if (filter == 2) guess = up;
      if (filter == 3) guess = (left + up) / 2;
      if (filter == 4) {
        const int to_left = std::abs(up - corner), to_up = std::abs(left - corner), to_corner = std::abs(left + up - 2 * corner);
        guess = to_left <= to_up && to_left <= to_corner ? left : to_up <= to_corner ? up : corner;
      }
      lines[at] = static_cast<std::uint8_t>(lines[at] + guess);
    }
  }
  return true;
}

}  // namespace

Result<PngPicture> read_png(ByteSpan file, int most_side) {
  static constexpr std::uint8_t kSignature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  if (file.size() < 8 || std::memcmp(file.data(), kSignature, 8) != 0) return bad("it is not a PNG file");

  std::uint32_t width = 0, height = 0;
  unsigned depth = 0, kind = 0;
  Bytes packed, palette, clear;
  bool begun = false, ended = false;
  for (std::size_t at = 8; !ended;) {
    if (!in_range(file.size(), at, 12)) return damaged();
    const std::uint32_t size = be32(file, at);
    if (!in_range(file.size(), at + 12, size)) return damaged();
    const ByteSpan data = file.subspan(at + 8, size);
    if (crc32(file.subspan(at + 4, std::size_t{size} + 4)) != be32(file, at + 8 + size)) return damaged();
    const auto is = [&](const char* name) { return std::memcmp(file.data() + at + 4, name, 4) == 0; };
    if (is("IHDR") == begun) return damaged();  // The first, and only once.
    if (is("IHDR")) {
      begun = true;
      if (size != 13) return damaged();
      width = be32(data, 0);
      height = be32(data, 4);
      depth = data[8];
      kind = data[9];
      if (width == 0 || height == 0 || data[10] != 0 || data[11] != 0 || data[12] > 1) return damaged();
      const bool small = kind == 0 || kind == 3;  // Kinds that can have less than 8 bits.
      if ((kind != 0 && kind != 2 && kind != 3 && kind != 4 && kind != 6) ||
          !(depth == 8 || (depth == 16 && kind != 3) || (small && (depth == 1 || depth == 2 || depth == 4))))
        return damaged();
      const std::uint32_t most = static_cast<std::uint32_t>(std::max(most_side, 0));
      if (width > most || height > most)
        return bad("it is " + std::to_string(width) + " x " + std::to_string(height) + ", and no picture here is over " +
                   std::to_string(most) + " a side");
      if (data[12] != 0) return bad("it is an interlaced PNG file: save it without interlacing");
    } else if (is("PLTE")) {
      if (size == 0 || size % 3 != 0 || size > 768 || !palette.empty()) return damaged();
      palette.assign(data.begin(), data.end());
    } else if (is("tRNS")) {
      if (size > 256) return damaged();
      clear.assign(data.begin(), data.end());
    } else if (is("IDAT")) {
      packed.insert(packed.end(), data.begin(), data.end());
    } else if (is("IEND")) {
      ended = true;
    } else if ((file[at + 4] & 0x20) == 0) {
      return bad("it is a PNG file of an unknown kind");  // A part that must be understood.
    }
    at += 12 + std::size_t{size};
  }
  if (kind == 3 && palette.empty()) return damaged();

  const unsigned parts = kind == 2 ? 3 : kind == 4 ? 2 : kind == 6 ? 4 : 1;
  const std::size_t line_bytes = (std::size_t{width} * parts * depth + 7) / 8;
  Bytes lines;
  if (!inflate(packed, (line_bytes + 1) * height, lines) || !unfilter(lines, line_bytes, std::max(1u, parts * depth / 8)))
    return damaged();

  PngPicture picture;
  picture.width = static_cast<int>(width);
  picture.height = static_cast<int>(height);
  picture.rgba.reserve(std::size_t{width} * height * 4);
  // The one colour that is transparent, in kinds without alpha.
  const bool keyed = (kind == 0 && clear.size() == 2) || (kind == 2 && clear.size() == 6);
  for (std::size_t y = 0; y < height; ++y) {
    const std::uint8_t* line = lines.data() + y * (line_bytes + 1) + 1;
    for (std::size_t x = 0; x < width; ++x) {
      std::array<unsigned, 4> v{};
      for (std::size_t p = 0; p < parts; ++p) {
        const std::size_t n = x * parts + p;
        if (depth == 16) v[p] = line[n * 2] * 256u + line[n * 2 + 1];
        else if (depth == 8) v[p] = line[n];
        else v[p] = (line[n * depth / 8] >> (8 - depth - n * depth % 8)) & ((1u << depth) - 1);
      }
      unsigned alpha = 255;
      if (keyed) {
        bool same = true;
        for (std::size_t p = 0; p < parts; ++p) same = same && v[p] == clear[p * 2] * 256u + clear[p * 2 + 1];
        if (same) alpha = 0;
      }
      if (kind == 3) {
        const std::size_t number = v[0];
        if (number * 3 >= palette.size()) return damaged();
        if (number < clear.size()) alpha = clear[number];
        v = {palette[number * 3], palette[number * 3 + 1], palette[number * 3 + 2], 0};
      } else {
        for (unsigned& part : v) part = depth == 16 ? part >> 8 : part * 255 / ((1u << depth) - 1);
        if (kind == 4) alpha = v[1];
        if (kind == 6) alpha = v[3];
        if (kind == 0 || kind == 4) v[1] = v[2] = v[0];
      }
      for (const unsigned part : {v[0], v[1], v[2], alpha}) picture.rgba.push_back(static_cast<std::uint8_t>(part));
    }
  }
  return picture;
}

}  // namespace bd::gfx
