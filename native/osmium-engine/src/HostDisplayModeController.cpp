#include "HostDisplayModeController.h"
#include "DriverSetupHelper.h"
#include "HostSystemAgent.h"
#include "VirtualDisplayManager.h"

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

using Microsoft::WRL::ComPtr;

namespace osmium
{
    namespace
    {
        // Standard Windows CCD DPI scaling percentage table.
        constexpr int32_t kWindowsDpiScales[] = {
            100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500
        };
        constexpr int32_t kWindowsDpiScaleCount =
            static_cast<int32_t>(sizeof(kWindowsDpiScales) / sizeof(kWindowsDpiScales[0]));

        // Undocumented-but-standard Windows CCD DPI scaling device info packets.
        constexpr DISPLAYCONFIG_DEVICE_INFO_TYPE kDisplayConfigGetDpiScale =
            static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-3);
        constexpr DISPLAYCONFIG_DEVICE_INFO_TYPE kDisplayConfigSetDpiScale =
            static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-4);

        struct DisplayConfigGetDpiScaleInfo
        {
            DISPLAYCONFIG_DEVICE_INFO_HEADER header;
            int32_t minScaleRel;
            int32_t curScaleRel;
            int32_t maxScaleRel;
        };

        struct DisplayConfigSetDpiScaleInfo
        {
            DISPLAYCONFIG_DEVICE_INFO_HEADER header;
            int32_t scaleRel;
        };

        struct GlobalSavedDisplayState
        {
            bool hasTopology = false;
            std::vector<DISPLAYCONFIG_PATH_INFO> paths;
            std::vector<DISPLAYCONFIG_MODE_INFO> modes;
            std::map<std::wstring, DEVMODEW> physicalDevModes;
            std::map<std::wstring, int32_t> dpiScales;
            int refCount = 0;
        };

        std::mutex g_SavedStateMutex;
        GlobalSavedDisplayState g_SavedState;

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

        bool QuerySourceGdiName(LUID adapterId, UINT32 sourceId, std::wstring& outName)
        {
            outName.clear();
            DISPLAYCONFIG_SOURCE_DEVICE_NAME srcName{};
            srcName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            srcName.header.size = sizeof(srcName);
            srcName.header.adapterId = adapterId;
            srcName.header.id = sourceId;
            if (DisplayConfigGetDeviceInfo(&srcName.header) != ERROR_SUCCESS)
            {
                return false;
            }
            outName = srcName.viewGdiDeviceName;
            return !outName.empty();
        }

        bool FindActiveSourceForGdiName(
            const std::wstring& gdiDeviceName,
            LUID& outAdapterId,
            UINT32& outSourceId)
        {
            if (gdiDeviceName.empty()) return false;
            UINT32 numPaths = 0, numModes = 0;
            if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &numPaths, &numModes) != ERROR_SUCCESS ||
                numPaths == 0)
            {
                return false;
            }
            std::vector<DISPLAYCONFIG_PATH_INFO> paths(numPaths);
            std::vector<DISPLAYCONFIG_MODE_INFO> modes(numModes);
            if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &numPaths, paths.data(), &numModes, modes.data(), nullptr) !=
                ERROR_SUCCESS)
            {
                return false;
            }
            for (UINT32 i = 0; i < numPaths; ++i)
            {
                std::wstring srcGdi;
                if (QuerySourceGdiName(paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id, srcGdi) &&
                    _wcsicmp(srcGdi.c_str(), gdiDeviceName.c_str()) == 0)
                {
                    outAdapterId = paths[i].sourceInfo.adapterId;
                    outSourceId = paths[i].sourceInfo.id;
                    return true;
                }
            }
            return false;
        }

        bool QueryActiveDisplayConfigSnapshot(
            std::vector<DISPLAYCONFIG_PATH_INFO>& outPaths,
            std::vector<DISPLAYCONFIG_MODE_INFO>& outModes)
        {
            outPaths.clear();
            outModes.clear();
            UINT32 numPaths = 0, numModes = 0;
            if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &numPaths, &numModes) != ERROR_SUCCESS ||
                numPaths == 0 || numModes == 0)
            {
                return false;
            }
            std::vector<DISPLAYCONFIG_PATH_INFO> paths(numPaths);
            std::vector<DISPLAYCONFIG_MODE_INFO> modes(numModes);
            if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &numPaths, paths.data(), &numModes, modes.data(), nullptr) !=
                ERROR_SUCCESS)
            {
                return false;
            }
            paths.resize(numPaths);
            modes.resize(numModes);
            outPaths = std::move(paths);
            outModes = std::move(modes);
            return !outPaths.empty();
        }

        void RegisterGlobalTopologyIfNeeded(
            const std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
            const std::vector<DISPLAYCONFIG_MODE_INFO>& modes)
        {
            std::lock_guard<std::mutex> lock(g_SavedStateMutex);
            if (!g_SavedState.hasTopology && !paths.empty())
            {
                g_SavedState.paths = paths;
                g_SavedState.modes = modes;
                g_SavedState.hasTopology = true;
            }
            ++g_SavedState.refCount;
        }

        void RegisterGlobalDevModeIfNeeded(const std::wstring& gdiName, const DEVMODEW& mode)
        {
            if (gdiName.empty()) return;
            std::lock_guard<std::mutex> lock(g_SavedStateMutex);
            if (g_SavedState.physicalDevModes.find(gdiName) == g_SavedState.physicalDevModes.end())
            {
                g_SavedState.physicalDevModes[gdiName] = mode;
            }
        }

        void RegisterGlobalDpiIfNeeded(const std::wstring& gdiName, int32_t scalePercent)
        {
            if (gdiName.empty() || scalePercent <= 0) return;
            std::lock_guard<std::mutex> lock(g_SavedStateMutex);
            if (g_SavedState.dpiScales.find(gdiName) == g_SavedState.dpiScales.end())
            {
                g_SavedState.dpiScales[gdiName] = scalePercent;
            }
        }

        void ReleaseGlobalSnapshotRef()
        {
            std::lock_guard<std::mutex> lock(g_SavedStateMutex);
            if (g_SavedState.refCount > 0)
            {
                --g_SavedState.refCount;
            }
            if (g_SavedState.refCount == 0)
            {
                g_SavedState.hasTopology = false;
                g_SavedState.paths.clear();
                g_SavedState.modes.clear();
                g_SavedState.physicalDevModes.clear();
                g_SavedState.dpiScales.clear();
            }
        }
    }

    HostDisplayModeController::~HostDisplayModeController()
    {
        Restore(nullptr);
    }

    bool HostDisplayModeController::IsActive() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Backend != ActiveBackend::None || m_DpiModified || m_TopologyModified;
    }

    bool HostDisplayModeController::IsUsingVirtualDisplay() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Backend == ActiveBackend::Virtual && m_HasVirtualSlot;
    }

    int32_t HostDisplayModeController::GetBaseDisplayIndex() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_OriginalDisplayIndex;
    }

    int32_t HostDisplayModeController::GetActiveModeId() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return static_cast<int32_t>(m_RequestedMode);
    }

    std::wstring HostDisplayModeController::GetCaptureTargetDeviceName() const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Backend == ActiveBackend::Virtual && !m_VirtualDeviceName.empty())
        {
            return m_VirtualDeviceName;
        }
        if (m_Backend == ActiveBackend::Physical && !m_OriginalGdiDeviceName.empty())
        {
            return m_OriginalGdiDeviceName;
        }
        return L"";
    }

    int32_t HostDisplayModeController::GetEffectiveDisplayIndex(int32_t fallbackIndex) const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_Backend == ActiveBackend::Virtual && m_HasVirtualSlot)
        {
            return m_VirtualDisplayIndex;
        }
        if (m_Backend == ActiveBackend::Physical)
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

    int32_t HostDisplayModeController::FindDxgiDisplayIndexByDeviceName(const std::wstring& gdiDeviceName)
    {
        if (gdiDeviceName.empty()) return 0;
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

        ComPtr<IDXGIFactory1> factory;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && factory)
        {
            int curIndex = 0;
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

                    if (_wcsicmp(desc.DeviceName, gdiDeviceName.c_str()) == 0)
                    {
                        return curIndex;
                    }
                    ++curIndex;
                }
            }
        }
        return 0;
    }

    std::vector<std::pair<int32_t, int32_t>> HostDisplayModeController::EnumerateNativeResolutionsForDevice(
        const std::wstring& gdiDeviceName)
    {
        std::vector<std::pair<int32_t, int32_t>> out;
        if (gdiDeviceName.empty()) return out;

        std::set<std::pair<int32_t, int32_t>> seen;
        DEVMODEW dm{};
        for (DWORD modeNum = 0;; ++modeNum)
        {
            std::memset(&dm, 0, sizeof(dm));
            dm.dmSize = sizeof(dm);
            if (!EnumDisplaySettingsExW(gdiDeviceName.c_str(), modeNum, &dm, 0))
            {
                break;
            }
            if (dm.dmBitsPerPel < 24) continue;
            if ((dm.dmFields & DM_DISPLAYFLAGS) != 0 && (dm.dmDisplayFlags & DM_INTERLACED) != 0) continue;
            const int32_t w = static_cast<int32_t>(dm.dmPelsWidth);
            const int32_t h = static_cast<int32_t>(dm.dmPelsHeight);
            if (w < 800 || h < 600) continue;
            seen.emplace(w, h);
        }

        out.assign(seen.begin(), seen.end());
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b)
        {
            const int64_t areaA = static_cast<int64_t>(a.first) * a.second;
            const int64_t areaB = static_cast<int64_t>(b.first) * b.second;
            if (areaA != areaB) return areaA > areaB;
            return a.first > b.first;
        });
        if (out.size() > 20)
        {
            out.resize(20);
        }
        return out;
    }

    std::vector<std::pair<int32_t, int32_t>> HostDisplayModeController::GetSupportedResolutions(
        int32_t displayIndex,
        const std::wstring& currentCaptureDeviceName) const
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (!m_CachedNativeResolutions.empty())
        {
            return m_CachedNativeResolutions;
        }
        std::wstring gdiName = !m_OriginalGdiDeviceName.empty()
                                   ? m_OriginalGdiDeviceName
                                   : currentCaptureDeviceName;
        if (gdiName.empty())
        {
            ResolvePhysicalGdiDeviceName(displayIndex, gdiName);
        }
        return EnumerateNativeResolutionsForDevice(gdiName);
    }

    int32_t HostDisplayModeController::GetActiveDpiScalePercent(
        int32_t displayIndex,
        const std::wstring& currentCaptureDeviceName) const
    {
        std::wstring gdiName;
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            if (m_Backend == ActiveBackend::Virtual && !m_VirtualDeviceName.empty())
            {
                gdiName = m_VirtualDeviceName;
            }
            else if (!currentCaptureDeviceName.empty())
            {
                gdiName = currentCaptureDeviceName;
            }
            else if (!m_OriginalGdiDeviceName.empty())
            {
                gdiName = m_OriginalGdiDeviceName;
            }
        }
        if (gdiName.empty())
        {
            ResolvePhysicalGdiDeviceName(displayIndex, gdiName);
        }
        int32_t pct = 0;
        if (QueryDpiScalePercent(gdiName, pct))
        {
            return pct;
        }
        return 100;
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
            if (idealHz > 60)
            {
                if (hz >= idealHz)
                {
                    score += 2400 - std::min(1200, (hz - idealHz) * 8);
                }
                else
                {
                    score += std::max(0, 1800 - (idealHz - hz) * 16);
                }
            }
            else
            {
                if (hasCur && hz == static_cast<int32_t>(cur.dmDisplayFrequency)) score += 1200;
                score += std::max(0, 1000 - std::abs(hz - idealHz) * 8);
            }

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

        // Dynamic mode switch (flags = 0, NOT CDS_UPDATEREGISTRY) so Windows registry
        // display preferences are never corrupted on unexpected process termination.
        // Run on the active input desktop so mode switches also work on Winlogon/lock screen.
        LONG rc = DISP_CHANGE_FAILED;
        HostSystemAgent::RunOnInputDesktop([&]()
        {
            rc = ChangeDisplaySettingsExW(gdiDeviceName.c_str(), &req, nullptr, 0, nullptr);
            if (rc != DISP_CHANGE_SUCCESSFUL && (req.dmFields & DM_DISPLAYFREQUENCY) != 0)
            {
                req.dmFields &= ~DM_DISPLAYFREQUENCY;
                rc = ChangeDisplaySettingsExW(gdiDeviceName.c_str(), &req, nullptr, 0, nullptr);
            }
        });
        if (rc != DISP_CHANGE_SUCCESSFUL)
        {
            OSM_LOG_WARN("ChangeDisplaySettingsExW(%ls, %lux%lu@%luHz) failed (rc=%ld)",
                         gdiDeviceName.c_str(), req.dmPelsWidth, req.dmPelsHeight, req.dmDisplayFrequency, rc);
            return false;
        }
        return true;
    }

    bool HostDisplayModeController::QueryDpiScalePercent(const std::wstring& gdiDeviceName, int32_t& outScalePercent)
    {
        outScalePercent = 0;
        LUID adapterId{};
        UINT32 sourceId = 0;
        if (!FindActiveSourceForGdiName(gdiDeviceName, adapterId, sourceId))
        {
            return false;
        }

        DisplayConfigGetDpiScaleInfo info{};
        info.header.type = kDisplayConfigGetDpiScale;
        info.header.size = sizeof(info);
        info.header.adapterId = adapterId;
        info.header.id = sourceId;
        if (DisplayConfigGetDeviceInfo(&info.header) != ERROR_SUCCESS)
        {
            return false;
        }

        const int32_t recIdx = std::clamp(-info.minScaleRel, 0, kWindowsDpiScaleCount - 1);
        const int32_t curIdx = std::clamp(recIdx + info.curScaleRel, 0, kWindowsDpiScaleCount - 1);
        outScalePercent = kWindowsDpiScales[curIdx];
        return true;
    }

    bool HostDisplayModeController::SetDpiScalePercent(
        const std::wstring& gdiDeviceName,
        int32_t targetScalePercent,
        int32_t* outAppliedPercent)
    {
        if (targetScalePercent <= 0) return false;
        LUID adapterId{};
        UINT32 sourceId = 0;
        if (!FindActiveSourceForGdiName(gdiDeviceName, adapterId, sourceId))
        {
            return false;
        }

        DisplayConfigGetDpiScaleInfo info{};
        info.header.type = kDisplayConfigGetDpiScale;
        info.header.size = sizeof(info);
        info.header.adapterId = adapterId;
        info.header.id = sourceId;
        if (DisplayConfigGetDeviceInfo(&info.header) != ERROR_SUCCESS)
        {
            return false;
        }

        const int32_t recIdx = std::clamp(-info.minScaleRel, 0, kWindowsDpiScaleCount - 1);
        const int32_t minIdx = std::clamp(recIdx + info.minScaleRel, 0, kWindowsDpiScaleCount - 1);
        const int32_t maxIdx = std::clamp(recIdx + info.maxScaleRel, minIdx, kWindowsDpiScaleCount - 1);

        int32_t bestIdx = minIdx;
        int32_t bestDiff = std::abs(kWindowsDpiScales[minIdx] - targetScalePercent);
        for (int32_t idx = minIdx + 1; idx <= maxIdx; ++idx)
        {
            const int32_t diff = std::abs(kWindowsDpiScales[idx] - targetScalePercent);
            if (diff < bestDiff)
            {
                bestDiff = diff;
                bestIdx = idx;
            }
        }

        const int32_t targetRel = bestIdx - recIdx;
        if (targetRel == info.curScaleRel)
        {
            if (outAppliedPercent) *outAppliedPercent = kWindowsDpiScales[bestIdx];
            return true;
        }

        DisplayConfigSetDpiScaleInfo req{};
        req.header.type = kDisplayConfigSetDpiScale;
        req.header.size = sizeof(req);
        req.header.adapterId = adapterId;
        req.header.id = sourceId;
        req.scaleRel = targetRel;

        LONG rc = DisplayConfigSetDeviceInfo(&req.header);
        if (rc != ERROR_SUCCESS)
        {
            OSM_LOG_WARN("DisplayConfigSetDeviceInfo(DPI=%d%%, rel=%d) for %ls failed (rc=%ld)",
                         kWindowsDpiScales[bestIdx], targetRel, gdiDeviceName.c_str(), rc);
            return false;
        }

        OSM_LOG_INFO("Set Windows DPI scale for %ls to %d%% (rel=%d)",
                     gdiDeviceName.c_str(), kWindowsDpiScales[bestIdx], targetRel);
        if (outAppliedPercent) *outAppliedPercent = kWindowsDpiScales[bestIdx];
        return true;
    }

    void HostDisplayModeController::WaitAndRestoreDpiEntries(
        const std::vector<std::pair<std::wstring, int32_t>>& entries)
    {
        if (entries.empty()) return;
        const uint64_t waitDeadline = NowMillis() + 1500ULL;
        while (NowMillis() < waitDeadline)
        {
            bool allActive = true;
            for (const auto& [gdiName, pct] : entries)
            {
                if (gdiName.empty() || pct <= 0) continue;
                int32_t curPct = 0;
                if (!QueryDpiScalePercent(gdiName, curPct))
                {
                    allActive = false;
                    break;
                }
            }
            if (allActive) break;
            Sleep(60);
        }

        for (const auto& [gdiName, pct] : entries)
        {
            if (!gdiName.empty() && pct > 0)
            {
                SetDpiScalePercent(gdiName, pct);
            }
        }

        // Windows PnP / DWM may asynchronously re-apply a cached topology DPI shortly after
        // unplugging a virtual monitor; verify and re-apply once if it drifted.
        Sleep(250);
        for (const auto& [gdiName, pct] : entries)
        {
            if (gdiName.empty() || pct <= 0) continue;
            int32_t curPct = 0;
            if (QueryDpiScalePercent(gdiName, curPct) && curPct != pct)
            {
                SetDpiScalePercent(gdiName, pct);
            }
        }
    }

    void HostDisplayModeController::CaptureOriginalStateOnceLocked(
        int32_t requestedDisplayIndex,
        const std::wstring& currentCaptureDeviceName)
    {
        if (m_HasOriginalSnapshot) return;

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
            m_CachedNativeResolutions = EnumerateNativeResolutionsForDevice(gdiName);
        }

        QueryActiveDisplayConfigSnapshot(m_SavedPaths, m_SavedModes);
        m_SavedDpiScales.clear();
        for (const auto& path : m_SavedPaths)
        {
            std::wstring srcGdi;
            if (!QuerySourceGdiName(path.sourceInfo.adapterId, path.sourceInfo.id, srcGdi)) continue;
            int32_t pct = 0;
            if (QueryDpiScalePercent(srcGdi, pct) && pct > 0)
            {
                m_SavedDpiScales.push_back(SavedDpiEntry{srcGdi, pct});
                RegisterGlobalDpiIfNeeded(srcGdi, pct);
            }
        }

        if (!m_OriginalGdiDeviceName.empty())
        {
            RegisterGlobalDevModeIfNeeded(m_OriginalGdiDeviceName, m_OriginalDevMode);
        }
        RegisterGlobalTopologyIfNeeded(m_SavedPaths, m_SavedModes);
        m_HasOriginalSnapshot = true;

        OSM_LOG_INFO("Captured original host display snapshot: %ls (idx=%d, %lux%lu@%luHz, paths=%zu, dpiEntries=%zu)",
                     m_OriginalGdiDeviceName.c_str(),
                     m_OriginalDisplayIndex,
                     m_OriginalDevMode.dmPelsWidth,
                     m_OriginalDevMode.dmPelsHeight,
                     m_OriginalDevMode.dmDisplayFrequency,
                     m_SavedPaths.size(),
                     m_SavedDpiScales.size());
    }

    bool HostDisplayModeController::SwitchToExclusiveVirtualTopologyLocked(
        const std::wstring& vddDeviceName,
        int32_t targetWidth,
        int32_t targetHeight,
        int32_t targetRefreshHz)
    {
        if (vddDeviceName.empty()) return false;

        UINT32 numPaths = 0, numModes = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &numPaths, &numModes) != ERROR_SUCCESS ||
            numPaths == 0)
        {
            return false;
        }
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(numPaths);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(numModes);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &numPaths, paths.data(), &numModes, modes.data(), nullptr) !=
            ERROR_SUCCESS)
        {
            return false;
        }
        paths.resize(numPaths);
        modes.resize(numModes);

        int vddPathIdx = -1;
        for (size_t i = 0; i < paths.size(); ++i)
        {
            std::wstring srcGdi;
            if (QuerySourceGdiName(paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id, srcGdi) &&
                _wcsicmp(srcGdi.c_str(), vddDeviceName.c_str()) == 0)
            {
                vddPathIdx = static_cast<int>(i);
                break;
            }
        }
        if (vddPathIdx < 0)
        {
            OSM_LOG_WARN("Could not locate active CCD path for virtual display %ls", vddDeviceName.c_str());
            return false;
        }

        // Already the sole active display; just ensure primary position (0,0).
        if (paths.size() == 1)
        {
            m_TopologyModified = true;
            return true;
        }

        DISPLAYCONFIG_PATH_INFO soloPath = paths[static_cast<size_t>(vddPathIdx)];
        soloPath.flags = DISPLAYCONFIG_PATH_ACTIVE;

        std::vector<DISPLAYCONFIG_MODE_INFO> soloModes;
        if (soloPath.sourceInfo.modeInfoIdx < modes.size())
        {
            DISPLAYCONFIG_MODE_INFO srcMode = modes[soloPath.sourceInfo.modeInfoIdx];
            srcMode.sourceMode.position.x = 0;
            srcMode.sourceMode.position.y = 0;
            if (targetWidth > 0 && targetHeight > 0)
            {
                srcMode.sourceMode.width = static_cast<UINT32>(targetWidth);
                srcMode.sourceMode.height = static_cast<UINT32>(targetHeight);
            }
            soloPath.sourceInfo.modeInfoIdx = static_cast<UINT32>(soloModes.size());
            soloModes.push_back(srcMode);
        }
        else
        {
            soloPath.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        }

        if (soloPath.targetInfo.modeInfoIdx < modes.size())
        {
            DISPLAYCONFIG_MODE_INFO tgtMode = modes[soloPath.targetInfo.modeInfoIdx];
            soloPath.targetInfo.modeInfoIdx = static_cast<UINT32>(soloModes.size());
            soloModes.push_back(tgtMode);
        }
        else
        {
            soloPath.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        }

        // Apply exclusive single-display topology (virtual display only, physical monitors deactivated).
        // Intentionally omit SDC_SAVE_TO_DATABASE so Windows' saved physical multi-monitor layout stays intact.
        // Execute on the active input desktop (Winlogon when locked) to avoid ERROR_ACCESS_DENIED (rc=5).
        LONG rc = ERROR_ACCESS_DENIED;
        HostSystemAgent::RunOnInputDesktop([&]()
        {
            rc = SetDisplayConfig(
                1, &soloPath,
                static_cast<UINT32>(soloModes.size()), soloModes.empty() ? nullptr : soloModes.data(),
                SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_NO_OPTIMIZATION);
            if (rc != ERROR_SUCCESS)
            {
                soloPath.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
                soloPath.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
                rc = SetDisplayConfig(
                    1, &soloPath, 0, nullptr,
                    SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
            }
        });

        if (rc != ERROR_SUCCESS)
        {
            OSM_LOG_WARN("SetDisplayConfig(exclusive virtual display %ls) failed (rc=%ld)",
                         vddDeviceName.c_str(), rc);
            return false;
        }

        m_TopologyModified = true;
        Sleep(260);

        // Verify virtual display settled at the requested dimensions & refresh rate; enforce via ChangeDisplaySettingsExW if needed.
        const int32_t desiredHz = std::clamp(targetRefreshHz > 0 ? targetRefreshHz : 60, 30, 240);
        DEVMODEW cur{};
        if (QueryCurrentDevMode(vddDeviceName, cur) &&
            (static_cast<int32_t>(cur.dmPelsWidth) != targetWidth ||
             static_cast<int32_t>(cur.dmPelsHeight) != targetHeight ||
             static_cast<int32_t>(cur.dmDisplayFrequency) < desiredHz))
        {
            DEVMODEW mode{};
            if (FindBestNativeMode(vddDeviceName, targetWidth, targetHeight, desiredHz, mode))
            {
                ApplyPhysicalDevMode(vddDeviceName, mode);
                WaitForPhysicalDimensions(vddDeviceName, targetWidth, targetHeight);
            }
        }

        OSM_LOG_INFO("Switched Windows display topology to exclusive virtual display %ls (%dx%d@%dHz)",
                     vddDeviceName.c_str(), targetWidth, targetHeight, desiredHz);
        return true;
    }

    bool HostDisplayModeController::RestoreSavedTopologyLocked()
    {
        if (!m_TopologyModified) return false;

        bool restored = false;
        HostSystemAgent::RunOnInputDesktop([&]()
        {
            if (!m_SavedPaths.empty())
            {
                LONG rc = SetDisplayConfig(
                    static_cast<UINT32>(m_SavedPaths.size()), m_SavedPaths.data(),
                    static_cast<UINT32>(m_SavedModes.size()), m_SavedModes.empty() ? nullptr : m_SavedModes.data(),
                    SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
                if (rc != ERROR_SUCCESS)
                {
                    auto cleanPaths = m_SavedPaths;
                    for (auto& p : cleanPaths)
                    {
                        p.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
                        p.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
                        p.flags |= DISPLAYCONFIG_PATH_ACTIVE;
                    }
                    rc = SetDisplayConfig(
                        static_cast<UINT32>(cleanPaths.size()), cleanPaths.data(),
                        0, nullptr,
                        SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
                }
                if (rc == ERROR_SUCCESS)
                {
                    restored = true;
                }
                else
                {
                    OSM_LOG_WARN("Restoring saved CCD paths failed (rc=%ld); falling back to database topology", rc);
                    if (SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_USE_DATABASE_CURRENT) == ERROR_SUCCESS)
                    {
                        restored = true;
                    }
                }
            }
            else
            {
                if (SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_USE_DATABASE_CURRENT) == ERROR_SUCCESS)
                {
                    restored = true;
                }
            }
        });

        m_TopologyModified = false;
        if (restored)
        {
            Sleep(260);
        }
        return restored;
    }

    bool HostDisplayModeController::RestorePhysicalDevModeLocked()
    {
        if (!m_PhysicalDevModeModified || m_OriginalGdiDeviceName.empty() || m_OriginalDevMode.dmPelsWidth == 0)
        {
            m_PhysicalDevModeModified = false;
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

        m_PhysicalDevModeModified = false;
        return restored;
    }

    void HostDisplayModeController::RestoreSavedDpiScalesLocked()
    {
        if (!m_DpiModified && !m_TopologyModified) return;
        std::vector<std::pair<std::wstring, int32_t>> entries;
        entries.reserve(m_SavedDpiScales.size());
        for (const auto& entry : m_SavedDpiScales)
        {
            if (!entry.gdiDeviceName.empty() && entry.scalePercent > 0)
            {
                entries.emplace_back(entry.gdiDeviceName, entry.scalePercent);
            }
        }
        WaitAndRestoreDpiEntries(entries);
        m_DpiModified = false;
        m_AppliedScalePercent = 0;
    }

    bool HostDisplayModeController::UnplugVirtualAndRestoreTopologyLocked(
        const std::function<void()>& beforeTopologyChange)
    {
        if (!m_HasVirtualSlot && !m_TopologyModified)
        {
            if (m_Backend == ActiveBackend::Virtual)
            {
                m_Backend = ActiveBackend::None;
                m_VirtualDeviceName.clear();
                m_AppliedWidth = 0;
                m_AppliedHeight = 0;
                m_AppliedRefreshHz = 0;
            }
            return false;
        }

        if (beforeTopologyChange)
        {
            beforeTopologyChange();
        }

        // CRITICAL: Always reactivate the original physical display topology BEFORE unplugging
        // the virtual display so Windows never enters a zero-active-display state.
        RestoreSavedTopologyLocked();

        if (m_HasVirtualSlot)
        {
            const uint32_t slotId = m_VirtualSlotId;
            m_HasVirtualSlot = false;
            m_VirtualSlotId = 0;
            m_VirtualDisplayIndex = 0;
            m_VirtualDeviceName.clear();
            OSM_LOG_INFO("Unplugging client-resolution virtual display slot=%u", slotId);
            VirtualDisplayManager::Instance().UnplugDisplay(slotId);
            Sleep(200);
        }

        if (m_Backend == ActiveBackend::Virtual)
        {
            m_Backend = ActiveBackend::None;
            m_AppliedWidth = 0;
            m_AppliedHeight = 0;
            m_AppliedRefreshHz = 0;
        }
        return true;
    }

    void HostDisplayModeController::RestoreAllActive()
    {
        GlobalSavedDisplayState snapshot;
        {
            std::lock_guard<std::mutex> lock(g_SavedStateMutex);
            snapshot = std::move(g_SavedState);
            g_SavedState = GlobalSavedDisplayState{};
        }

        if (snapshot.hasTopology && !snapshot.paths.empty())
        {
            OSM_LOG_INFO("Restoring saved host display topology (%zu paths) on shutdown", snapshot.paths.size());
            HostSystemAgent::RunOnInputDesktop([&]()
            {
                LONG rc = SetDisplayConfig(
                    static_cast<UINT32>(snapshot.paths.size()), snapshot.paths.data(),
                    static_cast<UINT32>(snapshot.modes.size()), snapshot.modes.empty() ? nullptr : snapshot.modes.data(),
                    SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
                if (rc != ERROR_SUCCESS)
                {
                    SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_USE_DATABASE_CURRENT);
                }
            });
            Sleep(220);
        }

        for (const auto& [gdiName, savedMode] : snapshot.physicalDevModes)
        {
            OSM_LOG_INFO("Restoring host display %ls to original %lux%lu@%luHz on shutdown",
                         gdiName.c_str(),
                         savedMode.dmPelsWidth,
                         savedMode.dmPelsHeight,
                         savedMode.dmDisplayFrequency);
            ApplyPhysicalDevMode(gdiName, savedMode);
        }

        std::vector<std::pair<std::wstring, int32_t>> dpiEntries(
            snapshot.dpiScales.begin(), snapshot.dpiScales.end());
        WaitAndRestoreDpiEntries(dpiEntries);
    }

    HostDisplayMatchResult HostDisplayModeController::Apply(
        int32_t requestedDisplayIndex,
        const std::wstring& currentCaptureDeviceName,
        proto::DisplayResolutionMode mode,
        int32_t targetWidth,
        int32_t targetHeight,
        int32_t targetRefreshHz,
        int32_t scalePercent,
        const std::function<void()>& beforeTopologyChange)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        HostDisplayMatchResult res{};
        res.displayIndex = requestedDisplayIndex;

        scalePercent = (scalePercent > 0) ? std::clamp(scalePercent, 100, 500) : 0;

        // Mode 0: FollowHost — restore original physical resolution/topology, optionally apply DPI scale.
        if (mode == proto::DisplayResolutionMode::FollowHost)
        {
            bool changed = false;
            const bool hadTopologyOrDpi = m_DpiModified || m_TopologyModified || m_HasVirtualSlot ||
                m_Backend == ActiveBackend::Virtual;
            if (m_HasVirtualSlot || m_TopologyModified || m_Backend == ActiveBackend::Virtual)
            {
                if (UnplugVirtualAndRestoreTopologyLocked(beforeTopologyChange))
                {
                    changed = true;
                }
            }
            if (m_PhysicalDevModeModified)
            {
                if (RestorePhysicalDevModeLocked())
                {
                    changed = true;
                }
            }

            if (scalePercent > 0)
            {
                CaptureOriginalStateOnceLocked(requestedDisplayIndex, currentCaptureDeviceName);
                if (changed)
                {
                    RestoreSavedDpiScalesLocked();
                }
                const std::wstring targetGdi = !m_OriginalGdiDeviceName.empty()
                                                   ? m_OriginalGdiDeviceName
                                                   : currentCaptureDeviceName;
                int32_t appliedPct = 0;
                if (!targetGdi.empty() && SetDpiScalePercent(targetGdi, scalePercent, &appliedPct))
                {
                    m_DpiModified = true;
                    m_AppliedScalePercent = appliedPct;
                    res.appliedScalePercent = appliedPct;
                }
            }
            else if (hadTopologyOrDpi)
            {
                RestoreSavedDpiScalesLocked();
            }

            m_RequestedMode = proto::DisplayResolutionMode::FollowHost;
            m_Backend = ActiveBackend::None;
            m_AppliedWidth = 0;
            m_AppliedHeight = 0;
            m_AppliedRefreshHz = 0;

            res.status = changed
                             ? HostDisplayMatchStatus::Restored
                             : (scalePercent > 0 ? HostDisplayMatchStatus::AppliedScaleOnly : HostDisplayMatchStatus::Unchanged);
            res.topologyOrModeChanged = changed;
            res.displayIndex = m_HasOriginalSnapshot ? m_OriginalDisplayIndex : requestedDisplayIndex;
            res.targetDeviceName = L"";
            return res;
        }

        // Normalize target dimensions for FollowClient / Custom.
        targetWidth = std::clamp(targetWidth, 320, 7680) & ~1;
        targetHeight = std::clamp(targetHeight, 320, 4320) & ~1;
        targetRefreshHz = std::clamp(targetRefreshHz > 0 ? targetRefreshHz : 60, 30, 240);

        // Fast path: same mode & dimensions already active and current refresh rate
        // already satisfies targetRefreshHz -> only update Windows DPI scaling if changed.
        bool refreshNeedsUpgrade = false;
        if (m_Backend == ActiveBackend::Virtual && targetRefreshHz > m_AppliedRefreshHz)
        {
            refreshNeedsUpgrade = true;
        }
        else if (m_Backend == ActiveBackend::Physical &&
                 targetRefreshHz > m_AppliedRefreshHz &&
                 !m_OriginalGdiDeviceName.empty())
        {
            DEVMODEW candidateMode{};
            if (FindBestNativeMode(m_OriginalGdiDeviceName, targetWidth, targetHeight, targetRefreshHz, candidateMode) &&
                static_cast<int32_t>(candidateMode.dmDisplayFrequency) > m_AppliedRefreshHz)
            {
                refreshNeedsUpgrade = true;
            }
        }

        if (m_Backend != ActiveBackend::None &&
            m_RequestedMode == mode &&
            m_AppliedWidth == targetWidth &&
            m_AppliedHeight == targetHeight &&
            !refreshNeedsUpgrade)
        {
            const std::wstring activeGdi =
                (m_Backend == ActiveBackend::Virtual) ? m_VirtualDeviceName : m_OriginalGdiDeviceName;
            if (scalePercent > 0 && scalePercent != m_AppliedScalePercent)
            {
                int32_t appliedPct = 0;
                if (SetDpiScalePercent(activeGdi, scalePercent, &appliedPct))
                {
                    m_DpiModified = true;
                    m_AppliedScalePercent = appliedPct;
                    res.status = HostDisplayMatchStatus::AppliedScaleOnly;
                    res.appliedScalePercent = appliedPct;
                }
                else
                {
                    res.status = HostDisplayMatchStatus::Unchanged;
                }
            }
            else if (scalePercent == 0 && m_DpiModified && m_Backend == ActiveBackend::Physical)
            {
                RestoreSavedDpiScalesLocked();
                res.status = HostDisplayMatchStatus::AppliedScaleOnly;
            }
            else
            {
                res.status = HostDisplayMatchStatus::Unchanged;
            }
            res.topologyOrModeChanged = false;
            res.displayIndex = (m_Backend == ActiveBackend::Virtual) ? m_VirtualDisplayIndex : m_OriginalDisplayIndex;
            res.targetDeviceName = activeGdi;
            res.appliedWidth = m_AppliedWidth;
            res.appliedHeight = m_AppliedHeight;
            res.appliedScalePercent = m_AppliedScalePercent;
            return res;
        }

        // Snapshot original host display state once before making any changes.
        CaptureOriginalStateOnceLocked(requestedDisplayIndex, currentCaptureDeviceName);

        // Priority 1 (for both FollowClient and Custom):
        // Check if the controlled physical monitor natively supports targetWidth x targetHeight.
        DEVMODEW nativeMode{};
        if (!m_OriginalGdiDeviceName.empty() &&
            FindBestNativeMode(m_OriginalGdiDeviceName, targetWidth, targetHeight, targetRefreshHz, nativeMode))
        {
            const bool exitedVirtual = UnplugVirtualAndRestoreTopologyLocked(beforeTopologyChange);

            DEVMODEW cur{};
            const bool alreadyTarget =
                QueryCurrentDevMode(m_OriginalGdiDeviceName, cur) &&
                static_cast<int32_t>(cur.dmPelsWidth) == targetWidth &&
                static_cast<int32_t>(cur.dmPelsHeight) == targetHeight &&
                cur.dmDisplayFrequency == nativeMode.dmDisplayFrequency;

            bool switchedPhysical = false;
            if (alreadyTarget)
            {
                switchedPhysical = true;
            }
            else if (ApplyPhysicalDevMode(m_OriginalGdiDeviceName, nativeMode))
            {
                WaitForPhysicalDimensions(m_OriginalGdiDeviceName, targetWidth, targetHeight);
                m_PhysicalDevModeModified = true;
                switchedPhysical = true;
                OSM_LOG_INFO("Switched physical display %ls to native mode %dx%d@%luHz",
                             m_OriginalGdiDeviceName.c_str(),
                             targetWidth,
                             targetHeight,
                             nativeMode.dmDisplayFrequency);
            }

            if (switchedPhysical)
            {
                int32_t appliedPct = 0;
                if (scalePercent > 0)
                {
                    if (SetDpiScalePercent(m_OriginalGdiDeviceName, scalePercent, &appliedPct))
                    {
                        m_DpiModified = true;
                        m_AppliedScalePercent = appliedPct;
                    }
                }
                else if (m_DpiModified)
                {
                    RestoreSavedDpiScalesLocked();
                }

                m_Backend = ActiveBackend::Physical;
                m_RequestedMode = mode;
                m_AppliedWidth = targetWidth;
                m_AppliedHeight = targetHeight;
                m_AppliedRefreshHz = static_cast<int32_t>(nativeMode.dmDisplayFrequency);

                res.status = HostDisplayMatchStatus::AppliedPhysical;
                res.topologyOrModeChanged = !alreadyTarget || exitedVirtual;
                res.displayIndex = FindDxgiDisplayIndexByDeviceName(m_OriginalGdiDeviceName);
                res.targetDeviceName = m_OriginalGdiDeviceName;
                res.appliedWidth = targetWidth;
                res.appliedHeight = targetHeight;
                res.appliedScalePercent = m_AppliedScalePercent;
                return res;
            }
        }

        // If user explicitly picked a Custom host resolution that failed to apply, don't force VDD.
        if (mode == proto::DisplayResolutionMode::Custom)
        {
            res.status = HostDisplayMatchStatus::Failed;
            res.topologyOrModeChanged = false;
            res.displayIndex = m_OriginalDisplayIndex;
            return res;
        }

        // Priority 2 (FollowClient only): Physical monitor lacks the tablet/phone resolution ->
        // Create OsmiumVdd virtual display and switch Windows topology to VIRTUAL DISPLAY ONLY
        // (blacking out physical displays so all windows and desktop move onto the virtual display).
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
            const bool exitedVirtual = UnplugVirtualAndRestoreTopologyLocked(beforeTopologyChange);
            const bool restoredPhysical = RestorePhysicalDevModeLocked();
            res.status = HostDisplayMatchStatus::VddUnavailable;
            res.topologyOrModeChanged = exitedVirtual || restoredPhysical;
            res.displayIndex = m_OriginalDisplayIndex;
            res.targetDeviceName = L"";
            return res;
        }

        // Cleanly tear down any previous virtual display or modified physical mode before plugging the new one.
        UnplugVirtualAndRestoreTopologyLocked(beforeTopologyChange);
        RestorePhysicalDevModeLocked();
        if (beforeTopologyChange)
        {
            beforeTopologyChange();
        }

        OsmiumVirtualDisplayInfo vddInfo{};
        // Plug virtual display at >=144Hz (up to 240Hz) so switching 60/90/120/144 FPS never gets
        // clamped to 60Hz by HostCapture::GetRefreshRate() or requires re-plugging the display.
        int vddHz = std::clamp(std::max(targetRefreshHz, 144), 60, 240);
        bool plugged = vdd.PlugDisplay(targetWidth, targetHeight, vddHz, 0, 0, vddInfo);
        if (!plugged && vddHz > targetRefreshHz)
        {
            vddHz = std::clamp(targetRefreshHz, 30, 240);
            plugged = vdd.PlugDisplay(targetWidth, targetHeight, vddHz, 0, 0, vddInfo);
        }
        if (!plugged)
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
        m_VirtualDeviceName = Utf8ToWide(vddInfo.deviceName);

        // Switch Windows display topology to exclusive virtual display (hide/deactivate physical monitors).
        if (!SwitchToExclusiveVirtualTopologyLocked(m_VirtualDeviceName, targetWidth, targetHeight, vddHz))
        {
            OSM_LOG_WARN("Exclusive virtual display topology switch failed; unplugging virtual display slot=%u to avoid capturing a blank extended desktop",
                         m_VirtualSlotId);
            vdd.UnplugDisplay(m_VirtualSlotId);
            m_HasVirtualSlot = false;
            m_VirtualSlotId = 0;
            m_VirtualDeviceName.clear();
            m_VirtualDisplayIndex = -1;
            RestoreSavedTopologyLocked();
            RestorePhysicalDevModeLocked();
            res.status = HostDisplayMatchStatus::Failed;
            res.topologyOrModeChanged = true;
            res.displayIndex = m_OriginalDisplayIndex;
            res.targetDeviceName = L"";
            return res;
        }

        // Refresh DXGI display index after topology switch (becomes 0 when sole active display).
        m_VirtualDisplayIndex = FindDxgiDisplayIndexByDeviceName(m_VirtualDeviceName);

        // Apply Windows DPI scaling (e.g. default 150%) on the virtual display.
        const int32_t effectiveScale = (scalePercent > 0) ? scalePercent : 150;
        int32_t appliedPct = 0;
        if (SetDpiScalePercent(m_VirtualDeviceName, effectiveScale, &appliedPct))
        {
            m_DpiModified = true;
            m_AppliedScalePercent = appliedPct;
        }

        m_Backend = ActiveBackend::Virtual;
        m_RequestedMode = mode;
        m_AppliedWidth = targetWidth;
        m_AppliedHeight = targetHeight;
        m_AppliedRefreshHz = vddHz;

        OSM_LOG_INFO("Activated exclusive virtual display %ls (slot=%u, idx=%d, %dx%d@%dHz, dpi=%d%%)",
                     m_VirtualDeviceName.c_str(),
                     m_VirtualSlotId,
                     m_VirtualDisplayIndex,
                     targetWidth,
                     targetHeight,
                     vddHz,
                     m_AppliedScalePercent);

        res.status = HostDisplayMatchStatus::AppliedVirtual;
        res.topologyOrModeChanged = true;
        res.displayIndex = m_VirtualDisplayIndex;
        res.targetDeviceName = m_VirtualDeviceName;
        res.appliedWidth = targetWidth;
        res.appliedHeight = targetHeight;
        res.appliedScalePercent = m_AppliedScalePercent;
        return res;
    }

    HostDisplayMatchResult HostDisplayModeController::Restore(const std::function<void()>& beforeTopologyChange)
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        HostDisplayMatchResult res{};
        res.displayIndex = m_OriginalDisplayIndex;

        bool changed = false;
        if (m_HasVirtualSlot || m_TopologyModified || m_Backend == ActiveBackend::Virtual)
        {
            if (UnplugVirtualAndRestoreTopologyLocked(beforeTopologyChange))
            {
                changed = true;
            }
        }
        if (m_PhysicalDevModeModified)
        {
            if (RestorePhysicalDevModeLocked())
            {
                changed = true;
            }
        }
        const bool hadTopologyOrDpi = m_DpiModified || m_TopologyModified || changed;
        if (hadTopologyOrDpi)
        {
            RestoreSavedDpiScalesLocked();
        }

        if (m_HasOriginalSnapshot)
        {
            ReleaseGlobalSnapshotRef();
        }

        m_HasOriginalSnapshot = false;
        m_OriginalGdiDeviceName.clear();
        std::memset(&m_OriginalDevMode, 0, sizeof(m_OriginalDevMode));
        m_CachedNativeResolutions.clear();
        m_SavedPaths.clear();
        m_SavedModes.clear();
        m_SavedDpiScales.clear();
        m_AppliedWidth = 0;
        m_AppliedHeight = 0;
        m_AppliedRefreshHz = 0;
        m_AppliedScalePercent = 0;
        m_Backend = ActiveBackend::None;
        m_RequestedMode = proto::DisplayResolutionMode::FollowHost;

        res.status = changed ? HostDisplayMatchStatus::Restored : HostDisplayMatchStatus::Unchanged;
        res.topologyOrModeChanged = changed;
        return res;
    }
}
