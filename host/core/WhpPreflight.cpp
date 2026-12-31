#include "WhpPreflight.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include <sstream>

namespace
{
// WinHvPlatform ABI: WHV_CAPABILITY_CODE::WHvCapabilityCodeHypervisorPresent == 0x00000000
using FnWHvGetCapability = HRESULT(WINAPI*)(
    UINT32 CapabilityCode,
    VOID* CapabilityBuffer,
    UINT32 CapabilityBufferSizeInBytes,
    UINT32* WrittenSizeInBytes);

bool IsEnvSimulateMissing() noexcept
{
    wchar_t buf[32]{};
    const DWORD n =
        ::GetEnvironmentVariableW(L"WSA_SIMULATE_WHP_MISSING", buf, static_cast<DWORD>(std::size(buf)));
    return (n > 0 && n < std::size(buf)) && (buf[0] == L'1' || buf[0] == L't' || buf[0] == L'T');
}
}  // namespace

namespace wsa::whp
{
PreflightResult CheckHypervisorPlatform(bool forceSimulateMissing) noexcept
{
    PreflightResult res;
    res.enablePowerShellCommand =
        L"Enable-WindowsOptionalFeature -Online -FeatureName HypervisorPlatform -All";
    res.optionalFeaturesCommand = L"OptionalFeatures.exe";

    if (forceSimulateMissing || IsEnvSimulateMissing())
    {
        res.hypervisorPresent = false;
        res.dllLoaded = true;
        res.simulatedMissing = true;
        res.hresult = 0xC0350004u; // WHV_E_HYPERVISOR_NOT_FOUND
        res.detail =
            "Simulated missing Windows Hypervisor Platform (HypervisorPlatform=Disabled)";
        return res;
    }

    HMODULE hWhv = ::LoadLibraryExW(L"WinHvPlatform.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!hWhv)
    {
        const DWORD err = ::GetLastError();
        res.dllLoaded = false;
        res.hresult = static_cast<uint32_t>(HRESULT_FROM_WIN32(err));
        std::ostringstream oss;
        oss << "WinHvPlatform.dll could not be loaded (Win32 err=" << err
            << "). Enable Windows Hypervisor Platform (HypervisorPlatform) and restart Windows.";
        res.detail = oss.str();
        return res;
    }

    res.dllLoaded = true;
    const auto fn =
        reinterpret_cast<FnWHvGetCapability>(::GetProcAddress(hWhv, "WHvGetCapability"));
    if (!fn)
    {
        ::FreeLibrary(hWhv);
        res.hresult = static_cast<uint32_t>(E_NOINTERFACE);
        res.detail = "WinHvPlatform.dll is missing WHvGetCapability export.";
        return res;
    }

    // WHV_CAPABILITY union for HypervisorPresent is BOOL (4 bytes, padded up to 64 bytes safely)
    alignas(8) uint8_t capBuf[64]{};
    UINT32 written = 0;
    const HRESULT hr = fn(0u /* WHvCapabilityCodeHypervisorPresent */, capBuf, sizeof(capBuf), &written);
    ::FreeLibrary(hWhv);
    res.hresult = static_cast<uint32_t>(hr);

    if (FAILED(hr))
    {
        std::ostringstream oss;
        oss << "WHvGetCapability(HypervisorPresent) failed with hr=0x" << std::hex
            << static_cast<uint32_t>(hr)
            << ". Enable Windows Hypervisor Platform (HypervisorPlatform) and restart Windows.";
        res.detail = oss.str();
        return res;
    }

    BOOL present = FALSE;
    if (written >= sizeof(BOOL))
    {
        present = *reinterpret_cast<const BOOL*>(capBuf);
    }
    res.hypervisorPresent = (present != FALSE);
    if (res.hypervisorPresent)
    {
        res.detail = "Windows Hypervisor Platform (WinHvPlatform.dll) is active (HypervisorPresent=1).";
    }
    else
    {
        res.detail =
            "WHvGetCapability reported HypervisorPresent=0. Enable 'Windows Hypervisor Platform' "
            "(HypervisorPlatform) and virtualization in BIOS/UEFI, then restart Windows.";
    }
    return res;
}

bool OpenWindowsOptionalFeaturesDialog() noexcept
{
    wchar_t sysDir[MAX_PATH]{};
    const UINT n = ::GetSystemDirectoryW(sysDir, static_cast<UINT>(std::size(sysDir)));
    std::wstring exePath =
        (n > 0 && n < std::size(sysDir))
            ? (std::wstring(sysDir, n) + L"\\OptionalFeatures.exe")
            : L"OptionalFeatures.exe";
    HINSTANCE hInst = ::ShellExecuteW(nullptr, L"open", exePath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(hInst) > 32;
}
}  // namespace wsa::whp
