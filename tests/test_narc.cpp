#include <string>

#include "codecs.h"
#include "rom/narc.h"

#include <map>
#include "test.h"

using bd::rom::Narc;
using bd_test::Bytes;

namespace {

Bytes span_bytes(bd::ByteSpan data) { return Bytes(data.begin(), data.end()); }

std::vector<bd_test::NarcMember> sample_members() {
  return {{"alpha.bin", bd_test::sample_data(100, 1)},
          {"beta.nsbmd", bd_test::sample_data(37, 2)},
          {"", Bytes{}},
          {"", bd_test::sample_data(9, 3)}};
}

}  // namespace

TEST(narc_reads_members_and_names) {
  const auto members = sample_members();
  const Bytes archive = bd_test::build_narc(members);
  const auto parsed = Narc::parse(archive);
  REQUIRE(parsed.ok());
  REQUIRE(parsed.value().file_count() == members.size());
  for (std::size_t i = 0; i < members.size(); ++i) {
    CHECK(span_bytes(parsed.value().file(i)) == members[i].data);
    CHECK(parsed.value().name(i) == members[i].name);
  }
}

TEST(narc_without_any_names) {
  const Bytes archive = bd_test::build_narc({{"", Bytes{1, 2, 3}}, {"", Bytes{4}}});
  const auto parsed = Narc::parse(archive);
  REQUIRE(parsed.ok());
  CHECK(parsed.value().file_count() == 2);
  CHECK(parsed.value().name(0).empty());
  CHECK(span_bytes(parsed.value().file(1)) == Bytes{4});

  const auto empty = Narc::parse(bd_test::build_narc({}));
  REQUIRE(empty.ok());
  CHECK(empty.value().file_count() == 0);
}

TEST(narc_accepts_name_table_pointing_into_its_own_header) {
  // Archives without names commonly store an 8-byte name table whose listing
  // offset is 4: the listing then reads the zero "first file" field and ends.
  Bytes archive = bd_test::build_narc({{"", Bytes{7, 7, 7}}});
  const std::string_view text(reinterpret_cast<const char*>(archive.data()), archive.size());
  const std::size_t btnf = text.find("BTNF");
  REQUIRE(btnf != std::string_view::npos);
  archive[btnf + 8] = 4;
  const auto parsed = Narc::parse(archive);
  REQUIRE(parsed.ok());
  CHECK(parsed.value().file_count() == 1);
}

TEST(narc_rejects_malformed_archives) {
  const Bytes good = bd_test::build_narc(sample_members());
  CHECK(!Narc::parse(Bytes{}).ok());
  CHECK(!Narc::parse(Bytes{'N', 'A', 'R', 'C'}).ok());
  Bytes wrong_magic = good;
  wrong_magic[0] = 'X';
  CHECK(!Narc::parse(wrong_magic).ok());
  for (std::size_t cut = 0; cut < good.size(); cut += 3)
    CHECK(!Narc::parse(bd::ByteSpan(good).first(cut)).ok());

  Bytes bad_member = good;  // First member's end beyond the data section.
  bad_member[16 + 8 + 4 + 4] = 0xFF;
  bad_member[16 + 8 + 4 + 5] = 0xFF;
  bad_member[16 + 8 + 4 + 6] = 0xFF;
  CHECK(!Narc::parse(bad_member).ok());

  Bytes bad_count = good;  // More members than the table holds.
  bad_count[16 + 8] = 0xFF;
  bad_count[16 + 8 + 1] = 0x7F;
  CHECK(!Narc::parse(bad_count).ok());
}

TEST(narc_survives_arbitrary_damage) {
  const Bytes good = bd_test::build_narc(sample_members());
  std::uint32_t state = 77;
  for (int i = 0; i < 5000; ++i) {
    Bytes damaged = good;
    for (int edits = 0; edits < 3; ++edits) {
      state = state * 1664525u + 1013904223u;
      damaged[(state >> 8) % damaged.size()] = static_cast<std::uint8_t>(state >> 24);
    }
    const auto parsed = Narc::parse(damaged);
    if (!parsed.ok()) continue;
    std::size_t total = 0;
    for (std::size_t m = 0; m < parsed.value().file_count(); ++m)
      total += parsed.value().file(m).size();
    CHECK(total <= damaged.size() * (parsed.value().file_count() + 1));
  }
}

TEST(narc_member_paths) {
  const Bytes archive = bd_test::build_narc(
      {{"a.bin", Bytes{1}}, {"A.BIN", Bytes{2}}, {"0003.bin", Bytes{3}}, {"", Bytes{4}}, {"", Bytes{5}}});
  const auto narc = Narc::parse(archive);
  REQUIRE(narc.ok());
  const std::vector<std::string> paths = bd::rom::member_paths(narc.value());
  REQUIRE(paths.size() == 5);
  CHECK(paths[0] == "a.bin");
  CHECK(paths[1] == "0001.bin");  // One file with the first, on some systems.
  CHECK(paths[2] == "0003.bin");
  CHECK(paths[3] == "_0003.bin");  // Another member has the name it would have.
  CHECK(paths[4] == "0004.bin");
}

