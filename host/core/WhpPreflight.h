#pragma once

#include <cstdint>
#include <string>

namespace wsa::whp
{
struct PreflightResult
{
    bool hypervisorPresent = false;
    bool dllLoaded = false;
    bool simulatedMissing = false;
    uint32_t hresult = 0;
    std::string detail;
    std::wstring enablePowerShellCommand;
    std::wstring optionalFeaturesCommand;
};

// Queries WinHvPlatform.dll!WHvGetCapability(WHvCapabilityCodeHypervisorPresent).
// When forceSimulateMissing is true (or env WSA_SIMULATE_WHP_MISSING=1 is set), returns
// hypervisorPresent=false with simulatedMissing=true so automated tests and reviewers can
// verify the WHP-missing guidance UI and CLI preflight path without disabling host Hyper-V.
PreflightResult CheckHypervisorPlatform(bool forceSimulateMissing = false) noexcept;

// Launches OptionalFeatures.exe (Windows Turn Windows features on or off dialog).
bool OpenWindowsOptionalFeaturesDialog() noexcept;
}  // namespace wsa::whp
