#include "Ext4Reader.h"
#include "GzipStream.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <unordered_map>

namespace wsa::ext4
{
namespace
{

uint16_t ReadLe16(const uint8_t* p) noexcept
{
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t ReadLe32(const uint8_t* p) noexcept
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8)
        | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t ReadLe64(const uint8_t* p) noexcept
{
    return static_cast<uint64_t>(ReadLe32(p)) | (static_cast<uint64_t>(ReadLe32(p + 4)) << 32);
}

class WinReadOnlyFile
{
public:
    explicit WinReadOnlyFile(const std::filesystem::path& path)
    {
        m_handle = ::CreateFileW(
            path.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_RANDOM_ACCESS,
            nullptr);
        if (m_handle == INVALID_HANDLE_VALUE)
        {
            throw std::runtime_error(
                "cannot open image file (err=" + std::to_string(::GetLastError())
                + "): " + path.string());
        }
        LARGE_INTEGER sz{};
        if (!::GetFileSizeEx(m_handle, &sz))
        {
            ::CloseHandle(m_handle);
            m_handle = INVALID_HANDLE_VALUE;
            throw std::runtime_error("GetFileSizeEx failed on " + path.string());
        }
        m_size = static_cast<uint64_t>(sz.QuadPart);
    }

    ~WinReadOnlyFile()
    {
        if (m_handle != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(m_handle);
        }
    }

    WinReadOnlyFile(const WinReadOnlyFile&) = delete;
    WinReadOnlyFile& operator=(const WinReadOnlyFile&) = delete;

    uint64_t Size() const noexcept { return m_size; }

    size_t ReadAt(uint64_t offset, uint8_t* dst, size_t len) const
    {
        if (offset >= m_size || len == 0)
        {
            return 0;
        }
        const size_t wantTotal = static_cast<size_t>(std::min<uint64_t>(len, m_size - offset));
        size_t totalGot = 0;
        while (totalGot < wantTotal)
        {
            OVERLAPPED ov{};
            const uint64_t cur = offset + totalGot;
            ov.Offset = static_cast<DWORD>(cur & 0xFFFFFFFFULL);
            ov.OffsetHigh = static_cast<DWORD>(cur >> 32);
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(wantTotal - totalGot, 4 * 1024 * 1024));
            DWORD got = 0;
            if (!::ReadFile(m_handle, dst + totalGot, chunk, &got, &ov))
            {
                const DWORD err = ::GetLastError();
                if (err == ERROR_HANDLE_EOF)
                {
                    break;
                }
                throw std::runtime_error("ReadFile failed (err=" + std::to_string(err) + ")");
            }
            if (got == 0)
            {
                break;
            }
            totalGot += got;
        }
        return totalGot;
    }

    void ReadExactAt(uint64_t offset, uint8_t* dst, size_t len) const
    {
        const size_t got = ReadAt(offset, dst, len);
        if (got != len)
        {
            throw std::runtime_error(
                "unexpected EOF reading offset " + std::to_string(offset) + " len "
                + std::to_string(len) + " (got " + std::to_string(got) + ")");
        }
    }

private:
    HANDLE m_handle{INVALID_HANDLE_VALUE};
    uint64_t m_size{0};
};

// Virtual random-access stream supporting raw files AND Android sparse images (0xED26FF3A)
// without writing a multi-GB unsparsed temporary file to disk.
class RandomAccessBlockStream
{
public:
    explicit RandomAccessBlockStream(std::shared_ptr<WinReadOnlyFile> file) : m_file(std::move(file))
    {
        m_virtualSize = m_file->Size();
        if (m_virtualSize >= 28)
        {
            uint8_t hdr[28]{};
            m_file->ReadExactAt(0, hdr, sizeof(hdr));
            if (ReadLe32(hdr) == 0xED26FF3AU)
            {
                ParseAndroidSparse(hdr);
            }
        }
    }

    uint64_t Size() const noexcept { return m_virtualSize; }

    void ReadExactAt(uint64_t offset, uint8_t* dst, size_t len) const
    {
        if (offset > m_virtualSize || len > m_virtualSize - offset)
        {
            throw std::runtime_error("read beyond virtual image bounds");
        }
        if (!m_isSparse)
        {
            m_file->ReadExactAt(offset, dst, len);
            return;
        }
        size_t done = 0;
        while (done < len)
        {
            const uint64_t cur = offset + done;
            auto it = std::upper_bound(
                m_chunks.begin(),
                m_chunks.end(),
                cur,
                [](uint64_t pos, const SparseChunk& c) { return pos < c.outEnd; });
            if (it == m_chunks.end() || cur < it->outStart)
            {
                throw std::runtime_error("sparse chunk map gap at offset " + std::to_string(cur));
            }
            const size_t avail = static_cast<size_t>(std::min<uint64_t>(len - done, it->outEnd - cur));
            const uint64_t inOff = cur - it->outStart;
            if (it->type == 0xCAC1U)  // RAW
            {
                m_file->ReadExactAt(it->fileOffset + inOff, dst + done, avail);
            }
            else if (it->type == 0xCAC2U)  // FILL
            {
                const uint32_t fv = it->fillValue;
                const uint8_t fb[4] = {
                    static_cast<uint8_t>(fv & 0xFFU),
                    static_cast<uint8_t>((fv >> 8) & 0xFFU),
                    static_cast<uint8_t>((fv >> 16) & 0xFFU),
                    static_cast<uint8_t>((fv >> 24) & 0xFFU),
                };
                for (size_t i = 0; i < avail; ++i)
                {
                    dst[done + i] = fb[(inOff + i) & 3U];
                }
            }
            else  // DONT_CARE
            {
                std::memset(dst + done, 0, avail);
            }
            done += avail;
        }
    }

private:
    struct SparseChunk
    {
        uint64_t outStart{0};
        uint64_t outEnd{0};
        uint64_t fileOffset{0};
        uint32_t fillValue{0};
        uint16_t type{0};
    };

