#include "GzipStream.h"

#include <windows.h>
#include <bcrypt.h>
#include <winioctl.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace wsa::gzip
{
namespace
{

const std::array<uint32_t, 256>& Crc32Table() noexcept
{
    static const std::array<uint32_t, 256> kTable = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i)
        {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
            {
                c = (c & 1U) ? (0xEDB88320U ^ (c >> 1U)) : (c >> 1U);
            }
            t[i] = c;
        }
        return t;
    }();
    return kTable;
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

bool HasAnyNonZeroByte(const uint8_t* data, size_t len) noexcept
{
    const uint64_t* words = reinterpret_cast<const uint64_t*>(data);
    const size_t wordCount = len / sizeof(uint64_t);
    for (size_t i = 0; i < wordCount; ++i)
    {
        if (words[i] != 0)
        {
            return true;
        }
    }
    for (size_t i = wordCount * sizeof(uint64_t); i < len; ++i)
    {
        if (data[i] != 0)
        {
            return true;
        }
    }
    return false;
}

class Sha256Hasher
{
public:
    Sha256Hasher()
    {
        NTSTATUS st = ::BCryptOpenAlgorithmProvider(&m_alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
        if (st < 0)
        {
            throw std::runtime_error("BCryptOpenAlgorithmProvider(SHA256) failed");
        }
        DWORD objLen = 0;
        DWORD cb = 0;
        st = ::BCryptGetProperty(
            m_alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &cb, 0);
        if (st < 0 || objLen == 0)
        {
            ::BCryptCloseAlgorithmProvider(m_alg, 0);
            m_alg = nullptr;
            throw std::runtime_error("BCryptGetProperty(BCRYPT_OBJECT_LENGTH) failed");
        }
        m_hashObj.resize(objLen);
        st = ::BCryptCreateHash(
            m_alg, &m_hash, m_hashObj.data(), static_cast<ULONG>(m_hashObj.size()), nullptr, 0, 0);
        if (st < 0)
        {
            ::BCryptCloseAlgorithmProvider(m_alg, 0);
            m_alg = nullptr;
            throw std::runtime_error("BCryptCreateHash(SHA256) failed");
        }
    }

    ~Sha256Hasher()
    {
        if (m_hash)
        {
            ::BCryptDestroyHash(m_hash);
        }
        if (m_alg)
        {
            ::BCryptCloseAlgorithmProvider(m_alg, 0);
        }
    }

    Sha256Hasher(const Sha256Hasher&) = delete;
    Sha256Hasher& operator=(const Sha256Hasher&) = delete;

    void Update(const uint8_t* data, size_t len)
    {
        if (len == 0)
        {
            return;
        }
        const NTSTATUS st = ::BCryptHashData(
            m_hash, const_cast<PUCHAR>(data), static_cast<ULONG>(len), 0);
        if (st < 0)
        {
            throw std::runtime_error("BCryptHashData(SHA256) failed");
        }
    }

    std::string FinalHex()
    {
        uint8_t digest[32]{};
        const NTSTATUS st = ::BCryptFinishHash(m_hash, digest, sizeof(digest), 0);
        if (st < 0)
        {
            throw std::runtime_error("BCryptFinishHash(SHA256) failed");
        }
        return BytesToLowerHex(digest, sizeof(digest));
    }

private:
    BCRYPT_ALG_HANDLE m_alg{nullptr};
    BCRYPT_HASH_HANDLE m_hash{nullptr};
    std::vector<uint8_t> m_hashObj;
};

class BitReader
{
public:
    explicit BitReader(std::function<size_t(uint8_t*, size_t)> readChunk)
        : m_readChunk(std::move(readChunk)), m_buf(65536)
    {
    }

    bool TryPeekByte(uint8_t& out)
    {
        AlignToByte();
        if (m_bitCount >= 8)
        {
            out = static_cast<uint8_t>(m_bitBuf & 0xFFU);
            return true;
        }
        if (m_pos == m_len && !Refill())
        {
            return false;
        }
        out = m_buf[m_pos];
        return true;
    }

    uint8_t ReadByte()
    {
        AlignToByte();
        if (m_bitCount >= 8)
        {
            const uint8_t b = static_cast<uint8_t>(m_bitBuf & 0xFFU);
            m_bitBuf >>= 8;
            m_bitCount -= 8;
            ++m_consumedBytes;
            return b;
        }
        if (m_pos == m_len && !Refill())
        {
            throw std::runtime_error("unexpected EOF in compressed stream");
        }
        ++m_consumedBytes;
        return m_buf[m_pos++];
    }

    void ReadExactBytes(uint8_t* dst, size_t count)
    {
        AlignToByte();
        while (count > 0 && m_bitCount >= 8)
        {
            *dst++ = static_cast<uint8_t>(m_bitBuf & 0xFFU);
            m_bitBuf >>= 8;
            m_bitCount -= 8;
            ++m_consumedBytes;
            --count;
        }
        while (count > 0)
        {
            if (m_pos == m_len && !Refill())
            {
                throw std::runtime_error("unexpected EOF reading exact bytes");
            }
            const size_t avail = m_len - m_pos;
            const size_t take = std::min(count, avail);
            std::memcpy(dst, m_buf.data() + m_pos, take);
            m_pos += take;
            dst += take;
            count -= take;
            m_consumedBytes += take;
        }
    }

    uint16_t ReadLe16()
    {
        uint8_t b[2]{};
        ReadExactBytes(b, 2);
        return static_cast<uint16_t>(b[0]) | (static_cast<uint16_t>(b[1]) << 8);
    }

    uint32_t ReadLe32()
    {
        uint8_t b[4]{};
        ReadExactBytes(b, 4);
        return static_cast<uint32_t>(b[0])
            | (static_cast<uint32_t>(b[1]) << 8)
            | (static_cast<uint32_t>(b[2]) << 16)
            | (static_cast<uint32_t>(b[3]) << 24);
    }

    void EnsureBits(int n)
    {
        while (m_bitCount < n)
        {
            if (m_pos == m_len && !Refill())
            {
                throw std::runtime_error("unexpected EOF reading DEFLATE bits");
            }
            m_bitBuf |= static_cast<uint64_t>(m_buf[m_pos++]) << m_bitCount;
            m_bitCount += 8;
        }
    }

    // Fills as many bytes as available up to 56 bits without throwing on EOF (used for fast peek).
    void FillUpTo(int n)
    {
        while (m_bitCount < n)
        {
            if (m_pos == m_len && !Refill())
            {
                break;
            }
            m_bitBuf |= static_cast<uint64_t>(m_buf[m_pos++]) << m_bitCount;
            m_bitCount += 8;
        }
    }

    uint32_t PeekBitsRaw() const noexcept { return static_cast<uint32_t>(m_bitBuf); }
    int AvailableBits() const noexcept { return m_bitCount; }

    void DropBits(int n) noexcept
    {
        m_bitBuf >>= n;
        m_bitCount -= n;
        m_consumedBits += static_cast<uint64_t>(n);
    }

    uint32_t ReadBits(int n)
    {
        if (n == 0)
        {
            return 0;
        }
        EnsureBits(n);
        const uint32_t val = static_cast<uint32_t>(m_bitBuf & ((1ULL << n) - 1ULL));
        DropBits(n);
        return val;
    }

    void AlignToByte() noexcept
    {
        const int rem = m_bitCount & 7;
        if (rem != 0)
        {
            DropBits(rem);
        }
    }

    uint64_t ConsumedBytes() const noexcept
    {
        return m_consumedBytes + ((m_consumedBits + 7ULL) >> 3);
    }

private:
    bool Refill()
    {
        if (m_eof)
        {
            return false;
        }
        const size_t got = m_readChunk(m_buf.data(), m_buf.size());
        m_pos = 0;
        m_len = got;
        if (got == 0)
        {
            m_eof = true;
            return false;
        }
        return true;
    }

    std::function<size_t(uint8_t*, size_t)> m_readChunk;
    std::vector<uint8_t> m_buf;
    size_t m_pos{0};
    size_t m_len{0};
    bool m_eof{false};
    uint64_t m_bitBuf{0};
    int m_bitCount{0};
    uint64_t m_consumedBytes{0};
    uint64_t m_consumedBits{0};
};

struct HuffmanTable
{
    static constexpr int kMaxBits = 15;
    static constexpr int kFastBits = 9;
    static constexpr int kFastMask = (1 << kFastBits) - 1;

    // Fast table entry: bits 0..3 = code length (0 = slow/invalid), bits 4..15 = symbol.
    std::array<uint16_t, 1 << kFastBits> fast{};
    std::array<int, kMaxBits + 1> count{};
    std::array<int, kMaxBits + 1> firstCode{};
    std::array<int, kMaxBits + 1> firstSymbol{};
    std::array<uint16_t, 320> symbols{};
    int maxLen{0};

    static uint32_t ReverseBits(uint32_t code, int len) noexcept
    {
        uint32_t rev = 0;
        for (int i = 0; i < len; ++i)
        {
            rev = (rev << 1) | (code & 1U);
            code >>= 1;
        }
        return rev;
    }

    void Build(const uint8_t* lengths, int numSymbols, bool allowEmpty)
    {
        fast.fill(0);
        count.fill(0);
        firstCode.fill(0);
        firstSymbol.fill(0);
        maxLen = 0;

        for (int i = 0; i < numSymbols; ++i)
        {
            const int len = lengths[i];
            if (len > kMaxBits)
            {
                throw std::runtime_error("invalid Huffman code length > 15");
            }
            if (len > 0)
            {
                ++count[len];
                if (len > maxLen)
                {
                    maxLen = len;
                }
            }
        }

        if (maxLen == 0)
        {
            if (allowEmpty)
            {
                return;
            }
            throw std::runtime_error("empty Huffman tree");
        }

        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len)
        {
            left <<= 1;
            left -= count[len];
            if (left < 0)
            {
                throw std::runtime_error("over-subscribed Huffman tree");
            }
        }
        // RFC 1951 permits an incomplete single-code tree of length 1 (e.g. distance tree with 1 symbol).
        if (left > 0 && !(maxLen == 1 && count[1] == 1))
        {
            // Some encoders emit incomplete distance trees; allow only if <= 1 non-zero code total.
            int totalNonZero = 0;
            for (int len = 1; len <= kMaxBits; ++len)
            {
                totalNonZero += count[len];
            }
            if (totalNonZero > 1)
            {
                throw std::runtime_error("incomplete Huffman tree");
            }
        }

        std::array<int, kMaxBits + 1> nextOffset{};
        int code = 0;
        int symIdx = 0;
        for (int len = 1; len <= kMaxBits; ++len)
        {
            code = (code + count[len - 1]) << 1;
            firstCode[len] = code;
            firstSymbol[len] = symIdx;
            nextOffset[len] = symIdx;
            symIdx += count[len];
        }

        for (int sym = 0; sym < numSymbols; ++sym)
        {
            const int len = lengths[sym];
            if (len == 0)
            {
                continue;
            }
            const int slot = nextOffset[len]++;
            symbols[slot] = static_cast<uint16_t>(sym);
            if (len <= kFastBits)
            {
                const int canonCode = firstCode[len] + (slot - firstSymbol[len]);
                const uint32_t rev = ReverseBits(static_cast<uint32_t>(canonCode), len);
                const uint16_t entry = static_cast<uint16_t>((sym << 4) | len);
                const uint32_t step = 1U << len;
                for (uint32_t idx = rev; idx < (1U << kFastBits); idx += step)
                {
                    fast[idx] = entry;
                }
            }
        }
    }

    int Decode(BitReader& br) const
    {
        if (maxLen == 0)
        {
            throw std::runtime_error("attempt to decode symbol from empty Huffman tree");
        }
        br.FillUpTo(kFastBits);
        if (br.AvailableBits() > 0)
        {
            const uint16_t entry = fast[br.PeekBitsRaw() & kFastMask];
            const int len = entry & 0x0F;
            if (len > 0 && br.AvailableBits() >= len)
            {
                br.DropBits(len);
                return entry >> 4;
            }
        }

        int code = 0;
        for (int len = 1; len <= maxLen; ++len)
        {
            code = (code << 1) | static_cast<int>(br.ReadBits(1));
            const int first = firstCode[len];
            const int cnt = count[len];
            if (code - first < cnt)
            {
                return symbols[firstSymbol[len] + (code - first)];
            }
        }
        throw std::runtime_error("invalid Huffman code in DEFLATE stream");
    }
};

struct DeflateTables
{
    HuffmanTable litLen;
    HuffmanTable dist;

    static const DeflateTables& Fixed()
    {
        static const DeflateTables kFixed = [] {
            DeflateTables t;
            std::array<uint8_t, 288> ll{};
            for (int i = 0; i <= 143; ++i) ll[i] = 8;
            for (int i = 144; i <= 255; ++i) ll[i] = 9;
            for (int i = 256; i <= 279; ++i) ll[i] = 7;
            for (int i = 280; i <= 287; ++i) ll[i] = 8;
            t.litLen.Build(ll.data(), static_cast<int>(ll.size()), false);

            std::array<uint8_t, 32> dl{};
            dl.fill(5);
            t.dist.Build(dl.data(), static_cast<int>(dl.size()), false);
            return t;
        }();
        return kFixed;
    }

    void BuildDynamic(BitReader& br)
    {
        static constexpr int kCodeLenOrder[19] = {
            16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
        };
        const int hlit = static_cast<int>(br.ReadBits(5)) + 257;
        const int hdist = static_cast<int>(br.ReadBits(5)) + 1;
        const int hclen = static_cast<int>(br.ReadBits(4)) + 4;
        if (hlit > 286 || hdist > 32)
        {
            throw std::runtime_error("invalid dynamic Huffman header counts");
        }

        std::array<uint8_t, 19> codeLenLens{};
        for (int i = 0; i < hclen; ++i)
        {
            codeLenLens[kCodeLenOrder[i]] = static_cast<uint8_t>(br.ReadBits(3));
        }
        HuffmanTable codeLenTable;
        codeLenTable.Build(codeLenLens.data(), static_cast<int>(codeLenLens.size()), false);

        std::array<uint8_t, 286 + 32> allLens{};
        const int total = hlit + hdist;
        int idx = 0;
        while (idx < total)
        {
            const int sym = codeLenTable.Decode(br);
            if (sym < 16)
            {
                allLens[idx++] = static_cast<uint8_t>(sym);
            }
            else if (sym == 16)
            {
                if (idx == 0)
                {
                    throw std::runtime_error("repeat-previous code length at start of table");
                }
                const int rep = static_cast<int>(br.ReadBits(2)) + 3;
                const uint8_t prev = allLens[idx - 1];
                if (idx + rep > total)
                {
                    throw std::runtime_error("dynamic code length overflow (sym 16)");
                }
                for (int r = 0; r < rep; ++r) allLens[idx++] = prev;
            }
            else if (sym == 17)
            {
                const int rep = static_cast<int>(br.ReadBits(3)) + 3;
                if (idx + rep > total)
                {
                    throw std::runtime_error("dynamic code length overflow (sym 17)");
                }
                for (int r = 0; r < rep; ++r) allLens[idx++] = 0;
            }
            else if (sym == 18)
            {
                const int rep = static_cast<int>(br.ReadBits(7)) + 11;
                if (idx + rep > total)
                {
                    throw std::runtime_error("dynamic code length overflow (sym 18)");
                }
                for (int r = 0; r < rep; ++r) allLens[idx++] = 0;
            }
            else
            {
                throw std::runtime_error("invalid code length symbol");
            }
        }

        litLen.Build(allLens.data(), hlit, false);
        dist.Build(allLens.data() + hlit, hdist, true);
    }
};

uint64_t InflateWithBitReader(
    BitReader& br,
    const std::function<bool(const uint8_t*, size_t)>& writeChunk)
{
    static constexpr uint16_t kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static constexpr uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static constexpr uint16_t kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static constexpr uint8_t kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    // 1 MiB output staging buffer with a 32 KiB sliding history prefix so match copies stay linear
    // and we emit large contiguous chunks to disk/hasher with minimal overhead.
    constexpr size_t kWindowSize = 32768;
    constexpr size_t kOutFlushThreshold = 1024 * 1024;
    std::vector<uint8_t> ring(kWindowSize + kOutFlushThreshold + 512);
    size_t writePos = kWindowSize;
    uint64_t totalOut = 0;

    auto flushOutput = [&]() {
        const size_t pending = writePos - kWindowSize;
        if (pending == 0)
        {
            return;
        }
        if (!writeChunk(ring.data() + kWindowSize, pending))
        {
            throw std::runtime_error("decompression aborted by output sink");
        }
        // Preserve last 32 KiB of output as history prefix before ring[kWindowSize].
        if (pending >= kWindowSize)
        {
            std::memcpy(ring.data(), ring.data() + writePos - kWindowSize, kWindowSize);
        }
        else
        {
            const size_t keep = kWindowSize - pending;
            std::memmove(ring.data(), ring.data() + pending, keep);
            std::memcpy(ring.data() + keep, ring.data() + kWindowSize, pending);
        }
        writePos = kWindowSize;
    };

    DeflateTables dynTables;
    bool bfinal = false;
    while (!bfinal)
    {
        bfinal = (br.ReadBits(1) != 0);
        const uint32_t btype = br.ReadBits(2);
        if (btype == 0)
        {
            const uint16_t len = br.ReadLe16();
            const uint16_t nlen = br.ReadLe16();
            if (static_cast<uint16_t>(len ^ 0xFFFFU) != nlen)
            {
                throw std::runtime_error("DEFLATE stored block LEN/NLEN mismatch");
            }
            size_t rem = len;
            while (rem > 0)
            {
                const size_t space = (kWindowSize + kOutFlushThreshold) - writePos;
                const size_t chunk = std::min(rem, space);
                br.ReadExactBytes(ring.data() + writePos, chunk);
                writePos += chunk;
                totalOut += chunk;
                rem -= chunk;
                if (writePos >= kWindowSize + kOutFlushThreshold)
                {
                    flushOutput();
                }
            }
        }
        else if (btype == 1 || btype == 2)
        {
            const DeflateTables* tables = nullptr;
            if (btype == 1)
            {
                tables = &DeflateTables::Fixed();
            }
            else
            {
                dynTables.BuildDynamic(br);
                tables = &dynTables;
            }

            for (;;)
            {
                const int sym = tables->litLen.Decode(br);
                if (sym < 256)
                {
                    ring[writePos++] = static_cast<uint8_t>(sym);
                    ++totalOut;
                }
                else if (sym == 256)
                {
                    break;
                }
                else
                {
                    if (sym > 285)
                    {
                        throw std::runtime_error("invalid DEFLATE length symbol");
                    }
                    const int lenIdx = sym - 257;
                    const size_t matchLen =
                        static_cast<size_t>(kLenBase[lenIdx]) + br.ReadBits(kLenExtra[lenIdx]);

                    const int distSym = tables->dist.Decode(br);
                    if (distSym >= 30)
                    {
                        throw std::runtime_error("invalid DEFLATE distance symbol");
                    }
                    const size_t dist =
                        static_cast<size_t>(kDistBase[distSym]) + br.ReadBits(kDistExtra[distSym]);
                    if (dist > totalOut || dist > writePos)
                    {
                        throw std::runtime_error("DEFLATE back-reference exceeds output history");
                    }

                    uint8_t* dst = ring.data() + writePos;
                    const uint8_t* src = dst - dist;
                    if (dist == 1)
                    {
                        // Fast path for sparse zero runs (97%+ of blank userdata.img).
                        std::memset(dst, src[0], matchLen);
                    }
                    else if (dist >= matchLen)
                    {
                        std::memcpy(dst, src, matchLen);
                    }
                    else
                    {
                        for (size_t i = 0; i < matchLen; ++i)
                        {
                            dst[i] = src[i];
                        }
                    }
                    writePos += matchLen;
                    totalOut += matchLen;
                }

                if (writePos >= kWindowSize + kOutFlushThreshold)
                {
                    flushOutput();
                }
            }
        }
        else
        {
            throw std::runtime_error("invalid DEFLATE block type 3");
        }
    }

    flushOutput();
    br.AlignToByte();
    return totalOut;
}

void SkipGzipHeader(BitReader& br)
{
    const uint8_t id1 = br.ReadByte();
    const uint8_t id2 = br.ReadByte();
    const uint8_t cm = br.ReadByte();
    const uint8_t flg = br.ReadByte();
    if (id1 != 0x1FU || id2 != 0x8BU || cm != 8U)
    {
        throw std::runtime_error("invalid gzip magic or compression method");
    }
    if ((flg & 0xE0U) != 0)
    {
        throw std::runtime_error("invalid gzip reserved header flags");
    }
    // Skip MTIME(4) + XFL(1) + OS(1).
    uint8_t fixedMeta[6]{};
    br.ReadExactBytes(fixedMeta, sizeof(fixedMeta));

    if (flg & 0x04U)  // FEXTRA
    {
        const uint16_t xlen = br.ReadLe16();
        std::vector<uint8_t> extra(xlen);
        if (xlen > 0)
        {
            br.ReadExactBytes(extra.data(), xlen);
        }
    }
    if (flg & 0x08U)  // FNAME
    {
        while (br.ReadByte() != 0) {}
    }
    if (flg & 0x10U)  // FCOMMENT
    {
        while (br.ReadByte() != 0) {}
    }
    if (flg & 0x02U)  // FHCRC
    {
        (void)br.ReadLe16();
    }
}

}  // namespace

