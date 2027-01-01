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
        || absPath == "/product/lib" || absPath.rfind("/product/lib/", 0) == 0
        || absPath == "/system_ext/lib64" || absPath.rfind("/system_ext/lib64/", 0) == 0
        || absPath == "/system_ext/lib" || absPath.rfind("/system_ext/lib/", 0) == 0)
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

    std::function<void(uint64_t, const std::string&, int)> walk =
        [&](uint64_t nid, const std::string& curPath, int depth) {
            if (depth > 32)
            {
                throw std::runtime_error("EROFS directory recursion depth exceeds safety cap");
            }
            if (nid > (UINT64_MAX - metaBase) / 32ULL)
            {
                throw std::runtime_error("EROFS inode nid overflow");
            }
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
                if (ino.i_size > 16ULL * 1024 * 1024)
                {
                    throw std::runtime_error("EROFS directory exceeds safety cap");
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
                    if (first.nameoff < sizeof(ErofsDirent) || first.nameoff > blkLen)
                    {
                        throw std::runtime_error("corrupt EROFS dirent nameoff");
                    }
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
                        walk(de.nid, childPath, depth + 1);
                    }
                }
            }
            else if (ftype == kSIfLnk)
            {
                if (ino.i_size > 4096ULL)
                {
                    throw std::runtime_error("EROFS symlink exceeds safety cap");
                }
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

    walk(sb.root_nid, "/", 0);
}

// ============================================================================
// Pure-Windows read-only EROFS v1 reader (supports compact/extended inodes,
// FLAT_PLAIN, FLAT_INLINE, and COMPRESSED_COMPACT LZ4 pclusters).
// ============================================================================

namespace
{
uint16_t RdLe16(const uint8_t* p) noexcept
{
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t RdLe32(const uint8_t* p) noexcept
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8)
        | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t RdLe64(const uint8_t* p) noexcept
{
    return static_cast<uint64_t>(RdLe32(p)) | (static_cast<uint64_t>(RdLe32(p + 4)) << 32);
}

void DecompressErofsLz4Block(
    const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstLen)
{
    // EROFS right-aligns LZ4 streams inside a 4 KiB pcluster with leading 0x00 padding bytes.
    size_t i = 0;
    while (i < srcLen && src[i] == 0)
    {
        ++i;
    }
    size_t out = 0;
    while (i < srcLen && out < dstLen)
    {
        const uint8_t token = src[i++];
        size_t litLen = token >> 4;
        if (litLen == 15)
        {
            while (i < srcLen)
            {
                const uint8_t b = src[i++];
                litLen += b;
                if (litLen > srcLen)
                {
                    throw std::runtime_error("corrupt EROFS LZ4 literal length");
                }
                if (b != 255) break;
            }
        }
        const size_t copyLit = std::min(litLen, dstLen - out);
        if (copyLit > srcLen - i)
        {
            throw std::runtime_error("corrupt EROFS LZ4 literal run");
        }
        if (copyLit > 0)
        {
            std::memcpy(dst + out, src + i, copyLit);
            i += copyLit;
            out += copyLit;
        }
        if (out >= dstLen || i >= srcLen)
        {
            break;
        }
        if (srcLen - i < 2)
        {
            throw std::runtime_error("truncated EROFS LZ4 match offset");
        }
        const size_t matchOff = static_cast<size_t>(src[i]) | (static_cast<size_t>(src[i + 1]) << 8);
        i += 2;
        if (matchOff == 0 || matchOff > out)
        {
            throw std::runtime_error("invalid EROFS LZ4 match offset");
        }
        size_t matchLen = static_cast<size_t>(token & 0x0F) + 4;
        if ((token & 0x0F) == 15)
        {
            while (i < srcLen)
            {
                const uint8_t b = src[i++];
                if (matchLen <= dstLen)
                {
                    matchLen += b;
                }
                if (b != 255) break;
            }
        }
        if (matchLen > dstLen - out)
        {
            // EROFS may decompress slightly past tail of last lcluster; clamp cleanly if valid
            matchLen = dstLen - out;
        }
        size_t mpos = out - matchOff;
        for (size_t k = 0; k < matchLen; ++k)
        {
            dst[out++] = dst[mpos++];
        }
    }
    if (out != dstLen)
    {
        throw std::runtime_error(
            "EROFS LZ4 block decompressed " + std::to_string(out) + " bytes, expected "
            + std::to_string(dstLen));
    }
}
}  // namespace