    void ParseAndroidSparse(const uint8_t* hdr)
    {
        const uint16_t fileHdrSz = ReadLe16(hdr + 8);
        const uint16_t chunkHdrSz = ReadLe16(hdr + 10);
        const uint32_t blkSz = ReadLe32(hdr + 12);
        const uint32_t totalBlks = ReadLe32(hdr + 16);
        const uint32_t totalChunks = ReadLe32(hdr + 20);
        if (blkSz == 0 || (blkSz & 3U) != 0 || fileHdrSz < 28 || chunkHdrSz < 12
            || totalChunks > 4000000U || fileHdrSz > m_file->Size())
        {
            throw std::runtime_error("invalid Android sparse image header");
        }
        m_isSparse = true;
        m_virtualSize = static_cast<uint64_t>(totalBlks) * blkSz;
        m_chunks.reserve(totalChunks);

        uint64_t filePos = fileHdrSz;
        uint64_t outPos = 0;
        std::vector<uint8_t> chBuf(chunkHdrSz);
        for (uint32_t i = 0; i < totalChunks; ++i)
        {
            m_file->ReadExactAt(filePos, chBuf.data(), chunkHdrSz);
            const uint16_t ctype = ReadLe16(chBuf.data());
            const uint32_t cblks = ReadLe32(chBuf.data() + 4);
            const uint32_t totalSz = ReadLe32(chBuf.data() + 8);
            if (totalSz < chunkHdrSz || totalSz > m_file->Size() - filePos)
            {
                throw std::runtime_error("corrupt Android sparse chunk size");
            }
            const uint64_t dataOff = filePos + chunkHdrSz;
            const uint64_t outBytes = static_cast<uint64_t>(cblks) * blkSz;
            if (outBytes > m_virtualSize - outPos)
            {
                throw std::runtime_error("Android sparse chunks exceed declared virtual size");
            }

            if (ctype == 0xCAC1U || ctype == 0xCAC2U || ctype == 0xCAC3U)
            {
                if (ctype == 0xCAC1U && outBytes > static_cast<uint64_t>(totalSz - chunkHdrSz))
                {
                    throw std::runtime_error("corrupt Android sparse RAW chunk payload length");
                }
                SparseChunk sc{};
                sc.outStart = outPos;
                sc.outEnd = outPos + outBytes;
                sc.type = ctype;
                sc.fileOffset = dataOff;
                if (ctype == 0xCAC2U)
                {
                    if (totalSz - chunkHdrSz < 4)
                    {
                        throw std::runtime_error("corrupt Android sparse FILL chunk payload length");
                    }
                    uint8_t fbuf[4]{};
                    m_file->ReadExactAt(dataOff, fbuf, 4);
                    sc.fillValue = ReadLe32(fbuf);
                }
                if (outBytes > 0)
                {
                    m_chunks.push_back(sc);
                }
                outPos += outBytes;
            }
            filePos += totalSz;
        }
    }

    std::shared_ptr<WinReadOnlyFile> m_file;
    bool m_isSparse{false};
    uint64_t m_virtualSize{0};
    std::vector<SparseChunk> m_chunks;
};

struct ByteRange
{
    uint64_t srcOffset{0};
    uint64_t length{0};
};

// Virtual linear view over one or more non-contiguous byte ranges inside a RandomAccessBlockStream
// (for GPT partitions or Android LP '0PLA' multi-extent super partitions).
class PartitionSliceStream
{
public:
    PartitionSliceStream(std::shared_ptr<RandomAccessBlockStream> base, std::vector<ByteRange> ranges)
        : m_base(std::move(base))
    {
        uint64_t pos = 0;
        for (const auto& r : ranges)
        {
            if (r.length == 0) continue;
            m_segments.push_back({pos, pos + r.length, r.srcOffset});
            pos += r.length;
        }
        m_totalSize = pos;
    }

    uint64_t Size() const noexcept { return m_totalSize; }

