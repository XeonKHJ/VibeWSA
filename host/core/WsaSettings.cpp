#include "WsaSettings.h"
#include "TextUtil.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

namespace wsa::settings
{
namespace
{
std::string ToLowerAscii(std::string s)
{
    for (char& c : s)
    {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::wstring MakeUniqueTempPath(const std::filesystem::path& target)
{
    static std::atomic<uint64_t> s_seq{0};
    const uint64_t seq = s_seq.fetch_add(1, std::memory_order_relaxed) + 1;
    return target.wstring() + L".tmp." + std::to_wstring(::GetCurrentProcessId()) + L"."
        + std::to_wstring(seq);
}

bool HasControlChars(const std::string& s)
{
    for (unsigned char c : s)
    {
        if (c < 0x20 || c == 0x7F) return true;
    }
    return false;
}

bool HasPathTraversal(const std::filesystem::path& p)
{
    for (const auto& part : p)
    {
        if (part == L"..") return true;
    }
    return false;
}

std::array<uint32_t, 256> BuildCrc32Table()
{
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i)
    {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k)
        {
            c = (c & 1U) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
        }
        t[i] = c;
    }
    return t;
}

uint32_t Crc32Bytes(const uint8_t* data, size_t len)
{
    static const auto kTable = BuildCrc32Table();
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; ++i)
    {
        crc = kTable[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFU;
}

void AppendLe16(std::vector<uint8_t>& out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFU));
}

void AppendLe32(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFU));
}

void GetDosDateTime(uint16_t& dosTime, uint16_t& dosDate)
{
    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    const uint16_t year = (st.wYear >= 1980) ? static_cast<uint16_t>(st.wYear - 1980) : 0;
    dosTime = static_cast<uint16_t>(
        ((st.wHour & 0x1F) << 11) | ((st.wMinute & 0x3F) << 5) | ((st.wSecond / 2) & 0x1F));
    dosDate = static_cast<uint16_t>(
        ((year & 0x7F) << 9) | ((st.wMonth & 0x0F) << 5) | (st.wDay & 0x1F));
}

bool IsAllowedDiagLogFile(const std::filesystem::path& p)
{
    const std::string ext = ToLowerAscii(p.extension().string());
    if (ext != ".log" && ext != ".txt" && ext != ".json")
    {
        return false;
    }
    const std::string name = ToLowerAscii(p.filename().string());
    // Never include secrets, certs, private keys, or disk/APK artifacts.
    for (const char* bad : {".pfx", ".cer", ".pk8", ".pem", "key", "secret", "password", "userdata"})
    {
        if (name.find(bad) != std::string::npos) return false;
    }
    return true;
}

std::string ReadTailBytes(const std::filesystem::path& p, size_t maxBytes)
{
    std::ifstream in(p, std::ios::binary | std::ios::ate);
    if (!in) return {};
    const auto sz = in.tellg();
    if (sz <= 0) return {};
    const uint64_t total = static_cast<uint64_t>(sz);
    std::string out;
    if (total > maxBytes)
    {
        const std::string hdr =
            "[truncated: showing last " + std::to_string(maxBytes) + " of "
            + std::to_string(total) + " bytes]\n";
        out.resize(hdr.size() + maxBytes);
        std::memcpy(out.data(), hdr.data(), hdr.size());
        in.seekg(static_cast<std::streamoff>(total - maxBytes), std::ios::beg);
        in.read(out.data() + hdr.size(), static_cast<std::streamsize>(maxBytes));
        out.resize(hdr.size() + static_cast<size_t>(in.gcount()));
    }
    else
    {
        out.resize(static_cast<size_t>(total));
        in.seekg(0, std::ios::beg);
        in.read(out.data(), static_cast<std::streamsize>(total));
        out.resize(static_cast<size_t>(in.gcount()));
    }
    return out;
}
}  // namespace