struct ErofsImageReader::Impl
{
    HANDLE hFile{INVALID_HANDLE_VALUE};
    uint64_t fileSize{0};
    uint32_t blockSize{4096};
    uint32_t rootNid{0};
    uint64_t metaBase{0};

    ~Impl()
    {
        if (hFile != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(hFile);
            hFile = INVALID_HANDLE_VALUE;
        }
    }

    void ReadAt(uint64_t off, uint8_t* dst, size_t len) const
    {
        if (len == 0) return;
        if (off > fileSize || len > fileSize - off)
        {
            throw std::runtime_error("EROFS read out of bounds");
        }
        size_t done = 0;
        while (done < len)
        {
            OVERLAPPED ov{};
            const uint64_t cur = off + done;
            ov.Offset = static_cast<DWORD>(cur & 0xFFFFFFFFULL);
            ov.OffsetHigh = static_cast<DWORD>(cur >> 32);
            const DWORD want = static_cast<DWORD>(std::min<size_t>(len - done, 4 * 1024 * 1024));
            DWORD got = 0;
            if (!::ReadFile(hFile, dst + done, want, &got, &ov) || got == 0)
            {
                throw std::runtime_error(
                    "ReadFile failed on EROFS image (err=" + std::to_string(::GetLastError()) + ")");
            }
            done += got;
        }
    }

    struct InodeMeta
    {
        uint8_t layout{0};
        uint8_t dataLayout{0};
        uint16_t mode{0};
        uint64_t size{0};
        uint32_t rawBlkAddr{0};
        uint64_t inlineOff{0};
    };

    InodeMeta ReadInode(uint64_t nid) const
    {
        if (nid > (UINT64_MAX - metaBase) / 32ULL)
        {
            throw std::runtime_error("EROFS inode nid overflow");
        }
        const uint64_t off = metaBase + nid * 32ULL;
        uint8_t raw[64]{};
        ReadAt(off, raw, 32);
        const uint16_t fmt = RdLe16(raw);
        InodeMeta im{};
        im.layout = static_cast<uint8_t>(fmt & 1U);
        im.dataLayout = static_cast<uint8_t>((fmt >> 1) & 7U);
        uint16_t xic = 0;
        size_t isize = 32;
        if (im.layout == 0)
        {
            xic = RdLe16(raw + 2);
            im.mode = RdLe16(raw + 4);
            im.size = RdLe32(raw + 8);
            im.rawBlkAddr = RdLe32(raw + 16);
        }
        else
        {
            ReadAt(off + 32, raw + 32, 32);
            isize = 64;
            xic = RdLe16(raw + 2);
            im.mode = RdLe16(raw + 4);
            im.size = RdLe64(raw + 8);
            im.rawBlkAddr = RdLe32(raw + 16);
        }
        const uint64_t xsz = (xic == 0) ? 0ULL : (12ULL + static_cast<uint64_t>(xic - 1U) * 4ULL);
        im.inlineOff = off + isize + xsz;
        return im;
    }

    static std::pair<uint16_t, uint8_t> DecodeCompactedBits(const uint8_t* pack, size_t bitPos)
    {
        const size_t bytePos = bitPos >> 3;
        const uint32_t v = RdLe32(pack + bytePos) >> (bitPos & 7U);
        return {static_cast<uint16_t>(v & 0xFFFU), static_cast<uint8_t>((v >> 12) & 3U)};
    }