    void ReadExactAt(uint64_t offset, uint8_t* dst, size_t len) const
    {
        if (offset > m_totalSize || len > m_totalSize - offset)
        {
            throw std::runtime_error(
                "partition read out of bounds: offset=" + std::to_string(offset) + " len="
                + std::to_string(len) + " total=" + std::to_string(m_totalSize));
        }
        size_t done = 0;
        while (done < len)
        {
            const uint64_t cur = offset + done;
            auto it = std::upper_bound(
                m_segments.begin(),
                m_segments.end(),
                cur,
                [](uint64_t p, const Seg& s) { return p < s.virtEnd; });
            if (it == m_segments.end() || cur < it->virtStart)
            {
                throw std::runtime_error("partition slice gap at offset " + std::to_string(cur));
            }
            const size_t avail = static_cast<size_t>(std::min<uint64_t>(len - done, it->virtEnd - cur));
            if (it->srcOffset == UINT64_MAX)
            {
                std::memset(dst + done, 0, avail);
            }
            else
            {
                m_base->ReadExactAt(it->srcOffset + (cur - it->virtStart), dst + done, avail);
            }
            done += avail;
        }
    }

private:
    struct Seg
    {
        uint64_t virtStart;
        uint64_t virtEnd;
        uint64_t srcOffset;  // UINT64_MAX = zero fill extent
    };
    std::shared_ptr<RandomAccessBlockStream> m_base;
    std::vector<Seg> m_segments;
    uint64_t m_totalSize{0};
};

std::vector<ByteRange> LocatePartitionRanges(
    const RandomAccessBlockStream& stream, const std::string& partitionName, bool allowRawFallback)
{
    const size_t probeLen = static_cast<size_t>(std::min<uint64_t>(stream.Size(), 4ULL * 1024 * 1024));
    std::vector<uint8_t> head(probeLen);
    stream.ReadExactAt(0, head.data(), probeLen);

    // 1. Direct raw ext4 image?
    if (allowRawFallback && probeLen >= 0x43A && ReadLe16(head.data() + 0x438) == 0xEF53U)
    {
        return {{0, stream.Size()}};
    }

    uint64_t superOff = 0;
    const std::string altName = partitionName + "_a";

    // 2. GPT header at LBA 1 (offset 512)?
    if (probeLen >= 1024 && std::memcmp(head.data() + 512, "EFI PART", 8) == 0)
    {
        const uint64_t partLba = ReadLe64(head.data() + 512 + 72);
        const uint32_t numParts = ReadLe32(head.data() + 512 + 80);
        const uint32_t entrySz = ReadLe32(head.data() + 512 + 84);
        if (entrySz >= 128 && partLba <= probeLen / 512ULL)
        {
            const uint64_t partTableOff = partLba * 512ULL;
            for (uint32_t i = 0; i < std::min<uint32_t>(numParts, 128); ++i)
            {
                const uint64_t rel = static_cast<uint64_t>(i) * entrySz;
                if (rel > probeLen - partTableOff || (probeLen - partTableOff - rel) < 128) break;
                const uint64_t off = partTableOff + rel;
                const uint64_t firstLba = ReadLe64(head.data() + off + 32);
                const uint64_t lastLba = ReadLe64(head.data() + off + 40);
                if (firstLba == 0 || lastLba < firstLba || firstLba > (stream.Size() / 512ULL)) continue;
                const uint64_t partStart = firstLba * 512ULL;
                const uint64_t lbaSpan = lastLba - firstLba + 1ULL;
                if (lbaSpan > (stream.Size() - partStart) / 512ULL) continue;
                std::string pname;
                for (int c = 0; c < 36; ++c)
                {
                    const uint16_t ch = ReadLe16(head.data() + off + 56 + c * 2);
                    if (ch == 0) break;
                    pname.push_back(ch < 128 ? static_cast<char>(ch) : '?');
                }
                if (pname == partitionName || pname == altName)
                {
                    return {{partStart, lbaSpan * 512ULL}};
                }
                if (pname == "super")
                {
                    superOff = partStart;
                }
            }
        }
    }

    // 3. Android Dynamic Partition LP ('0PLA') metadata at superOff (search first 256 KiB).
    if (superOff >= stream.Size())
    {
        throw std::runtime_error("Android LP super offset out of bounds");
    }
    const size_t lpLen = static_cast<size_t>(std::min<uint64_t>(stream.Size() - superOff, 256ULL * 1024));
    std::vector<uint8_t> lpBuf(lpLen);
    stream.ReadExactAt(superOff, lpBuf.data(), lpLen);

    size_t idx = std::string::npos;
    for (size_t i = 0; i + 128 <= lpLen; i += 4)
    {
        if (lpBuf[i] == '0' && lpBuf[i + 1] == 'P' && lpBuf[i + 2] == 'L' && lpBuf[i + 3] == 'A')
        {
            idx = i;
            break;
        }
    }
    if (idx == std::string::npos)
    {
        throw std::runtime_error(
            "could not locate ext4, GPT '" + partitionName + "', or Android LP super metadata");
    }

    const uint32_t hdrSize = ReadLe32(lpBuf.data() + idx + 8);
    const uint32_t pOff = ReadLe32(lpBuf.data() + idx + 80);
    const uint32_t pNum = ReadLe32(lpBuf.data() + idx + 84);
    const uint32_t pEsz = ReadLe32(lpBuf.data() + idx + 88);
    const uint32_t eOff = ReadLe32(lpBuf.data() + idx + 92);
    const uint32_t eNum = ReadLe32(lpBuf.data() + idx + 96);
    const uint32_t eEsz = ReadLe32(lpBuf.data() + idx + 100);
    if (hdrSize < 128 || hdrSize > lpLen - idx || pEsz < 52 || eEsz < 24 || pNum > 1024 || eNum > 4096)
    {
        throw std::runtime_error("corrupt Android LP super metadata header");
    }
    const size_t tbase = idx + hdrSize;

    for (uint32_t i = 0; i < pNum; ++i)
    {
        const uint64_t po64 = static_cast<uint64_t>(tbase) + pOff + static_cast<uint64_t>(i) * pEsz;
        if (po64 > lpLen || lpLen - po64 < 52) break;
        const size_t po = static_cast<size_t>(po64);
        const char* rawName = reinterpret_cast<const char*>(lpBuf.data() + po);
        size_t nlen = 0;
        while (nlen < 36 && rawName[nlen] != '\0') ++nlen;
        std::string pname(rawName, nlen);
        if (pname == partitionName || pname == altName)
        {
            const uint32_t firstExt = ReadLe32(lpBuf.data() + po + 40);
            const uint32_t numExt = ReadLe32(lpBuf.data() + po + 44);
            std::vector<ByteRange> ranges;
            for (uint32_t step = 0; step < numExt; ++step)
            {
                if (firstExt > eNum || step >= eNum - firstExt) break;
                const uint32_t ei = firstExt + step;
                const uint64_t eo64 = static_cast<uint64_t>(tbase) + eOff + static_cast<uint64_t>(ei) * eEsz;
                if (eo64 > lpLen || lpLen - eo64 < 24) break;
                const size_t eo = static_cast<size_t>(eo64);
                const uint64_t numSectors = ReadLe64(lpBuf.data() + eo);
                const uint32_t targetType = ReadLe32(lpBuf.data() + eo + 8);
                const uint64_t targetData = ReadLe64(lpBuf.data() + eo + 12);
                if (numSectors > (UINT64_MAX / 512ULL))
                {
                    throw std::runtime_error("corrupt Android LP extent sector count");
                }
                const uint64_t extBytes = numSectors * 512ULL;
                if (targetType == 1)  // LP_TARGET_TYPE_ZERO (0 = LP_TARGET_TYPE_LINEAR, 1 = LP_TARGET_TYPE_ZERO)
                {
                    ranges.push_back({UINT64_MAX, extBytes});
                }
                else if (targetType == 0)  // LP_TARGET_TYPE_LINEAR
                {
                    if (targetData > (stream.Size() - superOff) / 512ULL
                        || extBytes > (stream.Size() - superOff) - targetData * 512ULL)
                    {
                        throw std::runtime_error("Android LP extent exceeds super image bounds");
                    }
                    ranges.push_back({superOff + targetData * 512ULL, extBytes});
                }
                else
                {
                    throw std::runtime_error(
                        "unsupported Android LP extent target_type=" + std::to_string(targetType));
                }
            }
            if (!ranges.empty())
            {
                return ranges;
            }
        }
    }

    throw std::runtime_error("partition '" + partitionName + "' not found in Android LP super image");
}

}  // namespace

// ============================================================================
// ZipArchiveReader (supports ZIP & ZIP64 > 4 GiB entries)
// ============================================================================

struct ZipArchiveReader::Impl
{
    std::unique_ptr<WinReadOnlyFile> file;
};

