#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace wsa::addon
{

struct AddonRecord
{
    std::string id;              // "arm64" (H2) or "gms" (H3)
    bool installed{false};
    bool enabled{false};
    std::string version;         // e.g. "android-37.2 / berberis 16.0.0"
    std::string sourceSdk;       // e.g. "37"
    std::string sourceUrl;       // official Google URL or local path label
    std::string imagePath;       // e.g. "...\addons\arm64-addon.img"
    std::string imageSha256;     // lowercase SHA-256 of the EROFS image
    std::string bundleSha256;    // deterministic SHA-256 of extracted payload files
    uint64_t imageSizeBytes{0};
    uint32_t fileCount{0};
    uint32_t symlinkCount{0};
    uint32_t nativeBridgeVersion{0};
    std::string installedUtc;
};

struct AddonProgress
{
    std::string addonId;
    std::string stage;           // "catalog", "downloading", "extracting", "verifying", "building", "done", "error"
    uint64_t bytesDone{0};
    uint64_t bytesTotal{0};
    double percent{0.0};
    std::string detail;
};

struct OfficialCatalogEntry
{
    std::string packagePath;     // e.g. "system-images;android-37.2;google_apis_playstore;x86_64"
    std::string downloadUrl;     // full https://dl.google.com/... URL
    uint64_t sizeBytes{0};
    std::string sha1Hex;
    std::string apiLevel;        // "37.2" or "37"
};

struct InstallOptions
{
    bool acceptLicense{false};
    bool enableAfterInstall{true};
    bool allowSdkMismatch{false};
    std::string expectedSdk{"37"};
    std::filesystem::path localSourcePath;  // optional local .zip / system.img / staging dir
    std::filesystem::path downloadCacheDir; // optional cache dir for downloaded official zip
    std::function<void(const AddonProgress&)> onProgress;
    // Invoked ONLY after source download, verification, and staged EROFS image creation all succeed,
    // immediately before atomically committing the addon image into addonsDir (allows caller to stop
    // a running daemon safely without ever killing the VM on invalid arguments or corrupt inputs).
    std::function<void()> beforeFinalize;
};

struct ActiveAddonSelection
{
    bool hasActiveAddon{false};
    std::filesystem::path activeImagePath;
    std::vector<std::string> activeIds;
    std::string activeImageSha256;
};

// Pure-Windows (ZERO WSL runtime dependency) optional read-only addon manager.
// Stores persistent addon EROFS images and registry under `addonsDir` (e.g. LocalState\addons\
// when packaged in MSIX so installed addons survive MSIX upgrades intact).
class AddonManager
{
public:
    explicit AddonManager(std::filesystem::path addonsDir);

    const std::filesystem::path& AddonsDir() const noexcept { return m_addonsDir; }
    std::filesystem::path RegistryPath() const { return m_addonsDir / L"addons.json"; }
    std::filesystem::path ProgressPath() const { return m_addonsDir / L"progress.json"; }

    // Queries official Google Android SDK XML catalog via WinHTTP (automatically reusing Windows host proxy).
    static OfficialCatalogEntry QueryOfficialAndroid17Catalog(
        const std::string& preferredApiPrefix = "android-37");

    // Loads current installed/enabled state from `addons.json`.
    std::vector<AddonRecord> ListAddons() const;
    AddonRecord GetAddon(const std::string& id) const;

    // One-time pre-seeding of bundled read-only addons packaged alongside MSIX (e.g. built-in
    // arm64-addon.img in InstalledLocation\addons\). Runs ONLY when local `addons.json` does not
    // yet exist, so explicit user disable/uninstall choices are always preserved across restarts.
    bool SeedBundledAddonsIfNeeded(const std::filesystem::path& bundledAddonsDir);

    // Resolves the read-only EROFS image to attach as VirtIO PCI 00:03.0 (rebuilding merged
    // `active-addons.img` automatically when multiple addons are enabled, or returning the single
    // `<id>-addon.img` directly when exactly one addon is enabled).
    ActiveAddonSelection ResolveActiveAddonImage() const;

    // Installs `arm64` (H2) from official Google SDK online repository (requires `acceptLicense=true`)
    // or from a local `.zip` / `system.img` / staging directory. Verifies ELF64 architecture,
    // `NativeBridgeItf` version, SDK match, and builds deterministic read-only EROFS `arm64-addon.img`
    // with `security.selinux` xattrs and `/addon.prop`.
    AddonRecord InstallArm64Addon(const InstallOptions& opts);

    // Installs minimal Pico/Core `gms` (H3: Google Play Store + GmsCore + GSF + minimal permissions/
    // sysconfig, excluding Velvet/Wellbeing/AndroidAuto/SetupWizard/bloatware) from official Google
    // Android SDK `google_apis_playstore` online repository (requires `acceptLicense=true`) or a local
    // `.zip` / `system.img` / `product.img` / staging directory into `gms-addon.img`.
    AddonRecord InstallGmsAddon(const InstallOptions& opts);

    // Enables or disables an already-installed addon and updates active addon selection.
    AddonRecord SetAddonEnabled(const std::string& id, bool enabled);

    // Uninstalls an addon, removing its EROFS image, metadata, and rebuilding/deleting active image.
    void UninstallAddon(const std::string& id);

    // Reads last written progress snapshot (for WinUI 3 Settings Center / CLI polling).
    std::string ReadProgressJson() const;

private:
    void SaveRegistry(const std::vector<AddonRecord>& records) const;
    void WriteProgress(const AddonProgress& prog) const;
    ActiveAddonSelection RebuildActiveSelectionUnlocked(const std::vector<AddonRecord>& records) const;

    std::filesystem::path m_addonsDir;
};

}  // namespace wsa::addon
