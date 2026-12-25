#include "rom/pack.h"

#include <algorithm>
#include <string>
#include <utility>

#include "rom/compression.h"

namespace bd::rom {
namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kWindow = 0x1000;
constexpr std::size_t kTries = 192;            // Earlier places looked at for each copy.
constexpr std::size_t kBlock = 256 * 1024;     // Data looked at at a time.
constexpr std::size_t kLongEnough = 0x110;     // Longer copies are not tried shorter.
constexpr std::size_t kLayers = 4;

struct Scheme {
  std::uint8_t type;
  std::uint32_t shortest, longest, nearest, farthest;
  std::uint32_t two_bytes, three_bytes;  // The longest copy written in so many; the longer ones take four.

  // Bits in the packed file, with the one that says whether it is a copy.
  std::uint32_t cost(std::uint32_t length) const {
    return length <= two_bytes ? 17u : length <= three_bytes ? 25u : 33u;
  }
};
constexpr std::uint32_t kByteCost = 9;

Scheme scheme_of(FileFormat format) {
  if (format == FileFormat::Lz10) return {0x10, 3, 18, 2, 0x1000, 18, 18};
  if (format == FileFormat::Lz11) return {0x11, 3, 0x110 + 0x10000, 2, 0x1000, 0x10, 0x110};
  return {0x40, 2, 0x10F + 0x10000, 1, 0xFFF, 0xF, 0x10F};
}

struct Copy {
  std::uint32_t length = 0, distance = 0;
};

// Finds what was there before: the last places of each three bytes, chained
// from the newest back, as far as the window reaches; and the last place of
// each two, for a copy of no more than that.
class Finder {
 public:
  Finder(ByteSpan data, const Scheme& scheme)
      : data_(data), scheme_(scheme), newest_(std::size_t{1} << 15, kNone), before_(kWindow, kNone),
        pairs_(scheme.shortest == 2 ? 0x10000 : 0, kNone) {}

  // The longest copy at `at` that ends at `end` at the latest.
  Copy find(std::size_t at, std::size_t end) const {
    const std::size_t limit = std::min<std::size_t>(scheme_.longest, end - at);
    std::size_t longest = 0, distance = 0;
    if (limit >= 3) {
      std::size_t from = newest_[hash(at)];
      for (std::size_t tries = 0; tries < kTries && from != kNone && at - from <= scheme_.farthest; ++tries) {
        if (at - from >= scheme_.nearest && data_[from + longest] == data_[at + longest]) {
          std::size_t length = 0;
          while (length < limit && data_[from + length] == data_[at + length]) ++length;
          if (length > longest) longest = length, distance = at - from;
          if (length == limit) break;
        }
        const std::size_t next = before_[from % kWindow];
        if (next == kNone || next >= from) break;  // Its place in the ring was taken over.
        from = next;
      }
    }
    if (longest < 3) longest = 0;  // Another three bytes with the same hash.
    if (longest == 0 && !pairs_.empty() && limit >= 2) {
      const std::size_t from = pairs_[le16(data_, at)];
      if (from != kNone && at - from <= scheme_.farthest) longest = 2, distance = at - from;
    }
    return {static_cast<std::uint32_t>(longest), static_cast<std::uint32_t>(distance)};
  }

  void add(std::size_t at) {
    if (data_.size() - at < 2) return;
    if (!pairs_.empty()) pairs_[le16(data_, at)] = at;
    if (data_.size() - at < 3) return;
    std::size_t& newest = newest_[hash(at)];
    before_[at % kWindow] = newest;
    newest = at;
  }

 private:
  static constexpr std::size_t kNone = ~std::size_t{0};
  std::size_t hash(std::size_t at) const {
    const std::uint32_t three = data_[at] | std::uint32_t{data_[at + 1]} << 8 | std::uint32_t{data_[at + 2]} << 16;
    return (three * 2654435761u) >> 17;
  }