    void StreamInodeData(
        const InodeMeta& im,
        const std::function<void(const uint8_t*, size_t)>& sink) const
    {
        if (im.size == 0) return;

        if (im.dataLayout == 0)  // FLAT_PLAIN
        {
            const uint64_t baseOff = static_cast<uint64_t>(im.rawBlkAddr) * blockSize;
            std::vector<uint8_t> buf(std::min<size_t>(1024 * 1024, static_cast<size_t>(im.size)));
            uint64_t done = 0;
            while (done < im.size)
            {
                const size_t n = static_cast<size_t>(std::min<uint64_t>(buf.size(), im.size - done));
                ReadAt(baseOff + done, buf.data(), n);
                sink(buf.data(), n);
                done += n;
            }
            return;
        }
        if (im.dataLayout == 2)  // FLAT_INLINE
        {
            const uint64_t fullBytes = (im.size / blockSize) * blockSize;
            const size_t tailBytes = static_cast<size_t>(im.size % blockSize);
            if (fullBytes > 0)
            {
                const uint64_t baseOff = static_cast<uint64_t>(im.rawBlkAddr) * blockSize;
                std::vector<uint8_t> buf(std::min<size_t>(1024 * 1024, static_cast<size_t>(fullBytes)));
                uint64_t done = 0;
                while (done < fullBytes)
                {
                    const size_t n = static_cast<size_t>(std::min<uint64_t>(buf.size(), fullBytes - done));
                    ReadAt(baseOff + done, buf.data(), n);
                    sink(buf.data(), n);
                    done += n;
                }
            }
            if (tailBytes > 0)
            {
                std::vector<uint8_t> tail(tailBytes);
                ReadAt(im.inlineOff, tail.data(), tailBytes);
                sink(tail.data(), tailBytes);
            }
            return;
        }
        if (im.dataLayout != 3)  // COMPRESSED_COMPACT
        {
            throw std::runtime_error(
                "unsupported EROFS inode datalayout=" + std::to_string(im.dataLayout));
        }

        // Parse 8-byte z_erofs_map_header aligned up to 8 bytes.
        const uint64_t mhOff = (im.inlineOff + 7ULL) & ~7ULL;
        uint8_t mh[8]{};
        ReadAt(mhOff, mh, sizeof(mh));
        if ((mh[7] & 0x80U) != 0)
        {
            throw std::runtime_error("unsupported EROFS packed fragment inode");
        }
        const uint16_t advise = RdLe16(mh + 4);
        const uint8_t alg = mh[6] & 0x0FU;
        const uint8_t cbits = mh[7] & 0x07U;
        if (alg != 0 || cbits != 0 || (advise & ~(0x01U | 0x08U)) != 0)
        {
            throw std::runtime_error(
                "unsupported EROFS z_erofs_map_header (alg=" + std::to_string(alg)
                + ", cbits=" + std::to_string(cbits) + ", advise=" + std::to_string(advise) + ")");
        }

        const uint64_t ebase = mhOff + 8ULL;
        const uint64_t totalIdx = (im.size - 1ULL) / blockSize + 1ULL;
        if (totalIdx > 2000000ULL)
        {
            throw std::runtime_error("EROFS compressed file exceeds safety lcluster cap");
        }
        uint64_t compacted4bInit = (32ULL - (ebase % 32ULL)) / 4ULL;
        if (compacted4bInit == 8ULL) compacted4bInit = 0ULL;
        uint64_t compacted2b = 0ULL;
        if ((advise & 1U) != 0 && compacted4bInit < totalIdx)
        {
            compacted2b = ((totalIdx - compacted4bInit) / 16ULL) * 16ULL;
        }

        // Read the entire compact index table for this inode once into memory for fast scanning.
        const uint64_t rem4b = (totalIdx > compacted4bInit + compacted2b)
            ? (totalIdx - compacted4bInit - compacted2b)
            : 0ULL;
        const uint64_t indexStart = (ebase / 32ULL) * 32ULL;
        const uint64_t indexEnd = ((ebase + compacted4bInit * 4ULL + compacted2b * 2ULL + rem4b * 4ULL) + 31ULL) & ~31ULL;
        const size_t indexLen = static_cast<size_t>(std::min<uint64_t>(indexEnd - indexStart + 8ULL, fileSize - indexStart));
        std::vector<uint8_t> idxBuf(indexLen);
        ReadAt(indexStart, idxBuf.data(), idxBuf.size());

        struct HeadExtent
        {
            uint64_t logicalStart;
            uint8_t ltype;  // 0=PLAIN, 1=HEAD1
            uint32_t pblk;
        };
        std::vector<HeadExtent> heads;
        heads.reserve(static_cast<size_t>(totalIdx));

        for (uint64_t lcn = 0; lcn < totalIdx; ++lcn)
        {
            uint64_t pos = ebase;
            unsigned int shift = 2;
            uint64_t rel = lcn;
            if (lcn < compacted4bInit)
            {
                shift = 2;
                rel = lcn;
            }
            else
            {
                pos += compacted4bInit * 4ULL;
                const uint64_t afterInit = lcn - compacted4bInit;
                if (afterInit < compacted2b)
                {
                    shift = 1;
                    rel = afterInit;
                }
                else
                {
                    pos += compacted2b * 2ULL;
                    shift = 2;
                    rel = afterInit - compacted2b;
                }
            }
            pos += rel << shift;
            const unsigned int vcnt = (shift == 2) ? 2U : 16U;
            const size_t packSz = static_cast<size_t>(vcnt) << shift;
            const size_t encodeBits = ((packSz - 4U) * 8U) / vcnt;
            const uint64_t packBase = (pos / packSz) * packSz;
            const size_t packRelOff = static_cast<size_t>(packBase - indexStart);
            if (packRelOff + packSz > idxBuf.size())
            {
                throw std::runtime_error("EROFS compact index pack out of bounds");
            }
            const uint8_t* pack = idxBuf.data() + packRelOff;
            const int i = static_cast<int>((pos - packBase) >> shift);
            const auto [lo, ltype] = DecodeCompactedBits(pack, encodeBits * static_cast<size_t>(i));
            if (ltype == 2)  // NONHEAD
            {
                continue;
            }
            uint32_t nblk = 1;
            int j = i;
            while (j > 0)
            {
                --j;
                const auto [jlo, jtype] = DecodeCompactedBits(pack, encodeBits * static_cast<size_t>(j));
                if (jtype == 2)
                {
                    j -= static_cast<int>(jlo);
                }
                if (j >= 0)
                {
                    ++nblk;
                }
            }
            const uint32_t baseBlk = RdLe32(pack + packSz - 4U);
            heads.push_back({lcn * blockSize + lo, ltype, baseBlk + nblk});
        }

        if (!heads.empty() && heads[0].logicalStart != 0)
        {
            throw std::runtime_error("corrupt EROFS initial extent offset");
        }

        const bool interlaced = (advise & 0x08U) != 0;
        std::vector<uint8_t> rawBlk(blockSize);
        std::vector<uint8_t> decBuf;
        for (size_t idx = 0; idx < heads.size(); ++idx)
        {
            const uint64_t lstart = heads[idx].logicalStart;
            if (lstart == im.size)
            {
                // EROFS emits a sentinel EOF head at logicalStart == i_size when the previous
                // extent ends cleanly at EOF inside the final lcluster.
                break;
            }
            const uint64_t lend = (idx + 1 < heads.size()) ? heads[idx + 1].logicalStart : im.size;
            if (lstart > im.size || lend <= lstart || lend > im.size)
            {
                throw std::runtime_error("corrupt EROFS extent boundaries");
            }
            const size_t elen = static_cast<size_t>(lend - lstart);
            ReadAt(static_cast<uint64_t>(heads[idx].pblk) * blockSize, rawBlk.data(), blockSize);
            if (heads[idx].ltype == 0)  // PLAIN (SHIFTED by default; rotated only if Z_EROFS_ADVISE_INTERLACED_PCLUSTER)
            {
                if (elen > blockSize)
                {
                    throw std::runtime_error("EROFS PLAIN pcluster exceeds block size");
                }
                const size_t cofs = static_cast<size_t>(lstart % blockSize);
                if (!interlaced || cofs == 0)
                {
                    sink(rawBlk.data(), elen);
                }
                else
                {
                    const size_t rightPart = std::min(elen, static_cast<size_t>(blockSize) - cofs);
                    sink(rawBlk.data() + cofs, rightPart);
                    if (elen > rightPart)
                    {
                        sink(rawBlk.data(), elen - rightPart);
                    }
                }
            }
            else if (heads[idx].ltype == 1)  // HEAD1 LZ4 compressed
            {
                if (elen > 4U * 1024U * 1024U)
                {
                    throw std::runtime_error("EROFS compressed extent exceeds safety cap");
                }
                decBuf.resize(elen);
                DecompressErofsLz4Block(rawBlk.data(), blockSize, decBuf.data(), elen);
                sink(decBuf.data(), elen);
            }
            else
            {
                throw std::runtime_error(
                    "unsupported EROFS lcluster head type=" + std::to_string(heads[idx].ltype));
            }
        }
    }

