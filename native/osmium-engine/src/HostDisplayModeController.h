#pragma once

#include "OsmiumCommon.h"
#include <functional>
#include <mutex>
#include <string>

namespace osmium
{
    enum class HostDisplayMatchStatus
    {
        Unchanged = 0,
        AppliedPhysical = 1,
        AppliedVirtual = 2,
        Restored = 3,
        VddUnavailable = 4,
        Failed = 5
    };

    struct HostDisplayMatchResult
    {
        HostDisplayMatchStatus status = HostDisplayMatchStatus::Unchanged;
        bool topologyOrModeChanged = false;
        int32_t displayIndex = 0;
        std::wstring targetDeviceName;
        int32_t appliedWidth = 0;
        int32_t appliedHeight = 0;
    };

    /// Matches the host display resolution to the controller's viewport resolution.
    /// Priority:
    /// 1) Native physical display mode switch via EnumDisplaySettingsExW / ChangeDisplaySettingsExW.
    /// 2) Virtual display via VirtualDisplayManager (OsmiumVdd) when physical monitor lacks the mode.
    /// 3) Always records original display settings and restores them on switch-back, disconnect, or exit.
    class HostDisplayModeController
    {
    public:
        HostDisplayModeController() = default;
        ~HostDisplayModeController();

        HostDisplayModeController(const HostDisplayModeController&) = delete;
        HostDisplayModeController& operator=(const HostDisplayModeController&) = delete;

        bool IsActive() const;
        bool IsUsingVirtualDisplay() const;
        int32_t GetBaseDisplayIndex() const;
        std::wstring GetCaptureTargetDeviceName() const;
        int32_t GetEffectiveDisplayIndex(int32_t fallbackIndex) const;

        /// Applies or updates client-resolution matching for the given base physical display.
        /// [beforeTopologyChange] is invoked before unplugging a virtual display so DXGI capture can
        /// release its output handle cleanly.
        HostDisplayMatchResult Apply(
            int32_t requestedDisplayIndex,
            const std::wstring& currentCaptureDeviceName,
            int32_t targetWidth,
            int32_t targetHeight,
            int32_t targetRefreshHz,
            const std::function<void()>& beforeTopologyChange);

        /// Restores original physical resolution and/or unplugs any virtual display created for matching.
        HostDisplayMatchResult Restore(const std::function<void()>& beforeTopologyChange);

        /// Process-wide safety restore invoked on Osmium_Shutdown().
        static void RestoreAllActive();

    private:
        enum class ActiveMode
        {
            None = 0,
            Physical = 1,
            Virtual = 2
        };

        static bool ResolvePhysicalGdiDeviceName(int32_t displayIndex, std::wstring& outGdiName);
        static bool FindBestNativeMode(
            const std::wstring& gdiDeviceName,
            int32_t targetWidth,
            int32_t targetHeight,
            int32_t preferredHz,
            DEVMODEW& outBestMode);
        static bool ApplyPhysicalDevMode(const std::wstring& gdiDeviceName, const DEVMODEW& mode);
        static void RegisterGlobalOriginalMode(const std::wstring& gdiDeviceName, const DEVMODEW& origMode);
        static void UnregisterGlobalOriginalMode(const std::wstring& gdiDeviceName);

        bool RestorePhysicalLocked();
        bool UnplugVirtualLocked(const std::function<void()>& beforeTopologyChange);

        mutable std::mutex m_Mutex;
        ActiveMode m_Mode = ActiveMode::None;

        int32_t m_OriginalDisplayIndex = 0;
        std::wstring m_OriginalGdiDeviceName;
        DEVMODEW m_OriginalDevMode{};
        bool m_HasOriginalDevMode = false;

        bool m_HasVirtualSlot = false;
        uint32_t m_VirtualSlotId = 0;
        int32_t m_VirtualDisplayIndex = 0;
        std::wstring m_VirtualDeviceName;

        int32_t m_AppliedWidth = 0;
        int32_t m_AppliedHeight = 0;
    };
}
