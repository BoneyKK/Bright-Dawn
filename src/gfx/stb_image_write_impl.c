/* The PNG writer of the stb libraries (third_party/stb/stb_image_write.h),
   compiled once, as it comes, in its own target (bd_stb_image_write). Files
   are written by the caller (src/gfx/png_file.cpp), so no stdio here. */
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"