ZipArchiveReader::ZipArchiveReader(const std::filesystem::path& zipPath) : m_impl(std::make_unique<Impl>())
{
    m_impl->file = std::make_unique<WinReadOnlyFile>(zipPath);
    const uint64_t total = m_impl->file->Size();
    if (total < 22)
    {
        throw std::runtime_error("file too small to be a ZIP archive: " + zipPath.string());
    }

    const size_t tailLen = static_cast<size_t>(std::min<uint64_t>(total, 65536ULL + 22ULL));
    const uint64_t tailStart = total - tailLen;
    std::vector<uint8_t> tail(tailLen);
    m_impl->file->ReadExactAt(tailStart, tail.data(), tailLen);

    size_t eocdRel = std::string::npos;
    for (size_t i = tailLen - 22; ; --i)
    {
        if (ReadLe32(tail.data() + i) == 0x06054B50U)
        {
            eocdRel = i;
            break;
        }
        if (i == 0) break;
    }
    if (eocdRel == std::string::npos)
    {
        throw std::runtime_error("ZIP End-of-Central-Directory signature not found: " + zipPath.string());
    }

    uint64_t cdSize = ReadLe32(tail.data() + eocdRel + 12);
    uint64_t cdOffset = ReadLe32(tail.data() + eocdRel + 16);

    // Check for ZIP64 EOCD locator right before EOCD (20 bytes, sig 0x07064B50).
    if (eocdRel >= 20 && ReadLe32(tail.data() + eocdRel - 20) == 0x07064B50U)
    {
        const uint64_t z64EocdOff = ReadLe64(tail.data() + eocdRel - 20 + 8);
        if (z64EocdOff > total || total - z64EocdOff < 56)
        {
            throw std::runtime_error("ZIP64 EOCD offset out of bounds");
        }
        uint8_t z64[56]{};
        m_impl->file->ReadExactAt(z64EocdOff, z64, sizeof(z64));
        if (ReadLe32(z64) != 0x06064B50U)
        {
            throw std::runtime_error("corrupt ZIP64 EOCD record");
        }
        cdSize = ReadLe64(z64 + 40);
        cdOffset = ReadLe64(z64 + 48);
    }

    constexpr uint64_t kMaxCentralDirBytes = 256ULL * 1024 * 1024;
    if (cdOffset > total || cdSize > total - cdOffset || cdSize > kMaxCentralDirBytes)
    {
        throw std::runtime_error("ZIP central directory bounds out of range");
    }
    std::vector<uint8_t> cd(static_cast<size_t>(cdSize));
    m_impl->file->ReadExactAt(cdOffset, cd.data(), cd.size());

    size_t pos = 0;
    while (pos + 46 <= cd.size())
    {
        if (ReadLe32(cd.data() + pos) != 0x02014B50U)
        {
            break;
        }
        const uint16_t method = ReadLe16(cd.data() + pos + 10);
        const uint32_t crc = ReadLe32(cd.data() + pos + 16);
        uint64_t csz = ReadLe32(cd.data() + pos + 20);
        uint64_t usz = ReadLe32(cd.data() + pos + 24);
        const uint16_t nlen = ReadLe16(cd.data() + pos + 28);
        const uint16_t elen = ReadLe16(cd.data() + pos + 30);
        const uint16_t clen = ReadLe16(cd.data() + pos + 32);
        uint64_t loff = ReadLe32(cd.data() + pos + 42);
        if (pos + 46 + nlen + elen + clen > cd.size())
        {
            throw std::runtime_error("truncated ZIP Central Directory entry");
        }
        std::string name(reinterpret_cast<const char*>(cd.data() + pos + 46), nlen);

        // Parse ZIP64 Extended Information Extra Field (Header ID 0x0001) if any field == 0xFFFFFFFF.
        if (usz == 0xFFFFFFFFULL || csz == 0xFFFFFFFFULL || loff == 0xFFFFFFFFULL)
        {
            const uint8_t* ep = cd.data() + pos + 46 + nlen;
            size_t epos = 0;
            while (epos + 4 <= elen)
            {
                const uint16_t hid = ReadLe16(ep + epos);
                const uint16_t hsz = ReadLe16(ep + epos + 2);
                epos += 4;
                if (epos + hsz > elen) break;
                if (hid == 0x0001U)
                {
                    size_t foff = 0;
                    if (usz == 0xFFFFFFFFULL && foff + 8 <= hsz)
                    {
                        usz = ReadLe64(ep + epos + foff);
                        foff += 8;
                    }
                    if (csz == 0xFFFFFFFFULL && foff + 8 <= hsz)
                    {
                        csz = ReadLe64(ep + epos + foff);
                        foff += 8;
                    }
                    if (loff == 0xFFFFFFFFULL && foff + 8 <= hsz)
                    {
                        loff = ReadLe64(ep + epos + foff);
                        foff += 8;
                    }
                    break;
                }
                epos += hsz;
            }
        }

        m_entries.push_back({std::move(name), method, crc, csz, usz, loff});
        pos += 46 + nlen + elen + clen;
    }
}

ZipArchiveReader::~ZipArchiveReader() = default;

const ZipEntryInfo* ZipArchiveReader::FindSuffix(const std::string& suffix) const noexcept
{
    for (const auto& e : m_entries)
    {
        if (e.name == suffix
            || (e.name.size() > suffix.size()
                && e.name.compare(e.name.size() - suffix.size(), suffix.size(), suffix) == 0
                && e.name[e.name.size() - suffix.size() - 1] == '/'))
        {
            return &e;
        }
    }
    return nullptr;
}

