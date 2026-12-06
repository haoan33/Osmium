#include "HostDisplayModeController.h"
#include "DriverSetupHelper.h"
#include "VirtualDisplayManager.h"

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>

using Microsoft::WRL::ComPtr;

namespace osmium
{
    namespace
    {
        struct GlobalSavedDisplayMode
        {
            DEVMODEW devMode{};
            int refCount = 0;
        };

        std::mutex g_SavedModesMutex;
        std::map<std::wstring, GlobalSavedDisplayMode> g_SavedModes;

        std::wstring Utf8ToWide(const char* utf8)
        {
            if (!utf8 || utf8[0] == '\0') return L"";
            int len = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
            if (len <= 1) return L"";
            std::wstring out(static_cast<size_t>(len - 1), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out.data(), len);
            return out;
        }

        bool QueryCurrentDevMode(const std::wstring& gdiDeviceName, DEVMODEW& outMode)
        {
            if (gdiDeviceName.empty()) return false;
            std::memset(&outMode, 0, sizeof(outMode));
            outMode.dmSize = sizeof(outMode);
            return EnumDisplaySettingsExW(gdiDeviceName.c_str(), ENUM_CURRENT_SETTINGS, &outMode, 0) != FALSE &&
                   outMode.dmPelsWidth > 0 && outMode.dmPelsHeight > 0;
        }

        bool WaitForPhysicalDimensions(const std::wstring& gdiDeviceName, int32_t expectedW, int32_t expectedH)
        {
            const uint64_t deadline = NowMillis() + 900ULL;
            while (NowMillis() < deadline)
            {
                DEVMODEW cur{};
                if (QueryCurrentDevMode(gdiDeviceName, cur) &&
                    static_cast<int32_t>(cur.dmPelsWidth) == expectedW &&
                    static_cast<int32_t>(cur.dmPelsHeight) == expectedH)
                {
                    return true;
                }
                Sleep(40);
            }
            return false;
        }
    }

    HostDisplayModeController::~HostDisplayModeController()
    {
        Restore(nullptr);
    }