    std::vector<std::pair<std::string, uint64_t>> ReadDirRaw(uint64_t nid) const
    {
        const auto im = ReadInode(nid);
        if ((im.mode & 0170000U) != kSIfDir)
        {
            throw std::runtime_error("EROFS inode is not a directory");
        }
        if (im.size > 16ULL * 1024 * 1024)
        {
            throw std::runtime_error("EROFS directory exceeds safety cap");
        }
        std::vector<uint8_t> ddata;
        ddata.reserve(static_cast<size_t>(im.size));
        StreamInodeData(im, [&](const uint8_t* p, size_t n) { ddata.insert(ddata.end(), p, p + n); });

        std::vector<std::pair<std::string, uint64_t>> out;
        for (size_t blkOff = 0; blkOff < ddata.size(); blkOff += blockSize)
        {
            const size_t blkLen = std::min<size_t>(blockSize, ddata.size() - blkOff);
            if (blkLen < sizeof(ErofsDirent)) break;
            ErofsDirent first{};
            std::memcpy(&first, ddata.data() + blkOff, sizeof(first));
            if (first.nameoff < sizeof(ErofsDirent) || first.nameoff > blkLen)
            {
                throw std::runtime_error("corrupt EROFS dirent nameoff");
            }
            const size_t count = first.nameoff / sizeof(ErofsDirent);
            for (size_t i = 0; i < count; ++i)
            {
                ErofsDirent de{};
                std::memcpy(&de, ddata.data() + blkOff + i * sizeof(ErofsDirent), sizeof(de));
                size_t nextOff = blkLen;
                if (i + 1 < count)
                {
                    ErofsDirent nxt{};
                    std::memcpy(&nxt, ddata.data() + blkOff + (i + 1) * sizeof(ErofsDirent), sizeof(nxt));
                    nextOff = nxt.nameoff;
                }
                if (de.nameoff >= blkLen || nextOff > blkLen || nextOff < de.nameoff) continue;
                size_t nlen = nextOff - de.nameoff;
                const char* np = reinterpret_cast<const char*>(ddata.data() + blkOff + de.nameoff);
                while (nlen > 0 && np[nlen - 1] == '\0') --nlen;
                std::string name(np, nlen);
                if (name == "." || name == ".." || name.empty()) continue;
                out.emplace_back(std::move(name), de.nid);
            }
        }
        return out;
    }