bool ValidateSettings(const WsaSettings& cfg, std::string& errorOut)
{
    if (cfg.cpus < 2 || cfg.cpus > 16)
    {
        errorOut = "cpus must be between 2 and 16";
        return false;
    }
    if (cfg.memMb < 2048 || cfg.memMb > 32768 || (cfg.memMb % 256) != 0)
    {
        errorOut = "memMb must be 2048..32768 in 256 MiB increments";
        return false;
    }
    if (cfg.idleReclaimSeconds != 0
        && (cfg.idleReclaimSeconds < 15 || cfg.idleReclaimSeconds > 3600))
    {
        errorOut = "idleReclaimSeconds must be 0 (disabled) or 15..3600";
        return false;
    }
    if (cfg.minGuestHeadroomMb < 512 || cfg.minGuestHeadroomMb > 8192
        || cfg.minGuestHeadroomMb >= cfg.memMb)
    {
        errorOut = "minGuestHeadroomMb must be 512..8192 and less than memMb";
        return false;
    }
    if (cfg.windowMode != "tablet" && cfg.windowMode != "phone")
    {
        errorOut = "windowMode must be 'tablet' or 'phone'";
        return false;
    }
    if (!cfg.sharedDir.empty())
    {
        if (HasControlChars(cfg.sharedDir))
        {
            errorOut = "sharedDir contains invalid control characters";
            return false;
        }
        const std::filesystem::path sp(Widen(cfg.sharedDir));
        if (!sp.is_absolute() || HasPathTraversal(sp))
        {
            errorOut = "sharedDir must be an absolute path without '..' segments";
            return false;
        }
    }
    return true;
}

WsaSettings LoadSettings(const std::filesystem::path& path)
{
    WsaSettings cfg{};
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
    {
        return cfg;
    }
    try
    {
        std::ifstream in(path, std::ios::binary);
        const std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (raw.empty()) return cfg;
        const auto obj = JsonObject::Parse(winrt::to_hstring(raw));

        WsaSettings parsed = cfg;
        auto readStrictU32 = [&](const wchar_t* key, uint32_t& dst) -> bool {
            if (!obj.HasKey(key)) return true;
            const auto v = obj.GetNamedValue(key);
            if (v.ValueType() != winrt::Windows::Data::Json::JsonValueType::Number)
            {
                return false;
            }
            const double d = v.GetNumber();
            if (!std::isfinite(d) || d < 0.0 || d > 1e9 || std::floor(d) != d)
            {
                return false;
            }
            dst = static_cast<uint32_t>(d);
            return true;
        };
        if (!readStrictU32(L"cpus", parsed.cpus)
            || !readStrictU32(L"memMb", parsed.memMb)
            || !readStrictU32(L"idleReclaimSeconds", parsed.idleReclaimSeconds)
            || !readStrictU32(L"minGuestHeadroomMb", parsed.minGuestHeadroomMb))
        {
            return cfg;
        }
        if (obj.HasKey(L"windowMode"))
        {
            if (obj.GetNamedValue(L"windowMode").ValueType()
                != winrt::Windows::Data::Json::JsonValueType::String)
            {
                return cfg;
            }
            parsed.windowMode =
                ToLowerAscii(Narrow(obj.GetNamedString(L"windowMode", L"tablet").c_str()));
        }
        if (obj.HasKey(L"sharedDir"))
        {
            if (obj.GetNamedValue(L"sharedDir").ValueType()
                != winrt::Windows::Data::Json::JsonValueType::String)
            {
                return cfg;
            }
            parsed.sharedDir = Narrow(obj.GetNamedString(L"sharedDir", L"").c_str());
        }

        std::string err;
        if (ValidateSettings(parsed, err))
        {
            return parsed;
        }
    }
    catch (...)
    {
    }
    return cfg;
}