  ByteSpan data_;
  Scheme scheme_;
  std::vector<std::size_t> newest_, before_, pairs_;
};

// What to do at each byte of [begin, end) for the smallest result: the copy
// that starts there, or a byte as it is (length 0). Worked out from the end
// back, from the longest copy there is at each byte and all shorter ones.
void choose(Finder& finder, const Scheme& scheme, std::size_t begin, std::size_t end, std::vector<Copy>& steps) {
  const std::size_t size = end - begin;
  steps.assign(size, {});
  for (std::size_t i = 0; i < size; ++i) {
    // Inside a long copy the rest of it will do: there is no need to look.
    if (i > 0 && steps[i - 1].length > kLongEnough) steps[i] = {steps[i - 1].length - 1, steps[i - 1].distance};
    else steps[i] = finder.find(begin + i, end);
    finder.add(begin + i);
  }
  std::vector<std::uint32_t> cost(size + 1);  // Of the data from there to the end.
  for (std::size_t i = size; i-- > 0;) {
    const std::uint32_t longest = steps[i].length;
    std::uint32_t best = kByteCost + cost[i + 1], chosen = 0;
    const auto consider = [&](std::uint32_t length) {
      const std::uint32_t with = scheme.cost(length) + cost[i + length];
      if (with < best) best = with, chosen = length;
    };
    if (longest > kLongEnough) consider(longest);
    for (std::uint32_t length = std::min<std::uint32_t>(longest, kLongEnough); length >= scheme.shortest; --length)
      consider(length);
    cost[i] = best;
    steps[i].length = chosen;
  }
}

void put_copy(Bytes& out, FileFormat format, const Copy& copy) {
  const auto put = [&out](std::size_t byte) { out.push_back(static_cast<std::uint8_t>(byte)); };
  if (format == FileFormat::Lz40) {
    const std::size_t code = copy.length < 0x10 ? copy.length : copy.length < 0x110 ? 0 : 1;
    const std::size_t word = copy.distance << 4 | code;
    put(word);
    put(word >> 8);
    if (code == 0) {
      put(copy.length - 0x10);
    } else if (code == 1) {
      put(copy.length - 0x110);
      put((copy.length - 0x110) >> 8);
    }
    return;
  }
  const std::size_t back = copy.distance - 1;
  if (format == FileFormat::Lz10) {
    put((copy.length - 3) << 4 | back >> 8);
  } else if (copy.length <= 0x10) {
    put((copy.length - 1) << 4 | back >> 8);
  } else if (copy.length <= 0x110) {
    const std::size_t length = copy.length - 0x11;
    put(length >> 4);
    put((length & 0xF) << 4 | back >> 8);
  } else {
    const std::size_t length = copy.length - 0x111;
    put(0x10 | length >> 12);
    put(length >> 4);
    put((length & 0xF) << 4 | back >> 8);
  }
  put(back);
}

}  // namespace

Result<Bytes> pack(FileFormat format, ByteSpan data) {
  if (!is_compression(format)) return Error{ErrorCode::InvalidArgument, "not a compression format"};
  if (data.empty()) return Error{ErrorCode::InvalidArgument, "there is nothing to compress"};
  if (data.size() > kMostPacked)
    return Error{ErrorCode::Unsupported, "it is larger than the 16 MiB a compressed file can hold"};
  const Scheme scheme = scheme_of(format);
  Finder finder(data, scheme);
  Bytes out;
  out.reserve(data.size() / 2 + 16);
  out.push_back(scheme.type);
  for (unsigned shift = 0; shift < 24; shift += 8) out.push_back(static_cast<std::uint8_t>(data.size() >> shift));

  // Eight steps after each byte of flags, the first in its highest bit.
  std::size_t flags_at = 0;
  std::uint32_t flags = 0, bit = 0;
  const auto step = [&](bool copy) {
    if (bit == 0) {
      flags_at = out.size();
      flags = 0;
      bit = 0x80;
      out.push_back(0);
    }
    if (copy) flags |= bit;
    // LZ40 keeps them negated.
    out[flags_at] = static_cast<std::uint8_t>(format == FileFormat::Lz40 ? 0x100u - flags : flags);
    bit >>= 1;
  };
  std::vector<Copy> steps;
  for (std::size_t begin = 0; begin < data.size(); begin += kBlock) {
    const std::size_t end = std::min(begin + kBlock, data.size());
    choose(finder, scheme, begin, end, steps);
    for (std::size_t at = begin; at < end;) {
      const Copy& copy = steps[at - begin];
      step(copy.length != 0);
      if (copy.length == 0) {
        out.push_back(data[at++]);
      } else {
        put_copy(out, format, copy);
        at += copy.length;
      }
    }
  }
  if (format == FileFormat::Lz40) {
    // The mark for the end: a copy with distance 0.
    step(true);
    out.push_back(0);
    out.push_back(0);
  } else {
    while (out.size() % 4 != 0) out.push_back(0);
  }
  return out;
}

std::vector<FileFormat> compression_layers(ByteSpan data, Bytes* content, bool* ended) {
  if (ended != nullptr) *ended = true;
  std::vector<FileFormat> layers;
  Bytes inside;
  while (layers.size() < kLayers && data.size() > 4 && le32(data, 0) >> 8 != 0) {
    const FileFormat format = data[0] == 0x10   ? FileFormat::Lz10
                              : data[0] == 0x11 ? FileFormat::Lz11
                              : data[0] == 0x40 ? FileFormat::Lz40
                                                : FileFormat::Unknown;
    if (format == FileFormat::Unknown) break;
    std::size_t consumed = 0;
    bool mark = true;
    auto unpacked = format == FileFormat::Lz10   ? lz10_decompress(data, &consumed)
                    : format == FileFormat::Lz11 ? lz11_decompress(data, &consumed)
                                                 : lz40_decompress(data, &consumed, &mark);
    if (!unpacked || data.size() - consumed > kLz40MaxPadding) break;
    const ByteSpan padding = data.subspan(consumed);
    if (format != FileFormat::Lz40 && std::any_of(padding.begin(), padding.end(), [](std::uint8_t b) { return b != 0; }))
      break;
    if (ended != nullptr && !mark) *ended = false;
    inside = std::move(unpacked.value());
    data = inside;
    layers.push_back(format);
  }
  if (content != nullptr) content->assign(data.begin(), data.end());
  return layers;
}

}  // namespace bd::rom
