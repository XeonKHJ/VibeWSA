#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace wsa::ext4
{

struct ZipEntryInfo
{
    std::string name;
    uint16_t method{0};
    uint32_t crc32{0};
    uint64_t compressedSize{0};
    uint64_t uncompressedSize{0};
    uint64_t localHeaderOffset{0};
};

// Pure-Windows ZIP / ZIP64 reader (supports > 4 GiB entries such as Google SDK x86_64/system.img
// using wsa::gzip::InflateRawStream for DEFLATE entries and direct copy for Stored entries).
class ZipArchiveReader
{
public:
    explicit ZipArchiveReader(const std::filesystem::path& zipPath);
    ~ZipArchiveReader();

    ZipArchiveReader(const ZipArchiveReader&) = delete;
    ZipArchiveReader& operator=(const ZipArchiveReader&) = delete;

    const std::vector<ZipEntryInfo>& Entries() const noexcept { return m_entries; }
    const ZipEntryInfo* FindSuffix(const std::string& suffix) const noexcept;

    std::vector<uint8_t> ReadEntryBytes(const ZipEntryInfo& entry) const;
    void ExtractEntryToFile(
        const ZipEntryInfo& entry,
        const std::filesystem::path& outPath,
        const std::function<void(uint64_t doneBytes, uint64_t totalBytes)>& progressCb = {}) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    std::vector<ZipEntryInfo> m_entries;
};

struct DirEntry
{
    std::string name;
    uint32_t inode{0};
    uint8_t fileType{0};  // 1=reg, 2=dir, 7=symlink
};

struct StatInfo
{
    bool exists{false};
    uint32_t inode{0};
    uint16_t mode{0};
    uint64_t size{0};

    bool IsDir() const noexcept { return exists && ((mode & 0170000U) == 0040000U); }
    bool IsFile() const noexcept { return exists && ((mode & 0170000U) == 0100000U); }
    bool IsSymlink() const noexcept { return exists && ((mode & 0170000U) == 0120000U); }
};

// Pure-Windows read-only Android system/product ext4 reader.
// Transparently handles:
//   - direct raw ext4 partition images (0xEF53 at 0x438)
//   - Android sparse images (0xED26FF3A) via in-memory chunk map (zero full-disk unsparse copy!)
//   - GPT disks with direct partition names (system/system_a/product/product_a)
//   - Android Dynamic Partition LP ('0PLA') super images inside GPT or at offset 0
class Ext4ImageReader
{
public:
    // Opens `imagePath` and locates partition `partitionName` (e.g. "system" or "product";
    // automatically checks both `<name>` and `<name>_a`, or mounts directly if `allowRawFallback`
    // is true and the file is a raw single-partition ext4 image).
    Ext4ImageReader(
        const std::filesystem::path& imagePath,
        const std::string& partitionName = "system",
        bool allowRawFallback = true);
    ~Ext4ImageReader();

    Ext4ImageReader(const Ext4ImageReader&) = delete;
    Ext4ImageReader& operator=(const Ext4ImageReader&) = delete;

    StatInfo Stat(const std::string& absPath) const;
    std::vector<DirEntry> ListDir(const std::string& absPath) const;
    std::vector<uint8_t> ReadFile(const std::string& absPath) const;
    void ExtractFileToDisk(const std::string& absPath, const std::filesystem::path& dstPath) const;
    std::string ReadSymlink(const std::string& absPath) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace wsa::ext4
