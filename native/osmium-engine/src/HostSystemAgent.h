#pragma once

#include "OsmiumCommon.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace osmium
{
    constexpr uint32_t kAgentInputMagic = 0x494D534Fu;

    enum class AgentInputOp : uint8_t
    {
        Ping = 1,
        SetDisplayRect = 2,
        InjectPacket = 3,
        ReleaseAllInputs = 4,
        CaptureSecureDesktop = 5
    };

#pragma pack(push, 1)
    struct AgentInputMsgHeader
    {
        uint32_t magic;
        uint8_t op;
        uint8_t reserved[3];
        uint32_t payloadLen;
    };

    struct AgentCaptureRequest
    {
        RECT src;
        uint8_t drawCursor;
    };


    struct AgentCaptureReply
    {
        uint32_t magic;
        int32_t width;
        int32_t height;
        uint32_t bytes;
    };
#pragma pack(pop)


    class AgentSecureDesktopCapture
    {
    public:
        AgentSecureDesktopCapture() = default;
        ~AgentSecureDesktopCapture();
        AgentSecureDesktopCapture(const AgentSecureDesktopCapture&) = delete;
        AgentSecureDesktopCapture& operator=(const AgentSecureDesktopCapture&) = delete;

        bool Capture(RECT src, bool drawCursor, std::vector<uint8_t>& outPixels);

    private:
        bool Connect();
        void Close();
        void LogCaptureFailure();
        bool Transfer(void* buf, DWORD len, bool write, DWORD* outDone, bool* outMore);

        HANDLE m_Pipe = INVALID_HANDLE_VALUE;
        HANDLE m_Event = nullptr;
        uint64_t m_LastConnectMs = 0;
        uint64_t m_LastFailureLogMs = 0;
        uint64_t m_FailureCount = 0;
    };

    class HostSystemAgent
    {
    public:
        HostSystemAgent() = default;
        ~HostSystemAgent();

        static bool SyncThreadDesktopToInput(HDESK* inOutLastDesk = nullptr, ACCESS_MASK additionalAccess = 0);
        // Runs fn on the active input desktop (Winlogon when locked, Default otherwise)
        // using a clean short-lived worker thread when on a secure desktop so the
        // caller's thread desktop is never disturbed. Returns true if attached cleanly.
        static bool RunOnInputDesktop(const std::function<void()>& fn);
        static bool IsSessionLocked();
        static bool IsInputDesktopSecure();
        static bool IsSmartFullscreenOrCursorLocked(RECT targetDisplayRect);

        bool SendCtrlAltDel();
        bool OpenTaskManager();

        void ResetOnDisconnect();

        static int RunSystemServiceMain();
        static int RunOneShotSasServiceMain();
        static int RunInputAgentMain();

        static bool InstallSystemService();
        static bool UninstallSystemService();
        static bool IsSystemServiceRunning();

        static std::wstring GetInputAgentPipeName(DWORD sessionId);
        static bool RequestServiceEnsureInputAgent(DWORD timeoutMs = 2000);

    private:
        bool EnsureSoftwareSasPolicyEnabled();
        void RestoreSoftwareSasPolicy();
        bool InvokeSasViaLocalSystemHelper();

        bool m_ModifiedSasReg = false;
        bool m_HadOrigSasVal = false;
        DWORD m_OrigSasVal = 0;
    };
}
