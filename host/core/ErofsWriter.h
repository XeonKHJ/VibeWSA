#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace wsa::erofs
{

enum class EntryType : uint8_t
{
    Directory = 2,
    RegularFile = 1,
    Symlink = 7,
};

struct FsEntry
{
    EntryType type{EntryType::RegularFile};
    uint16_t mode{0644};  // permission bits (e.g. 0755, 0644, 0777)
    uint32_t uid{0};
    uint32_t gid{0};
    std::string selinuxContext;  // e.g. "u:object_r:system_lib_file:s0"
    std::string symlinkTarget;   // for Symlink
    std::vector<uint8_t> data;   // for RegularFile (in-memory payload)
    std::filesystem::path sourceFile;  // optional streaming file source for large RegularFile (e.g. APKs)
    uint64_t fileSize{0};        // set automatically when using sourceFile or data
};

// Pure-Windows deterministic read-only Linux EROFS v1 builder (4096-byte blocks, extended inodes,
// inline `security.selinux` xattrs, lexicographically sorted directory blocks).
// Generates images natively mountable by Linux 6.18 GKI EROFS + SELinux Enforcing with 0 WSL dependency.
class ErofsBuilder
{
public:
    explicit ErofsBuilder(std::string volumeName = "wsa_addon");

    // Sets SELinux context for the root "/" directory (default "u:object_r:system_file:s0").
    void SetRootContext(std::string selinuxContext);

    // Ensures all intermediate directories along `absPath` exist with `mode` & `selinuxContext`.
    // `absPath` must begin with '/' (e.g. "/system/lib64/arm64").
    void AddDirectory(
        const std::string& absPath,
        uint16_t mode = 0755,
        const std::string& selinuxContext = "u:object_r:system_file:s0");

    // Adds or replaces a regular file from in-memory bytes.
    void AddFileBytes(
        const std::string& absPath,
        std::vector<uint8_t> data,
        uint16_t mode = 0644,
        const std::string& selinuxContext = "u:object_r:system_file:s0");

    // Adds or replaces a regular file streamed from disk at WriteImage() time (avoids holding large APKs in RAM).
    void AddFileFromDisk(
        const std::string& absPath,
        const std::filesystem::path& sourceFile,
        uint16_t mode = 0644,
        const std::string& selinuxContext = "u:object_r:system_file:s0");

    // Adds or replaces a symbolic link.
    void AddSymlink(
        const std::string& absPath,
        std::string target,
        const std::string& selinuxContext = "u:object_r:system_file:s0");

    // Writes the complete deterministic EROFS v1 image atomically to `outImagePath` (via `.tmp` rename)
    // and returns the lowercase hex SHA-256 of the resulting image.
    std::string WriteImage(const std::filesystem::path& outImagePath) const;

    // Reads all entries from an existing uncompressed EROFS v1 image (built by ErofsBuilder) and merges
    // them into this builder (used when combining multiple enabled addons such as arm64 + gms).
    void ImportFromErofsImage(const std::filesystem::path& erofsImagePath);

    // Computes canonical Android SELinux file_contexts label for a `/system/...`, `/product/...`, or `/...` path.
    static std::string DefaultSelinuxContextForPath(const std::string& absPath, EntryType type);

private:
    struct Node
    {
        std::string name;
        std::string absPath;
        FsEntry entry;
        std::map<std::string, std::unique_ptr<Node>> children;

        // Assigned during layout pass
        uint64_t nid{0};
        uint32_t ino{0};
        uint32_t dataBlkAddr{0};
        uint64_t resolvedSize{0};
        std::vector<uint8_t> dirData;
        std::vector<uint8_t> xattrBody;
    };

    Node* EnsureDirNode(const std::string& absPath, uint16_t mode, const std::string& ctx);
    static std::vector<std::string> SplitAbsPath(const std::string& absPath);

    std::string m_volumeName;
    std::unique_ptr<Node> m_root;
};

struct ErofsDirEntry
{
    std::string name;
    uint8_t fileType{0};  // 1=reg, 2=dir, 7=symlink
    uint64_t size{0};
};

// Pure-Windows read-only Linux EROFS v1 reader supporting compact (32B) and extended (64B) inodes,
// FLAT_PLAIN, FLAT_INLINE, and COMPRESSED_COMPACT (2B/4B) LZ4 pclusters (used to unpack official
// Android 17 Google APEX payloads such as com.google.android.gmssystem*.apex -> apex_payload.img).
class ErofsImageReader
{
public:
    explicit ErofsImageReader(const std::filesystem::path& imagePath);
    ~ErofsImageReader();

    ErofsImageReader(const ErofsImageReader&) = delete;
    ErofsImageReader& operator=(const ErofsImageReader&) = delete;

    std::vector<ErofsDirEntry> ListDir(const std::string& absPath) const;
    std::vector<uint8_t> ReadFileBytes(const std::string& absPath) const;
    void ExtractFileToDisk(const std::string& absPath, const std::filesystem::path& dstPath) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace wsa::erofs