TEST(narc_with_other_members) {
  const auto members = sample_members();
  const Bytes archive = bd_test::build_narc(members);
  // As it was, to the byte, when nothing changes.
  CHECK(bd::rom::narc_with(archive, {}, 1 << 20).value() == archive);
  for (const std::size_t size : {0u, 1u, 3u, 64u, 5001u}) {
    for (std::size_t changed = 0; changed < members.size(); ++changed) {
      auto expected = members;
      expected[changed].data = bd_test::sample_data(size, 77);
      const auto made = bd::rom::narc_with(archive, {{changed, expected[changed].data}}, 1 << 20);
      REQUIRE(made.ok());
      CHECK(made.value() == bd_test::build_narc(expected));  // Names, order, sizes, padding.
    }
  }
  // Too large for the caller; and exactly as large as it may be.
  CHECK(!bd::rom::narc_with(archive, {{0, bd_test::sample_data(5000, 1)}}, 5000).ok());
}

TEST(narc_with_keeps_alignment_and_shared_members) {
  // Members at multiples of 32, padded with zeros; the last is the first's bytes.
  Bytes archive = bd_test::build_narc({{"", Bytes(64, 1)}, {"", Bytes(64, 2)}, {"", Bytes(32, 3)}, {"", Bytes{}}});
  const std::size_t table = 16 + 12, image = archive.size() - 160;
  const auto put = [&archive](std::size_t at, std::uint32_t v) {
    for (int b = 0; b < 4; ++b) archive[at + b] = static_cast<std::uint8_t>(v >> (8 * b));
  };
  const auto entry = [](const Bytes& data, std::size_t i) { return bd::le32(data, 16 + 12 + i * 8); };
  put(table + 4, 40);  // The first is 40 bytes, then zeros.
  std::fill(archive.begin() + static_cast<std::ptrdiff_t>(image + 40), archive.begin() + static_cast<std::ptrdiff_t>(image + 64), std::uint8_t{0});
  put(table + 24, 0);
  put(table + 28, 40);
  REQUIRE(Narc::parse(archive).ok());
  CHECK(bd::rom::narc_with(archive, {}, 1 << 20).value() == archive);
  const Bytes other(33, 9);
  const auto made = bd::rom::narc_with(archive, {{1, other}}, 1 << 20);
  REQUIRE(made.ok());
  const auto narc = Narc::parse(made.value());
  REQUIRE(narc.ok());
  CHECK(std::equal(other.begin(), other.end(), narc.value().file(1).begin()) && narc.value().file(1).size() == 33);
  CHECK(entry(made.value(), 1) == 64 && entry(made.value(), 2) == 128);
  CHECK(entry(made.value(), 3) == entry(made.value(), 0));
  CHECK(made.value()[image + 64 + 33] == 0);  // Filled as the original.
  CHECK(bd::le32(made.value(), 8) == made.value().size());
  // One of two that share their bytes changes; the other does not.
  const auto apart = bd::rom::narc_with(archive, {{0, other}}, 1 << 20);
  REQUIRE(apart.ok());
  CHECK(Narc::parse(apart.value()).value().file(3).size() == 40);
}

TEST(narc_with_survives_arbitrary_damage) {
  const Bytes good = bd_test::build_narc(sample_members());
  const Bytes other = bd_test::sample_data(100, 5);
  std::uint32_t random = 12345;
  const auto next = [&random] { return random = random * 1664525u + 1013904223u, random >> 8; };
  std::size_t made_count = 0;
  for (int round = 0; round < 20000; ++round) {
    Bytes bad = good;
    for (std::uint32_t i = 0, n = 1 + next() % 4; i < n; ++i) bad[next() % bad.size()] = static_cast<std::uint8_t>(next());
    if (next() % 8 == 0) bad.resize(next() % bad.size());
    const auto narc = Narc::parse(bad);
    const auto made = bd::rom::narc_with(bad, {{0, other}}, 1 << 16);
    if (!narc.ok()) CHECK(!made.ok());
    if (!made.ok()) continue;
    ++made_count;
    CHECK(made.value().size() <= 1 << 16);
    const auto after = Narc::parse(made.value());
    REQUIRE(after.ok() && after.value().file_count() == narc.value().file_count());
    for (std::size_t i = 0; i < after.value().file_count(); ++i) {
      const bd::ByteSpan is = after.value().file(i), was = i == 0 ? bd::ByteSpan(other) : narc.value().file(i);
      CHECK(is.size() == was.size() && std::equal(is.begin(), is.end(), was.begin()));
    }
  }
  CHECK(made_count > 1000);
}
