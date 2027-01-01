#include "PackagePaths.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <appmodel.h>

#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Storage.h>

#include <vector>

namespace
{
std::filesystem::path GetEnvPath(const wchar_t* varName)
{
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD n = ::GetEnvironmentVariableW(varName, buf, static_cast<DWORD>(std::size(buf)));
    if (n > 0 && n < std::size(buf))
    {
        return std::filesystem::path(std::wstring(buf, n));
    }
    return {};
}

std::filesystem::path CurrentModuleDir()
{
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD n = ::GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n > 0 && n < std::size(buf))
    {
        return std::filesystem::path(std::wstring(buf, n)).parent_path();
    }
    return {};
}
}  // namespace

namespace wsa::pkg
{
bool IsRunningPackaged() noexcept
{
    UINT32 len = 0;
    const LONG rc = ::GetCurrentPackageFullName(&len, nullptr);
    return rc != APPMODEL_ERROR_NO_PACKAGE;
}

std::wstring CurrentPackageFullName()
{
    UINT32 len = 0;
    if (::GetCurrentPackageFullName(&len, nullptr) != ERROR_INSUFFICIENT_BUFFER || len == 0)
    {
        return {};
    }
    std::vector<wchar_t> buf(len, L'\0');
    if (::GetCurrentPackageFullName(&len, buf.data()) != ERROR_SUCCESS)
    {
        return {};
    }
    return std::wstring(buf.data());
}

std::wstring CurrentPackageFamilyName()
{
    UINT32 len = 0;
    if (::GetCurrentPackageFamilyName(&len, nullptr) != ERROR_INSUFFICIENT_BUFFER || len == 0)
    {
        return {};
    }
    std::vector<wchar_t> buf(len, L'\0');
    if (::GetCurrentPackageFamilyName(&len, buf.data()) != ERROR_SUCCESS)
    {
        return {};
    }
    return std::wstring(buf.data());
}

std::filesystem::path PackagedInstalledLocation()
{
    if (!IsRunningPackaged())
    {
        return {};
    }
    try
    {
        const auto installed =
            winrt::Windows::ApplicationModel::Package::Current().InstalledLocation().Path();
        if (!installed.empty())
        {
            return std::filesystem::path(installed.c_str());
        }
    }
    catch (...)
    {
    }
    UINT32 len = 0;
    if (::GetCurrentPackagePath(&len, nullptr) == ERROR_INSUFFICIENT_BUFFER && len > 0)
    {
        std::vector<wchar_t> buf(len, L'\0');
        if (::GetCurrentPackagePath(&len, buf.data()) == ERROR_SUCCESS)
        {
            return std::filesystem::path(buf.data());
        }
    }
    return CurrentModuleDir();
}

std::filesystem::path PackagedLocalFolder()
{
    if (!IsRunningPackaged())
    {
        return {};
    }
    try
    {
        const auto folder =
            winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path();
        if (!folder.empty())
        {
            return std::filesystem::path(folder.c_str());
        }
    }
    catch (...)
    {
    }
    const auto localAppData = GetEnvPath(L"LOCALAPPDATA");
    const auto pfn = CurrentPackageFamilyName();
    if (!localAppData.empty() && !pfn.empty())
    {
        return localAppData / L"Packages" / pfn / L"LocalState";
    }
    return {};
}

std::filesystem::path DefaultStateDir()
{
    if (IsRunningPackaged())
    {
        const auto lf = PackagedLocalFolder();
        if (!lf.empty())
        {
            return lf;
        }
    }
    const auto localAppData = GetEnvPath(L"LOCALAPPDATA");
    return localAppData.empty() ? std::filesystem::path(L"WsaWhp") : (localAppData / L"WsaWhp");
}

std::filesystem::path DefaultRuntimeDir()
{
    if (IsRunningPackaged())
    {
        const auto inst = PackagedInstalledLocation();
        if (!inst.empty())
        {
            return inst / L"runtime";
        }
    }
    return DefaultStateDir() / L"runtime";
}

std::filesystem::path DefaultImageDir()
{
    if (IsRunningPackaged())
    {
        const auto inst = PackagedInstalledLocation();
        if (!inst.empty())
        {
            return inst / L"images";
        }
    }
    return DefaultStateDir() / L"images" / L"c2";
}

std::filesystem::path DefaultDiskDir()
{
    if (IsRunningPackaged())
    {
        const auto lf = PackagedLocalFolder();
        if (!lf.empty())
        {
            return lf / L"disks";
        }
    }
    return {};
}

std::filesystem::path DefaultLogDir()
{
    if (IsRunningPackaged())
    {
        const auto lf = PackagedLocalFolder();
        if (!lf.empty())
        {
            return lf / L"logs";
        }
    }
    return DefaultStateDir() / L"logs" / L"daemon";
}

std::filesystem::path DefaultIconCacheDir()
{
    if (IsRunningPackaged())
    {
        const auto lf = PackagedLocalFolder();
        if (!lf.empty())
        {
            return lf / L"icons";
        }
    }
    return DefaultStateDir() / L"icons";
}

std::filesystem::path DefaultAddonsDir()
{
    if (IsRunningPackaged())
    {
        const auto lf = PackagedLocalFolder();
        if (!lf.empty())
        {
            return lf / L"addons";
        }
    }
    return DefaultStateDir() / L"addons";
}

std::filesystem::path ResolveStableExePath(
    const wchar_t* exeName, const std::filesystem::path& fallbackPath)
{
    if (IsRunningPackaged())
    {
        const auto localAppData = GetEnvPath(L"LOCALAPPDATA");
        if (!localAppData.empty())
        {
            const auto aliasPath = localAppData / L"Microsoft" / L"WindowsApps" / exeName;
            // AppExecutionAlias files are IO_REPARSE_TAG_APPEXECLINK reparse points where
            // std::filesystem::exists() fails with ERROR_CANT_ACCESS_FILE; GetFileAttributesW succeeds.
            const DWORD attrs = ::GetFileAttributesW(aliasPath.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0)
            {
                return aliasPath;
            }
        }
        const auto inst = PackagedInstalledLocation();
        if (!inst.empty())
        {
            const auto instExe = inst / exeName;
            std::error_code ec;
            if (std::filesystem::is_regular_file(instExe, ec))
            {
                return instExe;
            }
        }
    }
    if (!fallbackPath.empty())
    {
        std::error_code ec;
        if (std::filesystem::is_regular_file(fallbackPath, ec))
        {
            return fallbackPath;
        }
    }
    const auto selfDir = CurrentModuleDir();
    if (!selfDir.empty())
    {
        const auto sibling = selfDir / exeName;
        std::error_code ec;
        if (std::filesystem::is_regular_file(sibling, ec))
        {
            return sibling;
        }
    }
    return fallbackPath.empty() ? std::filesystem::path(exeName) : fallbackPath;
}
}  // namespace wsa::pkg