std::vector<uint8_t> ZipArchiveReader::ReadEntryBytes(const ZipEntryInfo& entry) const
{
    uint8_t lh[30]{};
    m_impl->file->ReadExactAt(entry.localHeaderOffset, lh, sizeof(lh));
    if (ReadLe32(lh) != 0x04034B50U)
    {
        throw std::runtime_error("invalid ZIP local file header for " + entry.name);
    }
    const uint64_t dataStart =
        entry.localHeaderOffset + 30 + ReadLe16(lh + 26) + ReadLe16(lh + 28);

    std::vector<uint8_t> out;
    out.reserve(static_cast<size_t>(entry.uncompressedSize));
    uint32_t crc = 0;

    if (entry.method == 0)  // Stored
    {
        out.resize(static_cast<size_t>(entry.uncompressedSize));
        if (!out.empty())
        {
            m_impl->file->ReadExactAt(dataStart, out.data(), out.size());
            crc = wsa::gzip::UpdateCrc32(0, out.data(), out.size());
        }
    }
    else if (entry.method == 8)  // DEFLATE
    {
        uint64_t rem = entry.compressedSize;
        uint64_t pos = dataStart;
        wsa::gzip::InflateRawStream(
            [&](uint8_t* dst, size_t cap) -> size_t {
                if (rem == 0) return 0;
                const size_t take = static_cast<size_t>(std::min<uint64_t>(cap, rem));
                const size_t got = m_impl->file->ReadAt(pos, dst, take);
                pos += got;
                rem -= got;
                return got;
            },
            [&](const uint8_t* data, size_t len) -> bool {
                crc = wsa::gzip::UpdateCrc32(crc, data, len);
                out.insert(out.end(), data, data + len);
                return true;
            });
    }
    else
    {
        throw std::runtime_error(
            "unsupported ZIP compression method " + std::to_string(entry.method) + " for "
            + entry.name);
    }

    if (crc != entry.crc32 || out.size() != entry.uncompressedSize)
    {
        throw std::runtime_error("ZIP CRC32/size verification failed for " + entry.name);
    }
    return out;
}

void ZipArchiveReader::ExtractEntryToFile(
    const ZipEntryInfo& entry,
    const std::filesystem::path& outPath,
    const std::function<void(uint64_t, uint64_t)>& progressCb) const
{
    uint8_t lh[30]{};
    m_impl->file->ReadExactAt(entry.localHeaderOffset, lh, sizeof(lh));
    if (ReadLe32(lh) != 0x04034B50U)
    {
        throw std::runtime_error("invalid ZIP local file header for " + entry.name);
    }
    const uint64_t dataStart =
        entry.localHeaderOffset + 30 + ReadLe16(lh + 26) + ReadLe16(lh + 28);

    if (outPath.has_parent_path())
    {
        std::filesystem::create_directories(outPath.parent_path());
    }
    HANDLE hOut = ::CreateFileW(
        outPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE)
    {
        throw std::runtime_error(
            "cannot create extracted ZIP output file (err=" + std::to_string(::GetLastError())
            + "): " + outPath.string());
    }

    uint32_t crc = 0;
    uint64_t writtenTotal = 0;
    uint64_t lastReported = 0;
    try
    {
        auto writeSink = [&](const uint8_t* data, size_t len) -> bool {
            if (len == 0) return true;
            crc = wsa::gzip::UpdateCrc32(crc, data, len);
            size_t off = 0;
            while (off < len)
            {
                const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - off, 4 * 1024 * 1024));
                DWORD wr = 0;
                if (!::WriteFile(hOut, data + off, chunk, &wr, nullptr) || wr != chunk)
                {
                    throw std::runtime_error(
                        "WriteFile failed extracting ZIP entry (err="
                        + std::to_string(::GetLastError()) + ")");
                }
                off += wr;
                writtenTotal += wr;
            }
            if (progressCb && (writtenTotal - lastReported >= 16ULL * 1024 * 1024))
            {
                lastReported = writtenTotal;
                progressCb(writtenTotal, entry.uncompressedSize);
            }
            return true;
        };

        if (entry.method == 0)
        {
            std::vector<uint8_t> buf(2 * 1024 * 1024);
            uint64_t pos = dataStart;
            uint64_t rem = entry.uncompressedSize;
            while (rem > 0)
            {
                const size_t take = static_cast<size_t>(std::min<uint64_t>(buf.size(), rem));
                m_impl->file->ReadExactAt(pos, buf.data(), take);
                writeSink(buf.data(), take);
                pos += take;
                rem -= take;
            }
        }
        else if (entry.method == 8)
        {
            uint64_t rem = entry.compressedSize;
            uint64_t pos = dataStart;
            wsa::gzip::InflateRawStream(
                [&](uint8_t* dst, size_t cap) -> size_t {
                    if (rem == 0) return 0;
                    const size_t take = static_cast<size_t>(std::min<uint64_t>(cap, rem));
                    const size_t got = m_impl->file->ReadAt(pos, dst, take);
                    pos += got;
                    rem -= got;
                    return got;
                },
                writeSink);
        }
        else
        {
            throw std::runtime_error("unsupported ZIP method " + std::to_string(entry.method));
        }

        if (crc != entry.crc32 || writtenTotal != entry.uncompressedSize)
        {
            throw std::runtime_error("extracted ZIP entry CRC32/size mismatch for " + entry.name);
        }
        if (progressCb)
        {
            progressCb(writtenTotal, entry.uncompressedSize);
        }
        ::FlushFileBuffers(hOut);
        ::CloseHandle(hOut);
    }
    catch (...)
    {
        ::CloseHandle(hOut);
        ::DeleteFileW(outPath.c_str());
        throw;
    }
}

// ============================================================================
// Ext4ImageReader
// ============================================================================

struct Ext4ImageReader::Impl
{
    std::unique_ptr<PartitionSliceStream> part;
    uint32_t blockSize{4096};
    uint32_t inodesPerGroup{0};
    uint16_t inodeSize{128};
    uint16_t descSize{32};
    uint32_t incompatFlags{0};
    uint64_t bgdtOffset{4096};

    struct RawInode
    {
        uint32_t ino{0};
        uint16_t mode{0};
        uint64_t size{0};
        uint32_t blocksLo{0};
        uint32_t flags{0};
        std::array<uint8_t, 60> blockData{};
    };

