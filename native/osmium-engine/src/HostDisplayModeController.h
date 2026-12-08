#pragma once

#include "OsmiumCommon.h"
#include "OsmiumProtocol.h"
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace osmium
{
    enum class HostDisplayMatchStatus
    {
        Unchanged = 0,
        AppliedPhysical = 1,
        AppliedVirtual = 2,
        AppliedScaleOnly = 3,
        Restored = 4,
        VddUnavailable = 5,
        Failed = 6
    };

    struct HostDisplayMatchResult
    {
        HostDisplayMatchStatus status = HostDisplayMatchStatus::Unchanged;
        bool topologyOrModeChanged = false;
        int32_t displayIndex = 0;
        std::wstring targetDeviceName;
        int32_t appliedWidth = 0;
        int32_t appliedHeight = 0;
        int32_t appliedScalePercent = 0;
    };

    /// Controls Windows host display resolution, exclusive virtual display fallback,
    /// and Windows DPI scaling synchronized with System Display Settings.
    ///
    /// Modes:
    /// - FollowHost (0): Keep/restore host's original topology & resolution; optional DPI scale.
    /// - FollowClient (1): Match controller's full-screen resolution:
    ///     1) If physical monitor natively supports it -> switch physical monitor directly.
    ///     2) Otherwise -> plug OsmiumVdd virtual display and switch Windows CCD topology to
    ///        VIRTUAL DISPLAY ONLY (deactivating physical displays so all windows/taskbar move
    ///        onto the virtual display instead of creating an empty extended screen).
    /// - Custom (2): Switch physical monitor to a specific native host resolution.
    ///
    /// Original topology, DEVMODE, and DPI scaling are always snapshotted and restored on
    /// switch-back to FollowHost, session disconnect, or Osmium_Shutdown().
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
        int32_t GetActiveModeId() const;
        std::wstring GetCaptureTargetDeviceName() const;
        int32_t GetEffectiveDisplayIndex(int32_t fallbackIndex) const;

        /// Returns deduplicated native resolutions (WxH, sorted descending) of the base physical
        /// monitor. Remains valid even while exclusive virtual display mode is active.
        std::vector<std::pair<int32_t, int32_t>> GetSupportedResolutions(
            int32_t displayIndex,
            const std::wstring& currentCaptureDeviceName) const;

        /// Returns current Windows DPI scale percentage (e.g. 100, 125, 150, 200) of active display.
        int32_t GetActiveDpiScalePercent(
            int32_t displayIndex,
            const std::wstring& currentCaptureDeviceName) const;

        /// Applies the requested display resolution mode and optional Windows DPI scale percent.
        /// [scalePercent] == 0 keeps/restores the host's original DPI scale.
        /// [beforeTopologyChange] is invoked before topology changes / virtual display unplug
        /// so DXGI Desktop Duplication can cleanly release its output handle.
        HostDisplayMatchResult Apply(
            int32_t requestedDisplayIndex,
            const std::wstring& currentCaptureDeviceName,
            proto::DisplayResolutionMode mode,
            int32_t targetWidth,
            int32_t targetHeight,
            int32_t targetRefreshHz,
            int32_t scalePercent,
            const std::function<void()>& beforeTopologyChange);

        /// Restores original physical topology, resolution, and DPI scaling, and unplugs any
        /// virtual display created for client resolution matching.
        HostDisplayMatchResult Restore(const std::function<void()>& beforeTopologyChange);

        /// Process-wide safety restore invoked on Osmium_Shutdown().
        static void RestoreAllActive();

    private:
        enum class ActiveBackend
        {
            None = 0,
            Physical = 1,
            Virtual = 2
        };

        struct SavedDpiEntry
        {
            std::wstring gdiDeviceName;
            int32_t scalePercent = 0;
        };

        static bool ResolvePhysicalGdiDeviceName(int32_t displayIndex, std::wstring& outGdiName);
        static int32_t FindDxgiDisplayIndexByDeviceName(const std::wstring& gdiDeviceName);
        static std::vector<std::pair<int32_t, int32_t>> EnumerateNativeResolutionsForDevice(
            const std::wstring& gdiDeviceName);
        static bool FindBestNativeMode(
            const std::wstring& gdiDeviceName,
            int32_t targetWidth,
            int32_t targetHeight,
            int32_t preferredHz,
            DEVMODEW& outBestMode);
        static bool ApplyPhysicalDevMode(const std::wstring& gdiDeviceName, const DEVMODEW& mode);
        static bool QueryDpiScalePercent(const std::wstring& gdiDeviceName, int32_t& outScalePercent);
        static bool SetDpiScalePercent(const std::wstring& gdiDeviceName, int32_t targetScalePercent, int32_t* outAppliedPercent = nullptr);
        static void WaitAndRestoreDpiEntries(const std::vector<std::pair<std::wstring, int32_t>>& entries);

        void CaptureOriginalStateOnceLocked(
            int32_t requestedDisplayIndex,
            const std::wstring& currentCaptureDeviceName);
        bool SwitchToExclusiveVirtualTopologyLocked(
            const std::wstring& vddDeviceName,
            int32_t targetWidth,
            int32_t targetHeight,
            int32_t targetRefreshHz);
        bool RestoreSavedTopologyLocked();
        bool RestorePhysicalDevModeLocked();
        void RestoreSavedDpiScalesLocked();
        bool UnplugVirtualAndRestoreTopologyLocked(const std::function<void()>& beforeTopologyChange);

        mutable std::mutex m_Mutex;
        ActiveBackend m_Backend = ActiveBackend::None;
        proto::DisplayResolutionMode m_RequestedMode = proto::DisplayResolutionMode::FollowHost;

        bool m_HasOriginalSnapshot = false;
        int32_t m_OriginalDisplayIndex = 0;
        std::wstring m_OriginalGdiDeviceName;
        DEVMODEW m_OriginalDevMode{};
        bool m_PhysicalDevModeModified = false;
        std::vector<std::pair<int32_t, int32_t>> m_CachedNativeResolutions;

        std::vector<DISPLAYCONFIG_PATH_INFO> m_SavedPaths;
        std::vector<DISPLAYCONFIG_MODE_INFO> m_SavedModes;
        std::vector<SavedDpiEntry> m_SavedDpiScales;
        bool m_TopologyModified = false;
        bool m_DpiModified = false;

        bool m_HasVirtualSlot = false;
        uint32_t m_VirtualSlotId = 0;
        int32_t m_VirtualDisplayIndex = 0;
        std::wstring m_VirtualDeviceName;

        int32_t m_AppliedWidth = 0;
        int32_t m_AppliedHeight = 0;
        int32_t m_AppliedRefreshHz = 0;
        int32_t m_AppliedScalePercent = 0;
    };
}
