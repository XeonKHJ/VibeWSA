#include "ErofsWriter.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace wsa::erofs
{
namespace
{

constexpr uint32_t kBlockSize = 4096;
constexpr uint8_t kBlkSzBits = 12;
constexpr uint32_t kSuperMagic = 0xE0F5E1E2U;
constexpr uint32_t kSuperOffset = 1024;
constexpr uint16_t kInodeLayoutExtended = 1;
constexpr uint16_t kInodeFlatPlain = 0;  // shifted by 1 -> 0
constexpr uint8_t kXattrIndexSecurity = 6;

constexpr uint16_t kSIfDir = 0040000;
constexpr uint16_t kSIfReg = 0100000;
constexpr uint16_t kSIfLnk = 0120000;

#pragma pack(push, 1)
struct ErofsSuperBlock
{
    uint32_t magic;
    uint32_t checksum;
    uint32_t feature_compat;
    uint8_t blkszbits;
    uint8_t sb_extslots;
    uint16_t root_nid;
    uint64_t inos;
    uint64_t build_time;
    uint32_t build_time_nsec;
    uint32_t blocks;
    uint32_t meta_blkaddr;
    uint32_t xattr_blkaddr;
    uint8_t uuid[16];
    char volume_name[16];
    uint32_t feature_incompat;
    uint16_t available_compr_algs;
    uint16_t extra_devices;
    uint16_t devt_slotoff;
    uint8_t dirblkbits;
    uint8_t xattr_prefix_count;
    uint32_t xattr_prefix_start;
    uint64_t packed_nid;
    uint8_t xattr_filter_reserved;
    uint8_t reserved2[23];
};
static_assert(sizeof(ErofsSuperBlock) == 128, "ErofsSuperBlock must be 128 bytes");

struct ErofsInodeExtended
{
    uint16_t i_format;
    uint16_t i_xattr_icount;
    uint16_t i_mode;
    uint16_t i_reserved;
    uint64_t i_size;
    uint32_t raw_blkaddr;
    uint32_t i_ino;
    uint32_t i_uid;
    uint32_t i_gid;
    uint64_t i_mtime;
    uint32_t i_mtime_nsec;
    uint32_t i_nlink;
    uint8_t i_reserved2[16];
};
static_assert(sizeof(ErofsInodeExtended) == 64, "ErofsInodeExtended must be 64 bytes");

struct ErofsXattrIbodyHeader
{
    uint32_t h_name_filter;
    uint8_t h_shared_count;
    uint8_t h_reserved2[7];
};
static_assert(sizeof(ErofsXattrIbodyHeader) == 12, "ErofsXattrIbodyHeader must be 12 bytes");

struct ErofsXattrEntry
{
    uint8_t e_name_len;
    uint8_t e_name_index;
    uint16_t e_value_size;
};
static_assert(sizeof(ErofsXattrEntry) == 4, "ErofsXattrEntry must be 4 bytes");

struct ErofsDirent
{
    uint64_t nid;
    uint16_t nameoff;
    uint8_t file_type;
    uint8_t reserved;
};
static_assert(sizeof(ErofsDirent) == 12, "ErofsDirent must be 12 bytes");
#pragma pack(pop)

size_t AlignUp(size_t val, size_t align) noexcept
{
    return (val + align - 1) & ~(align - 1);
}

std::string BytesToLowerHex(const uint8_t* data, size_t len)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(len * 2, '\0');
    for (size_t i = 0; i < len; ++i)
    {
        out[i * 2] = kHex[(data[i] >> 4) & 0x0F];
        out[i * 2 + 1] = kHex[data[i] & 0x0F];
    }
    return out;
}

std::vector<uint8_t> BuildSelinuxXattrBody(const std::string& ctx, uint16_t& outIcount)
{
    if (ctx.empty())
    {
        outIcount = 0;
        return {};
    }
    static constexpr char kName[] = "selinux";  // 7 bytes, prefix index 6 = "security."
    const size_t nameLen = sizeof(kName) - 1;
    const size_t valLen = ctx.size();  // erofs-utils stores strlen(secontext) without trailing NUL
    const size_t entrySize = AlignUp(sizeof(ErofsXattrEntry) + nameLen + valLen, 4);
    const size_t totalSize = sizeof(ErofsXattrIbodyHeader) + entrySize;

    std::vector<uint8_t> buf(totalSize, 0);
    ErofsXattrIbodyHeader hdr{};
    hdr.h_name_filter = 0;
    hdr.h_shared_count = 0;
    std::memcpy(buf.data(), &hdr, sizeof(hdr));

    ErofsXattrEntry ent{};
    ent.e_name_len = static_cast<uint8_t>(nameLen);
    ent.e_name_index = kXattrIndexSecurity;
    ent.e_value_size = static_cast<uint16_t>(valLen);
    std::memcpy(buf.data() + sizeof(hdr), &ent, sizeof(ent));
    std::memcpy(buf.data() + sizeof(hdr) + sizeof(ent), kName, nameLen);
    std::memcpy(buf.data() + sizeof(hdr) + sizeof(ent) + nameLen, ctx.data(), valLen);

    outIcount = static_cast<uint16_t>(1 + (totalSize - sizeof(ErofsXattrIbodyHeader)) / 4);
    return buf;
}

class StreamingSha256Writer
{
public:
    explicit StreamingSha256Writer(const std::filesystem::path& path)
    {
        m_handle = ::CreateFileW(
            path.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (m_handle == INVALID_HANDLE_VALUE)
        {
            throw std::runtime_error(
                "cannot create EROFS output file (err=" + std::to_string(::GetLastError())
                + "): " + path.string());
        }
        if (::BCryptOpenAlgorithmProvider(&m_alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        {
            Close();
            throw std::runtime_error("BCryptOpenAlgorithmProvider(SHA256) failed");
        }
        DWORD objLen = 0;
        DWORD cb = 0;
        if (::BCryptGetProperty(
                m_alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &cb, 0)
                < 0
            || objLen == 0)
        {
            Close();
            throw std::runtime_error("BCryptGetProperty(SHA256) failed");
        }
        m_hashObj.resize(objLen);
        if (::BCryptCreateHash(
                m_alg, &m_hash, m_hashObj.data(), static_cast<ULONG>(m_hashObj.size()), nullptr, 0, 0)
            < 0)
        {
            Close();
            throw std::runtime_error("BCryptCreateHash(SHA256) failed");
        }
    }

    ~StreamingSha256Writer() { Close(); }

    void Write(const uint8_t* data, size_t len)
    {
        if (len == 0)
        {
            return;
        }
        if (::BCryptHashData(m_hash, const_cast<PUCHAR>(data), static_cast<ULONG>(len), 0) < 0)
        {
            throw std::runtime_error("BCryptHashData failed writing EROFS image");
        }
        size_t off = 0;
        while (off < len)
        {
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - off, 4 * 1024 * 1024));
            DWORD written = 0;
            if (!::WriteFile(m_handle, data + off, chunk, &written, nullptr) || written != chunk)
            {
                throw std::runtime_error(
                    "WriteFile failed writing EROFS image (err=" + std::to_string(::GetLastError())
                    + ")");
            }
            off += written;
            m_bytesWritten += written;
        }
    }

    void WriteZeros(size_t count)
    {
        static const std::array<uint8_t, 65536> kZeros{};
        while (count > 0)
        {
            const size_t n = std::min(count, kZeros.size());
            Write(kZeros.data(), n);
            count -= n;
        }
    }

    void CopyFromFile(const std::filesystem::path& srcPath, uint64_t expectedBytes)
    {
        HANDLE hIn = ::CreateFileW(
            srcPath.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr);
        if (hIn == INVALID_HANDLE_VALUE)
        {
            throw std::runtime_error("cannot open source file for EROFS: " + srcPath.string());
        }
        std::vector<uint8_t> buf(1024 * 1024);
        uint64_t copied = 0;
        while (copied < expectedBytes)
        {
            const DWORD want = static_cast<DWORD>(
                std::min<uint64_t>(buf.size(), expectedBytes - copied));
            DWORD got = 0;
            if (!::ReadFile(hIn, buf.data(), want, &got, nullptr) || got == 0)
            {
                ::CloseHandle(hIn);
                throw std::runtime_error("short read copying file into EROFS: " + srcPath.string());
            }
            Write(buf.data(), got);
            copied += got;
        }
        ::CloseHandle(hIn);
    }

    uint64_t BytesWritten() const noexcept { return m_bytesWritten; }

    std::string Finish()
    {
        uint8_t digest[32]{};
        if (::BCryptFinishHash(m_hash, digest, sizeof(digest), 0) < 0)
        {
            throw std::runtime_error("BCryptFinishHash failed");
        }
        ::FlushFileBuffers(m_handle);
        Close();
        return BytesToLowerHex(digest, sizeof(digest));
    }

private:
    void Close() noexcept
    {
        if (m_hash)
        {
            ::BCryptDestroyHash(m_hash);
            m_hash = nullptr;
        }
        if (m_alg)
        {
            ::BCryptCloseAlgorithmProvider(m_alg, 0);
            m_alg = nullptr;
        }
        if (m_handle != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(m_handle);
            m_handle = INVALID_HANDLE_VALUE;
        }
    }

    HANDLE m_handle{INVALID_HANDLE_VALUE};
    BCRYPT_ALG_HANDLE m_alg{nullptr};
    BCRYPT_HASH_HANDLE m_hash{nullptr};
    std::vector<uint8_t> m_hashObj;
    uint64_t m_bytesWritten{0};
};

}  // namespace

ErofsBuilder::ErofsBuilder(std::string volumeName) : m_volumeName(std::move(volumeName))
{
    m_root = std::make_unique<Node>();
    m_root->name = "";
    m_root->absPath = "/";
    m_root->entry.type = EntryType::Directory;
    m_root->entry.mode = 0755;
    m_root->entry.selinuxContext = "u:object_r:system_file:s0";
}

void ErofsBuilder::SetRootContext(std::string selinuxContext)
{
    m_root->entry.selinuxContext = std::move(selinuxContext);
}

std::string ErofsBuilder::DefaultSelinuxContextForPath(const std::string& absPath, EntryType /*type*/)
{
    if (absPath == "/system/etc/ld.config.arm64.txt"
        || absPath.rfind("/system/etc/ld.config.", 0) == 0)
    {
        return "u:object_r:system_linker_config_file:s0";
    }
    if (absPath == "/system/lib64" || absPath.rfind("/system/lib64/", 0) == 0
        || absPath == "/system/lib" || absPath.rfind("/system/lib/", 0) == 0
        || absPath == "/product/lib64" || absPath.rfind("/product/lib64/", 0) == 0
        || absPath == "/product/lib" || absPath.rfind("/product/lib/", 0) == 0)
    {
        return "u:object_r:system_lib_file:s0";
    }
    return "u:object_r:system_file:s0";
}

std::vector<std::string> ErofsBuilder::SplitAbsPath(const std::string& absPath)
{
    if (absPath.empty() || absPath[0] != '/')
    {
        throw std::invalid_argument("EROFS path must start with '/': " + absPath);
    }
    std::vector<std::string> parts;
    size_t i = 1;
    while (i < absPath.size())
    {
        while (i < absPath.size() && absPath[i] == '/')
        {
            ++i;
        }
        if (i >= absPath.size())
        {
            break;
        }
        const size_t start = i;
        while (i < absPath.size() && absPath[i] != '/')
        {
            ++i;
        }
        std::string comp = absPath.substr(start, i - start);
        if (comp == "." || comp == "..")
        {
            throw std::invalid_argument("EROFS path must not contain '.' or '..': " + absPath);
        }
        parts.push_back(std::move(comp));
    }
    return parts;
}

ErofsBuilder::Node* ErofsBuilder::EnsureDirNode(
    const std::string& absPath, uint16_t mode, const std::string& ctx)
{
    const auto parts = SplitAbsPath(absPath);
    Node* cur = m_root.get();
    std::string built;
    for (size_t idx = 0; idx < parts.size(); ++idx)
    {
        const auto& seg = parts[idx];
        built += "/" + seg;
        auto it = cur->children.find(seg);
        if (it == cur->children.end())
        {
            auto child = std::make_unique<Node>();
            child->name = seg;
            child->absPath = built;
            child->entry.type = EntryType::Directory;
            child->entry.mode = (idx + 1 == parts.size()) ? mode : 0755;
            child->entry.selinuxContext = (idx + 1 == parts.size() && !ctx.empty())
                ? ctx
                : DefaultSelinuxContextForPath(built, EntryType::Directory);
            Node* ptr = child.get();
            cur->children.emplace(seg, std::move(child));
            cur = ptr;
        }
        else
        {
            if (it->second->entry.type != EntryType::Directory)
            {
                throw std::runtime_error("EROFS path conflict: non-directory parent " + built);
            }
            if (idx + 1 == parts.size())
            {
                it->second->entry.mode = mode;
                if (!ctx.empty())
                {
                    it->second->entry.selinuxContext = ctx;
                }
            }
            cur = it->second.get();
        }
    }
    return cur;
}

void ErofsBuilder::AddDirectory(
    const std::string& absPath, uint16_t mode, const std::string& selinuxContext)
{
    EnsureDirNode(absPath, mode, selinuxContext);
}

void ErofsBuilder::AddFileBytes(
    const std::string& absPath,
    std::vector<uint8_t> data,
    uint16_t mode,
    const std::string& selinuxContext)
{
    const auto parts = SplitAbsPath(absPath);
    if (parts.empty())
    {
        throw std::invalid_argument("cannot add regular file at root '/'");
    }
    std::string parentPath = "/";
    for (size_t i = 0; i + 1 < parts.size(); ++i)
    {
        if (i > 0) parentPath += "/";
        parentPath += parts[i];
    }
    Node* parent = EnsureDirNode(parentPath, 0755, "");
    auto node = std::make_unique<Node>();
    node->name = parts.back();
    node->absPath = absPath;
    node->entry.type = EntryType::RegularFile;
    node->entry.mode = mode;
    node->entry.selinuxContext = selinuxContext.empty()
        ? DefaultSelinuxContextForPath(absPath, EntryType::RegularFile)
        : selinuxContext;
    node->entry.fileSize = data.size();
    node->entry.data = std::move(data);
    parent->children[node->name] = std::move(node);
}

void ErofsBuilder::AddFileFromDisk(
    const std::string& absPath,
    const std::filesystem::path& sourceFile,
    uint16_t mode,
    const std::string& selinuxContext)
{
    if (!std::filesystem::is_regular_file(sourceFile))
    {
        throw std::runtime_error("EROFS source file does not exist: " + sourceFile.string());
    }
    const auto parts = SplitAbsPath(absPath);
    if (parts.empty())
    {
        throw std::invalid_argument("cannot add regular file at root '/'");
    }
    std::string parentPath = "/";
    for (size_t i = 0; i + 1 < parts.size(); ++i)
    {
        if (i > 0) parentPath += "/";
        parentPath += parts[i];
    }
    Node* parent = EnsureDirNode(parentPath, 0755, "");
    auto node = std::make_unique<Node>();
    node->name = parts.back();
    node->absPath = absPath;
    node->entry.type = EntryType::RegularFile;
    node->entry.mode = mode;
    node->entry.selinuxContext = selinuxContext.empty()
        ? DefaultSelinuxContextForPath(absPath, EntryType::RegularFile)
        : selinuxContext;
    node->entry.sourceFile = sourceFile;
    node->entry.fileSize = std::filesystem::file_size(sourceFile);
    parent->children[node->name] = std::move(node);
}

void ErofsBuilder::AddSymlink(
    const std::string& absPath, std::string target, const std::string& selinuxContext)
{
    const auto parts = SplitAbsPath(absPath);
    if (parts.empty())
    {
        throw std::invalid_argument("cannot add symlink at root '/'");
    }
    std::string parentPath = "/";
    for (size_t i = 0; i + 1 < parts.size(); ++i)
    {
        if (i > 0) parentPath += "/";
        parentPath += parts[i];
    }
    Node* parent = EnsureDirNode(parentPath, 0755, "");
    auto node = std::make_unique<Node>();
    node->name = parts.back();
    node->absPath = absPath;
    node->entry.type = EntryType::Symlink;
    node->entry.mode = 0777;
    node->entry.selinuxContext = selinuxContext.empty()
        ? DefaultSelinuxContextForPath(absPath, EntryType::Symlink)
        : selinuxContext;
    node->entry.symlinkTarget = std::move(target);
    node->entry.fileSize = node->entry.symlinkTarget.size();
    parent->children[node->name] = std::move(node);
}

std::string ErofsBuilder::WriteImage(const std::filesystem::path& outImagePath) const
{
    // 1. Collect all nodes in deterministic BFS/preorder traversal (std::map guarantees sorted children).
    std::vector<Node*> allNodes;
    std::vector<Node*> parents;
    std::function<void(Node*, Node*)> collect = [&](Node* n, Node* parent) {
        allNodes.push_back(n);
        parents.push_back(parent);
        for (auto& [_, child] : n->children)
        {
            collect(child.get(), n);
        }
    };
    collect(m_root.get(), m_root.get());

    // 2. Assign metadata slots (meta_blkaddr = 1, slot 0 reserved padding so root_nid = 1, ino starts at 1).
    size_t metaBytes = 32;  // reserve slot 0 so root_nid == 1 (never 0)
    for (size_t idx = 0; idx < allNodes.size(); ++idx)
    {
        Node* n = allNodes[idx];
        uint16_t icount = 0;
        n->xattrBody = BuildSelinuxXattrBody(n->entry.selinuxContext, icount);
        n->nid = static_cast<uint64_t>(metaBytes / 32);
        n->ino = static_cast<uint32_t>(idx + 1);
        const size_t slotBytes = AlignUp(sizeof(ErofsInodeExtended) + n->xattrBody.size(), 32);
        metaBytes += slotBytes;
    }

    const uint32_t metaBlkAddr = 1;
    const uint32_t metaBlocks = static_cast<uint32_t>(AlignUp(metaBytes, kBlockSize) / kBlockSize);

    // 3. Build directory block payloads (sorted lexicographically by entry name, "." and ".." included).
    for (size_t idx = 0; idx < allNodes.size(); ++idx)
    {
        Node* n = allNodes[idx];
        if (n->entry.type != EntryType::Directory)
        {
            continue;
        }
        struct PendingEnt
        {
            std::string name;
            uint64_t nid;
            uint8_t fileType;
        };
        std::vector<PendingEnt> ents;
        ents.reserve(n->children.size() + 2);
        ents.push_back({".", n->nid, static_cast<uint8_t>(EntryType::Directory)});
        ents.push_back({"..", parents[idx]->nid, static_cast<uint8_t>(EntryType::Directory)});
        for (const auto& [cname, cnode] : n->children)
        {
            ents.push_back({cname, cnode->nid, static_cast<uint8_t>(cnode->entry.type)});
        }
        std::sort(ents.begin(), ents.end(), [](const PendingEnt& a, const PendingEnt& b) {
            return a.name < b.name;
        });

        n->dirData.clear();
        size_t pos = 0;
        while (pos < ents.size())
        {
            // Pack as many entries into one 4096-byte directory block as fit (leave 1 NUL byte if multi-block
            // or exact end-of-block; EROFS uses next dirent nameoff or NUL/block-end for the last entry).
            size_t count = 0;
            size_t namesBytes = 0;
            while (pos + count < ents.size())
            {
                const size_t nextNames = namesBytes + ents[pos + count].name.size();
                const size_t nextDirents = (count + 1) * sizeof(ErofsDirent);
                if (nextDirents + nextNames > kBlockSize)
                {
                    if (count == 0)
                    {
                        throw std::runtime_error("directory entry name exceeds EROFS block size");
                    }
                    break;
                }
                namesBytes = nextNames;
                ++count;
            }

            std::array<uint8_t, kBlockSize> blk{};
            size_t nameOff = count * sizeof(ErofsDirent);
            for (size_t i = 0; i < count; ++i)
            {
                const auto& pe = ents[pos + i];
                ErofsDirent de{};
                de.nid = pe.nid;
                de.nameoff = static_cast<uint16_t>(nameOff);
                de.file_type = pe.fileType;
                de.reserved = 0;
                std::memcpy(blk.data() + i * sizeof(ErofsDirent), &de, sizeof(de));
                std::memcpy(blk.data() + nameOff, pe.name.data(), pe.name.size());
                nameOff += pe.name.size();
            }

            const bool isLastBlock = (pos + count == ents.size());
            if (isLastBlock && pos == 0)
            {
                // Single-block directory: i_size = exact used bytes (nameOff).
                n->dirData.insert(n->dirData.end(), blk.begin(), blk.begin() + nameOff);
            }
            else if (isLastBlock)
            {
                n->dirData.insert(n->dirData.end(), blk.begin(), blk.begin() + nameOff);
            }
            else
            {
                n->dirData.insert(n->dirData.end(), blk.begin(), blk.end());
            }
            pos += count;
        }
        n->resolvedSize = n->dirData.size();
    }

    // 4. Assign 4096-byte aligned data block addresses (starting right after metadata blocks).
    uint32_t nextDataBlk = metaBlkAddr + metaBlocks;
    for (Node* n : allNodes)
    {
        if (n->entry.type == EntryType::Directory)
        {
            n->resolvedSize = n->dirData.size();
        }
        else if (n->entry.type == EntryType::Symlink)
        {
            n->resolvedSize = n->entry.symlinkTarget.size();
        }
        else
        {
            n->resolvedSize = n->entry.sourceFile.empty() ? n->entry.data.size() : n->entry.fileSize;
        }

        if (n->resolvedSize > 0)
        {
            n->dataBlkAddr = nextDataBlk;
            const uint64_t blks = (n->resolvedSize + kBlockSize - 1) / kBlockSize;
            nextDataBlk += static_cast<uint32_t>(blks);
        }
        else
        {
            n->dataBlkAddr = 0;
        }
    }
    const uint32_t totalBlocks = nextDataBlk;

    // 5. Write image atomically via `.tmp` file + streaming SHA-256.
    if (outImagePath.has_parent_path())
    {
        std::filesystem::create_directories(outImagePath.parent_path());
    }
    const auto tmpPath = outImagePath.wstring() + L".tmp";
    ::DeleteFileW(tmpPath.c_str());

    std::string sha256Hex;
    try
    {
        StreamingSha256Writer writer(tmpPath);

        // Block 0: 1024-byte pad + 128-byte superblock + pad to 4096 bytes.
        std::array<uint8_t, kBlockSize> block0{};
        ErofsSuperBlock sb{};
        sb.magic = kSuperMagic;
        sb.checksum = 0;
        sb.feature_compat = 0;
        sb.blkszbits = kBlkSzBits;
        sb.sb_extslots = 0;
        sb.root_nid = static_cast<uint16_t>(m_root->nid);
        sb.inos = static_cast<uint64_t>(allNodes.size());
        sb.build_time = 0;
        sb.build_time_nsec = 0;
        sb.blocks = totalBlocks;
        sb.meta_blkaddr = metaBlkAddr;
        sb.xattr_blkaddr = 0;
        const size_t vnLen = std::min<size_t>(m_volumeName.size(), sizeof(sb.volume_name));
        std::memcpy(sb.volume_name, m_volumeName.data(), vnLen);
        sb.feature_incompat = 0;
        sb.dirblkbits = 0;
        std::memcpy(block0.data() + kSuperOffset, &sb, sizeof(sb));
        writer.Write(block0.data(), block0.size());

        // Blocks [1 .. metaBlocks]: metadata area (32-byte leading pad + extended inodes + inline xattrs).
        std::vector<uint8_t> metaArea(static_cast<size_t>(metaBlocks) * kBlockSize, 0);
        for (Node* n : allNodes)
        {
            const size_t off = static_cast<size_t>(n->nid) * 32;
            uint16_t icount = 0;
            const auto xattr = BuildSelinuxXattrBody(n->entry.selinuxContext, icount);

            uint16_t typeBits = kSIfReg;
            uint32_t nlink = 1;
            if (n->entry.type == EntryType::Directory)
            {
                typeBits = kSIfDir;
                nlink = 2;
                for (const auto& [_, ch] : n->children)
                {
                    if (ch->entry.type == EntryType::Directory)
                    {
                        ++nlink;
                    }
                }
            }
            else if (n->entry.type == EntryType::Symlink)
            {
                typeBits = kSIfLnk;
            }

            ErofsInodeExtended ino{};
            ino.i_format = static_cast<uint16_t>(kInodeLayoutExtended | (kInodeFlatPlain << 1));
            ino.i_xattr_icount = icount;
            ino.i_mode = static_cast<uint16_t>(typeBits | (n->entry.mode & 07777));
            ino.i_reserved = 0;
            ino.i_size = n->resolvedSize;
            ino.raw_blkaddr = n->dataBlkAddr;
            ino.i_ino = n->ino;
            ino.i_uid = n->entry.uid;
            ino.i_gid = n->entry.gid;
            ino.i_mtime = 0;
            ino.i_mtime_nsec = 0;
            ino.i_nlink = nlink;

            std::memcpy(metaArea.data() + off, &ino, sizeof(ino));
            if (!xattr.empty())
            {
                std::memcpy(metaArea.data() + off + sizeof(ino), xattr.data(), xattr.size());
            }
        }
        writer.Write(metaArea.data(), metaArea.size());

        // Data blocks for every non-empty node in exact assigned order.
        for (Node* n : allNodes)
        {
            if (n->resolvedSize == 0)
            {
                continue;
            }
            const uint64_t expectedPos = static_cast<uint64_t>(n->dataBlkAddr) * kBlockSize;
            if (writer.BytesWritten() != expectedPos)
            {
                throw std::runtime_error("internal EROFS data block alignment error");
            }
            if (n->entry.type == EntryType::Directory)
            {
                writer.Write(n->dirData.data(), n->dirData.size());
            }
            else if (n->entry.type == EntryType::Symlink)
            {
                writer.Write(
                    reinterpret_cast<const uint8_t*>(n->entry.symlinkTarget.data()),
                    n->entry.symlinkTarget.size());
            }
            else if (!n->entry.sourceFile.empty())
            {
                writer.CopyFromFile(n->entry.sourceFile, n->resolvedSize);
            }
            else
            {
                writer.Write(n->entry.data.data(), n->entry.data.size());
            }
            const size_t rem = static_cast<size_t>(n->resolvedSize % kBlockSize);
            if (rem != 0)
            {
                writer.WriteZeros(kBlockSize - rem);
            }
        }

        const uint64_t expectedTotal = static_cast<uint64_t>(totalBlocks) * kBlockSize;
        if (writer.BytesWritten() != expectedTotal)
        {
            throw std::runtime_error("internal EROFS total size mismatch");
        }
        sha256Hex = writer.Finish();
    }
    catch (...)
    {
        ::DeleteFileW(tmpPath.c_str());
        throw;
    }

    if (!::MoveFileExW(tmpPath.c_str(), outImagePath.c_str(), MOVEFILE_REPLACE_EXISTING))
    {
        const DWORD err = ::GetLastError();
        ::DeleteFileW(tmpPath.c_str());
        throw std::runtime_error(
            "MoveFileExW failed finalizing EROFS image (err=" + std::to_string(err) + ")");
    }
    return sha256Hex;
}

void ErofsBuilder::ImportFromErofsImage(const std::filesystem::path& erofsImagePath)
{
    std::ifstream in(erofsImagePath, std::ios::binary);
    if (!in)
    {
        throw std::runtime_error("cannot open EROFS image for import: " + erofsImagePath.string());
    }
    auto readAt = [&](uint64_t off, void* dst, size_t len) {
        in.seekg(static_cast<std::streamoff>(off), std::ios::beg);
        in.read(static_cast<char*>(dst), static_cast<std::streamsize>(len));
        if (static_cast<size_t>(in.gcount()) != len)
        {
            throw std::runtime_error("truncated EROFS image: " + erofsImagePath.string());
        }
    };

    ErofsSuperBlock sb{};
    readAt(kSuperOffset, &sb, sizeof(sb));
    if (sb.magic != kSuperMagic || sb.blkszbits != kBlkSzBits)
    {
        throw std::runtime_error("unsupported EROFS image header: " + erofsImagePath.string());
    }
    const uint64_t metaBase = static_cast<uint64_t>(sb.meta_blkaddr) * kBlockSize;

    auto readSelinuxCtx = [&](uint64_t xattrOff, uint16_t icount) -> std::string {
        if (icount == 0)
        {
            return {};
        }
        const size_t ibodySz = sizeof(ErofsXattrIbodyHeader) + 4U * (icount - 1U);
        std::vector<uint8_t> buf(ibodySz);
        readAt(xattrOff, buf.data(), ibodySz);
        ErofsXattrIbodyHeader hdr{};
        std::memcpy(&hdr, buf.data(), sizeof(hdr));
        size_t pos = sizeof(ErofsXattrIbodyHeader) + static_cast<size_t>(hdr.h_shared_count) * 4U;
        while (pos + sizeof(ErofsXattrEntry) <= ibodySz)
        {
            ErofsXattrEntry ent{};
            std::memcpy(&ent, buf.data() + pos, sizeof(ent));
            const size_t nameStart = pos + sizeof(ErofsXattrEntry);
            const size_t valStart = nameStart + ent.e_name_len;
            const size_t valEnd = valStart + ent.e_value_size;
            if (valEnd > ibodySz)
            {
                break;
            }
            if (ent.e_name_index == kXattrIndexSecurity && ent.e_name_len == 7
                && std::memcmp(buf.data() + nameStart, "selinux", 7) == 0)
            {
                return std::string(
                    reinterpret_cast<const char*>(buf.data() + valStart), ent.e_value_size);
            }
            pos += AlignUp(sizeof(ErofsXattrEntry) + ent.e_name_len + ent.e_value_size, 4);
        }
        return {};
    };

    std::function<void(uint64_t, const std::string&)> walk = [&](uint64_t nid, const std::string& curPath) {
        const uint64_t inoOff = metaBase + nid * 32ULL;
        ErofsInodeExtended ino{};
        readAt(inoOff, &ino, sizeof(ino));
        if ((ino.i_format & 1U) != kInodeLayoutExtended)
        {
            throw std::runtime_error("ImportFromErofsImage only supports extended flat EROFS inodes");
        }
        const std::string ctx = readSelinuxCtx(inoOff + sizeof(ino), ino.i_xattr_icount);
        const uint16_t ftype = ino.i_mode & 0170000;
        const uint16_t perm = ino.i_mode & 07777;

        if (ftype == kSIfDir)
        {
            if (curPath != "/")
            {
                AddDirectory(curPath, perm, ctx);
            }
            if (ino.i_size == 0)
            {
                return;
            }
            std::vector<uint8_t> ddata(static_cast<size_t>(ino.i_size));
            readAt(static_cast<uint64_t>(ino.raw_blkaddr) * kBlockSize, ddata.data(), ddata.size());
            for (size_t blkOff = 0; blkOff < ddata.size(); blkOff += kBlockSize)
            {
                const size_t blkLen = std::min<size_t>(kBlockSize, ddata.size() - blkOff);
                if (blkLen < sizeof(ErofsDirent))
                {
                    break;
                }
                ErofsDirent first{};
                std::memcpy(&first, ddata.data() + blkOff, sizeof(first));
                const size_t count = first.nameoff / sizeof(ErofsDirent);
                for (size_t i = 0; i < count; ++i)
                {
                    ErofsDirent de{};
                    std::memcpy(&de, ddata.data() + blkOff + i * sizeof(ErofsDirent), sizeof(de));
                    size_t nextOff = blkLen;
                    if (i + 1 < count)
                    {
                        ErofsDirent nxt{};
                        std::memcpy(
                            &nxt, ddata.data() + blkOff + (i + 1) * sizeof(ErofsDirent), sizeof(nxt));
                        nextOff = nxt.nameoff;
                    }
                    if (de.nameoff >= blkLen || nextOff > blkLen || nextOff < de.nameoff)
                    {
                        continue;
                    }
                    size_t nlen = nextOff - de.nameoff;
                    const char* namePtr = reinterpret_cast<const char*>(ddata.data() + blkOff + de.nameoff);
                    while (nlen > 0 && namePtr[nlen - 1] == '\0')
                    {
                        --nlen;
                    }
                    std::string name(namePtr, nlen);
                    if (name == "." || name == ".." || name.empty())
                    {
                        continue;
                    }
                    const std::string childPath = (curPath == "/") ? ("/" + name) : (curPath + "/" + name);
                    walk(de.nid, childPath);
                }
            }
        }
        else if (ftype == kSIfLnk)
        {
            std::string target(static_cast<size_t>(ino.i_size), '\0');
            if (ino.i_size > 0)
            {
                readAt(static_cast<uint64_t>(ino.raw_blkaddr) * kBlockSize, target.data(), target.size());
            }
            AddSymlink(curPath, std::move(target), ctx);
        }
        else if (ftype == kSIfReg)
        {
            std::vector<uint8_t> bytes(static_cast<size_t>(ino.i_size));
            if (ino.i_size > 0)
            {
                readAt(static_cast<uint64_t>(ino.raw_blkaddr) * kBlockSize, bytes.data(), bytes.size());
            }
            AddFileBytes(curPath, std::move(bytes), perm, ctx);
        }
    };

    walk(sb.root_nid, "/");
}

}  // namespace wsa::erofs
