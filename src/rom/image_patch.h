// A stretch of the cartridge's address space that holds other bytes than the
// ROM image does. The image itself is never changed: the console's cartridge
// (nds/cartridge.h) looks through these first. It may lie past the image's
// end, where there is nothing to replace.
#pragma once

#include <cstdint>

#include "core/bytes.h"

namespace bd::rom {

struct ImagePatch {
  std::uint32_t address = 0;
  ByteSpan bytes;
};

}  // namespace bd::rom
