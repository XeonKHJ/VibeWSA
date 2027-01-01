#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace wsa::gzip
{

struct SparseDecompressResult
{
    uint64_t uncompressedBytes{};
    uint64_t nonZeroBytesWritten{};
    std::string sha256Hex;
};

// Computes standard IEEE 802.3 CRC-32 (gzip / zip).
uint32_t UpdateCrc32(uint32_t crc, const uint8_t* data, size_t len) noexcept;

// Streaming RFC 1951 raw DEFLATE decompressor (also reusable for ZIP entries).
// `readChunk` fills up to `cap` bytes and returns the number of bytes read (0 on EOF).
// `writeChunk` receives decompressed bytes and returns false to abort early.
// On success returns total uncompressed bytes; throws std::runtime_error on corrupt input.
uint64_t InflateRawStream(
    const std::function<size_t(uint8_t* dst, size_t cap)>& readChunk,
    const std::function<bool(const uint8_t* data, size_t len)>& writeChunk,
    uint64_t* outInputBytesConsumed = nullptr);

// Streaming RFC 1952 GZIP decompressor directly into an NTFS sparse file (`FSCTL_SET_SPARSE`).
// Skips all-zero 1 MiB blocks so sparse disk allocation stays minimal, computes streaming SHA-256,
// validates RFC 1952 CRC-32 & ISIZE (mod 2^32) for every gzip member plus optional exact 64-bit
// `expectedUncompressedBytes` and lowercase hex `expectedSha256`, and atomically renames the
// temporary file into `dstSparseImg`.
SparseDecompressResult DecompressGzipToSparseFile(
    const std::filesystem::path& srcGzPath,
    const std::filesystem::path& dstSparseImg,
    uint64_t expectedUncompressedBytes = 0,
    const std::string& expectedSha256 = {});

}  // namespace wsa::gzip