    uint64_t LookupNid(const std::string& absPath) const
    {
        if (absPath.empty() || absPath[0] != '/')
        {
            throw std::invalid_argument("EROFS path must start with '/': " + absPath);
        }
        uint64_t cur = rootNid;
        size_t i = 1;
        while (i < absPath.size())
        {
            while (i < absPath.size() && absPath[i] == '/') ++i;
            if (i >= absPath.size()) break;
            const size_t s = i;
            while (i < absPath.size() && absPath[i] != '/') ++i;
            const std::string seg = absPath.substr(s, i - s);
            const auto entries = ReadDirRaw(cur);
            bool found = false;
            for (const auto& [name, childNid] : entries)
            {
                if (name == seg)
                {
                    cur = childNid;
                    found = true;
                    break;
                }
            }
            if (!found)
            {
                throw std::runtime_error("EROFS path not found: " + absPath);
            }
        }
        return cur;
    }
};

ErofsImageReader::ErofsImageReader(const std::filesystem::path& imagePath)
    : m_impl(std::make_unique<Impl>())
{
    m_impl->hFile = ::CreateFileW(
        imagePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_RANDOM_ACCESS,
        nullptr);
    if (m_impl->hFile == INVALID_HANDLE_VALUE)
    {
        throw std::runtime_error("cannot open EROFS image: " + imagePath.string());
    }
    LARGE_INTEGER li{};
    if (!::GetFileSizeEx(m_impl->hFile, &li) || li.QuadPart < 2048)
    {
        throw std::runtime_error("invalid EROFS image size: " + imagePath.string());
    }
    m_impl->fileSize = static_cast<uint64_t>(li.QuadPart);

    uint8_t sb[128]{};
    m_impl->ReadAt(kSuperOffset, sb, sizeof(sb));
    if (RdLe32(sb) != kSuperMagic)
    {
        throw std::runtime_error("not a valid EROFS image: " + imagePath.string());
    }
    const uint8_t blkBits = sb[12];
    if (blkBits != 12)
    {
        throw std::runtime_error("unsupported EROFS block size bits: " + std::to_string(blkBits));
    }
    m_impl->blockSize = 1U << blkBits;
    m_impl->rootNid = RdLe16(sb + 14);
    m_impl->metaBase = static_cast<uint64_t>(RdLe32(sb + 40)) * m_impl->blockSize;
}

