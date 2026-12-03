#pragma once

// Thin, hardened wrapper around zlib's inflate and crc32 primitives.
//
// Every entry point either returns a complete result or throws InflateError;
// nothing is signalled with sentinel values, and decompressed output is capped so
// a hostile stream cannot exhaust memory.

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace ofd {

struct InflateError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// Default ceiling for one decompressed blob (512 MiB).
inline constexpr std::size_t kInflateMaxOutput = 512ull * 1024 * 1024;

// Inflates a bare DEFLATE stream (no zlib header, i.e. ZIP method 8 payloads).
// expected_size != 0 requires the result to be exactly that long; producing more
// than `limit` bytes fails before the output buffer grows past the limit.
std::vector<std::byte> inflate_raw(std::span<const std::byte> in, std::size_t expected_size = 0,
                                   std::size_t limit = kInflateMaxOutput);

// Inflates a zlib-wrapped stream (2-byte header plus Adler-32 trailer).
std::vector<std::byte> inflate_zlib(std::span<const std::byte> in, std::size_t expected_size = 0,
                                    std::size_t limit = kInflateMaxOutput);

// CRC-32 (IEEE 802.3) of `data`, delegating to zlib; an empty span yields 0.
std::uint32_t crc32(std::span<const std::byte> data);

}  // namespace ofd
