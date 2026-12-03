#include "ofd/inflate.hpp"

#include <algorithm>
#include <limits>
#include <string>

#include <zlib.h>

namespace ofd {
namespace {

// Output is produced in fixed chunks: a hostile stream therefore cannot make us
// reserve its declared size up front, and the working buffer stays bounded.
constexpr std::size_t kChunkSize = 64 * 1024;

// Owns the z_stream so inflateEnd runs on every exit path, including throws.
class InflateStream {
 public:
  // window_bits < 0 requests a bare DEFLATE stream, otherwise zlib framing.
  explicit InflateStream(int window_bits) {
    const int result =
        window_bits < 0 ? ::inflateInit2(&stream_, window_bits) : ::inflateInit(&stream_);
    if (result != Z_OK) {
      throw InflateError("zlib inflateInit failed (code " + std::to_string(result) + ')');
    }
    initialized_ = true;
  }

  ~InflateStream() {
    if (initialized_) {
      ::inflateEnd(&stream_);
    }
  }

  InflateStream(const InflateStream&) = delete;
  InflateStream& operator=(const InflateStream&) = delete;

  z_stream& stream() noexcept { return stream_; }

 private:
  z_stream stream_{};
  bool initialized_ = false;
};

[[noreturn]] void throw_stream_error(const char* format, int code, const char* zlib_message) {
  std::string message = "inflate failed on ";
  message += format;
  message += " stream (zlib code ";
  message += std::to_string(code);
  message += ')';
  if (zlib_message != nullptr) {
    message += ": ";
    message += zlib_message;
  }
  throw InflateError(message);
}

[[noreturn]] void throw_truncated(const char* format) {
  throw InflateError(std::string("truncated ") + format + " stream");
}

std::vector<std::byte> inflate_impl(std::span<const std::byte> in, std::size_t expected_size,
                                    std::size_t limit, int window_bits, const char* format) {
  if (in.size() > std::numeric_limits<uInt>::max()) {
    throw InflateError(std::string("compressed input for ") + format + " stream is too large");
  }

  InflateStream stream(window_bits);
  z_stream& zs = stream.stream();
  zs.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(in.data()));
  zs.avail_in = static_cast<uInt>(in.size());

  // Offer one byte more than the room left so that output past `limit` becomes
  // observable, while the buffer never exceeds limit + 1 bytes.
  const std::size_t scratch_size = limit < kChunkSize ? limit + 1 : kChunkSize;
  std::vector<std::byte> scratch(scratch_size);
  std::vector<std::byte> out;

  for (;;) {
    const std::size_t room = limit - out.size();
    const std::size_t offer = room < scratch_size ? room + 1 : scratch_size;
    zs.next_out = reinterpret_cast<Bytef*>(scratch.data());
    zs.avail_out = static_cast<uInt>(offer);

    const int result = ::inflate(&zs, Z_NO_FLUSH);
    const std::size_t produced = offer - zs.avail_out;
    if (produced > room) {
      throw InflateError(std::string("inflated ") + format + " output exceeds the limit of " +
                         std::to_string(limit) + " bytes");
    }
    out.insert(out.end(), scratch.begin(),
               scratch.begin() + static_cast<std::ptrdiff_t>(produced));

    if (result == Z_STREAM_END) {
      break;
    }
    if (result == Z_OK) {
      if (zs.avail_in == 0 && produced == 0) {
        throw_truncated(format);
      }
      continue;
    }
    if (result == Z_BUF_ERROR) {
      // All input is handed over at once, so "no progress possible" means the
      // stream ended prematurely.
      throw_truncated(format);
    }
    throw_stream_error(format, result, zs.msg);
  }

  if (zs.avail_in != 0) {
    throw InflateError(std::string("trailing data after the end of the ") + format + " stream");
  }
  if (expected_size != 0 && out.size() != expected_size) {
    throw InflateError("inflated " + std::string(format) + " size " + std::to_string(out.size()) +
                       " does not match the expected " + std::to_string(expected_size) + " bytes");
  }
  return out;
}

}  // namespace

std::vector<std::byte> inflate_raw(std::span<const std::byte> in, std::size_t expected_size,
                                   std::size_t limit) {
  return inflate_impl(in, expected_size, limit, -MAX_WBITS, "raw deflate");
}

std::vector<std::byte> inflate_zlib(std::span<const std::byte> in, std::size_t expected_size,
                                    std::size_t limit) {
  return inflate_impl(in, expected_size, limit, MAX_WBITS, "zlib");
}

std::uint32_t crc32(std::span<const std::byte> data) {
  ::uLong value = ::crc32(0L, Z_NULL, 0);
  std::size_t offset = 0;
  while (offset < data.size()) {
    // zlib takes a 32-bit length, so long inputs are folded in chunks.
    const std::size_t chunk = std::min(kChunkSize, data.size() - offset);
    value = ::crc32(value, reinterpret_cast<const Bytef*>(data.data() + offset),
                    static_cast<uInt>(chunk));
    offset += chunk;
  }
  return static_cast<std::uint32_t>(value);
}

}  // namespace ofd
