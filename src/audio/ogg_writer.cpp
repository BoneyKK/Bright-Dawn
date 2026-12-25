#include "audio/ogg_writer.h"

#include <algorithm>
#include <fstream>
#include <system_error>

#include <ogg/ogg.h>
#include <vorbis/codec.h>
#include <vorbis/vorbisenc.h>

#include "core/utf8_path.h"

namespace bd::audio {

namespace {

// libvorbis's state for one file, freed in the right order.
struct Encoder {
  vorbis_info info{};
  vorbis_comment comment{};
  vorbis_dsp_state dsp{};
  vorbis_block block{};
  ogg_stream_state stream{};
  bool dsp_ready = false, stream_ready = false;

  Encoder() {
    vorbis_info_init(&info);
    vorbis_comment_init(&comment);
  }
  ~Encoder() {
    if (stream_ready) ogg_stream_clear(&stream);
    if (dsp_ready) {
      vorbis_block_clear(&block);
      vorbis_dsp_clear(&dsp);
    }
    vorbis_comment_clear(&comment);
    vorbis_info_clear(&info);
  }
  Encoder(const Encoder&) = delete;
  Encoder& operator=(const Encoder&) = delete;
};

bool write_page(std::ofstream& out, const ogg_page& page) {
  out.write(reinterpret_cast<const char*>(page.header), page.header_len);
  out.write(reinterpret_cast<const char*>(page.body), page.body_len);
  return static_cast<bool>(out);
}

}  // namespace

Status write_ogg(const std::filesystem::path& file, const std::int16_t* samples, std::size_t frames, int channels,
                 int rate, const std::vector<OggTag>& tags, float quality) {
  const std::string name = utf8(file.filename());
  if (frames == 0 || samples == nullptr) return Error{ErrorCode::InvalidArgument, name + ": no sound to write"};
  if (channels != 1 && channels != 2) return Error{ErrorCode::InvalidArgument, name + ": only 1 or 2 channels"};
  Encoder e;
  if (vorbis_encode_init_vbr(&e.info, channels, rate, quality) != 0)
    return Error{ErrorCode::Unsupported, name + ": the encoder cannot take " + std::to_string(rate) + " samples a second"};
  vorbis_comment_add_tag(&e.comment, "ENCODER", "Bright Dawn (libvorbis)");
  for (const auto& [tag, value] : tags) vorbis_comment_add_tag(&e.comment, tag.c_str(), value.c_str());
  vorbis_analysis_init(&e.dsp, &e.info);
  vorbis_block_init(&e.dsp, &e.block);
  e.dsp_ready = true;
  // A serial number of the stream: any number, the same for the same sound.
  // Unsigned, as it wraps.
  std::uint32_t serial = 0x42440000;
  for (std::size_t i = 0; i < frames * static_cast<std::size_t>(channels); i += 4097)
    serial = serial * 31 + static_cast<std::uint32_t>(samples[i]);
  ogg_stream_init(&e.stream, static_cast<int>(serial));
  e.stream_ready = true;

  std::filesystem::path part = file;
  part += ".part";
  std::ofstream out(part, std::ios::binary | std::ios::trunc);
  if (!out) return Error{ErrorCode::Io, "cannot write " + utf8(part)};

  ogg_packet header, comments, codebooks;
  vorbis_analysis_headerout(&e.dsp, &e.comment, &header, &comments, &codebooks);
  ogg_stream_packetin(&e.stream, &header);
  ogg_stream_packetin(&e.stream, &comments);
  ogg_stream_packetin(&e.stream, &codebooks);
  ogg_page page;
  bool good = true;
  while (good && ogg_stream_flush(&e.stream, &page) != 0) good = write_page(out, page);

  // The sound, a piece at a time; then the end.
  constexpr std::size_t kPiece = 4096;
  std::size_t done = 0;
  bool ended = false;
  while (good && !ended) {
    if (done < frames) {
      const std::size_t n = std::min(kPiece, frames - done);
      float** buffer = vorbis_analysis_buffer(&e.dsp, static_cast<int>(n));
      for (std::size_t f = 0; f < n; ++f)
        for (int c = 0; c < channels; ++c)
          buffer[c][f] = static_cast<float>(samples[(done + f) * static_cast<std::size_t>(channels) + static_cast<std::size_t>(c)]) / 32768.0f;
      vorbis_analysis_wrote(&e.dsp, static_cast<int>(n));
      done += n;
    } else {
      vorbis_analysis_wrote(&e.dsp, 0);
    }
    while (good && vorbis_analysis_blockout(&e.dsp, &e.block) == 1) {
      vorbis_analysis(&e.block, nullptr);
      vorbis_bitrate_addblock(&e.block);
      ogg_packet packet;
      while (good && vorbis_bitrate_flushpacket(&e.dsp, &packet) == 1) {
        ogg_stream_packetin(&e.stream, &packet);
        while (good && ogg_stream_pageout(&e.stream, &page) != 0) {
          good = write_page(out, page);
          if (ogg_page_eos(&page)) ended = true;
        }
      }
    }
  }
  out.close();
  std::error_code ec;
  if (!good || !out) {
    std::filesystem::remove(part, ec);
    return Error{ErrorCode::Io, "cannot write " + utf8(part)};
  }
  std::filesystem::rename(part, file, ec);
  if (ec) {
    std::filesystem::remove(part, ec);
    return Error{ErrorCode::Io, "cannot rename " + utf8(part) + ": " + ec.message()};
  }
  return {};
}

}  // namespace bd::audio
