// The packers, against the project's own unpackers.
#include "rom/pack.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "codecs.h"
#include "rom/compression.h"
#include "test.h"

namespace {

using bd::rom::FileFormat;
using bd_test::Bytes;
using bd_test::sample_data;

constexpr FileFormat kKinds[] = {FileFormat::Lz10, FileFormat::Lz11, FileFormat::Lz40};

struct Random {
  std::uint32_t state;
  std::uint32_t operator()() { return state = state * 1664525u + 1013904223u, state >> 8; }
};

// What the copies of a packed stream are like, read without unpacking.
struct Copies {
  std::size_t count = 0, nearest = ~std::size_t{0}, farthest = 0, shortest = ~std::size_t{0}, longest = 0;
  bool ends = false;  // With LZ40's mark for the end, and nothing after it.
};
Copies copies(const Bytes& in) {
  Copies c;
  const std::size_t size = bd::le32(in, 0) >> 8;
  std::size_t pos = 4, out = 0;
  while (!c.ends && (out < size || in[0] == 0x40)) {
    if (pos >= in.size()) return c;
    unsigned flags = in[pos++];
    if (in[0] == 0x40) flags = (0x100u - flags) & 0xFF;
    for (unsigned bit = 0x80; bit != 0 && (out < size || in[0] == 0x40); bit >>= 1) {
      if (out == size) {
        c.ends = flags == (flags & (0x100u - bit)) && (flags & bit) != 0 && pos + 2 == in.size() && in[pos] == 0 &&
                 in[pos + 1] == 0;
        return c;
      }
      if ((flags & bit) == 0) {
        ++pos, ++out;
        continue;
      }
      std::size_t length, distance;
      if (in[0] == 0x40) {
        const unsigned word = in[pos] | in[pos + 1] << 8;
        pos += 2;
        length = word & 15, distance = word >> 4;
        if (length == 0) length = in[pos] + 16u, pos += 1;
        else if (length == 1) length = (in[pos] | in[pos + 1] << 8) + 272u, pos += 2;
      } else {
        const unsigned high = in[pos] >> 4;
        if (in[0] == 0x10) length = high + 3;
        else if (high == 0) length = ((in[pos] & 15u) << 4 | in[pos + 1] >> 4) + 0x11, pos += 1;
        else if (high == 1) length = ((in[pos] & 15u) << 12 | in[pos + 1] << 4 | in[pos + 2] >> 4) + 0x111u, pos += 2;
        else length = high + 1;
        distance = ((in[pos] & 15u) << 8 | in[pos + 1]) + 1;
        pos += 2;
      }
      ++c.count, out += length;
      c.nearest = std::min(c.nearest, distance), c.farthest = std::max(c.farthest, distance);
      c.shortest = std::min(c.shortest, length), c.longest = std::max(c.longest, length);
    }
  }
  return c;
}

// Packs it in each kind; checks the way back and what every reader can do.
void round_trip(const Bytes& data) {
  for (const FileFormat kind : kKinds) {
    const auto packed = bd::rom::pack(kind, data);
    REQUIRE(packed.ok());
    const auto back = bd::rom::decompress(kind, packed.value());
    CHECK(back.ok() && back.value() == data);
    CHECK(packed.value().size() <= 4 + data.size() + data.size() / 8 + 4);
    const Copies c = copies(packed.value());
    if (kind == FileFormat::Lz40) CHECK(c.ends);
    else CHECK(packed.value().size() % 4 == 0);
    if (c.count == 0) continue;
    CHECK(c.nearest >= (kind == FileFormat::Lz40 ? 1u : 2u) && c.shortest >= (kind == FileFormat::Lz40 ? 2u : 3u));
    CHECK(c.farthest <= (kind == FileFormat::Lz40 ? 0xFFFu : 0x1000u));
  }
}

}  // namespace

