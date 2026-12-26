#include "pch.h"
#include "CliOptions.h"

namespace
{
std::wstring_view ConsumeValue(int& index, int argc, wchar_t** argv, std::wstring_view option)
{
    if (index + 1 >= argc)
    {
        throw std::invalid_argument("missing value for " + Narrow(option));
    }
    return argv[++index];
}

uint32_t ParseUInt(std::wstring_view option, std::wstring_view text, uint32_t minimum)
{
    if (text.empty())
    {
        throw std::invalid_argument("invalid " + Narrow(option));
    }
    uint64_t value = 0;
    for (const auto ch : text)
    {
        if (ch < L'0' || ch > L'9')
        {
            throw std::invalid_argument("invalid " + Narrow(option));
        }
        value = value * 10 + static_cast<uint32_t>(ch - L'0');
        if (value > UINT32_MAX)
        {
            throw std::out_of_range(Narrow(option) + " is too large");
        }
    }
    if (value < minimum)
    {
        throw std::out_of_range(Narrow(option) + " is below the supported minimum");
    }
    return static_cast<uint32_t>(value);
}
}

std::string Narrow(std::wstring_view text)
{
    if (text.empty())
    {
        return {};
    }
    const int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), count, nullptr, nullptr);
    return result;
}

CliOptions ParseCliOptions(int argc, wchar_t** argv)
{
    CliOptions result;
    bool haveVm = false;
    bool haveApk = false;
    bool havePackage = false;
    for (int index = 1; index < argc; ++index)
    {
        const std::wstring_view option = argv[index];
        if (option == L"--vm-id")
        {
            const auto value = ConsumeValue(index, argc, argv, option);
            std::wstring guidText(value);
            if (guidText.front() != L'{')
            {
                guidText.insert(guidText.begin(), L'{');
                guidText.push_back(L'}');
            }
            if (FAILED(IIDFromString(guidText.c_str(), &result.vmId)))
            {
                throw std::invalid_argument("--vm-id must be a GUID");
            }
            haveVm = true;
        }
        else if (option == L"--apk")
        {
            result.apkPath = ConsumeValue(index, argc, argv, option);
            haveApk = true;
        }
        else if (option == L"--screenshot")
        {
            result.screenshotPath = ConsumeValue(index, argc, argv, option);
        }
        else if (option == L"--h264-dump")
        {
            result.h264DumpPath = ConsumeValue(index, argc, argv, option);
        }
        else if (option == L"--package")
        {
            result.packageName = Narrow(ConsumeValue(index, argc, argv, option));
            havePackage = true;
        }
        else if (option == L"--activity")
        {
            result.activity = Narrow(ConsumeValue(index, argc, argv, option));
        }
        else if (option == L"--width")
        {
            result.width = ParseUInt(option, ConsumeValue(index, argc, argv, option), 1);
        }
        else if (option == L"--height")
        {
            result.height = ParseUInt(option, ConsumeValue(index, argc, argv, option), 1);
        }
        else if (option == L"--density")
        {
            result.densityDpi = ParseUInt(option, ConsumeValue(index, argc, argv, option), 72);
        }
        else if (option == L"--fps")
        {
            result.fps = ParseUInt(option, ConsumeValue(index, argc, argv, option), 1);
        }
        else if (option == L"--acceptance")
        {
            result.acceptance = true;
        }
        else if (option == L"--duration-seconds")
        {
            result.durationSeconds = ParseUInt(option, ConsumeValue(index, argc, argv, option), 1);
        }
        else if (option == L"--connect-wait-seconds")
        {
            result.connectWaitSeconds = ParseUInt(option, ConsumeValue(index, argc, argv, option), 1);
        }
        else if (option == L"--help" || option == L"-h")
        {
            PrintUsage();
            throw std::runtime_error("help");
        }
        else
        {
            throw std::invalid_argument("unknown argument " + Narrow(option));
        }
    }
    if (!haveVm || !haveApk || !havePackage)
    {
        throw std::invalid_argument("--vm-id, --apk and --package are required");
    }
    if (!std::filesystem::is_regular_file(result.apkPath))
    {
        throw std::invalid_argument("--apk does not name a regular file");
    }
    if (result.packageName.empty())
    {
        throw std::invalid_argument("--package cannot be empty");
    }
    if (result.screenshotPath.empty() && result.acceptance)
    {
        throw std::invalid_argument("--screenshot is required in acceptance mode");
    }
    return result;
}

void PrintUsage()
{
    std::cout <<
        "usage: wsa-c2-window --vm-id GUID --apk PATH --package NAME [options]\n"
        "  --activity NAME          optional Android activity\n"
        "  --width N                guest pixels (default 720)\n"
        "  --height N               guest pixels (default 1280)\n"
        "  --density N              density DPI (default 320)\n"
        "  --fps N                  guest H.264 frame rate (default 30)\n"
        "  --acceptance             run focus/click/text/frame/close acceptance\n"
        "  --screenshot PATH        save one decoded/presented D3D11 frame as PNG\n"
        "  --h264-dump PATH         append received Annex-B H.264 frames for diagnosis\n"
        "  --duration-seconds N     acceptance observation duration (default 10)\n"
        "  --connect-wait-seconds N total initial connection wait (default 15)\n";
}
