#include "VirtualDisplayManager.h"
#include "DriverSetupHelper.h"
#include "HostCapture.h"
#include "HostSystemAgent.h"
#include "../../osmium-vdd/OsmiumVddShared.h"

#include <setupapi.h>
#include <algorithm>
#include <cstring>
#include <vector>

#pragma comment(lib, "setupapi.lib")

namespace osmium
{
    namespace
    {
        bool LuidsEqual(LUID a, LUID b)
        {
            return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
        }

        bool QuerySourceGdiName(LUID adapterId, UINT32 sourceId, std::wstring& outName)
        {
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

        bool FindActivePathForTarget(
            LUID adapterLuid,
            UINT targetId,
            DISPLAYCONFIG_PATH_INFO& outPath,
            std::wstring& outGdiName)
        {
            UINT32 numPaths = 0, numModes = 0;
            if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &numPaths, &numModes) != ERROR_SUCCESS || numPaths == 0)
            {
                return false;
            }
            std::vector<DISPLAYCONFIG_PATH_INFO> paths(numPaths);
            std::vector<DISPLAYCONFIG_MODE_INFO> modes(numModes);
            if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &numPaths, paths.data(), &numModes, modes.data(), nullptr) != ERROR_SUCCESS)
            {
                return false;
            }
            for (UINT32 i = 0; i < numPaths; ++i)
            {
                if (LuidsEqual(paths[i].targetInfo.adapterId, adapterLuid) &&
                    paths[i].targetInfo.id == targetId &&
                    (paths[i].flags & DISPLAYCONFIG_PATH_ACTIVE) != 0)
                {
                    if (QuerySourceGdiName(paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id, outGdiName))
                    {
                        outPath = paths[i];
                        return true;
                    }
                }
            }
            return false;
        }

        bool TryExtendWithTarget(LUID adapterLuid, UINT targetId, int width, int height, int refreshHz)
        {
            UINT32 allPathCount = 0, allModeCount = 0;
            if (GetDisplayConfigBufferSizes(QDC_ALL_PATHS, &allPathCount, &allModeCount) != ERROR_SUCCESS || allPathCount == 0)
            {
                return false;
            }
            std::vector<DISPLAYCONFIG_PATH_INFO> allPaths(allPathCount);
            std::vector<DISPLAYCONFIG_MODE_INFO> allModes(allModeCount);
            if (QueryDisplayConfig(QDC_ALL_PATHS, &allPathCount, allPaths.data(), &allModeCount, allModes.data(), nullptr) != ERROR_SUCCESS)
            {
                return false;
            }

            UINT32 activePathCount = 0, activeModeCount = 0;
            if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &activePathCount, &activeModeCount) != ERROR_SUCCESS)
            {
                return false;
            }
            std::vector<DISPLAYCONFIG_PATH_INFO> activePaths(activePathCount);
            std::vector<DISPLAYCONFIG_MODE_INFO> activeModes(activeModeCount);
            if (activePathCount > 0 &&
                QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &activePathCount, activePaths.data(), &activeModeCount, activeModes.data(), nullptr) != ERROR_SUCCESS)
            {
                return false;
            }

            for (const auto& p : activePaths)
            {
                if (LuidsEqual(p.targetInfo.adapterId, adapterLuid) && p.targetInfo.id == targetId)
                {
                    return true;
                }
            }

            auto isSourceUsed = [&](LUID srcAdapter, UINT32 srcId) -> bool
            {
                for (const auto& p : activePaths)
                {
                    if (LuidsEqual(p.sourceInfo.adapterId, srcAdapter) && p.sourceInfo.id == srcId)
                    {
                        return true;
                    }
                }
                return false;
            };

            const DISPLAYCONFIG_PATH_INFO* candidate = nullptr;
            for (const auto& p : allPaths)
            {
                if (LuidsEqual(p.targetInfo.adapterId, adapterLuid) &&
                    p.targetInfo.id == targetId &&
                    p.targetInfo.targetAvailable)
                {
                    if (!isSourceUsed(p.sourceInfo.adapterId, p.sourceInfo.id))
                    {
                        candidate = &p;
                        break;
                    }
                }
            }
            if (!candidate)
            {
                return false;
            }

            LONG maxRightX = 0;
            for (const auto& p : activePaths)
            {
                if (p.sourceInfo.modeInfoIdx < activeModes.size() &&
                    activeModes[p.sourceInfo.modeInfoIdx].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
                {
                    const auto& sm = activeModes[p.sourceInfo.modeInfoIdx].sourceMode;
                    maxRightX = std::max(maxRightX, sm.position.x + static_cast<LONG>(sm.width));
                }
            }

            DISPLAYCONFIG_PATH_INFO newPath = *candidate;
            newPath.flags = DISPLAYCONFIG_PATH_ACTIVE;
            newPath.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            newPath.targetInfo.refreshRate.Numerator = static_cast<UINT32>(refreshHz);
            newPath.targetInfo.refreshRate.Denominator = 1;
            newPath.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
            newPath.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
            newPath.targetInfo.scaling = DISPLAYCONFIG_SCALING_IDENTITY;

            DISPLAYCONFIG_MODE_INFO newSrcMode{};
            newSrcMode.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
            newSrcMode.id = newPath.sourceInfo.id;
            newSrcMode.adapterId = newPath.sourceInfo.adapterId;
            newSrcMode.sourceMode.width = static_cast<UINT32>(width);
            newSrcMode.sourceMode.height = static_cast<UINT32>(height);
            newSrcMode.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
            newSrcMode.sourceMode.position.x = maxRightX;
            newSrcMode.sourceMode.position.y = 0;

            newPath.sourceInfo.modeInfoIdx = static_cast<UINT32>(activeModes.size());
            activeModes.push_back(newSrcMode);
            activePaths.push_back(newPath);

            LONG rc = ERROR_ACCESS_DENIED;
            HostSystemAgent::RunOnInputDesktop([&]()
            {
                rc = SetDisplayConfig(
                    static_cast<UINT32>(activePaths.size()),
                    activePaths.data(),
                    static_cast<UINT32>(activeModes.size()),
                    activeModes.data(),
                    SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_SAVE_TO_DATABASE);
                if (rc == ERROR_SUCCESS) return;
                OSM_LOG_WARN("SetDisplayConfig explicit extend returned %ld; trying SDC_TOPOLOGY_EXTEND fallback", rc);
                rc = SetDisplayConfig(0, nullptr, 0, nullptr, SDC_TOPOLOGY_EXTEND | SDC_APPLY);
            });
            return rc == ERROR_SUCCESS;
        }

        void EnsureDisplayModeMatches(const std::wstring& gdiDeviceName, int width, int height, int refreshHz)
        {
            DEVMODEW cur{};
            cur.dmSize = sizeof(cur);
            if (!EnumDisplaySettingsExW(gdiDeviceName.c_str(), ENUM_CURRENT_SETTINGS, &cur, 0))
            {
                return;
            }

            if (static_cast<int>(cur.dmPelsWidth) == width &&
                static_cast<int>(cur.dmPelsHeight) == height &&
                (refreshHz <= 0 || static_cast<int>(cur.dmDisplayFrequency) == refreshHz))
            {
                return;
            }

            DEVMODEW desired = cur;
            desired.dmPelsWidth = static_cast<DWORD>(width);
            desired.dmPelsHeight = static_cast<DWORD>(height);
            desired.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
            if (refreshHz >= 30 && refreshHz <= 240)
            {
                desired.dmDisplayFrequency = static_cast<DWORD>(refreshHz);
                desired.dmFields |= DM_DISPLAYFREQUENCY;
            }

            LONG rc = DISP_CHANGE_FAILED;
            HostSystemAgent::RunOnInputDesktop([&]()
            {
                rc = ChangeDisplaySettingsExW(
                    gdiDeviceName.c_str(), &desired, nullptr, CDS_UPDATEREGISTRY | CDS_GLOBAL, nullptr);
                if (rc != DISP_CHANGE_SUCCESSFUL && (desired.dmFields & DM_DISPLAYFREQUENCY) != 0)
                {
                    desired.dmFields &= ~DM_DISPLAYFREQUENCY;
                    rc = ChangeDisplaySettingsExW(
                        gdiDeviceName.c_str(), &desired, nullptr, CDS_UPDATEREGISTRY | CDS_GLOBAL, nullptr);
                }
            });
            if (rc != DISP_CHANGE_SUCCESSFUL)
            {
                OSM_LOG_WARN("ChangeDisplaySettingsExW(%ls, %dx%d@%d) returned %ld",
                             gdiDeviceName.c_str(), width, height, refreshHz, rc);
            }
        }
    }

    VirtualDisplayManager& VirtualDisplayManager::Instance()
    {
        static VirtualDisplayManager s_Instance;
        return s_Instance;
    }

    VirtualDisplayManager::~VirtualDisplayManager()
    {
        UnplugAll();
    }

    HANDLE VirtualDisplayManager::OpenDeviceHandle()
    {
        HDEVINFO devInfo = SetupDiGetClassDevsW(
            &GUID_DEVINTERFACE_OSMIUM_VDD,
            nullptr,
            nullptr,
            DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (devInfo == INVALID_HANDLE_VALUE)
        {
            return INVALID_HANDLE_VALUE;
        }

        HANDLE result = INVALID_HANDLE_VALUE;
        SP_DEVICE_INTERFACE_DATA ifData{};
        ifData.cbSize = sizeof(ifData);
        if (SetupDiEnumDeviceInterfaces(devInfo, nullptr, &GUID_DEVINTERFACE_OSMIUM_VDD, 0, &ifData))
        {
            DWORD reqSize = 0;
            SetupDiGetDeviceInterfaceDetailW(devInfo, &ifData, nullptr, 0, &reqSize, nullptr);
            if (reqSize > 0)
            {
                std::vector<BYTE> buf(reqSize);
                auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(buf.data());
                detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
                if (SetupDiGetDeviceInterfaceDetailW(devInfo, &ifData, detail, reqSize, nullptr, nullptr))
                {
                    result = CreateFileW(
                        detail->DevicePath,
                        GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        nullptr,
                        OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL,
                        nullptr);
                }
            }
        }

        SetupDiDestroyDeviceInfoList(devInfo);
        return result;
    }

    bool VirtualDisplayManager::IsDriverInstalled(bool* outIsRunning)
    {
        return DriverSetupHelper::IsDeviceInstalled(OSMIUM_VDD_HARDWARE_ID, outIsRunning);
    }

    bool VirtualDisplayManager::IsDriverReady(uint32_t* outActiveCount)
    {
        if (outActiveCount) *outActiveCount = 0;

        HANDLE hDev = OpenDeviceHandle();
        if (hDev == INVALID_HANDLE_VALUE)
        {
            return false;
        }

        OsmiumVddStatusResponse status{};
        DWORD bytesRet = 0;
        BOOL ok = DeviceIoControl(
            hDev,
            IOCTL_OSMIUM_VDD_QUERY_STATUS,
            nullptr, 0,
            &status, sizeof(status),
            &bytesRet,
            nullptr);
        CloseHandle(hDev);

        if (!ok || bytesRet < sizeof(status))
        {
            return false;
        }

        if (outActiveCount) *outActiveCount = status.activeCount;
        return status.adapterReady != 0;
    }

    bool VirtualDisplayManager::EnsureDriverInstalled()
    {
        if (IsDriverReady())
        {
            return true;
        }

        if (!DriverSetupHelper::IsProcessElevated())
        {
            return DriverSetupHelper::RunElevatedSelfArgs(L"--install-vdd", 60000) && IsDriverReady();
        }

        const std::wstring baseDir = DriverSetupHelper::GetDriversBaseDir() + L"\\osmium_vdd";
        const std::wstring infPath = baseDir + L"\\" + OSMIUM_VDD_INF_NAME;
        const std::wstring catPath = baseDir + L"\\osmiumvdd.cat";

        if (!DriverSetupHelper::InstallRootDriver(infPath, OSMIUM_VDD_HARDWARE_ID, catPath))
        {
            OSM_LOG_ERROR("Failed to install OsmiumVdd driver from %ls", infPath.c_str());
            return false;
        }

        for (int attempt = 0; attempt < 40; ++attempt)
        {
            if (IsDriverReady())
            {
                OSM_LOG_INFO("OsmiumVdd driver installed and adapter ready");
                return true;
            }
            Sleep(150);
        }

        OSM_LOG_WARN("OsmiumVdd driver installed, but adapter did not report ready within timeout");
        return IsDriverReady();
    }

    bool VirtualDisplayManager::UninstallDriver()
    {
        UnplugAll();
        if (!DriverSetupHelper::IsProcessElevated())
        {
            return DriverSetupHelper::RunElevatedSelfArgs(L"--uninstall-vdd", 60000);
        }
        return DriverSetupHelper::UninstallRootDriver(OSMIUM_VDD_HARDWARE_ID, OSMIUM_VDD_INF_NAME);
    }

    void VirtualDisplayManager::EnsureHeartbeatStartedLocked()
    {
        if (m_HeartbeatThread.joinable())
        {
            return;
        }
        m_HeartbeatStop.store(false);
        m_HeartbeatWakeEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        m_HeartbeatThread = std::thread(&VirtualDisplayManager::HeartbeatLoop, this);
    }

    void VirtualDisplayManager::StopHeartbeatThread()
    {
        m_HeartbeatStop.store(true);
        HANDLE wake = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            wake = m_HeartbeatWakeEvent;
        }
        if (wake)
        {
            SetEvent(wake);
        }
        if (m_HeartbeatThread.joinable())
        {
            m_HeartbeatThread.join();
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (m_HeartbeatWakeEvent)
        {
            CloseHandle(m_HeartbeatWakeEvent);
            m_HeartbeatWakeEvent = nullptr;
        }
    }

    void VirtualDisplayManager::HeartbeatLoop()
    {
        while (!m_HeartbeatStop.load())
        {
            uint32_t mask = 0;
            HANDLE wake = nullptr;
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                for (uint32_t slotId : m_ActiveSlots)
                {
                    if (slotId < OSMIUM_VDD_MAX_MONITORS)
                    {
                        mask |= (1U << slotId);
                    }
                }
                wake = m_HeartbeatWakeEvent;
            }

            if (mask != 0)
            {
                HANDLE hDev = OpenDeviceHandle();
                if (hDev != INVALID_HANDLE_VALUE)
                {
                    OsmiumVddHeartbeatRequest req{};
                    req.structSize = sizeof(req);
                    req.slotMask = mask;
                    req.leaseMs = 20000;
                    DWORD bytesRet = 0;
                    DeviceIoControl(
                        hDev,
                        IOCTL_OSMIUM_VDD_HEARTBEAT,
                        &req, sizeof(req),
                        nullptr, 0,
                        &bytesRet,
                        nullptr);
                    CloseHandle(hDev);
                }
            }

            if (wake)
            {
                WaitForSingleObject(wake, 3000);
            }
            else
            {
                Sleep(3000);
            }
        }
    }

    bool VirtualDisplayManager::ActivateAndLocateDisplay(
        LUID adapterLuid,
        UINT targetId,
        int width,
        int height,
        int refreshHz,
        OsmiumVirtualDisplayInfo& outInfo)
    {
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

        bool triedExtend = false;
        uint64_t lastExtendAttemptMs = 0;
        const uint64_t startMs = NowMillis();

        while (NowMillis() - startMs < 6000ULL)
        {
            DISPLAYCONFIG_PATH_INFO activePath{};
            std::wstring gdiName;
            if (!FindActivePathForTarget(adapterLuid, targetId, activePath, gdiName))
            {
                const uint64_t nowMs = NowMillis();
                if (!triedExtend || (nowMs - lastExtendAttemptMs) >= 800ULL)
                {
                    triedExtend = true;
                    lastExtendAttemptMs = nowMs;
                    TryExtendWithTarget(adapterLuid, targetId, width, height, refreshHz);
                }
                Sleep(120);
                continue;
            }

            EnsureDisplayModeMatches(gdiName, width, height, refreshHz);

            char utf8Gdi[128]{};
            WideCharToMultiByte(CP_UTF8, 0, gdiName.c_str(), -1, utf8Gdi, sizeof(utf8Gdi), nullptr, nullptr);

            auto displays = HostCapture::EnumerateDisplays();
            for (const auto& d : displays)
            {
                if (utf8Gdi[0] != '\0' && std::strstr(d.name, utf8Gdi) != nullptr && d.width > 0 && d.height > 0)
                {
                    outInfo.displayIndex = d.index;
                    outInfo.width = d.width;
                    outInfo.height = d.height;
                    outInfo.refreshRate = d.refreshRate > 0 ? d.refreshRate : refreshHz;
                    outInfo.left = d.left;
                    outInfo.top = d.top;
                    CopyStringSafe(outInfo.deviceName, sizeof(outInfo.deviceName), utf8Gdi);
                    return true;
                }
            }

            Sleep(120);
        }

        return false;
    }

    bool VirtualDisplayManager::PlugDisplay(
        int width,
        int height,
        int refreshHz,
        int physicalWidthMm,
        int physicalHeightMm,
        OsmiumVirtualDisplayInfo& outInfo)
    {
        memset(&outInfo, 0, sizeof(outInfo));

        width = std::clamp(width, 320, 7680) & ~1;
        height = std::clamp(height, 320, 4320) & ~1;
        refreshHz = std::clamp(refreshHz > 0 ? refreshHz : 60, 30, 240);

        HANDLE hDev = OpenDeviceHandle();
        if (hDev == INVALID_HANDLE_VALUE)
        {
            OSM_LOG_ERROR("VirtualDisplayManager::PlugDisplay failed: OsmiumVdd device interface unavailable");
            return false;
        }

        OsmiumVddPlugRequest req{};
        req.structSize = sizeof(req);
        req.width = static_cast<uint32_t>(width);
        req.height = static_cast<uint32_t>(height);
        req.refreshHz = static_cast<uint32_t>(refreshHz);
        req.physicalWidthMm = physicalWidthMm > 0 ? static_cast<uint32_t>(physicalWidthMm) : 0U;
        req.physicalHeightMm = physicalHeightMm > 0 ? static_cast<uint32_t>(physicalHeightMm) : 0U;
        req.leaseMs = 20000;

        OsmiumVddPlugResponse resp{};
        DWORD bytesRet = 0;
        BOOL ok = DeviceIoControl(
            hDev,
            IOCTL_OSMIUM_VDD_PLUG_MONITOR,
            &req, sizeof(req),
            &resp, sizeof(resp),
            &bytesRet,
            nullptr);
        DWORD err = GetLastError();
        CloseHandle(hDev);

        if (!ok || bytesRet < sizeof(resp))
        {
            OSM_LOG_ERROR("IOCTL_OSMIUM_VDD_PLUG_MONITOR failed (err=%lu)", err);
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_ActiveSlots.insert(resp.slotId);
            EnsureHeartbeatStartedLocked();
        }

        LUID adapterLuid{};
        adapterLuid.LowPart = resp.adapterLuidLow;
        adapterLuid.HighPart = resp.adapterLuidHigh;

        outInfo.slotId = resp.slotId;
        if (!ActivateAndLocateDisplay(adapterLuid, resp.targetId, width, height, refreshHz, outInfo))
        {
            OSM_LOG_ERROR("Virtual display slot %u arrived, but failed to activate/locate in Windows display topology",
                          resp.slotId);
            UnplugDisplay(resp.slotId);
            return false;
        }

        OSM_LOG_INFO("Plugged virtual extended display slot=%u -> %s (index=%d, %dx%d@%dHz, pos=%d,%d)",
                     outInfo.slotId, outInfo.deviceName, outInfo.displayIndex,
                     outInfo.width, outInfo.height, outInfo.refreshRate,
                     outInfo.left, outInfo.top);
        return true;
    }

    bool VirtualDisplayManager::UnplugDisplay(uint32_t slotId)
    {
        bool shouldStopHeartbeat = false;
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_ActiveSlots.erase(slotId);
            shouldStopHeartbeat = m_ActiveSlots.empty();
        }

        HANDLE hDev = OpenDeviceHandle();
        bool ok = false;
        if (hDev != INVALID_HANDLE_VALUE)
        {
            OsmiumVddUnplugRequest req{};
            req.structSize = sizeof(req);
            req.slotId = slotId;
            DWORD bytesRet = 0;
            ok = DeviceIoControl(
                hDev,
                IOCTL_OSMIUM_VDD_UNPLUG_MONITOR,
                &req, sizeof(req),
                nullptr, 0,
                &bytesRet,
                nullptr) != FALSE;
            CloseHandle(hDev);
        }

        if (shouldStopHeartbeat)
        {
            StopHeartbeatThread();
        }

        OSM_LOG_INFO("Unplugged virtual extended display slot=%u (ok=%d)", slotId, ok ? 1 : 0);
        return ok;
    }

    void VirtualDisplayManager::UnplugAll()
    {
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_ActiveSlots.clear();
        }
        StopHeartbeatThread();

        HANDLE hDev = OpenDeviceHandle();
        if (hDev != INVALID_HANDLE_VALUE)
        {
            DWORD bytesRet = 0;
            DeviceIoControl(
                hDev,
                IOCTL_OSMIUM_VDD_UNPLUG_ALL,
                nullptr, 0,
                nullptr, 0,
                &bytesRet,
                nullptr);
            CloseHandle(hDev);
        }
    }
}