    RawInode ReadInode(uint32_t ino) const
    {
        if (ino == 0)
        {
            throw std::runtime_error("invalid ext4 inode 0");
        }
        const uint32_t group = (ino - 1) / inodesPerGroup;
        const uint32_t index = (ino - 1) % inodesPerGroup;

        std::vector<uint8_t> gdesc(descSize);
        part->ReadExactAt(bgdtOffset + static_cast<uint64_t>(group) * descSize, gdesc.data(), descSize);
        uint64_t inodeTableBlk = ReadLe32(gdesc.data() + 8);
        if ((incompatFlags & 0x80U) != 0 && descSize >= 64)
        {
            inodeTableBlk |= static_cast<uint64_t>(ReadLe32(gdesc.data() + 40)) << 32;
        }

        const uint64_t maxBlk = part->Size() / blockSize;
        if (inodeTableBlk >= maxBlk)
        {
            throw std::runtime_error("ext4 inode table block out of bounds");
        }
        const uint64_t inoTableOff = inodeTableBlk * blockSize;
        const uint64_t inoRelOff = static_cast<uint64_t>(index) * inodeSize;
        if (inoRelOff > part->Size() - inoTableOff)
        {
            throw std::runtime_error("ext4 inode offset out of bounds");
        }
        const uint64_t inoOff = inoTableOff + inoRelOff;
        std::vector<uint8_t> raw(std::max<uint16_t>(inodeSize, 128));
        part->ReadExactAt(inoOff, raw.data(), raw.size());

        RawInode ri{};
        ri.ino = ino;
        ri.mode = ReadLe16(raw.data() + 0x00);
        const uint32_t sizeLo = ReadLe32(raw.data() + 0x04);
        const uint32_t sizeHi = ReadLe32(raw.data() + 0x6C);
        ri.size = static_cast<uint64_t>(sizeLo);
        if ((ri.mode & 0170000U) == 0100000U)
        {
            ri.size |= static_cast<uint64_t>(sizeHi) << 32;
        }
        ri.blocksLo = ReadLe32(raw.data() + 0x1C);
        ri.flags = ReadLe32(raw.data() + 0x20);
        std::memcpy(ri.blockData.data(), raw.data() + 0x28, 60);
        return ri;
    }

    struct PhysExtent
    {
        uint32_t logicalBlk;
        uint32_t lenBlks;
        uint64_t physBlk;  // UINT64_MAX = unwritten / hole (zero)
    };

    void CollectExtentsFromNode(
        const uint8_t* nodeBytes, size_t nodeLen, std::vector<PhysExtent>& out, int maxAllowedDepth) const
    {
        if (nodeLen < 12 || ReadLe16(nodeBytes) != 0xF30AU)
        {
            throw std::runtime_error("corrupt ext4 extent header");
        }
        const uint16_t entries = ReadLe16(nodeBytes + 2);
        const uint16_t depth = ReadLe16(nodeBytes + 6);
        if (static_cast<int>(depth) > maxAllowedDepth || depth > 5)
        {
            throw std::runtime_error("ext4 extent tree depth invalid or cyclic");
        }
        if (static_cast<size_t>(entries) > (nodeLen - 12) / 12)
        {
            throw std::runtime_error("ext4 extent entry count exceeds node buffer");
        }
        if (depth == 0)
        {
            if (out.size() + entries > 1000000U)
            {
                throw std::runtime_error("ext4 extent count exceeds safety limit");
            }
            for (uint16_t i = 0; i < entries; ++i)
            {
                const uint8_t* ep = nodeBytes + 12 + static_cast<size_t>(i) * 12;
                const uint32_t lblk = ReadLe32(ep);
                uint16_t rawLen = ReadLe16(ep + 4);
                const bool unwritten = (rawLen > 32768U);
                const uint32_t len = unwritten ? (rawLen - 32768U) : rawLen;
                const uint64_t pblk = static_cast<uint64_t>(ReadLe32(ep + 8))
                    | (static_cast<uint64_t>(ReadLe16(ep + 6)) << 32);
                out.push_back({lblk, len, unwritten ? UINT64_MAX : pblk});
            }
        }
        else
        {
            std::vector<uint8_t> child(blockSize);
            const uint64_t maxBlk = part->Size() / blockSize;
            for (uint16_t i = 0; i < entries; ++i)
            {
                const uint8_t* ip = nodeBytes + 12 + static_cast<size_t>(i) * 12;
                const uint64_t leafBlk = static_cast<uint64_t>(ReadLe32(ip + 4))
                    | (static_cast<uint64_t>(ReadLe16(ip + 8)) << 32);
                if (leafBlk >= maxBlk)
                {
                    throw std::runtime_error("ext4 extent child block out of bounds");
                }
                part->ReadExactAt(leafBlk * blockSize, child.data(), blockSize);
                CollectExtentsFromNode(child.data(), blockSize, out, static_cast<int>(depth) - 1);
            }
        }
    }

