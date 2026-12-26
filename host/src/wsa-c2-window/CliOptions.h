#pragma once

struct CliOptions
{
    GUID vmId{};
    std::filesystem::path apkPath;
    std::filesystem::path screenshotPath;
    std::filesystem::path h264DumpPath;
    std::string packageName;
    std::string activity;
    uint32_t width = 720;
    uint32_t height = 1280;
    uint32_t densityDpi = 320;
    uint32_t fps = 30;
    bool acceptance = false;
    uint32_t durationSeconds = 10;
    uint32_t connectWaitSeconds = 15;
};

CliOptions ParseCliOptions(int argc, wchar_t** argv);
void PrintUsage();
std::string Narrow(std::wstring_view text);