void SaveSettings(const std::filesystem::path& path, const WsaSettings& cfg)
{
    std::string err;
    if (!ValidateSettings(cfg, err))
    {
        throw std::invalid_argument(err);
    }
    if (path.has_parent_path())
    {
        std::filesystem::create_directories(path.parent_path());
    }
    JsonObject obj;
    obj.SetNamedValue(L"schema", JsonValue::CreateStringValue(L"wsa.settings.v1"));
    obj.SetNamedValue(L"cpus", JsonValue::CreateNumberValue(cfg.cpus));
    obj.SetNamedValue(L"memMb", JsonValue::CreateNumberValue(cfg.memMb));
    obj.SetNamedValue(L"idleReclaimSeconds", JsonValue::CreateNumberValue(cfg.idleReclaimSeconds));
    obj.SetNamedValue(L"minGuestHeadroomMb", JsonValue::CreateNumberValue(cfg.minGuestHeadroomMb));
    obj.SetNamedValue(L"windowMode", JsonValue::CreateStringValue(winrt::to_hstring(cfg.windowMode)));
    obj.SetNamedValue(L"sharedDir", JsonValue::CreateStringValue(winrt::to_hstring(cfg.sharedDir)));

    const std::string text = Narrow(obj.Stringify().c_str()) + "\n";
    const auto tmpPath = MakeUniqueTempPath(path);
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out)
        {
            throw std::runtime_error("cannot open settings temp file: " + Narrow(tmpPath));
        }
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out.good())
        {
            throw std::runtime_error("failed writing settings temp file: " + Narrow(tmpPath));
        }
    }
    if (!::MoveFileExW(
            tmpPath.c_str(),
            path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        const DWORD gle = ::GetLastError();
        ::DeleteFileW(tmpPath.c_str());
        throw std::runtime_error(
            "MoveFileExW failed committing settings.json (err=" + std::to_string(gle) + ")");
    }
}