    void StreamInodeData(
        const RawInode& ri,
        const std::function<void(const uint8_t* data, size_t len)>& sink) const
    {
        if (ri.size == 0)
        {
            return;
        }
        const uint64_t totalBlks = (ri.size - 1) / blockSize + 1;
        const uint64_t maxPartBlk = part->Size() / blockSize;
        std::vector<uint8_t> blkBuf(blockSize);

        auto emitLogicalBlock = [&](uint64_t lblk, uint64_t physBlk) {
            const uint64_t byteOff = lblk * blockSize;
            if (byteOff >= ri.size) return;
            const size_t valid = static_cast<size_t>(std::min<uint64_t>(blockSize, ri.size - byteOff));
            if (physBlk == 0 || physBlk == UINT64_MAX)
            {
                std::memset(blkBuf.data(), 0, valid);
            }
            else
            {
                if (physBlk >= maxPartBlk)
                {
                    throw std::runtime_error("ext4 physical block out of bounds");
                }
                part->ReadExactAt(physBlk * blockSize, blkBuf.data(), valid);
            }
            sink(blkBuf.data(), valid);
        };

        if ((ri.flags & 0x80000U) != 0)  // EXT4_EXTENTS_FL
        {
            std::vector<PhysExtent> exts;
            CollectExtentsFromNode(ri.blockData.data(), ri.blockData.size(), exts, 5);
            std::sort(exts.begin(), exts.end(), [](const PhysExtent& a, const PhysExtent& b) {
                return a.logicalBlk < b.logicalBlk;
            });

            uint64_t curBlk = 0;
            size_t extIdx = 0;
            std::vector<uint8_t> batchBuf(std::min<size_t>(1024 * 1024, static_cast<size_t>(std::max<uint64_t>(blockSize, std::min<uint64_t>(ri.size, 1024ULL * 1024)))));
            while (curBlk < totalBlks)
            {
                while (extIdx < exts.size()
                       && static_cast<uint64_t>(exts[extIdx].logicalBlk) + exts[extIdx].lenBlks <= curBlk)
                {
                    ++extIdx;
                }
                if (extIdx >= exts.size() || curBlk < exts[extIdx].logicalBlk)
                {
                    emitLogicalBlock(curBlk, 0);
                    ++curBlk;
                    continue;
                }
                const auto& ex = exts[extIdx];
                const uint64_t offsetInExt = curBlk - ex.logicalBlk;
                const uint64_t remInExt = ex.lenBlks - offsetInExt;
                const uint64_t maxBlksPerRead = std::max<uint64_t>(1, batchBuf.size() / blockSize);
                const uint64_t runBlks = std::min({remInExt, totalBlks - curBlk, maxBlksPerRead});
                const uint64_t byteOff = curBlk * blockSize;
                const size_t wantBytes = static_cast<size_t>(
                    std::min<uint64_t>(runBlks * blockSize, ri.size - byteOff));
                if (ex.physBlk == UINT64_MAX)
                {
                    std::memset(batchBuf.data(), 0, wantBytes);
                }
                else
                {
                    if (ex.physBlk >= maxPartBlk || offsetInExt > maxPartBlk - ex.physBlk)
                    {
                        throw std::runtime_error("ext4 extent physical block out of bounds");
                    }
                    part->ReadExactAt((ex.physBlk + offsetInExt) * blockSize, batchBuf.data(), wantBytes);
                }
                sink(batchBuf.data(), wantBytes);
                curBlk += runBlks;
            }
            return;
        }

        // Legacy ext2/3/4 direct + single/double/triple indirect blocks.
        const uint32_t ptrsPerBlk = blockSize / 4;
        auto resolveBlock = [&](uint64_t lblk) -> uint64_t {
            if (lblk < 12)
            {
                return ReadLe32(ri.blockData.data() + lblk * 4);
            }
            lblk -= 12;
            if (lblk < ptrsPerBlk)
            {
                const uint32_t ind = ReadLe32(ri.blockData.data() + 12 * 4);
                if (ind == 0) return 0;
                uint8_t b[4]{};
                part->ReadExactAt(static_cast<uint64_t>(ind) * blockSize + lblk * 4, b, 4);
                return ReadLe32(b);
            }
            lblk -= ptrsPerBlk;
            const uint64_t dindCap = static_cast<uint64_t>(ptrsPerBlk) * ptrsPerBlk;
            if (lblk < dindCap)
            {
                const uint32_t dind = ReadLe32(ri.blockData.data() + 13 * 4);
                if (dind == 0) return 0;
                uint8_t b[4]{};
                part->ReadExactAt(static_cast<uint64_t>(dind) * blockSize + (lblk / ptrsPerBlk) * 4, b, 4);
                const uint32_t ind = ReadLe32(b);
                if (ind == 0) return 0;
                part->ReadExactAt(static_cast<uint64_t>(ind) * blockSize + (lblk % ptrsPerBlk) * 4, b, 4);
                return ReadLe32(b);
            }
            lblk -= dindCap;
            const uint32_t tind = ReadLe32(ri.blockData.data() + 14 * 4);
            if (tind == 0) return 0;
            uint8_t b[4]{};
            part->ReadExactAt(static_cast<uint64_t>(tind) * blockSize + (lblk / dindCap) * 4, b, 4);
            const uint32_t dind = ReadLe32(b);
            if (dind == 0) return 0;
            const uint64_t rem = lblk % dindCap;
            part->ReadExactAt(static_cast<uint64_t>(dind) * blockSize + (rem / ptrsPerBlk) * 4, b, 4);
            const uint32_t ind = ReadLe32(b);
            if (ind == 0) return 0;
            part->ReadExactAt(static_cast<uint64_t>(ind) * blockSize + (rem % ptrsPerBlk) * 4, b, 4);
            return ReadLe32(b);
        };

        for (uint64_t b = 0; b < totalBlks; ++b)
        {
            emitLogicalBlock(b, resolveBlock(b));
        }
    }

    std::vector<DirEntry> ReadDirEntries(const RawInode& dirIno) const
    {
        if ((dirIno.mode & 0170000U) != 0040000U)
        {
            throw std::runtime_error("ext4 inode is not a directory");
        }
        if (dirIno.size > 64ULL * 1024 * 1024)
        {
            throw std::runtime_error("ext4 directory exceeds safety size limit");
        }
        std::vector<uint8_t> raw;
        raw.reserve(static_cast<size_t>(dirIno.size));
        StreamInodeData(dirIno, [&](const uint8_t* d, size_t n) {
            raw.insert(raw.end(), d, d + n);
        });

        std::vector<DirEntry> entries;
        for (size_t blkOff = 0; blkOff < raw.size(); blkOff += blockSize)
        {
            const size_t blkEnd = std::min(raw.size(), blkOff + blockSize);
            size_t pos = blkOff;
            while (pos + 8 <= blkEnd)
            {
                const uint32_t ino = ReadLe32(raw.data() + pos);
                const uint16_t recLen = ReadLe16(raw.data() + pos + 4);
                const uint8_t nameLen = raw[pos + 6];
                const uint8_t ftype = raw[pos + 7];
                if (recLen < 8 || pos + recLen > blkEnd)
                {
                    break;
                }
                if (ino != 0 && nameLen > 0 && pos + 8 + nameLen <= pos + recLen)
                {
                    std::string name(reinterpret_cast<const char*>(raw.data() + pos + 8), nameLen);
                    if (name != "." && name != "..")
                    {
                        entries.push_back({std::move(name), ino, ftype});
                    }
                }
                pos += recLen;
            }
        }
        return entries;
    }

    uint32_t LookupInode(const std::string& absPath) const
    {
        if (absPath.empty() || absPath[0] != '/')
        {
            return 0;
        }
        uint32_t cur = 2;  // EXT4_ROOT_INO
        size_t i = 1;
        while (i < absPath.size())
        {
            while (i < absPath.size() && absPath[i] == '/') ++i;
            if (i >= absPath.size()) break;
            const size_t start = i;
            while (i < absPath.size() && absPath[i] != '/') ++i;
            const std::string seg = absPath.substr(start, i - start);
            const RawInode dir = ReadInode(cur);
            if ((dir.mode & 0170000U) != 0040000U)
            {
                return 0;
            }
            const auto entries = ReadDirEntries(dir);
            uint32_t next = 0;
            for (const auto& e : entries)
            {
                if (e.name == seg)
                {
                    next = e.inode;
                    break;
                }
            }
            if (next == 0)
            {
                return 0;
            }
            cur = next;
        }
        return cur;
    }
};