uint32_t UpdateCrc32(uint32_t crc, const uint8_t* data, size_t len) noexcept
{
    const auto& table = Crc32Table();
    uint32_t c = crc ^ 0xFFFFFFFFU;
    for (size_t i = 0; i < len; ++i)
    {
        c = table[(c ^ data[i]) & 0xFFU] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFU;
}

uint64_t InflateRawStream(
    const std::function<size_t(uint8_t*, size_t)>& readChunk,
    const std::function<bool(const uint8_t*, size_t)>& writeChunk,
    uint64_t* outInputBytesConsumed)
{
    BitReader br(readChunk);
    const uint64_t outBytes = InflateWithBitReader(br, writeChunk);
    if (outInputBytesConsumed)
    {
        *outInputBytesConsumed = br.ConsumedBytes();
    }
    return outBytes;
}

SparseDecompressResult DecompressGzipToSparseFile(
    const std::filesystem::path& srcGzPath,
    const std::filesystem::path& dstSparseImg,
    uint64_t expectedUncompressedBytes,
    const std::string& expectedSha256)
{
    if (!std::filesystem::is_regular_file(srcGzPath))
    {
        throw std::runtime_error("missing compressed template: " + srcGzPath.string());
    }

    std::filesystem::create_directories(dstSparseImg.parent_path());
    const auto tmpDst = dstSparseImg.wstring() + L".init_tmp";
    ::DeleteFileW(tmpDst.c_str());

    HANDLE hIn = ::CreateFileW(
        srcGzPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hIn == INVALID_HANDLE_VALUE)
    {
        throw std::runtime_error(
            "cannot open compressed userdata template (err=" + std::to_string(::GetLastError())
            + "): " + srcGzPath.string());
    }

    HANDLE hOut = ::CreateFileW(
        tmpDst.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hOut == INVALID_HANDLE_VALUE)
    {
        const DWORD err = ::GetLastError();
        ::CloseHandle(hIn);
        throw std::runtime_error(
            "cannot create temporary sparse userdata.img (err=" + std::to_string(err)
            + "): " + dstSparseImg.string());
    }

    auto cleanupOnFail = [&]() {
        if (hOut != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(hOut);
            hOut = INVALID_HANDLE_VALUE;
        }
        if (hIn != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(hIn);
            hIn = INVALID_HANDLE_VALUE;
        }
        ::DeleteFileW(tmpDst.c_str());
    };

    try
    {
        DWORD bytesRet = 0;
        ::DeviceIoControl(hOut, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &bytesRet, nullptr);

        if (expectedUncompressedBytes > 0)
        {
            LARGE_INTEGER preSize{};
            preSize.QuadPart = static_cast<LONGLONG>(expectedUncompressedBytes);
            if (!::SetFilePointerEx(hOut, preSize, nullptr, FILE_BEGIN) || !::SetEndOfFile(hOut))
            {
                throw std::runtime_error(
                    "failed pre-sizing sparse userdata.img (err=" + std::to_string(::GetLastError())
                    + ")");
            }
        }

        Sha256Hasher sha;
        uint64_t totalOffset = 0;
        uint64_t nonZeroWritten = 0;

        auto readIn = [&](uint8_t* dst, size_t cap) -> size_t {
            DWORD got = 0;
            if (!::ReadFile(hIn, dst, static_cast<DWORD>(cap), &got, nullptr))
            {
                throw std::runtime_error(
                    "ReadFile failed on compressed userdata template (err="
                    + std::to_string(::GetLastError()) + ")");
            }
            return got;
        };

        BitReader br(readIn);
        int memberCount = 0;
        uint8_t peek = 0;
        while (br.TryPeekByte(peek))
        {
            SkipGzipHeader(br);
            ++memberCount;
            uint32_t memberCrc = 0;
            uint64_t memberBytes = 0;

            auto writeSparse = [&](const uint8_t* data, size_t len) -> bool {
                if (len == 0)
                {
                    return true;
                }
                memberCrc = UpdateCrc32(memberCrc, data, len);
                sha.Update(data, len);
                // Process in 64 KiB sub-blocks so localized non-zero regions (like GPT headers
                // or ext4 metadata superblocks) don't materialize full 1 MiB of adjacent zeros.
                constexpr size_t kSubBlock = 65536;
                size_t pos = 0;
                while (pos < len)
                {
                    const size_t n = std::min(kSubBlock, len - pos);
                    const uint8_t* chunk = data + pos;
                    if (HasAnyNonZeroByte(chunk, n))
                    {
                        LARGE_INTEGER off{};
                        off.QuadPart = static_cast<LONGLONG>(totalOffset + pos);
                        if (!::SetFilePointerEx(hOut, off, nullptr, FILE_BEGIN))
                        {
                            throw std::runtime_error(
                                "SetFilePointerEx failed writing sparse userdata.img (err="
                                + std::to_string(::GetLastError()) + ")");
                        }
                        DWORD written = 0;
                        if (!::WriteFile(hOut, chunk, static_cast<DWORD>(n), &written, nullptr)
                            || written != n)
                        {
                            throw std::runtime_error(
                                "WriteFile failed writing sparse userdata.img (err="
                                + std::to_string(::GetLastError()) + ")");
                        }
                        nonZeroWritten += n;
                    }
                    pos += n;
                }
                totalOffset += len;
                memberBytes += len;
                return true;
            };

            const uint64_t inflated = InflateWithBitReader(br, writeSparse);
            if (inflated != memberBytes)
            {
                throw std::runtime_error("gzip inflated byte count mismatch");
            }
            const uint32_t expectedCrc = br.ReadLe32();
            const uint32_t expectedIsize = br.ReadLe32();
            if (memberCrc != expectedCrc)
            {
                throw std::runtime_error("gzip CRC-32 mismatch in userdata template");
            }
            const uint32_t actualIsize = static_cast<uint32_t>(memberBytes & 0xFFFFFFFFULL);
            if (actualIsize != expectedIsize)
            {
                throw std::runtime_error("gzip ISIZE mismatch in userdata template");
            }
        }

        if (memberCount == 0 || totalOffset == 0)
        {
            throw std::runtime_error("empty gzip stream in userdata template");
        }
        if (expectedUncompressedBytes > 0 && totalOffset != expectedUncompressedBytes)
        {
            throw std::runtime_error(
                "uncompressed userdata size mismatch: got " + std::to_string(totalOffset)
                + ", expected " + std::to_string(expectedUncompressedBytes));
        }

        const std::string actualSha = sha.FinalHex();
        if (!expectedSha256.empty())
        {
            std::string expLower = expectedSha256;
            std::transform(expLower.begin(), expLower.end(), expLower.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (actualSha != expLower)
            {
                throw std::runtime_error(
                    "decompressed userdata SHA-256 mismatch: got " + actualSha + ", expected "
                    + expLower);
            }
        }

        LARGE_INTEGER finalSize{};
        finalSize.QuadPart = static_cast<LONGLONG>(totalOffset);
        if (!::SetFilePointerEx(hOut, finalSize, nullptr, FILE_BEGIN) || !::SetEndOfFile(hOut))
        {
            throw std::runtime_error(
                "failed finalizing sparse userdata.img size (err="
                + std::to_string(::GetLastError()) + ")");
        }
        ::FlushFileBuffers(hOut);
        ::CloseHandle(hOut);
        hOut = INVALID_HANDLE_VALUE;
        ::CloseHandle(hIn);
        hIn = INVALID_HANDLE_VALUE;

        if (!::MoveFileExW(tmpDst.c_str(), dstSparseImg.c_str(), MOVEFILE_REPLACE_EXISTING))
        {
            const DWORD err = ::GetLastError();
            ::DeleteFileW(tmpDst.c_str());
            throw std::runtime_error(
                "MoveFileExW failed finalizing sparse userdata.img (err=" + std::to_string(err)
                + ")");
        }

        return SparseDecompressResult{totalOffset, nonZeroWritten, actualSha};
    }
    catch (...)
    {
        cleanupOnFail();
        throw;
    }
}

}  // namespace wsa::gzip
