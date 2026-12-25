// Damaged copies of a file, for the tests of its reader: which must give an
// error or some result, never read or write outside its data (a build with
// -DBD_SANITIZE=ON checks that) and never run on without end.
#pragma once

#include <algorithm>
#include <cstdint>
#include <random>

#include "codecs.h"

namespace bd_test {

// Calls `read` with `copies` copies of `file`, each with a few bytes changed
// (most of them near the start, where the tables are), some also cut short.
// The same `seed` gives the same copies.
template <class Read>
void for_damaged_copies(const Bytes& file, int copies, std::uint32_t seed, const Read& read) {
  std::mt19937 random(seed);
  const auto below = [&random](std::size_t n) { return static_cast<std::size_t>(random()) % n; };
  for (int i = 0; i < copies; ++i) {
    Bytes damaged = file;
    const std::size_t changes = 1 + below(6);
    for (std::size_t c = 0; c < changes; ++c) {
      const std::size_t reach = below(3) == 0 ? damaged.size() : std::min<std::size_t>(damaged.size(), 16u << below(8));
      const std::size_t at = below(reach);
      static constexpr std::uint8_t kEdges[] = {0x00, 0x01, 0x7F, 0x80, 0xFF, 0x40};
      damaged[at] = below(2) == 0 ? kEdges[below(6)] : static_cast<std::uint8_t>(random());
    }
    if (below(4) == 0) damaged.resize(1 + below(damaged.size()));
    read(damaged);
  }
}

}  // namespace bd_test