Ext4ImageReader::Ext4ImageReader(
    const std::filesystem::path& imagePath, const std::string& partitionName, bool allowRawFallback)
    : m_impl(std::make_unique<Impl>())
{
    auto file = std::make_shared<WinReadOnlyFile>(imagePath);
    auto stream = std::make_shared<RandomAccessBlockStream>(std::move(file));
    auto ranges = LocatePartitionRanges(*stream, partitionName, allowRawFallback);
    m_impl->part = std::make_unique<PartitionSliceStream>(std::move(stream), std::move(ranges));

    uint8_t sb[1024]{};
    m_impl->part->ReadExactAt(1024, sb, sizeof(sb));
    if (ReadLe16(sb + 0x38) != 0xEF53U)
    {
        throw std::runtime_error(
            "partition '" + partitionName + "' in " + imagePath.string() + " is not an ext4 filesystem");
    }
    const uint32_t logBlkSz = ReadLe32(sb + 0x18);
    if (logBlkSz > 6)
    {
        throw std::runtime_error(
            "invalid ext4 superblock s_log_block_size=" + std::to_string(logBlkSz));
    }
    m_impl->blockSize = 1024U << logBlkSz;
    const uint32_t blocksPerGroup = ReadLe32(sb + 0x20);
    m_impl->inodesPerGroup = ReadLe32(sb + 0x28);
    if (m_impl->inodesPerGroup == 0 || blocksPerGroup == 0)
    {
        throw std::runtime_error("invalid ext4 superblock: inodes_per_group or blocks_per_group is 0");
    }
    const uint32_t revLevel = ReadLe32(sb + 0x4C);
    m_impl->inodeSize = (revLevel >= 1) ? ReadLe16(sb + 0x58) : 128;
    if (m_impl->inodeSize < 128 || m_impl->inodeSize > m_impl->blockSize)
    {
        throw std::runtime_error(
            "invalid ext4 superblock inode_size=" + std::to_string(m_impl->inodeSize));
    }
    m_impl->incompatFlags = ReadLe32(sb + 0x60);
    const uint16_t rawDescSz = ReadLe16(sb + 0xFE);
    if ((m_impl->incompatFlags & 0x80U) != 0)
    {
        if (rawDescSz != 0 && (rawDescSz < 64 || rawDescSz > m_impl->blockSize))
        {
            throw std::runtime_error(
                "invalid ext4 superblock desc_size=" + std::to_string(rawDescSz));
        }
        m_impl->descSize = (rawDescSz >= 64) ? rawDescSz : 32;
    }
    else
    {
        m_impl->descSize = 32;
    }
    m_impl->bgdtOffset = (m_impl->blockSize == 1024) ? 2048ULL : static_cast<uint64_t>(m_impl->blockSize);
}

Ext4ImageReader::~Ext4ImageReader() = default;

StatInfo Ext4ImageReader::Stat(const std::string& absPath) const
{
    const uint32_t ino = m_impl->LookupInode(absPath);
    if (ino == 0)
    {
        return {};
    }
    const auto ri = m_impl->ReadInode(ino);
    return StatInfo{true, ino, ri.mode, ri.size};
}

std::vector<DirEntry> Ext4ImageReader::ListDir(const std::string& absPath) const
{
    const uint32_t ino = m_impl->LookupInode(absPath);
    if (ino == 0)
    {
        return {};
    }
    const auto ri = m_impl->ReadInode(ino);
    if ((ri.mode & 0170000U) != 0040000U)
    {
        return {};
    }
    return m_impl->ReadDirEntries(ri);
}

std::vector<uint8_t> Ext4ImageReader::ReadFile(const std::string& absPath) const
{
    const uint32_t ino = m_impl->LookupInode(absPath);
    if (ino == 0)
    {
        throw std::runtime_error("ext4 file not found: " + absPath);
    }
    const auto ri = m_impl->ReadInode(ino);
    std::vector<uint8_t> out;
    out.reserve(static_cast<size_t>(ri.size));
    m_impl->StreamInodeData(ri, [&](const uint8_t* d, size_t n) {
        out.insert(out.end(), d, d + n);
    });
    return out;
}

void Ext4ImageReader::ExtractFileToDisk(
    const std::string& absPath, const std::filesystem::path& dstPath) const
{
    const uint32_t ino = m_impl->LookupInode(absPath);
    if (ino == 0)
    {
        throw std::runtime_error("ext4 file not found: " + absPath);
    }
    const auto ri = m_impl->ReadInode(ino);
    if (dstPath.has_parent_path())
    {
        std::filesystem::create_directories(dstPath.parent_path());
    }
    HANDLE hOut = ::CreateFileW(
        dstPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE)
    {
        throw std::runtime_error(
            "cannot create extracted file (err=" + std::to_string(::GetLastError())
            + "): " + dstPath.string());
    }
    try
    {
        m_impl->StreamInodeData(ri, [&](const uint8_t* d, size_t n) {
            size_t off = 0;
            while (off < n)
            {
                const DWORD chunk = static_cast<DWORD>(std::min<size_t>(n - off, 4 * 1024 * 1024));
                DWORD wr = 0;
                if (!::WriteFile(hOut, d + off, chunk, &wr, nullptr) || wr != chunk)
                {
                    throw std::runtime_error("WriteFile failed extracting ext4 file");
                }
                off += wr;
            }
        });
        ::CloseHandle(hOut);
    }
    catch (...)
    {
        ::CloseHandle(hOut);
        ::DeleteFileW(dstPath.c_str());
        throw;
    }
}

std::string Ext4ImageReader::ReadSymlink(const std::string& absPath) const
{
    const uint32_t ino = m_impl->LookupInode(absPath);
    if (ino == 0)
    {
        throw std::runtime_error("ext4 symlink not found: " + absPath);
    }
    const auto ri = m_impl->ReadInode(ino);
    if ((ri.mode & 0170000U) != 0120000U)
    {
        throw std::runtime_error("ext4 path is not a symlink: " + absPath);
    }
    if (ri.blocksLo == 0 && ri.size <= 60)
    {
        return std::string(reinterpret_cast<const char*>(ri.blockData.data()), static_cast<size_t>(ri.size));
    }
    const auto bytes = ReadFile(absPath);
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

}  // namespace wsa::ext4
