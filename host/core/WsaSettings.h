#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace wsa::settings
{
struct WsaSettings
{
    uint32_t cpus = 4;
    uint32_t memMb = 4096;
    uint32_t idleReclaimSeconds = 60;
    uint32_t minGuestHeadroomMb = 1280;
    std::string windowMode = "tablet";
    std::string sharedDir;  // Empty = default %USERPROFILE%\Downloads\WSA
};

bool ValidateSettings(const WsaSettings& cfg, std::string& errorOut);
WsaSettings LoadSettings(const std::filesystem::path& path);
void SaveSettings(const std::filesystem::path& path, const WsaSettings& cfg);

struct DiagnosticsExportOptions
{
    std::filesystem::path outputZipPath;
    std::filesystem::path logDir;
    std::vector<std::pair<std::string, std::string>> inlineJsonEntries;
    size_t maxLogFileTailBytes = 512 * 1024;
    size_t maxLogFiles = 32;
};

struct DiagnosticsExportResult
{
    std::filesystem::path zipPath;
    uint64_t zipBytes = 0;
    uint32_t entryCount = 0;
    std::vector<std::string> entryNames;
};

// Pure-Windows zero-dependency ZIP archive writer for sanitized WSA diagnostic logs & telemetry.
DiagnosticsExportResult ExportDiagnosticsZip(const DiagnosticsExportOptions& opts);
}  // namespace wsa::settings
