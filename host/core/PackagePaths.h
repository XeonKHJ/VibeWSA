#pragma once

#include <filesystem>
#include <string>

namespace wsa::pkg
{
bool IsRunningPackaged() noexcept;
std::wstring CurrentPackageFullName();
std::wstring CurrentPackageFamilyName();

// Package.Current.InstalledLocation (read-only WindowsApps package root when packaged)
std::filesystem::path PackagedInstalledLocation();

// ApplicationData.Current.LocalFolder (writable %LOCALAPPDATA%\Packages\<PFN>\LocalState when packaged)
std::filesystem::path PackagedLocalFolder();

std::filesystem::path DefaultRuntimeDir();
std::filesystem::path DefaultImageDir();
std::filesystem::path DefaultDiskDir();
std::filesystem::path DefaultLogDir();
std::filesystem::path DefaultIconCacheDir();
std::filesystem::path DefaultAddonsDir();
std::filesystem::path DefaultStateDir();

// Returns %LOCALAPPDATA%\Microsoft\WindowsApps\<exeName> (version-stable AppExecutionAlias)
// when running inside an MSIX package if the alias exists, otherwise InstalledLocation\<exeName>
// or sibling of current module.
std::filesystem::path ResolveStableExePath(
    const wchar_t* exeName, const std::filesystem::path& fallbackPath = {});
}  // namespace wsa::pkg
