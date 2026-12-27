#pragma once

struct CliOptions
{
    GUID vmId{};
    std::filesystem::path apkPath;
    std::filesystem::path screenshotPath;
    std::filesystem::path h264DumpPath;
    std::filesystem::path secondScreenshotPath;
    std::filesystem::path secondH264DumpPath;
    std::string packageName;
    std::string activity;
    std::string networkUrl;
    std::string secondActivity;
    uint32_t width = 720;
    uint32_t height = 1280;
    uint32_t densityDpi = 320;
    uint32_t fps = 30;
    uint32_t secondWidth = 640;
    uint32_t secondHeight = 960;
    uint32_t secondDensityDpi = 320;
    uint32_t secondFps = 30;
    bool acceptance = false;
    bool c3Acceptance = false;
    bool staticApp = false;
    uint32_t durationSeconds = 10;
    uint32_t connectWaitSeconds = 15;
    uint32_t screenshotDelaySeconds = 0;
    bool compositionScaleTest = false;
    bool crossDpiTest = false;

    bool IsC3() const noexcept
    {
        return c3Acceptance || !secondActivity.empty();
    }
};

CliOptions ParseCliOptions(int argc, wchar_t** argv);
void PrintUsage();
std::string Narrow(std::wstring_view text);