TEST(pack_gives_back_the_same_bytes) {
  for (std::size_t size = 1; size <= 40; ++size) round_trip(sample_data(size, static_cast<std::uint32_t>(size)));
  for (const std::size_t size : {255u, 4095u, 4096u, 4097u, 70000u, 300000u}) round_trip(sample_data(size, 3));
  // One value for so long that a copy is as long as it can be, and the
  // lengths where the way to write them changes.
  for (const std::size_t size : {3u, 4u, 5u, 17u, 18u, 19u, 20u, 21u, 33u, 273u, 274u, 275u, 276u, 65807u, 65808u, 65809u,
                                 65810u, 65811u, 65812u, 200000u})
    round_trip(Bytes(size, 0x5A));
  Bytes noise(20000);
  Random random{9};
  for (auto& b : noise) b = static_cast<std::uint8_t>(random());
  round_trip(noise);
  // The same noise again, from just as far back as each kind can reach, and
  // just not.
  for (const std::size_t apart : {4094u, 4095u, 4096u, 4097u}) {
    Bytes twice(noise.begin(), noise.begin() + static_cast<std::ptrdiff_t>(apart));
    twice.insert(twice.end(), noise.begin(), noise.begin() + 300);
    round_trip(twice);
    const std::size_t farthest = copies(bd::rom::pack(FileFormat::Lz11, twice).value()).farthest;
    CHECK((farthest == apart) == (apart <= 4096));
  }
}

TEST(pack_random_data_of_every_kind) {
  Random random{77};
  for (int round = 0; round < 600; ++round) {
    Bytes data;
    const std::uint32_t values = 1 + random() % 200;
    for (const std::size_t size = 1 + random() % 6000; data.size() < size;) {
      if (data.size() > 1 && random() % 3 == 0) {
        const std::size_t from = random() % data.size();
        for (std::uint32_t i = 0, n = random() % 400; i < n; ++i) data.push_back(data[from + i]);
      } else {
        data.push_back(static_cast<std::uint8_t>(random() % values));
      }
    }
    round_trip(data);
  }
}

TEST(pack_is_about_as_small_as_a_full_search) {
  const Bytes data = sample_data(20000, 4);
  // The tests' packers look at every place, and may use distance one, but
  // take the longest copy each time.
  CHECK(bd::rom::pack(FileFormat::Lz10, data).value().size() <= bd_test::lz10_compress(data).size() * 21 / 20);
  CHECK(bd::rom::pack(FileFormat::Lz11, data).value().size() <= bd_test::lz11_compress(data).size() * 21 / 20);
  CHECK(bd::rom::pack(FileFormat::Lz40, data).value().size() <= bd_test::lz40_compress(data).size() * 21 / 20);
}

TEST(pack_refuses_what_it_cannot_say) {
  for (const FileFormat kind : kKinds) {
    CHECK(!bd::rom::pack(kind, {}).ok());
    CHECK(!bd::rom::pack(kind, Bytes(bd::rom::kMostPacked + 1)).ok());
    const Bytes most(bd::rom::kMostPacked, 7);
    CHECK(bd::rom::decompress(kind, bd::rom::pack(kind, most).value()).value() == most);
  }
  CHECK(!bd::rom::pack(FileFormat::Narc, Bytes{1}).ok());
}

TEST(pack_compression_layers) {
  using bd::rom::compression_layers;
  const Bytes data = sample_data(500, 8);
  Bytes content;
  CHECK(compression_layers(data, &content).empty() && content == data);
  CHECK(compression_layers({}).empty());
  const Bytes once = bd::rom::pack(FileFormat::Lz11, data).value();
  const Bytes twice = bd::rom::pack(FileFormat::Lz40, once).value();
  CHECK(compression_layers(twice, &content) == (std::vector{FileFormat::Lz40, FileFormat::Lz11}) && content == data);
  // Data that begins like a packed file and is not one.
  Bytes longer = once;
  longer.insert(longer.end(), 8, 1);
  CHECK(compression_layers(longer).empty());
  longer = twice;
  longer.insert(longer.end(), 100, 0);
  CHECK(compression_layers(longer).empty());
  // Any damage: no crash, and never more layers than it looks for.
  Random random{5};
  for (int round = 0; round < 20000; ++round) {
    Bytes bad = twice;
    for (std::uint32_t i = 0, n = 1 + random() % 4; i < n; ++i)
      bad[(random() % 2 != 0 ? random() % 12 : random()) % bad.size()] = static_cast<std::uint8_t>(random());
    if (bad[3] > 0) bad[3] = 0;  // Up to 64 KiB, or this takes long.
    if (random() % 8 == 0) bad.resize(random() % bad.size());
    CHECK(compression_layers(bad, &content).size() <= 4);
  }
}