DiagnosticsExportResult ExportDiagnosticsZip(const DiagnosticsExportOptions& opts)
{
    if (opts.outputZipPath.empty())
    {
        throw std::invalid_argument("outputZipPath is required");
    }
    if (HasPathTraversal(opts.outputZipPath))
    {
        throw std::invalid_argument("outputZipPath must not contain '..' segments");
    }
    if (ToLowerAscii(opts.outputZipPath.extension().string()) != ".zip")
    {
        throw std::invalid_argument("outputZipPath must end with .zip");
    }

    struct ZipItem
    {
        std::string name;
        std::string data;
    };
    std::vector<ZipItem> items;
    items.reserve(opts.inlineJsonEntries.size() + 16);

    for (const auto& [name, content] : opts.inlineJsonEntries)
    {
        if (name.empty()) continue;
        std::string clean = name;
        std::replace(clean.begin(), clean.end(), '\\', '/');
        if (clean.find("..") != std::string::npos) continue;
        items.push_back({std::move(clean), content});
    }

    std::error_code ec;
    if (!opts.logDir.empty() && std::filesystem::is_directory(opts.logDir, ec))
    {
        std::vector<std::filesystem::directory_entry> candidates;
        for (const auto& de : std::filesystem::directory_iterator(opts.logDir, ec))
        {
            if (!de.is_regular_file(ec)) continue;
            if (!IsAllowedDiagLogFile(de.path())) continue;
            candidates.push_back(de);
        }
        std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
            std::error_code e1, e2;
            return a.last_write_time(e1) > b.last_write_time(e2);
        });
        const size_t limit = std::min(candidates.size(), opts.maxLogFiles);
        for (size_t i = 0; i < limit; ++i)
        {
            const auto& p = candidates[i].path();
            const std::string entryName = "logs/" + Narrow(p.filename().wstring());
            items.push_back({entryName, ReadTailBytes(p, opts.maxLogFileTailBytes)});
        }
    }

    if (opts.outputZipPath.has_parent_path())
    {
        std::filesystem::create_directories(opts.outputZipPath.parent_path(), ec);
    }

    uint16_t dosTime = 0;
    uint16_t dosDate = 0;
    GetDosDateTime(dosTime, dosDate);

    std::vector<uint8_t> archive;
    std::vector<uint8_t> centralDir;
    DiagnosticsExportResult res{};
    res.zipPath = opts.outputZipPath;

    for (const auto& item : items)
    {
        const uint32_t localOffset = static_cast<uint32_t>(archive.size());
        const uint32_t crc = Crc32Bytes(
            reinterpret_cast<const uint8_t*>(item.data.data()), item.data.size());
        const uint32_t sz = static_cast<uint32_t>(item.data.size());
        const uint16_t nameLen = static_cast<uint16_t>(item.name.size());

        // Local File Header (PK\x03\x04), method=0 (STORE), UTF-8 bit 11 set (0x0800)
        AppendLe32(archive, 0x04034B50U);
        AppendLe16(archive, 20U);
        AppendLe16(archive, 0x0800U);
        AppendLe16(archive, 0U);
        AppendLe16(archive, dosTime);
        AppendLe16(archive, dosDate);
        AppendLe32(archive, crc);
        AppendLe32(archive, sz);
        AppendLe32(archive, sz);
        AppendLe16(archive, nameLen);
        AppendLe16(archive, 0U);
        archive.insert(archive.end(), item.name.begin(), item.name.end());
        archive.insert(archive.end(), item.data.begin(), item.data.end());

        // Central Directory Header (PK\x01\x02)
        AppendLe32(centralDir, 0x02014B50U);
        AppendLe16(centralDir, 20U);
        AppendLe16(centralDir, 20U);
        AppendLe16(centralDir, 0x0800U);
        AppendLe16(centralDir, 0U);
        AppendLe16(centralDir, dosTime);
        AppendLe16(centralDir, dosDate);
        AppendLe32(centralDir, crc);
        AppendLe32(centralDir, sz);
        AppendLe32(centralDir, sz);
        AppendLe16(centralDir, nameLen);
        AppendLe16(centralDir, 0U);
        AppendLe16(centralDir, 0U);
        AppendLe16(centralDir, 0U);
        AppendLe16(centralDir, 0U);
        AppendLe32(centralDir, 0U);
        AppendLe32(centralDir, localOffset);
        centralDir.insert(centralDir.end(), item.name.begin(), item.name.end());

        res.entryNames.push_back(item.name);
        ++res.entryCount;
    }

    const uint32_t cdOffset = static_cast<uint32_t>(archive.size());
    const uint32_t cdSize = static_cast<uint32_t>(centralDir.size());
    archive.insert(archive.end(), centralDir.begin(), centralDir.end());

    // End of Central Directory (PK\x05\x06)
    AppendLe32(archive, 0x06054B50U);
    AppendLe16(archive, 0U);
    AppendLe16(archive, 0U);
    AppendLe16(archive, static_cast<uint16_t>(res.entryCount));
    AppendLe16(archive, static_cast<uint16_t>(res.entryCount));
    AppendLe32(archive, cdSize);
    AppendLe32(archive, cdOffset);
    AppendLe16(archive, 0U);

    const auto tmpPath = MakeUniqueTempPath(opts.outputZipPath);
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out)
        {
            throw std::runtime_error("cannot create diagnostics zip temp file: " + Narrow(tmpPath));
        }
        out.write(
            reinterpret_cast<const char*>(archive.data()),
            static_cast<std::streamsize>(archive.size()));
        out.flush();
        if (!out.good())
        {
            throw std::runtime_error("failed writing diagnostics zip temp file: " + Narrow(tmpPath));
        }
    }
    if (!::MoveFileExW(
            tmpPath.c_str(),
            opts.outputZipPath.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        const DWORD gle = ::GetLastError();
        ::DeleteFileW(tmpPath.c_str());
        throw std::runtime_error(
            "MoveFileExW failed committing diagnostics zip (err=" + std::to_string(gle) + ")");
    }
    res.zipBytes = archive.size();
    return res;
}
}  // namespace wsa::settings