    bool HostDisplayModeController::IsActive() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Mode != ActiveMode::None;
    }

    bool HostDisplayModeController::IsUsingVirtualDisplay() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Mode == ActiveMode::Virtual && m_HasVirtualSlot;
    }

    int32_t HostDisplayModeController::GetBaseDisplayIndex() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_OriginalDisplayIndex;
    }

    std::wstring HostDisplayModeController::GetCaptureTargetDeviceName() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Mode == ActiveMode::Virtual && !m_VirtualDeviceName.empty())
        {
            return m_VirtualDeviceName;
        }
        if (m_Mode == ActiveMode::Physical && !m_OriginalGdiDeviceName.empty())
        {
            return m_OriginalGdiDeviceName;
        }
        return L"";
    }

    int32_t HostDisplayModeController::GetEffectiveDisplayIndex(int32_t fallbackIndex) const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Mode == ActiveMode::Virtual && m_HasVirtualSlot)
        {
            return m_VirtualDisplayIndex;
        }
        if (m_Mode == ActiveMode::Physical)
        {
            return m_OriginalDisplayIndex;
        }
        return fallbackIndex;
    }

    bool HostDisplayModeController::ResolvePhysicalGdiDeviceName(int32_t displayIndex, std::wstring& outGdiName)
    {
        outGdiName.clear();
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

        ComPtr<IDXGIFactory1> factory;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && factory)
        {
            int curIndex = 0;
            std::wstring firstAttached;
            for (UINT a = 0;; ++a)
            {
                ComPtr<IDXGIAdapter1> adapter;
                if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;

                for (UINT o = 0;; ++o)
                {
                    ComPtr<IDXGIOutput> output;
                    if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;

                    DXGI_OUTPUT_DESC desc{};
                    if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) continue;

                    if (firstAttached.empty()) firstAttached = desc.DeviceName;
                    const bool isPrimary =
                        (desc.DesktopCoordinates.left == 0 && desc.DesktopCoordinates.top == 0);
                    if (curIndex == displayIndex || (displayIndex < 0 && isPrimary))
                    {
                        outGdiName = desc.DeviceName;
                        return !outGdiName.empty();
                    }
                    ++curIndex;
                }
            }
            if (!firstAttached.empty())
            {
                outGdiName = firstAttached;
                return true;
            }
        }

        DISPLAY_DEVICEW dd{};
        dd.cb = sizeof(dd);
        for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i)
        {
            if ((dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0 &&
                (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0)
            {
                outGdiName = dd.DeviceName;
                return !outGdiName.empty();
            }
        }
        return false;
    }

    bool HostDisplayModeController::FindBestNativeMode(
        const std::wstring& gdiDeviceName,
        int32_t targetWidth,
        int32_t targetHeight,
        int32_t preferredHz,
        DEVMODEW& outBestMode)
    {
        if (gdiDeviceName.empty() || targetWidth <= 0 || targetHeight <= 0) return false;

        DEVMODEW cur{};
        const bool hasCur = QueryCurrentDevMode(gdiDeviceName, cur);
        const DWORD curOrientation = hasCur ? cur.dmDisplayOrientation : DMDO_DEFAULT;
        const int32_t idealHz = std::clamp(
            preferredHz > 0 ? preferredHz : (hasCur && cur.dmDisplayFrequency >= 30 ? static_cast<int32_t>(cur.dmDisplayFrequency) : 60),
            30, 240);

        bool found = false;
        int bestScore = -1;
        DEVMODEW best{};

        DEVMODEW dm{};
        for (DWORD modeNum = 0;; ++modeNum)
        {
            std::memset(&dm, 0, sizeof(dm));
            dm.dmSize = sizeof(dm);
            if (!EnumDisplaySettingsExW(gdiDeviceName.c_str(), modeNum, &dm, 0))
            {
                break;
            }

            if (static_cast<int32_t>(dm.dmPelsWidth) != targetWidth ||
                static_cast<int32_t>(dm.dmPelsHeight) != targetHeight)
            {
                continue;
            }

            if ((dm.dmFields & DM_DISPLAYFLAGS) != 0 && (dm.dmDisplayFlags & DM_INTERLACED) != 0)
            {
                continue;
            }

            int score = 0;
            if (dm.dmBitsPerPel >= 32) score += 10000;
            else if (dm.dmBitsPerPel >= 24) score += 5000;

            if (!hasCur || dm.dmDisplayOrientation == curOrientation)
            {
                score += 4000;
            }

            const int32_t hz = static_cast<int32_t>(dm.dmDisplayFrequency);
            if (hz >= 59) score += 2000;
            if (hasCur && hz == static_cast<int32_t>(cur.dmDisplayFrequency)) score += 1200;
            score += std::max(0, 1000 - std::abs(hz - idealHz) * 8);

            if (!found || score > bestScore)
            {
                found = true;
                bestScore = score;
                best = dm;
            }
        }

        if (!found) return false;
        outBestMode = best;
        return true;
    }

    bool HostDisplayModeController::ApplyPhysicalDevMode(const std::wstring& gdiDeviceName, const DEVMODEW& mode)
    {
        if (gdiDeviceName.empty()) return false;

        DEVMODEW req = mode;
        req.dmSize = sizeof(req);
        req.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        if (req.dmBitsPerPel >= 16) req.dmFields |= DM_BITSPERPEL;
        if (req.dmDisplayFrequency >= 24 && req.dmDisplayFrequency <= 500)
        {
            req.dmFields |= DM_DISPLAYFREQUENCY;
        }
        if ((mode.dmFields & DM_DISPLAYORIENTATION) != 0)
        {
            req.dmFields |= DM_DISPLAYORIENTATION;
        }

        // Dynamic mode switch (flags = 0, NOT CDS_UPDATEREGISTRY) so original Windows registry
        // display preferences are never corrupted even on unexpected process termination.
        LONG rc = ChangeDisplaySettingsExW(gdiDeviceName.c_str(), &req, nullptr, 0, nullptr);
        if (rc != DISP_CHANGE_SUCCESSFUL && (req.dmFields & DM_DISPLAYFREQUENCY) != 0)
        {
            req.dmFields &= ~DM_DISPLAYFREQUENCY;
            rc = ChangeDisplaySettingsExW(gdiDeviceName.c_str(), &req, nullptr, 0, nullptr);
        }
        if (rc != DISP_CHANGE_SUCCESSFUL)
        {
            OSM_LOG_WARN("ChangeDisplaySettingsExW(%ls, %lux%lu@%luHz) failed (rc=%ld)",
                         gdiDeviceName.c_str(), req.dmPelsWidth, req.dmPelsHeight, req.dmDisplayFrequency, rc);
            return false;
        }
        return true;
    }

    void HostDisplayModeController::RegisterGlobalOriginalMode(
        const std::wstring& gdiDeviceName,
        const DEVMODEW& origMode)
    {
        if (gdiDeviceName.empty()) return;
        std::lock_guard<std::mutex> lock(g_SavedModesMutex);
        auto it = g_SavedModes.find(gdiDeviceName);
        if (it == g_SavedModes.end())
        {
            g_SavedModes[gdiDeviceName] = GlobalSavedDisplayMode{origMode, 1};
        }
        else
        {
            ++it->second.refCount;
        }
    }

    void HostDisplayModeController::UnregisterGlobalOriginalMode(const std::wstring& gdiDeviceName)
    {
        if (gdiDeviceName.empty()) return;
        std::lock_guard<std::mutex> lock(g_SavedModesMutex);
        auto it = g_SavedModes.find(gdiDeviceName);
        if (it != g_SavedModes.end())
        {
            if (--it->second.refCount <= 0)
            {
                g_SavedModes.erase(it);
            }
        }
    }

    void HostDisplayModeController::RestoreAllActive()
    {
        std::map<std::wstring, GlobalSavedDisplayMode> snapshot;
        {
            std::lock_guard<std::mutex> lock(g_SavedModesMutex);
            snapshot.swap(g_SavedModes);
        }
        for (const auto& [gdiName, saved] : snapshot)
        {
            OSM_LOG_INFO("Restoring host display %ls to original %lux%lu@%luHz on shutdown",
                         gdiName.c_str(),
                         saved.devMode.dmPelsWidth,
                         saved.devMode.dmPelsHeight,
                         saved.devMode.dmDisplayFrequency);
            ApplyPhysicalDevMode(gdiName, saved.devMode);
        }
    }

    bool HostDisplayModeController::RestorePhysicalLocked()
    {
        if (m_Mode != ActiveMode::Physical || !m_HasOriginalDevMode || m_OriginalGdiDeviceName.empty())
        {
            return false;
        }

        bool restored = false;
        DEVMODEW cur{};
        const bool alreadyOriginal =
            QueryCurrentDevMode(m_OriginalGdiDeviceName, cur) &&
            cur.dmPelsWidth == m_OriginalDevMode.dmPelsWidth &&
            cur.dmPelsHeight == m_OriginalDevMode.dmPelsHeight &&
            cur.dmDisplayFrequency == m_OriginalDevMode.dmDisplayFrequency;

        if (!alreadyOriginal)
        {
            OSM_LOG_INFO("Restoring physical display %ls to original %lux%lu@%luHz",
                         m_OriginalGdiDeviceName.c_str(),
                         m_OriginalDevMode.dmPelsWidth,
                         m_OriginalDevMode.dmPelsHeight,
                         m_OriginalDevMode.dmDisplayFrequency);
            if (ApplyPhysicalDevMode(m_OriginalGdiDeviceName, m_OriginalDevMode))
            {
                WaitForPhysicalDimensions(
                    m_OriginalGdiDeviceName,
                    static_cast<int32_t>(m_OriginalDevMode.dmPelsWidth),
                    static_cast<int32_t>(m_OriginalDevMode.dmPelsHeight));
                restored = true;
            }
        }

        UnregisterGlobalOriginalMode(m_OriginalGdiDeviceName);
        m_Mode = ActiveMode::None;
        m_AppliedWidth = 0;
        m_AppliedHeight = 0;
        return restored;
    }

    bool HostDisplayModeController::UnplugVirtualLocked(const std::function<void()>& beforeTopologyChange)
    {
        if (!m_HasVirtualSlot)
        {
            if (m_Mode == ActiveMode::Virtual)
            {
                m_Mode = ActiveMode::None;
                m_VirtualDeviceName.clear();
                m_AppliedWidth = 0;
                m_AppliedHeight = 0;
            }
            return false;
        }

        if (beforeTopologyChange)
        {
            beforeTopologyChange();
        }

        const uint32_t slotId = m_VirtualSlotId;
        m_HasVirtualSlot = false;
        m_VirtualSlotId = 0;
        m_VirtualDisplayIndex = 0;
        m_VirtualDeviceName.clear();
        if (m_Mode == ActiveMode::Virtual)
        {
            m_Mode = ActiveMode::None;
            m_AppliedWidth = 0;
            m_AppliedHeight = 0;
        }

        OSM_LOG_INFO("Unplugging client-resolution virtual display slot=%u", slotId);
        VirtualDisplayManager::Instance().UnplugDisplay(slotId);
        // Give Windows display topology a brief settle before re-initializing capture on the original monitor.
        Sleep(180);
        return true;
    }

    HostDisplayMatchResult HostDisplayModeController::Apply(
        int32_t requestedDisplayIndex,
        const std::wstring& currentCaptureDeviceName,
        int32_t targetWidth,
        int32_t targetHeight,
        int32_t targetRefreshHz,
        const std::function<void()>& beforeTopologyChange)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        HostDisplayMatchResult res{};

        targetWidth = std::clamp(targetWidth, 320, 7680) & ~1;
        targetHeight = std::clamp(targetHeight, 320, 4320) & ~1;
        targetRefreshHz = std::clamp(targetRefreshHz > 0 ? targetRefreshHz : 60, 30, 240);

        // Already matched to the exact requested dimensions on this display.
        if (m_Mode != ActiveMode::None &&
            m_AppliedWidth == targetWidth &&
            m_AppliedHeight == targetHeight)
        {
            res.status = HostDisplayMatchStatus::Unchanged;
            res.topologyOrModeChanged = false;
            res.displayIndex = (m_Mode == ActiveMode::Virtual) ? m_VirtualDisplayIndex : m_OriginalDisplayIndex;
            res.targetDeviceName = (m_Mode == ActiveMode::Virtual) ? m_VirtualDeviceName : m_OriginalGdiDeviceName;
            res.appliedWidth = m_AppliedWidth;
            res.appliedHeight = m_AppliedHeight;
            return res;
        }

        // Snapshot original physical display state once before any session modification.
        if (!m_HasOriginalDevMode)
        {
            m_OriginalDisplayIndex = requestedDisplayIndex;
            std::wstring gdiName = currentCaptureDeviceName;
            if (gdiName.empty())
            {
                ResolvePhysicalGdiDeviceName(requestedDisplayIndex, gdiName);
            }
            DEVMODEW orig{};
            if (!gdiName.empty() && QueryCurrentDevMode(gdiName, orig))
            {
                m_OriginalGdiDeviceName = gdiName;
                m_OriginalDevMode = orig;
                m_HasOriginalDevMode = true;
                OSM_LOG_INFO("Saved original display mode for %ls (idx=%d): %lux%lu@%luHz",
                             m_OriginalGdiDeviceName.c_str(),
                             m_OriginalDisplayIndex,
                             m_OriginalDevMode.dmPelsWidth,
                             m_OriginalDevMode.dmPelsHeight,
                             m_OriginalDevMode.dmDisplayFrequency);
            }
        }

        // Priority 1: Check whether the controlled physical monitor natively supports targetWidth x targetHeight.
        DEVMODEW nativeMode{};
        if (m_HasOriginalDevMode &&
            FindBestNativeMode(m_OriginalGdiDeviceName, targetWidth, targetHeight, targetRefreshHz, nativeMode))
        {
            const bool unpluggedVirtual = UnplugVirtualLocked(beforeTopologyChange);

            DEVMODEW cur{};
            const bool alreadyTarget =
                QueryCurrentDevMode(m_OriginalGdiDeviceName, cur) &&
                static_cast<int32_t>(cur.dmPelsWidth) == targetWidth &&
                static_cast<int32_t>(cur.dmPelsHeight) == targetHeight;

            bool switchedPhysical = false;
            if (alreadyTarget)
            {
                switchedPhysical = true;
            }
            else
            {
                if (m_Mode != ActiveMode::Physical)
                {
                    RegisterGlobalOriginalMode(m_OriginalGdiDeviceName, m_OriginalDevMode);
                }
                if (ApplyPhysicalDevMode(m_OriginalGdiDeviceName, nativeMode))
                {
                    WaitForPhysicalDimensions(m_OriginalGdiDeviceName, targetWidth, targetHeight);
                    switchedPhysical = true;
                    OSM_LOG_INFO("Switched physical display %ls to native mode %dx%d@%luHz",
                                 m_OriginalGdiDeviceName.c_str(),
                                 targetWidth,
                                 targetHeight,
                                 nativeMode.dmDisplayFrequency);
                }
                else if (m_Mode != ActiveMode::Physical)
                {
                    UnregisterGlobalOriginalMode(m_OriginalGdiDeviceName);
                }
            }

            if (switchedPhysical)
            {
                if (m_Mode != ActiveMode::Physical && !alreadyTarget)
                {
                    // Already registered above.
                }
                else if (m_Mode != ActiveMode::Physical && alreadyTarget)
                {
                    RegisterGlobalOriginalMode(m_OriginalGdiDeviceName, m_OriginalDevMode);
                }
                m_Mode = ActiveMode::Physical;
                m_AppliedWidth = targetWidth;
                m_AppliedHeight = targetHeight;

                res.status = HostDisplayMatchStatus::AppliedPhysical;
                res.topologyOrModeChanged = !alreadyTarget || unpluggedVirtual;
                res.displayIndex = m_OriginalDisplayIndex;
                res.targetDeviceName = m_OriginalGdiDeviceName;
                res.appliedWidth = targetWidth;
                res.appliedHeight = targetHeight;
                return res;
            }
        }

        // Priority 2: Physical monitor does not natively support this resolution -> use OsmiumVdd virtual display.
        const bool restoredPhysical = (m_Mode == ActiveMode::Physical) && RestorePhysicalLocked();

        auto& vdd = VirtualDisplayManager::Instance();
        bool vddReady = vdd.IsDriverReady();
        if (!vddReady && DriverSetupHelper::IsProcessElevated())
        {
            OSM_LOG_INFO("OsmiumVdd not ready; attempting elevated auto-install for client resolution %dx%d",
                         targetWidth, targetHeight);
            vddReady = vdd.EnsureDriverInstalled();
        }

        if (!vddReady)
        {
            OSM_LOG_WARN("Physical display does not support %dx%d and OsmiumVdd driver is not ready",
                         targetWidth, targetHeight);
            const bool unplugged = UnplugVirtualLocked(beforeTopologyChange);
            res.status = HostDisplayMatchStatus::VddUnavailable;
            res.topologyOrModeChanged = restoredPhysical || unplugged;
            res.displayIndex = m_OriginalDisplayIndex;
            res.targetDeviceName = L"";
            return res;
        }

        // Unplug any previous client-resolution virtual display before creating the new size.
        UnplugVirtualLocked(beforeTopologyChange);
        if (beforeTopologyChange)
        {
            beforeTopologyChange();
        }

        OsmiumVirtualDisplayInfo vddInfo{};
        const int vddHz = std::clamp(targetRefreshHz, 30, 144);
        if (!vdd.PlugDisplay(targetWidth, targetHeight, vddHz, 0, 0, vddInfo))
        {
            OSM_LOG_ERROR("VirtualDisplayManager::PlugDisplay(%dx%d@%dHz) failed for client resolution match",
                          targetWidth, targetHeight, vddHz);
            res.status = HostDisplayMatchStatus::Failed;
            res.topologyOrModeChanged = true;
            res.displayIndex = m_OriginalDisplayIndex;
            res.targetDeviceName = L"";
            return res;
        }

        m_HasVirtualSlot = true;
        m_VirtualSlotId = vddInfo.slotId;
        m_VirtualDisplayIndex = vddInfo.displayIndex;
        m_VirtualDeviceName = Utf8ToWide(vddInfo.deviceName);
        m_Mode = ActiveMode::Virtual;
        m_AppliedWidth = targetWidth;
        m_AppliedHeight = targetHeight;

        OSM_LOG_INFO("Activated virtual display %ls (slot=%u, idx=%d, %dx%d@%dHz) to match client resolution %dx%d",
                     m_VirtualDeviceName.c_str(),
                     m_VirtualSlotId,
                     m_VirtualDisplayIndex,
                     vddInfo.width,
                     vddInfo.height,
                     vddInfo.refreshRate,
                     targetWidth,
                     targetHeight);

        res.status = HostDisplayMatchStatus::AppliedVirtual;
        res.topologyOrModeChanged = true;
        res.displayIndex = m_VirtualDisplayIndex;
        res.targetDeviceName = m_VirtualDeviceName;
        res.appliedWidth = vddInfo.width > 0 ? vddInfo.width : targetWidth;
        res.appliedHeight = vddInfo.height > 0 ? vddInfo.height : targetHeight;
        return res;
    }

    HostDisplayMatchResult HostDisplayModeController::Restore(const std::function<void()>& beforeTopologyChange)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        HostDisplayMatchResult res{};
        res.displayIndex = m_OriginalDisplayIndex;

        bool changed = false;
        if (m_HasVirtualSlot || m_Mode == ActiveMode::Virtual)
        {
            if (UnplugVirtualLocked(beforeTopologyChange))
            {
                changed = true;
            }
        }
        if (m_Mode == ActiveMode::Physical)
        {
            if (RestorePhysicalLocked())
            {
                changed = true;
            }
        }

        m_HasOriginalDevMode = false;
        m_OriginalGdiDeviceName.clear();
        std::memset(&m_OriginalDevMode, 0, sizeof(m_OriginalDevMode));
        m_AppliedWidth = 0;
        m_AppliedHeight = 0;
        m_Mode = ActiveMode::None;

        res.status = changed ? HostDisplayMatchStatus::Restored : HostDisplayMatchStatus::Unchanged;
        res.topologyOrModeChanged = changed;
        return res;
    }
}