ErofsImageReader::~ErofsImageReader() = default;

std::vector<ErofsDirEntry> ErofsImageReader::ListDir(const std::string& absPath) const
{
    const uint64_t nid = m_impl->LookupNid(absPath);
    const auto raw = m_impl->ReadDirRaw(nid);
    std::vector<ErofsDirEntry> out;
    out.reserve(raw.size());
    for (const auto& [name, childNid] : raw)
    {
        const auto im = m_impl->ReadInode(childNid);
        const uint16_t ft = im.mode & 0170000U;
        uint8_t dt = 0;
        if (ft == kSIfReg) dt = 1;
        else if (ft == kSIfDir) dt = 2;
        else if (ft == kSIfLnk) dt = 7;
        out.push_back({name, dt, im.size});
    }
    return out;
}

std::vector<uint8_t> ErofsImageReader::ReadFileBytes(const std::string& absPath) const
{
    const uint64_t nid = m_impl->LookupNid(absPath);
    const auto im = m_impl->ReadInode(nid);
    if ((im.mode & 0170000U) != kSIfReg)
    {
        throw std::runtime_error("EROFS path is not a regular file: " + absPath);
    }
    if (im.size > 64ULL * 1024 * 1024)
    {
        throw std::runtime_error("EROFS ReadFileBytes exceeds 64 MiB safety cap: " + absPath);
    }
    std::vector<uint8_t> out;
    out.reserve(static_cast<size_t>(im.size));
    m_impl->StreamInodeData(im, [&](const uint8_t* p, size_t n) { out.insert(out.end(), p, p + n); });
    return out;
}

void ErofsImageReader::ExtractFileToDisk(
    const std::string& absPath, const std::filesystem::path& dstPath) const
{
    const uint64_t nid = m_impl->LookupNid(absPath);
    const auto im = m_impl->ReadInode(nid);
    if ((im.mode & 0170000U) != kSIfReg)
    {
        throw std::runtime_error("EROFS path is not a regular file: " + absPath);
    }
    std::filesystem::create_directories(dstPath.parent_path());
    HANDLE hOut = ::CreateFileW(
        dstPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE)
    {
        throw std::runtime_error("cannot create EROFS extract file: " + dstPath.string());
    }
    try
    {
        m_impl->StreamInodeData(im, [&](const uint8_t* p, size_t n) {
            size_t off = 0;
            while (off < n)
            {
                const DWORD chunk = static_cast<DWORD>(std::min<size_t>(n - off, 4 * 1024 * 1024));
                DWORD written = 0;
                if (!::WriteFile(hOut, p + off, chunk, &written, nullptr) || written != chunk)
                {
                    throw std::runtime_error("WriteFile failed extracting EROFS file");
                }
                off += written;
            }
        });
    }
    catch (...)
    {
        ::CloseHandle(hOut);
        ::DeleteFileW(dstPath.c_str());
        throw;
    }
    ::CloseHandle(hOut);
}

}  // namespace wsa::erofs
