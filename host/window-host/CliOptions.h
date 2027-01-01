#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>

struct CliOptions
{
    std::wstring controlPipePath;
    std::wstring displayCtrlPipePath;
    std::wstring zeroCopyPipePath;
    std::wstring daemonPipePath;
    std::wstring uiPipePath;
    bool launcherMode = false;
    bool settingsMode = false;
    std::string settingsTab = "addons";
    bool packagedEntryMode = false;
    bool simulateWhpMissing = false;
    std::filesystem::path whpGuideScreenshotPath;
    uint32_t autoCloseMs = 0;
    std::filesystem::path activateApkPath;
    std::string activateToastUri;
    std::filesystem::path apkPath;
    std::filesystem::path screenshotPath;
    std::filesystem::path secondScreenshotPath;
    std::string packageName;
    std::string activity;
    std::string networkUrl;
    std::string secondActivity;
    std::map<std::string, std::string> stringExtras;
    uint32_t width = 720;
    uint32_t height = 1080;
    uint32_t densityDpi = 320;
    uint32_t fps = 60;
    bool autoDensity = false;
    bool autoFps = false;
    uint32_t secondWidth = 640;
    uint32_t secondHeight = 960;
    uint32_t secondDensityDpi = 320;
    uint32_t secondFps = 60;
    bool acceptance = false;
    bool c3Acceptance = false;
    bool f1Acceptance = false;
    bool f4Acceptance = false;
    bool staticApp = false;
    bool skipInstall = false;
    uint32_t durationSeconds = 10;
    uint32_t connectWaitSeconds = 120;
    uint32_t screenshotDelaySeconds = 0;
    uint32_t stressCycles = 0;
    bool compositionScaleTest = false;
    bool crossDpiTest = false;

    bool IsMultiWindow() const noexcept
    {
        return c3Acceptance || f4Acceptance || !secondActivity.empty() || stressCycles > 0;
    }

    bool IsAutomated() const noexcept
    {
        return acceptance || c3Acceptance || f1Acceptance || f4Acceptance || stressCycles > 0;
    }

    bool IsDaemonAttached() const noexcept
    {
        return !daemonPipePath.empty();
    }
};

CliOptions ParseCliOptions(int argc, wchar_t** argv);
void PrintUsage();
