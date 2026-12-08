using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Serialization;
using Osmium.Core.Interop;
using Osmium.Core.Models;
using Osmium.Core.Services;

namespace Osmium.Core.Network;

public sealed class HostStatusDisplayDto
{
    [JsonPropertyName("index")]
    public int Index
    {
        get;
        set;
    }

    [JsonPropertyName("width")]
    public int Width
    {
        get;
        set;
    }

    [JsonPropertyName("height")]
    public int Height
    {
        get;
        set;
    }

    [JsonPropertyName("refreshRate")]
    public int RefreshRate
    {
        get;
        set;
    }

    [JsonPropertyName("isPrimary")]
    public bool IsPrimary
    {
        get;
        set;
    }

    [JsonPropertyName("name")]
    public string Name
    {
        get;
        set;
    } = string.Empty;

    [JsonPropertyName("deviceName")]
    public string DeviceName
    {
        get;
        set;
    } = string.Empty;
}

public sealed class HostSessionStatusDto
{
    [JsonPropertyName("transportRoute")]
    public int TransportRoute { get; set; }

    [JsonPropertyName("activeDisplayIndex")]
    public int ActiveDisplayIndex
    {
        get;
        set;
    }

    [JsonPropertyName("nativeWidth")]
    public int NativeWidth
    {
        get;
        set;
    }

    [JsonPropertyName("nativeHeight")]
    public int NativeHeight
    {
        get;
        set;
    }

    [JsonPropertyName("streamWidth")]
    public int StreamWidth
    {
        get;
        set;
    }

    [JsonPropertyName("streamHeight")]
    public int StreamHeight
    {
        get;
        set;
    }

    [JsonPropertyName("fps")]
    public int Fps
    {
        get;
        set;
    }

    [JsonPropertyName("bitrateKbps")]
    public int BitrateKbps
    {
        get;
        set;
    }

    [JsonPropertyName("hostHdrEnabled")]
    public bool HostHdrEnabled
    {
        get;
        set;
    }

    [JsonPropertyName("hdr")]
    public bool Hdr
    {
        get;
        set;
    }

    [JsonPropertyName("yuv444")]
    public bool Yuv444
    {
        get;
        set;
    }

    [JsonPropertyName("mouseMode")]
    public int MouseMode
    {
        get;
        set;
    }

    [JsonPropertyName("virtualMouseEngaged")]
    public bool VirtualMouseEngaged
    {
        get;
        set;
    }

    [JsonPropertyName("virtualMouseHardware")]
    public bool VirtualMouseHardware
    {
        get;
        set;
    }

    [JsonPropertyName("smartFullscreenEngaged")]
    public bool SmartFullscreenEngaged
    {
        get;
        set;
    }

    [JsonPropertyName("virtualSpeakerActive")]
    public bool VirtualSpeakerActive
    {
        get;
        set;
    }

    [JsonPropertyName("virtualMicActive")]
    public bool VirtualMicActive
    {
        get;
        set;
    }

    [JsonPropertyName("screenLocked")]
    public bool ScreenLocked
    {
        get;
        set;
    }

    [JsonPropertyName("secureDesktopActive")]
    public bool SecureDesktopActive { get; set; }

    [JsonIgnore]
    public bool RequiresSecureDesktopInput => ScreenLocked || SecureDesktopActive;

    [JsonPropertyName("allowPrivacyScreen")]
    public bool AllowPrivacyScreen
    {
        get;
        set;
    }

    [JsonPropertyName("privacyScreenActive")]
    public bool PrivacyScreenActive
    {
        get;
        set;
    }

    [JsonPropertyName("hasUsbIpDriver")]
    public bool HasUsbIpDriver
    {
        get;
        set;
    }

    [JsonPropertyName("allowRemoteDriverMgmt")]
    public bool AllowRemoteDriverMgmt
    {
        get;
        set;
    } = true;

    [JsonPropertyName("lastAction")]
    public string LastAction
    {
        get;
        set;
    } = string.Empty;

    [JsonPropertyName("lastActionSeq")]
    public uint LastActionSeq
    {
        get;
        set;
    }

    [JsonPropertyName("displays")]
    public List<HostStatusDisplayDto> Displays
    {
        get;
        set;
    } = [];
}

public sealed class RemoteSessionLaunchArgs
{
    public required IntPtr Transport
    {
        get;
        init;
    }

    public required string SessionId
    {
        get;
        init;
    }

    public required string TargetDeviceId
    {
        get;
        init;
    }

    public required string HostName
    {
        get;
        init;
    }

    public string TargetDeviceName
    {
        get;
        init;
    } = string.Empty;

    public required int TransportRoute
    {
        get;
        init;
    }

    public required string ActiveEndpoint
    {
        get;
        init;
    }

    public Func<RelayConnectionInfo?>? GetVideoRelayInfo { get; init; }
    public Func<RelayConnectionInfo?>? GetAudioRelayInfo { get; init; }

    public required string SignalingServerUrl
    {
        get;
        init;
    }

    public required string SignalingServerHost
    {
        get;
        init;
    }

    public required string SignalingServerIp
    {
        get;
        init;
    }

    public required OsmiumClientConfig InitialConfig
    {
        get;
        init;
    }

    public bool KcpEnabled
    {
        get;
        init;
    }

    public bool Encrypted { get; init; }

    public bool ChatSupported
    {
        get;
        init;
    }

    public Action<IntPtr>? OnClientHandleReady
    {
        get;
        init;
    }
}

public sealed class HostSessionActiveInfo
{
    public required string SessionId
    {
        get;
        init;
    }

    public required string PeerDeviceId
    {
        get;
        init;
    }

    public required string PeerName
    {
        get;
        init;
    }

    public string? ControllerUserId
    {
        get;
        init;
    }

    public string ControllerDeviceName
    {
        get;
        init;
    } = string.Empty;

    public bool IsSameAccount
    {
        get;
        init;
    }

    public string ControllerDisplayName
    {
        get;
        init;
    } = string.Empty;

    public string HostDisplayName
    {
        get;
        init;
    } = string.Empty;

    public required string ActiveEndpoint
    {
        get;
        init;
    }

    public required int TransportRoute
    {
        get;
        init;
    }

    public bool ChatSupported
    {
        get;
        init;
    }
}

public sealed class RemoteChatSessionContext
{
    public required string SessionId { get; init; }
    public required bool IsHost { get; init; }
    public required string PeerDeviceId { get; init; }
    public required string PeerName { get; init; }
    public required bool ChatSupported { get; init; }
    public required byte[] ChatSessionToken16 { get; init; }
    public required byte[] ChatAesKey32 { get; init; }
    public string StunHost { get; init; } = string.Empty;
    public ushort StunPort { get; init; }
    public bool SamePublicNetwork { get; init; }

    public void ZeroKeys()
    {
        CryptographicOperations.ZeroMemory(ChatSessionToken16);
        CryptographicOperations.ZeroMemory(ChatAesKey32);
    }
}

/// <summary>
/// Per-connect UI callbacks. The global <see cref="P2PCoordinator.ClientStageUpdated"/> style
/// events cannot be attributed to a session, so a page that starts a connect passes its own sink
/// here; that keeps two simultaneous connects in the same process from writing into each other's
/// progress dialog (issue #28).
/// </summary>
public sealed class ClientConnectUiSink
{
    public Action<string>? Stage
    {
        get;
        init;
    }

    public Action? StreamStarted
    {
        get;
        init;
    }
}

public sealed partial class P2PCoordinator : IDisposable
{
    private sealed class ClientSessionState
    {
        public required string SessionId { get; init; }
        public required string TargetDeviceId { get; init; }
        public bool Established { get; set; }
        public bool DirectRoute { get; set; }
        public bool PeerEnded { get; set; }
    }

    private readonly SettingsService _settings;
    private readonly SignalingClient _signaling;
    private readonly AccountService _account;
    private readonly LoggingService _log;

    private readonly object _hostLock = new();
    private IntPtr _activeHostHandle = IntPtr.Zero;
    private IntPtr _activeHostTransport = IntPtr.Zero;
    private IntPtr _activeHostAudioTransport = IntPtr.Zero;
    private CloudRelayTransport? _activeHostRelay;
    private DirectRelayRecovery? _activeHostRecovery;
    private CloudRelayTransport? _activeHostAudioRelay;
    private CancellationTokenSource? _activeHostAudioCts;
    private Task? _activeHostAudioTask;
    private WebRtcPeerTransport? _activeHostWebRtc;
    private string? _activeHostSessionId;
    private string? _activeHostPeerId;
    private volatile bool _hostSessionEstablished;
    private HostSessionActiveInfo? _pendingHostSessionInfo;
    private bool _pendingHostRefreshTempCode;
    private CancellationTokenSource? _hostConfirmTimeoutCts;

    private readonly object _clientLock = new();
    // One entry per outbound (controller) session. A device may control several hosts at the same
    // time, and may also be a host while it does so (issue #28), so no single "active" slot exists.
    private readonly Dictionary<string, ClientSessionState> _clientSessions = new(StringComparer.Ordinal);
    private long _connectCooldownUntilTickMs;
    private readonly ReaderWriterLockSlim _hostNativeHandleLock = new(LockRecursionPolicy.NoRecursion);

    private OsmiumHostStatsDelegate? _hostStatsDelegate;
    private OsmiumHostEndedDelegate? _hostEndedDelegate;
    private OsmiumHostDriverConfirmDelegate? _hostDriverConfirmDelegate;
    private OsmiumAuxDataDelegate? _hostAuxDataDelegate;
    private AuxTransferChannel? _hostAuxChannel;
    private CancellationTokenSource? _hostClipboardWatchCts;
    private volatile bool _hostViewOnlySession;
    private volatile bool _hostRemoteSharedClipboardEnabled;
    private volatile bool _hostRemoteFileTransferEnabled;
    private volatile int _hostRemoteFileTransferDirection;
    private volatile int _hostRemoteMaxFileTransferMb = 256;
    private volatile int _hostRemoteMaxClipboardMb = 16;
    private long _lastHostWrittenClipboardSeq = -1;
    private byte[]? _lastHostSyncedClipboardHash;

    public Func<IncomingConnectEventArgs, Task<bool>>? ConfirmIncomingConnectionAsync
    {
        get;
        set;
    }

    public Func<bool, string, Task<bool>>? ConfirmDriverActionAsync
    {
        get;
        set;
    }

    public Func<string, string, int, CancellationToken, Task<bool>>? ConfirmPortMappingAsync { get; set; }

    public Func<RemoteSessionLaunchArgs, Task>? LaunchRemoteSessionAsync
    {
        get;
        set;
    }

    public Func<AccountChallengeInfo, Task<bool>>? SolveRemoteCaptchaAsync
    {
        get;
        set;
    }

    public Func<string, object[], string>? Localizer
    {
        get;
        set;
    }

    private string Tr(string key, string fallback, params object[] args)
    {
        if (Localizer != null)
        {
            string res = Localizer(key, args);
            if (!string.IsNullOrEmpty(res) && res != key) return res;
        }

        return args.Length > 0 ? string.Format(fallback, args) : fallback;
    }

    public event Action<HostSessionActiveInfo>? HostSessionStarted;
    public event Action<OsmiumHostStats>? HostStatsUpdated;
    public event Action<string>? HostSessionEnded;

    public event Action<string>? ClientStageUpdated;
    public event Action? ClientStreamStarted;
    public event Action<string, long>? ClientSessionEstablished;
    public event Action<OsmiumClientStats>? ClientStatsUpdated;
    public event Action<string, string>? ClientSessionEnded;
    public event Action<int>? ConnectCooldownChanged;
    public event Action? RemoteSessionStateChanged;
    public event Action<RemoteChatSessionContext?>? RemoteChatContextChanged;

    private readonly object _chatCtxLock = new();
    private readonly Dictionary<string, RemoteChatSessionContext> _chatContexts = new(StringComparer.Ordinal);
    private string? _activeChatSessionId;

    public RemoteChatSessionContext? ActiveChatContext
    {
        get
        {
            lock (_chatCtxLock)
            {
                if (string.IsNullOrEmpty(_activeChatSessionId)) return null;
                return _chatContexts.TryGetValue(_activeChatSessionId, out var ctx) ? ctx : null;
            }
        }
    }

    // Chat contexts are kept per session so a second session cannot silently take over an open
    // chat. The service (and the chat window) binds to one session at a time; that binding only
    // moves when the user opens chat from another session window.
    private void SetActiveChatContext(RemoteChatSessionContext? context)
    {
        if (context == null)
        {
            ClearActiveChatContext(null);
            return;
        }

        RemoteChatSessionContext? adopt = null;
        lock (_chatCtxLock)
        {
            if (_chatContexts.TryGetValue(context.SessionId, out var existing) &&
                !ReferenceEquals(existing, context))
            {
                existing.ZeroKeys();
            }

            _chatContexts[context.SessionId] = context;
            if (string.IsNullOrEmpty(_activeChatSessionId))
            {
                _activeChatSessionId = context.SessionId;
                adopt = context;
            }
        }

        // Only the first session adopts the service; later sessions stay available without
        // hijacking the conversation that is already open.
        if (adopt != null)
        {
            RemoteChatContextChanged?.Invoke(adopt);
        }
    }

    private void ClearActiveChatContext(string? sessionId)
    {
        RemoteChatSessionContext? cleared = null;
        bool wasActive = false;
        lock (_chatCtxLock)
        {
            if (string.IsNullOrEmpty(sessionId))
            {
                foreach (var ctx in _chatContexts.Values) ctx.ZeroKeys();
                _chatContexts.Clear();
                _activeChatSessionId = null;
                wasActive = true;
            }
            else if (_chatContexts.Remove(sessionId, out var removed))
            {
                cleared = removed;
                if (string.Equals(_activeChatSessionId, sessionId, StringComparison.Ordinal))
                {
                    _activeChatSessionId = null;
                    wasActive = true;
                }
            }
        }

        if (cleared != null && !wasActive)
        {
            cleared.ZeroKeys();
        }

        if (wasActive)
        {
            cleared?.ZeroKeys();
            RemoteChatContextChanged?.Invoke(null);
        }
    }

    /// <summary>
    /// Points the chat service at the session the user opened chat from. Returns false when that
    /// session has no chat context (unsupported or already gone).
    /// </summary>
    public bool BindChatContext(string sessionId)
    {
        RemoteChatSessionContext? target = null;
        bool changed = false;
        lock (_chatCtxLock)
        {
            if (string.IsNullOrEmpty(sessionId) || !_chatContexts.TryGetValue(sessionId, out target)) return false;
            if (!string.Equals(_activeChatSessionId, sessionId, StringComparison.Ordinal))
            {
                _activeChatSessionId = sessionId;
                changed = true;
            }
        }

        if (changed)
        {
            RemoteChatContextChanged?.Invoke(target);
        }

        return true;
    }

    public RemoteChatSessionContext? GetChatContext(string sessionId)
    {
        lock (_chatCtxLock)
        {
            return !string.IsNullOrEmpty(sessionId) && _chatContexts.TryGetValue(sessionId, out var ctx) ? ctx : null;
        }
    }

    public bool HasActiveHostPipeline => _activeHostHandle != IntPtr.Zero;
    public bool IsHostStreaming => _activeHostHandle != IntPtr.Zero && _hostSessionEstablished;
    public bool IsHostViewOnly => _hostViewOnlySession;

    public bool IsClientSessionActive
    {
        get
        {
            lock (_clientLock) return _clientSessions.Count > 0;
        }
    }

    public bool IsAnyRemoteSessionActive => IsHostStreaming || IsClientSessionActive;

    /// <summary>
    /// Whether this device accepts incoming remote control. Being a controller yourself is not a
    /// reason to refuse (that would make two-way control impossible), so only the user's own
    /// preference decides.
    /// </summary>
    public bool EffectiveAllowRemoteControl => _settings.Settings.AllowRemoteControl;

    public int ActiveClientSessionCount
    {
        get
        {
            lock (_clientLock) return _clientSessions.Count;
        }
    }

    public bool IsClientSessionEstablished(string sessionId)
    {
        if (string.IsNullOrEmpty(sessionId)) return false;
        lock (_clientLock)
        {
            return _clientSessions.TryGetValue(sessionId, out var state) && state.Established;
        }
    }

    /// <summary>
    /// True when this device is already controlling <paramref name="targetDeviceId"/>. Used to avoid
    /// opening a second window onto the same host.
    /// </summary>
    public bool IsControllingDevice(string targetDeviceId)
    {
        if (string.IsNullOrWhiteSpace(targetDeviceId)) return false;
        string normalized = DeviceIdentity.NormalizeDeviceId(targetDeviceId);
        lock (_clientLock)
        {
            foreach (var state in _clientSessions.Values)
            {
                if (string.Equals(state.TargetDeviceId, normalized, StringComparison.Ordinal)) return true;
            }
        }

        return false;
    }

    public Task ConfirmClientSessionAsync(string sessionId)
        => string.IsNullOrWhiteSpace(sessionId) ? Task.CompletedTask : _signaling.SendSessionConfirmAsync(sessionId);

    public DateTimeOffset? HostSessionStartedAtUtc
    {
        get;
        private set;
    }

    public HostSessionActiveInfo? ActiveHostSessionInfo
    {
        get;
        private set;
    }

    public int RemainingConnectCooldownMs
    {
        get
        {
            long until = Interlocked.Read(ref _connectCooldownUntilTickMs);
            if (until <= 0) return 0;
            long remaining = until - Environment.TickCount64;
            return remaining > 0 ? (int)Math.Min(int.MaxValue, remaining) : 0;
        }
    }

    public P2PCoordinator(SettingsService settings, SignalingClient signaling, AccountService account,
        LoggingService log)
    {
        _settings = settings;
        _signaling = signaling;
        _account = account;
        _log = log;

        _signaling.IncomingConnect += OnIncomingConnect;
        _signaling.SessionEnded += OnSignalingSessionEnded;
        _signaling.SessionEstablishedReceived += OnSignalingSessionEstablished;
        _signaling.ConnectCooldownUpdated += OnSignalingConnectCooldownUpdated;
    }

    public async Task ForceDisconnectAccountDeviceAsync(string targetHostDeviceId)
    {
        string norm = DeviceIdentity.NormalizeDeviceId(targetHostDeviceId);
        await _signaling.SendAccountForceDisconnectAsync(norm);
        if (norm == _settings.Identity.DeviceId && HasActiveHostPipeline)
        {
            StopHostSession();
        }
    }

    public async Task BlacklistControllerOnDeviceAsync(string targetHostDeviceId)
    {
        string norm = DeviceIdentity.NormalizeDeviceId(targetHostDeviceId);
        await _signaling.SendAccountBlacklistUserAsync(norm);
        if (norm == _settings.Identity.DeviceId && HasActiveHostPipeline)
        {
            StopHostSession();
        }
    }

    private void OnSignalingConnectCooldownUpdated(int remainingMs, string reason)
    {
        if (remainingMs <= 0)
        {
            if (string.Equals(reason, "REGISTERED", StringComparison.OrdinalIgnoreCase) ||
                string.Equals(reason, "CLEARED", StringComparison.OrdinalIgnoreCase))
            {
                Interlocked.Exchange(ref _connectCooldownUntilTickMs, 0);
                ConnectCooldownChanged?.Invoke(0);
            }

            return;
        }

        long until = Environment.TickCount64 + remainingMs;
        Interlocked.Exchange(ref _connectCooldownUntilTickMs, until);
        _log.Info($"Server granted controller connect cooldown: {remainingMs}ms ({reason})");
        ConnectCooldownChanged?.Invoke(remainingMs);
    }

    private async Task SendClientSessionEndAndAwaitCooldownAsync(string sessionId, string targetDeviceId, string reason)
    {
        if (_signaling.State != SignalingConnectionState.Connected)
        {
            return;
        }

        var ackTcs = new TaskCompletionSource<int>(TaskCreationOptions.RunContinuationsAsynchronously);

        void OnCooldown(int remainingMs, string _)
        {
            if (remainingMs > 0)
            {
                ackTcs.TrySetResult(remainingMs);
            }
        }

        _signaling.ConnectCooldownUpdated += OnCooldown;
        try
        {
            await _signaling.SendSessionEndAsync(sessionId, targetDeviceId, reason, role: "client");
            using var timeoutCts = new CancellationTokenSource(TimeSpan.FromMilliseconds(500));
            using var reg = timeoutCts.Token.Register(() => ackTcs.TrySetResult(0));
            await ackTcs.Task;
        }
        catch
        {
        }
        finally
        {
            _signaling.ConnectCooldownUpdated -= OnCooldown;
        }
    }

    private (string host, ushort stunPort) GetStunEndpoint()
    {
        var uri = new Uri(SignalingClient.NormalizeServerUrl(_settings.Settings.SignalingServerUrl));
        if (_settings.Settings.StunPortOverride > 0)
        {
            return (uri.Host, (ushort)_settings.Settings.StunPortOverride);
        }

        string host = !string.IsNullOrWhiteSpace(_signaling.AdvertisedStunHost)
            ? _signaling.AdvertisedStunHost
            : uri.Host;
        return (host, _signaling.AdvertisedStunPort);
    }

    private TimeSpan GetEffectiveProbeTimeout()
    {
        var s = _settings.Settings;
        int ms = s.AdvancedSettingsUnlocked ? Math.Clamp(s.AdvStunProbeTimeoutMs, 1000, 10000) : 3500;
        return TimeSpan.FromMilliseconds(ms);
    }

    private int GetEffectiveP2pPunchTimeoutMs()
    {
        var s = _settings.Settings;
        return s.AdvancedSettingsUnlocked ? Math.Clamp(s.AdvP2pPunchTimeoutMs, 600, 6000) : 2400;
    }

    private int GetEffectiveP2pMaxAttempts()
    {
        var s = _settings.Settings;
        return s.AdvancedSettingsUnlocked ? Math.Clamp(s.AdvP2pMaxAttempts, 1, 5) : 2;
    }

    private bool GetEffectiveKcpAllowed()
    {
        var s = _settings.Settings;
        return !s.AdvancedSettingsUnlocked || s.AdvKcpMode != 1;
    }

    private bool GetEffectiveRelayAutoUpgrade(bool relayOnly)
    {
        if (relayOnly) return false;
        var s = _settings.Settings;
        return !s.AdvancedSettingsUnlocked || s.AdvRelayAutoUpgradeP2p;
    }

    private int GetEffectiveRelayUpgradeInitialDelayMs()
    {
        var s = _settings.Settings;
        return s.AdvancedSettingsUnlocked ? Math.Clamp(s.AdvRelayUpgradeInitialDelaySec, 1, 120) * 1000 : 1000;
    }

    private int GetEffectiveRelayUpgradeIntervalMs()
    {
        var s = _settings.Settings;
        return s.AdvancedSettingsUnlocked ? Math.Clamp(s.AdvRelayUpgradeIntervalSec, 10, 180) * 1000 : 15000;
    }

    private int GetEffectiveRelayConnectTimeoutMs()
    {
        var s = _settings.Settings;
        return s.AdvancedSettingsUnlocked ? Math.Clamp(s.AdvRelayConnectTimeoutMs, 4000, 30000) : 12000;
    }

    private int GetEffectiveRelayMaxBitrateKbps()
    {
        var s = _settings.Settings;
        return s.AdvancedSettingsUnlocked ? Math.Clamp(s.AdvRelayMaxBitrateKbps, 2000, 60000) : 50000;
    }

    private static (IntPtr Handle, string CandidatesJson) CreateSessionTransport(string? stunHost, ushort stunPort,
        bool interfaceOnly = false)
    {
        var candidates = new StringBuilder(4096);
        int created = interfaceOnly
            ? NativeMethods.Osmium_CreateLocalTransport(out IntPtr handle, candidates, candidates.Capacity)
            : NativeMethods.Osmium_CreateTransport(stunHost, stunPort, out handle, candidates, candidates.Capacity);
        return created != 0 && handle != IntPtr.Zero
            ? (handle, candidates.ToString())
            : (IntPtr.Zero, "[]");
    }

    private static string? RefreshTransportCandidates(IntPtr transport, string? stunHost, ushort stunPort)
    {
        if (transport == IntPtr.Zero) return null;
        var candidates = new StringBuilder(4096);
        int ok = NativeMethods.Osmium_RefreshTransportCandidates(transport, stunHost, stunPort, candidates,
            candidates.Capacity);
        if (ok == 0) return null;
        string json = candidates.ToString();
        return string.IsNullOrWhiteSpace(json) ? null : json;
    }

    private static void ReleaseTransportWhenReady(Task<(IntPtr Handle, string CandidatesJson)>? probe)
    {
        if (probe == null) return;
        _ = probe.ContinueWith(task =>
        {
            if (task.IsCompletedSuccessfully && task.Result.Handle != IntPtr.Zero)
            {
                NativeMethods.Osmium_DestroyTransport(task.Result.Handle);
            }
        }, TaskScheduler.Default);
    }

    private static async Task<(IntPtr Handle, string CandidatesJson)> CompleteTransportProbeAsync(
        Task<(IntPtr Handle, string CandidatesJson)> probe, bool relayOnly, CancellationToken deadline,
        CancellationToken cancellation = default)
    {
        try
        {
            var result = await probe.WaitAsync(deadline);
            if (result.Handle != IntPtr.Zero) return result;
        }
        catch (OperationCanceledException) when (deadline.IsCancellationRequested)
        {
            ReleaseTransportWhenReady(probe);
            cancellation.ThrowIfCancellationRequested();
        }


        var local = CreateSessionTransport(null, 0, interfaceOnly: !relayOnly);
        return local.Handle != IntPtr.Zero || relayOnly ? local : CreateSessionTransport(null, 0);
    }

    private static byte[] DeriveSessionAesKey(
        ECDiffieHellman localEcdh,
        byte[] peerPublicKeyBytes,
        byte[] sessionToken16)
    {
        using var peerEcdh = ECDiffieHellman.Create();
        peerEcdh.ImportSubjectPublicKeyInfo(peerPublicKeyBytes, out _);
        byte[] rawSecret = localEcdh.DeriveRawSecretAgreement(peerEcdh.PublicKey);
        try
        {
            byte[] info = Encoding.ASCII.GetBytes("OSM1-SESSION-KEY-V1");
            return HKDF.DeriveKey(HashAlgorithmName.SHA256, rawSecret, 32, sessionToken16, info);
        }
        finally
        {
            CryptographicOperations.ZeroMemory(rawSecret);
        }
    }

    private static byte[] DeriveAudioSessionToken(byte[] sessionToken16)
    {
        byte[] tok = (byte[])sessionToken16.Clone();
        if (tok.Length >= 16)
        {
            tok[15] ^= 0xA5;
        }

        return tok;
    }

    private static byte[] DeriveAudioAesKey(byte[] sessionAesKey32)
    {
        using var hmac = new HMACSHA256(sessionAesKey32);
        return hmac.ComputeHash(Encoding.ASCII.GetBytes("OSM2-AUDIO-KEY"));
    }

    private static byte[] DeriveChatSessionToken(byte[] sessionToken16)
    {
        byte[] tok = (byte[])sessionToken16.Clone();
        if (tok.Length >= 16)
        {
            tok[15] ^= 0x5C;
            tok[14] ^= 0x3A;
        }

        return tok;
    }

    private static byte[] DeriveChatAesKey(byte[] sessionAesKey32)
    {
        using var hmac = new HMACSHA256(sessionAesKey32);
        return hmac.ComputeHash(Encoding.ASCII.GetBytes("OSM2-CHAT-KEY"));
    }

    private static byte[] ComputeAccessAuthTag(
        string accessCode,
        byte[] sessionToken16,
        byte[] challengeNonce,
        byte[] clientPub,
        byte[] hostPub)
    {
        byte[] codeBytes = Encoding.UTF8.GetBytes(accessCode.Trim().ToUpperInvariant());
        byte[] codeHash = SHA256.HashData(codeBytes);
        try
        {
            using var hmac = new HMACSHA256(codeHash);
            using var ms = new MemoryStream();
            ms.Write(sessionToken16);
            ms.Write(challengeNonce);
            ms.Write(clientPub);
            ms.Write(hostPub);
            return hmac.ComputeHash(ms.ToArray());
        }
        finally
        {
            CryptographicOperations.ZeroMemory(codeBytes);
            CryptographicOperations.ZeroMemory(codeHash);
        }
    }

    private static byte[] BindSignalingAuthTag(byte[] aesKey, byte[] authTag)
    {
        ReadOnlySpan<byte> context = "OSM1-CONNECT-AUTH-V2"u8;
        Span<byte> input = stackalloc byte[context.Length + 32];
        context.CopyTo(input);
        authTag.CopyTo(input[context.Length..]);
        byte[] bound = HMACSHA256.HashData(aesKey, input);
        CryptographicOperations.ZeroMemory(input);
        return bound;
    }

    /// <summary>
    /// Removes punch-dependent candidates (types such as "nat-s+1" / "nat-sh") from a candidate
    /// JSON array. Used by <see cref="RemoteConnectionMode.DirectOnly"/>, which must only try addresses
    /// that are reachable without NAT hole punching.
    /// </summary>
    private static string StripPunchCandidates(string candidatesJson)
    {
        if (string.IsNullOrWhiteSpace(candidatesJson) ||
            string.Equals(candidatesJson, "[]", StringComparison.Ordinal))
        {
            return candidatesJson;
        }

        try
        {
            using var doc = System.Text.Json.JsonDocument.Parse(candidatesJson);
            if (doc.RootElement.ValueKind != System.Text.Json.JsonValueKind.Array) return candidatesJson;

            var sb = new StringBuilder(candidatesJson.Length);
            sb.Append('[');
            int kept = 0;
            foreach (var candidate in doc.RootElement.EnumerateArray())
            {
                string type = candidate.TryGetProperty("type", out var typeEl) &&
                              typeEl.ValueKind == System.Text.Json.JsonValueKind.String
                    ? typeEl.GetString() ?? string.Empty
                    : string.Empty;
                if (type.StartsWith("nat-", StringComparison.OrdinalIgnoreCase)) continue;
                if (kept++ > 0) sb.Append(',');
                sb.Append(candidate.GetRawText());
            }

            sb.Append(']');
            return kept == doc.RootElement.GetArrayLength() ? candidatesJson : sb.ToString();
        }
        catch
        {
            return candidatesJson;
        }
    }

    public Task<(bool success, string message)> ConnectToSameAccountDeviceAsync(
        string targetDeviceId,
        bool viewOnly,
        CancellationToken ct = default,
        ClientConnectUiSink? uiSink = null)
        => ConnectToRemoteAsync(targetDeviceId, string.Empty, ct, sameAccountConnect: true, viewOnly: viewOnly,
            uiSink: uiSink);

    private async Task<bool> RefreshSignalingAuthAsync(CancellationToken ct)
    {
        if (!_account.IsLoggedIn) return false;
        if (_signaling.IsDeviceIdRejectedForAuth(_account.BoundDeviceId))
        {
            _log.Warn(
                $"Skipping connect auth refresh: account device ID {_account.BoundDeviceId} was rejected by signaling server");
            return false;
        }

        var rotate = await _account.RotateLtokenAsync();
        if (!rotate.Ok || !_account.HasLtoken) return false;
        if (_signaling.IsDeviceIdRejectedForAuth(_account.BoundDeviceId)) return false;

        await _signaling.UpdateAuthTokenAsync(_account.CurrentLtoken);
        if (_signaling.State == SignalingConnectionState.Connected && !_signaling.IsAccountAuthenticated)
        {
            await _signaling.WaitForAccountAuthAsync(TimeSpan.FromSeconds(3), ct);
        }

        return _account.IsLoggedIn && _account.HasLtoken &&
               !_signaling.IsDeviceIdRejectedForAuth(_account.BoundDeviceId);
    }

    public async Task<(bool success, string message)> ConnectToRemoteAsync(
        string targetDeviceId,
        string accessCode,
        CancellationToken ct = default,
        bool sameAccountConnect = false,
        bool viewOnly = false,
        bool captchaRetried = false,
        bool authRetried = false,
        ClientConnectUiSink? uiSink = null)
    {
        // NOTE: this used to refuse while the local device was being controlled by someone else.
        // Being a host and a controller at the same time is supported (issue #28): the native
        // engine keeps one handle per session, so both directions can run concurrently.

        // Progress goes to the global event (kept for compatibility) and to the caller's own sink,
        // so simultaneous connects cannot overwrite each other's progress dialog.
        void ReportStage(string text)
        {
            if (string.IsNullOrEmpty(text)) return;
            ClientStageUpdated?.Invoke(text);
            uiSink?.Stage?.Invoke(text);
        }

        void ReportStreamStarted()
        {
            ClientStreamStarted?.Invoke();
            uiSink?.StreamStarted?.Invoke();
        }

        string normalizedTarget = DeviceIdentity.NormalizeDeviceId(targetDeviceId);
        if (normalizedTarget.Length < 6)
        {
            return (false, Tr("Conn_InvalidId", "Please enter a valid target Device ID"));
        }

        if (!sameAccountConnect && string.IsNullOrWhiteSpace(accessCode))
        {
            return (false, Tr("Conn_EmptyCode", "Please enter an access code"));
        }

        if (_signaling.State != SignalingConnectionState.Connected)
        {
            return (false, Tr("Conn_Offline", "Device is offline; please check network connection or server URL"));
        }

        if (!_account.IsLoggedIn && !_signaling.GuestControllerEnabled)
        {
            return (false,
                Tr("Conn_AccountRequired", "Please sign in to an Osmium account before initiating remote control"));
        }

        if (_account.IsLoggedIn)
        {
            if (!authRetried && (_account.IsLtokenExpiringSoon || !_signaling.IsAccountAuthenticated))
            {
                await RefreshSignalingAuthAsync(ct);
            }
            else if (!await _account.EnsureAuthenticatedAsync())
            {
                return (false,
                    Tr("Conn_AccountRequired", "Please sign in to an Osmium account before initiating remote control"));
            }

            if (!_account.IsLoggedIn || !_account.HasLtoken)
            {
                return (false, Tr("Acc_ErrAuthRequired", "Session expired; please sign in again"));
            }

            if (_signaling.IsDeviceIdRejectedForAuth(_account.BoundDeviceId) && !_signaling.IsAccountAuthenticated)
            {
                return (false, Tr("Acc_ErrAuthRequired", "Session expired; please sign in again"));
            }

            if (_account.IsLocked)
            {
                return (false, Tr("Acc_ErrLocked", "Account is currently locked"));
            }
        }

        int activeCooldownMs = RemainingConnectCooldownMs;
        if (activeCooldownMs > 0)
        {
            int waitSeconds = Math.Max(1, (int)Math.Ceiling(activeCooldownMs / 1000.0));
            return (false, Tr("Conn_CooldownWait", "Please wait {0}s before connecting again", waitSeconds));
        }

        byte[] sessionToken = RandomNumberGenerator.GetBytes(16);
        byte[] audioSessionToken = DeriveAudioSessionToken(sessionToken);
        string sessionId = Convert.ToHexString(sessionToken);
        var connectionMode = _settings.Settings.ConnectionMode;
        bool relayOnly = connectionMode == RemoteConnectionMode.RelayOnly;
        // "Direct only" must not punch through NAT, and neither punch-only nor direct-only may
        // silently fall back to the cloud relay.
        bool punchEnabled = connectionMode != RemoteConnectionMode.DirectOnly;
        bool relayFallbackAllowed = connectionMode is RemoteConnectionMode.Auto or RemoteConnectionMode.RelayOnly;
        _log.Info($"Connecting with method {connectionMode} (punch={punchEnabled}, relayFallback={relayFallbackAllowed})");
        IntPtr transport = IntPtr.Zero;
        IntPtr audioTransport = IntPtr.Zero;
        Task<(IntPtr Handle, string CandidatesJson)>? preTransportTask = null;
        Task<(IntPtr Handle, string CandidatesJson)>? preAudioTransportTask = null;
        CloudRelayTransport? clientRelay = null;
        DirectRelayRecovery? clientRecovery = null;
        CloudRelayTransport? clientAudioRelay = null;
        using var audioSetupCts = CancellationTokenSource.CreateLinkedTokenSource(ct);
        Task? audioConnectTask = null;
        var audioAttachLock = new object();
        IntPtr activeClientHandleForAudio = IntPtr.Zero;
        bool audioTransportConnected = false;
        bool audioTransportAttached = false;
        bool bridgeReadyReached = false;
        bool launchedSessionHandledEnd = false;

        bool firstClientSession;
        lock (_clientLock)
        {
            _clientSessions[sessionId] = new ClientSessionState
            {
                SessionId = sessionId,
                TargetDeviceId = normalizedTarget,
                Established = false,
                DirectRoute = false,
                PeerEnded = false
            };
            firstClientSession = _clientSessions.Count == 1;
        }

        if (firstClientSession)
        {
            // Announce that we are a controller, but keep the "accepting remote control" flag as
            // the user configured it: being a controller must not disable being a host (#28).
            _ = _signaling.UpdateStatusAsync(_settings.Settings.AllowRemoteControl, _settings.Identity.DeviceName);
        }

        RemoteSessionStateChanged?.Invoke();

        try
        {
            using var clientEcdh = ECDiffieHellman.Create(ECCurve.NamedCurves.nistP256);
            byte[] clientPubBytes = clientEcdh.PublicKey.ExportSubjectPublicKeyInfo();
            string clientPubB64 = Convert.ToBase64String(clientPubBytes);

            var challengeTcs =
                new TaskCompletionSource<ConnectChallengeEventArgs>(TaskCreationOptions.RunContinuationsAsynchronously);
            var bridgeReadyTcs =
                new TaskCompletionSource<BridgeReadyEventArgs>(TaskCreationOptions.RunContinuationsAsynchronously);
            var relayFallbackTcs =
                new TaskCompletionSource<RelayFallbackEventArgs>(TaskCreationOptions.RunContinuationsAsynchronously);
            var rejectTcs =
                new TaskCompletionSource<ConnectRejectEventArgs>(TaskCreationOptions.RunContinuationsAsynchronously);

            void OnChallenge(ConnectChallengeEventArgs c)
            {
                if (c.SessionId == sessionId) challengeTcs.TrySetResult(c);
            }

            void OnBridgeReady(BridgeReadyEventArgs br)
            {
                if (br.SessionId == sessionId) bridgeReadyTcs.TrySetResult(br);
            }

            void OnRelayFallback(RelayFallbackEventArgs rf)
            {
                if (rf.SessionId == sessionId &&
                    !string.Equals(rf.Channel, "audio", StringComparison.OrdinalIgnoreCase))
                {
                    relayFallbackTcs.TrySetResult(rf);
                }
            }

            var trickleLock = new object();
            bool trickleDisposed = false;

            void OnReject(ConnectRejectEventArgs r)
            {
                if (r.SessionId == sessionId) rejectTcs.TrySetResult(r);
            }

            void OnCandidateTrickle(CandidateTrickleEventArgs t)
            {
                if (t.SessionId != sessionId || string.IsNullOrWhiteSpace(t.CandidateJson)) return;
                if (!punchEnabled && t.CandidateJson.Contains("\"nat-", StringComparison.OrdinalIgnoreCase)) return;
                lock (trickleLock)
                {
                    if (trickleDisposed) return;
                    if (string.Equals(t.Channel, "audio", StringComparison.OrdinalIgnoreCase))
                    {
                        if (audioTransport != IntPtr.Zero)
                            NativeMethods.Osmium_AddTransportPeerCandidates(audioTransport, t.CandidateJson);
                    }
                    else if (transport != IntPtr.Zero)
                    {
                        NativeMethods.Osmium_AddTransportPeerCandidates(transport, t.CandidateJson);
                    }
                }
            }

            _signaling.ConnectChallengeReceived += OnChallenge;
            _signaling.BridgeReady += OnBridgeReady;
            _signaling.CandidateTrickleReceived += OnCandidateTrickle;
            _signaling.RelayFallbackReceived += OnRelayFallback;
            _signaling.ConnectRejected += OnReject;

            byte[]? aesKey = null;
            byte[]? chatAesKey = null;
            byte[]? authTag = null;
            try
            {
                bool clientEncrypt = _signaling.EncryptionRequired || _settings.Settings.EnableEncryption;
                ReportStage(Tr("Conn_Requesting", "Connecting to {0}...",
                    DeviceIdentity.FormatDeviceId(normalizedTarget)));


                var (stunHost, stunPort) = relayOnly ? (null, (ushort)0) : GetStunEndpoint();
                preTransportTask = Task.Run(() => CreateSessionTransport(stunHost, stunPort));
                preAudioTransportTask = preTransportTask.ContinueWith(
                    _ => CreateSessionTransport(stunHost, stunPort),
                    TaskScheduler.Default);

                await _signaling.SendConnectRequestAsync(
                    sessionId,
                    normalizedTarget,
                    clientPubB64,
                    "[]",
                    clientEncrypt,
                    _account.CurrentLtoken,
                    sameAccountConnect,
                    viewOnly,
                    relayOnly);

                (bool rejected, string rejectMsg) FormatReject(ConnectRejectEventArgs rej)
                {
                    if (int.TryParse(rej.Code, out int numericCode))
                    {
                        switch (numericCode)
                        {
                            case OsmiumErrorCode.AccountAuthRequired:
                                return (true,
                                    Tr("Acc_ErrAuthRequired", "Session expired; please sign in again"));
                            case OsmiumErrorCode.AccountLocked:
                                return (true, Tr("Acc_ErrLocked", "Account is currently locked"));
                            case OsmiumErrorCode.BlacklistedByHost:
                                return (true,
                                    Tr("Conn_BlacklistedByHost", "Your account has been blocked by the target device"));
                            case OsmiumErrorCode.CaptchaRequired:
                                return (true,
                                    Tr("Conn_CaptchaRequired",
                                        "Daily remote control limit reached; please complete security verification"));
                            case OsmiumErrorCode.ConnectCooldown:
                            {
                                int cdMs = rej.CooldownMs > 0 ? rej.CooldownMs : RemainingConnectCooldownMs;
                                int waitSeconds = Math.Max(1, (int)Math.Ceiling(Math.Max(1000, cdMs) / 1000.0));
                                return (true,
                                    Tr("Conn_CooldownWait", "Please wait {0}s before connecting again", waitSeconds));
                            }
                            case OsmiumErrorCode.DeviceOffline:
                                return (true, Tr("Conn_TargetOffline", "Target device is currently offline"));
                            case OsmiumErrorCode.RemoteDisabled:
                                return (true,
                                    Tr("Conn_TargetRemoteDisabled", "Target device has disabled remote control"));
                            case OsmiumErrorCode.SelfConnect:
                                return (true, Tr("Conn_SelfConnect", "Cannot connect to this device itself"));
                            case OsmiumErrorCode.RateLimited:
                                return (true, Tr("Acc_ErrRateLimited", "Too many requests; please try again shortly"));
                        }
                    }

                    if (string.Equals(rej.Code, "REMOTE_DISABLED", StringComparison.OrdinalIgnoreCase))
                    {
                        return (true, Tr("Conn_TargetRemoteDisabled", "Target device has disabled remote control"));
                    }

                    if (string.Equals(rej.Code, "ENCRYPTION_MISMATCH", StringComparison.OrdinalIgnoreCase))
                    {
                        return (true,
                            Tr("Conn_EncryptionMismatch",
                                "Encryption setting mismatch: both host and controller must enable or disable encrypted transport"));
                    }

                    if (string.Equals(rej.Code, "INVALID_ACCESS_CODE", StringComparison.OrdinalIgnoreCase))
                    {
                        return (true, Tr("Conn_InvalidCode", "Incorrect access code"));
                    }

                    if (string.Equals(rej.Code, "RELAY_NOT_ALLOWED", StringComparison.OrdinalIgnoreCase))
                    {
                        return (true, Tr("Conn_HostRelayBlocked",
                            "The target device's connection method does not allow the Cloud Relay"));
                    }

                    return string.IsNullOrWhiteSpace(rej.Reason)
                        ? (true, Tr("Conn_RejectedCode", "Connection rejected - {0}", rej.Code))
                        : (true, Tr("Conn_Rejected", "Connection rejected {0}: {1}", rej.Code, rej.Reason));
                }

                ConnectChallengeEventArgs challenge;
                using (var challengeTimeout = CancellationTokenSource.CreateLinkedTokenSource(ct))
                {
                    challengeTimeout.CancelAfter(TimeSpan.FromSeconds(20));
                    using var reg =
                        challengeTimeout.Token.Register(() => challengeTcs.TrySetCanceled(challengeTimeout.Token));
                    var finished = await Task.WhenAny(challengeTcs.Task, rejectTcs.Task);
                    if (finished == rejectTcs.Task)
                    {
                        var rej = await rejectTcs.Task;
                        bool hasNumericCode = int.TryParse(rej.Code, out int rejNum);
                        if (!authRetried &&
                            hasNumericCode &&
                            rejNum == OsmiumErrorCode.AccountAuthRequired &&
                            _account.IsLoggedIn)
                        {
                            _log.Warn(
                                "Connect rejected with AccountAuthRequired (2010); refreshing ltoken and retrying once");
                            bool refreshed = await RefreshSignalingAuthAsync(ct);
                            if (refreshed)
                            {
                                return await ConnectToRemoteAsync(
                                    targetDeviceId,
                                    accessCode,
                                    ct,
                                    sameAccountConnect,
                                    viewOnly,
                                    captchaRetried,
                                    authRetried: true,
                                    uiSink: uiSink);
                            }
                        }

                        bool isCaptchaReject = hasNumericCode &&
                                               rejNum == OsmiumErrorCode.CaptchaRequired;
                        if (!captchaRetried &&
                            isCaptchaReject &&
                            rej.Challenge != null &&
                            SolveRemoteCaptchaAsync != null)
                        {
                            ReportStage(Tr("Conn_CaptchaRequired",
                                "Daily remote control limit reached; please complete security verification"));
                            bool solved = await SolveRemoteCaptchaAsync(rej.Challenge);
                            if (solved)
                            {
                                return await ConnectToRemoteAsync(
                                    targetDeviceId,
                                    accessCode,
                                    ct,
                                    sameAccountConnect,
                                    viewOnly,
                                    captchaRetried: true,
                                    authRetried: authRetried,
                                    uiSink: uiSink);
                            }

                            return (false, Tr("Conn_CaptchaCancelled", "Security verification was canceled"));
                        }

                        var (_, msg) = FormatReject(rej);
                        return (false, msg);
                    }

                    challenge = await challengeTcs.Task;
                }

                if (challenge.EnableEncryption != clientEncrypt ||
                    (challenge.EncryptionRequired && !challenge.EnableEncryption))
                {
                    return (false,
                        Tr("Conn_EncryptionMismatch",
                            "Encryption setting mismatch: both host and controller must enable or disable encrypted transport"));
                }

                string effectiveCode = sameAccountConnect && !string.IsNullOrEmpty(challenge.SameAccountAuthSecret)
                    ? challenge.SameAccountAuthSecret
                    : accessCode;
                if (string.IsNullOrWhiteSpace(effectiveCode))
                {
                    return (false, Tr("Conn_InvalidCode", "Incorrect access code"));
                }

                byte[] hostPubBytes = Convert.FromBase64String(challenge.HostPublicKeyBase64);
                byte[] challengeNonce = Convert.FromBase64String(challenge.HostChallengeNonceBase64);
                aesKey = DeriveSessionAesKey(clientEcdh, hostPubBytes, sessionToken);
                authTag = ComputeAccessAuthTag(effectiveCode, sessionToken, challengeNonce, clientPubBytes,
                    hostPubBytes);

                if (challenge.RelayOnly && !relayFallbackAllowed)
                {
                    return (false, Tr("Conn_ModeRelayRequired",
                        "The host requires a Cloud Relay connection, which the selected connection method does not allow"));
                }

                relayOnly |= challenge.RelayOnly;
                if (!relayOnly && _settings.Settings.StunPortOverride <= 0 &&
                    !string.IsNullOrWhiteSpace(challenge.StunHost) && challenge.StunPort > 0)
                {
                    (stunHost, stunPort) = (challenge.StunHost, challenge.StunPort);
                }

                ReportStage(relayOnly
                    ? Tr("Conn_VerifyingAuth", "Verifying access code...")
                    : Tr("Conn_Probing", "Detecting network endpoints..."));
                string localCandidatesJson;
                string localAudioCandidatesJson;
                using (var probeTimeout = CancellationTokenSource.CreateLinkedTokenSource(ct))
                {
                    probeTimeout.CancelAfter(GetEffectiveProbeTimeout());
                    var videoProbe = preTransportTask;
                    preTransportTask = null;
                    (transport, localCandidatesJson) =
                        await CompleteTransportProbeAsync(videoProbe, relayOnly, probeTimeout.Token, ct);
                    var audioProbe = preAudioTransportTask;
                    preAudioTransportTask = null;
                    (audioTransport, localAudioCandidatesJson) =
                        await CompleteTransportProbeAsync(audioProbe, relayOnly, probeTimeout.Token, ct);
                }

                if (transport == IntPtr.Zero)
                {
                    return (false, Tr("Conn_BindFailed", "Unable to bind local UDP transport port"));
                }

                // "Direct only" advertises only addresses the peer can reach without punching.
                string advertisedCandidatesJson = localCandidatesJson;
                string advertisedAudioCandidatesJson = localAudioCandidatesJson;
                if (!punchEnabled)
                {
                    advertisedCandidatesJson = StripPunchCandidates(localCandidatesJson);
                    advertisedAudioCandidatesJson = StripPunchCandidates(localAudioCandidatesJson);
                    _log.Info("Direct-only mode: advertised candidates exclude NAT punching endpoints");
                }

                ReportStage(Tr("Conn_VerifyingAuth", "Verifying access code..."));


                if (!await _signaling.SendConnectAuthAsync(
                        sessionId,
                        normalizedTarget,
                        Convert.ToBase64String(challenge.BoundAuth ? BindSignalingAuthTag(aesKey, authTag) : authTag),
                        relayOnly ? "[]" : advertisedCandidatesJson,
                        relayOnly ? "[]" : advertisedAudioCandidatesJson,
                        ct))
                {
                    return (false,
                        Tr("Conn_Offline", "Device is offline; please check network connection or server URL"));
                }

                BridgeReadyEventArgs bridge;
                using (var bridgeTimeout = CancellationTokenSource.CreateLinkedTokenSource(ct))
                {
                    bridgeTimeout.CancelAfter(TimeSpan.FromSeconds(18));
                    using var reg =
                        bridgeTimeout.Token.Register(() => bridgeReadyTcs.TrySetCanceled(bridgeTimeout.Token));
                    var waitBridgeTask = Task.WhenAny(bridgeReadyTcs.Task, rejectTcs.Task);
                    while (!waitBridgeTask.IsCompleted && !bridgeTimeout.IsCancellationRequested)
                    {
                        using var retryDelayCts = CancellationTokenSource.CreateLinkedTokenSource(bridgeTimeout.Token);
                        var retryDelay = Task.Delay(TimeSpan.FromSeconds(4), retryDelayCts.Token);
                        var step = await Task.WhenAny(waitBridgeTask, retryDelay);
                        if (step == waitBridgeTask)
                        {
                            retryDelayCts.Cancel();
                            break;
                        }

                        if (!bridgeTimeout.IsCancellationRequested)
                        {
                            if (!await _signaling.SendBridgeCandidatesAsync(
                                    sessionId,
                                    relayOnly ? "[]" : advertisedCandidatesJson,
                                    relayOnly ? "[]" : advertisedAudioCandidatesJson,
                                    ct))
                            {
                                return (false,
                                    Tr("Conn_Offline",
                                        "Device is offline; please check network connection or server URL"));
                            }
                        }
                    }

                    var finished = await waitBridgeTask;
                    if (finished == rejectTcs.Task)
                    {
                        var (_, msg) = FormatReject(await rejectTcs.Task);
                        return (false, msg);
                    }

                    try
                    {
                        bridge = await bridgeReadyTcs.Task;
                        bridgeReadyReached = true;
                    }
                    catch (OperationCanceledException) when (!ct.IsCancellationRequested)
                    {
                        return (false, Tr("Conn_BridgeTimeout", "Timed out establishing connection bridge"));
                    }
                }

                NativeMethods.Osmium_SetNatPunchConservative(_settings.Settings.ConservativeNatPunch ? 1 : 0);
                NativeMethods.Osmium_SetTransportPunchHint(transport, bridge.PunchDelayMs,
                    bridge.SamePublicNetwork ? 1 : 0);
                if (audioTransport != IntPtr.Zero)
                {
                    NativeMethods.Osmium_SetTransportPunchHint(audioTransport, 0, bridge.SamePublicNetwork ? 1 : 0);
                }

                // "Direct only" also refuses the peer's punch-dependent endpoints, otherwise
                // ConnectPeerP2P would still punch through the NAT.
                string peerCandidatesJson = bridge.CandidatesJson;
                string peerAudioCandidatesJson = bridge.AudioCandidatesJson;
                if (!punchEnabled)
                {
                    peerCandidatesJson = StripPunchCandidates(bridge.CandidatesJson);
                    peerAudioCandidatesJson = StripPunchCandidates(bridge.AudioCandidatesJson);
                }

                var videoPunchDoneTcs =
                    new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
                bool hasSymmetricNat =
                    localCandidatesJson.Contains("\"nat-s", StringComparison.Ordinal) ||
                    (!string.IsNullOrWhiteSpace(peerCandidatesJson) &&
                     peerCandidatesJson.Contains("\"nat-s", StringComparison.Ordinal));
                bool bothHardSym =
                    localCandidatesJson.Contains("\"nat-sh\"", StringComparison.Ordinal) &&
                    !string.IsNullOrWhiteSpace(peerCandidatesJson) &&
                    peerCandidatesJson.Contains("\"nat-sh\"", StringComparison.Ordinal);


                if (audioTransport != IntPtr.Zero)
                {
                    byte[] audioAesKey = DeriveAudioAesKey(aesKey);
                    try
                    {
                        NativeMethods.Osmium_SetTransportEncryption(audioTransport, clientEncrypt ? 1 : 0);
                        if (clientEncrypt)
                        {
                            NativeMethods.Osmium_SetTransportKey(audioTransport, audioAesKey);
                        }

                        NativeMethods.Osmium_SetTransportKcpEnabled(audioTransport, 0);
                    }
                    finally
                    {
                        CryptographicOperations.ZeroMemory(audioAesKey);
                    }

                    CancellationToken audioCt = audioSetupCts.Token;
                    audioConnectTask = Task.Run(async () =>
                    {
                        var audioFbTcs = new TaskCompletionSource<RelayFallbackEventArgs>(
                            TaskCreationOptions.RunContinuationsAsynchronously);

                        void OnAudioFb(RelayFallbackEventArgs rf)
                        {
                            if (rf.SessionId == sessionId &&
                                string.Equals(rf.Channel, "audio", StringComparison.OrdinalIgnoreCase))
                            {
                                audioFbTcs.TrySetResult(rf);
                            }
                        }

                        _signaling.RelayFallbackReceived += OnAudioFb;
                        try
                        {
                            if (!relayOnly && !audioCt.IsCancellationRequested)
                            {
                                int staggerMs = hasSymmetricNat ? 5500 : 80;
                                try
                                {
                                    await Task.WhenAny(videoPunchDoneTcs.Task, Task.Delay(staggerMs, audioCt));
                                }
                                catch (OperationCanceledException)
                                {
                                    return;
                                }
                            }

                            bool videoDirectSucceeded =
                                videoPunchDoneTcs.Task.IsCompletedSuccessfully && videoPunchDoneTcs.Task.Result;
                            int audioRoute = 0;
                            var audioEpSb = new StringBuilder(128);
                            int audioPunchOk = 0;
                            bool skipDirectAudio = relayOnly || localAudioCandidatesJson == "[]" ||
                                                   string.IsNullOrWhiteSpace(peerAudioCandidatesJson) ||
                                                   peerAudioCandidatesJson == "[]" ||
                                                   (bothHardSym && !videoDirectSucceeded);
                            if (bothHardSym && !videoDirectSucceeded && !relayOnly)
                            {
                                _log.Info(
                                    "Skipping direct audio punch after failed double-hard-symmetric video punch to avoid extra router NAT pressure");
                            }

                            int maxAudioAttempts = bothHardSym ? 1 : GetEffectiveP2pMaxAttempts();
                            int audioPunchTimeoutMs = GetEffectiveP2pPunchTimeoutMs();
                            if (!skipDirectAudio)
                            {
                                for (int aAttempt = 1;
                                     aAttempt <= maxAudioAttempts && !audioCt.IsCancellationRequested;
                                     aAttempt++)
                                {
                                    audioEpSb.Clear();
                                    audioPunchOk = NativeMethods.Osmium_ConnectPeerP2P(
                                        audioTransport,
                                        audioSessionToken,
                                        1,
                                        peerAudioCandidatesJson,
                                        audioPunchTimeoutMs,
                                        out audioRoute,
                                        audioEpSb,
                                        audioEpSb.Capacity);
                                    if (audioPunchOk != 0 || audioFbTcs.Task.IsCompleted) break;
                                }
                            }

                            bool audioReady = audioPunchOk != 0;
                            if (!audioReady && !relayFallbackAllowed)
                            {
                                _log.Info("Independent audio skipped: connection method forbids the cloud relay");
                            }

                            if (!audioReady && relayFallbackAllowed && !audioCt.IsCancellationRequested)
                            {
                                try
                                {
                                    if (!skipDirectAudio || string.IsNullOrWhiteSpace(bridge.AudioRelayToken))
                                    {
                                        await _signaling.SendRelayFallbackAsync(sessionId, "audio");
                                    }
                                }
                                catch
                                {
                                }

                                RelayFallbackEventArgs? allocation = null;
                                string arToken = bridge.AudioRelayToken;
                                string arPath = string.IsNullOrWhiteSpace(bridge.AudioRelayPath)
                                    ? "/relay-audio"
                                    : bridge.AudioRelayPath;
                                if (string.IsNullOrWhiteSpace(arToken))
                                {
                                    try
                                    {
                                        var rf = allocation = await _signaling.WaitForRelayAllocationAsync(
                                            audioFbTcs.Task, sessionId, "audio", audioCt);
                                        arToken = rf.AudioRelayToken;
                                        if (!string.IsNullOrWhiteSpace(rf.AudioRelayPath)) arPath = rf.AudioRelayPath;
                                    }
                                    catch
                                    {
                                    }
                                }

                                if (!string.IsNullOrWhiteSpace(arToken) && !audioCt.IsCancellationRequested)
                                {
                                    string sigNorm =
                                        SignalingClient.NormalizeServerUrl(_settings.Settings.SignalingServerUrl);
                                    var relayUri = CloudRelayTransport.BuildRelayUri(
                                        sigNorm, arPath, sessionId, "client", arToken);
                                    var audioRelay = new CloudRelayTransport(audioTransport, "Audio Relay", _log);
                                    bool relayOk = await audioRelay.ConnectAndBindAsync(
                                        relayUri, audioSessionToken, 1, GetEffectiveRelayConnectTimeoutMs(), audioCt, _signaling, allocation);
                                    if (relayOk && !audioCt.IsCancellationRequested)
                                    {
                                        clientAudioRelay = audioRelay;
                                        audioReady = true;
                                        _log.Info($"Client independent audio connected via {arPath}");
                                    }
                                    else
                                    {
                                        audioRelay.Dispose();
                                    }
                                }
                            }
                            else if (audioReady)
                            {
                                _log.Info(
                                    $"Client independent audio connected direct (route={audioRoute}, ep={audioEpSb})");
                            }

                            if (audioReady && !audioCt.IsCancellationRequested)
                            {
                                IntPtr attachHandle = IntPtr.Zero;
                                lock (audioAttachLock)
                                {
                                    audioTransportConnected = true;
                                    if (activeClientHandleForAudio != IntPtr.Zero && !audioTransportAttached)
                                    {
                                        attachHandle = activeClientHandleForAudio;
                                        audioTransportAttached = true;
                                    }
                                }

                                if (attachHandle != IntPtr.Zero)
                                {
                                    NativeMethods.Osmium_AttachClientAudioTransport(attachHandle, audioTransport);
                                }
                            }
                        }
                        catch (Exception ex)
                        {
                            _log.Warn($"Client independent audio setup failed (video unaffected): {ex.Message}");
                        }
                        finally
                        {
                            _signaling.RelayFallbackReceived -= OnAudioFb;
                        }
                    }, CancellationToken.None);
                }

                bool skipDirectVideo = relayOnly || advertisedCandidatesJson == "[]" ||
                                       string.IsNullOrWhiteSpace(peerCandidatesJson) ||
                                       peerCandidatesJson == "[]";
                int maxDirectAttempts = GetEffectiveP2pMaxAttempts();
                int p2pPunchTimeoutMs = GetEffectiveP2pPunchTimeoutMs();
                var epSb = new StringBuilder(128);
                int transportRoute = 0;
                async Task<bool> TryDirectVideoAsync()
                {
                    int punchOk = 0;
                    for (int attempt = 1; !skipDirectVideo && attempt <= maxDirectAttempts; attempt++)
                    {
                        ct.ThrowIfCancellationRequested();
                        ReportStage(attempt == 1
                            ? Tr("Conn_Punching", "Establishing direct connection...")
                            : Tr("Conn_PunchRetryingFmt", "Retrying direct connection ({0}/{1})...", attempt,
                                maxDirectAttempts));

                        if (attempt > 1)
                        {
                            if (punchEnabled)
                            {
                                string? refreshed = await Task.Run(
                                    () => RefreshTransportCandidates(transport, stunHost, stunPort), ct);
                                if (!string.IsNullOrWhiteSpace(refreshed) && refreshed != "[]")
                                {
                                    localCandidatesJson = refreshed;
                                    advertisedCandidatesJson = refreshed;
                                }
                            }
                            try
                            {
                                await _signaling.SendBridgeCandidatesAsync(sessionId, advertisedCandidatesJson,
                                    advertisedAudioCandidatesJson);
                            }
                            catch
                            {
                            }
                        }

                        long attemptStartMs = Environment.TickCount64;
                        epSb.Clear();
                        punchOk = await Task.Run(() => NativeMethods.Osmium_ConnectPeerP2P(
                            transport,
                            sessionToken,
                            1,
                            peerCandidatesJson,
                            p2pPunchTimeoutMs,
                            out transportRoute,
                            epSb,
                            epSb.Capacity), ct);

                        if (punchOk != 0)
                        {
                            _log.Info(
                                $"Client video direct P2P succeeded (attempt={attempt}, route={transportRoute}, ep={epSb})");
                            break;
                        }

                        if (Environment.TickCount64 - attemptStartMs < 200 || relayFallbackTcs.Task.IsCompleted)
                        {
                            break;
                        }
                    }
                    return punchOk != 0;
                }

                NativeMethods.Osmium_SetTransportEncryption(transport, clientEncrypt ? 1 : 0);
                if (clientEncrypt)
                {
                    NativeMethods.Osmium_SetTransportKey(transport, aesKey);
                }

                async Task<bool> SwitchToCloudRelayAsync()
                {
                    ReportStage(Tr("Conn_ConnectingRelay", "Connecting to Cloud Relay…"));
                    try
                    {
                        if (string.IsNullOrWhiteSpace(bridge.RelayToken) && !relayFallbackTcs.Task.IsCompleted)
                        {
                            await _signaling.SendRelayFallbackAsync(sessionId);
                        }
                    }
                    catch
                    {
                    }

                    RelayFallbackEventArgs? allocation = null;
                    string rToken = bridge.RelayToken;
                    string rPath = string.IsNullOrWhiteSpace(bridge.RelayPath) ? "/relay" : bridge.RelayPath;
                    if (string.IsNullOrWhiteSpace(rToken))
                    {
                        try
                        {
                            var rf = allocation = await _signaling.WaitForRelayAllocationAsync(
                                relayFallbackTcs.Task, sessionId, "video", ct, queue =>
                                    ReportStage(Tr("Conn_RelayQueue",
                                        "Relay full - Position {0} of {1}", queue.Position, queue.Total)));
                            rToken = rf.RelayToken;
                            if (!string.IsNullOrWhiteSpace(rf.RelayPath)) rPath = rf.RelayPath;
                        }
                        catch
                        {
                        }
                    }

                    if (string.IsNullOrWhiteSpace(rToken))
                    {
                        return false;
                    }

                    ReportStage(Tr("Conn_ConnectingRelay", "Connecting to Cloud Relay…"));

                    clientRelay?.Dispose();
                    string sigNorm = SignalingClient.NormalizeServerUrl(_settings.Settings.SignalingServerUrl);
                    var relayUri = CloudRelayTransport.BuildRelayUri(sigNorm, rPath, sessionId, "client", rToken);
                    clientRelay = new CloudRelayTransport(transport, "Relay", _log);
                    bool relayOk = await clientRelay.ConnectAndBindAsync(relayUri, sessionToken, 1,
                        GetEffectiveRelayConnectTimeoutMs(), ct, _signaling, allocation);
                    if (!relayOk)
                    {
                        clientRelay.Dispose();
                        clientRelay = null;
                        return false;
                    }

                    transportRoute = 4;
                    epSb.Clear();
                    epSb.Append(clientRelay.EndpointLabel);
                    bool allowUpgrade = GetEffectiveRelayAutoUpgrade(relayOnly);
                    var (upgStunHost, upgStunPort) = allowUpgrade ? GetStunEndpoint() : (null, (ushort)0);
                    NativeMethods.Osmium_ConfigureTransportP2pUpgrade(
                        transport,
                        allowUpgrade ? 1 : 0,
                        upgStunHost,
                        upgStunPort,
                        GetEffectiveRelayUpgradeInitialDelayMs(),
                        GetEffectiveRelayUpgradeIntervalMs());
                    return true;
                }

                bool punched = false;
                try
                {
                    punched = await TryDirectVideoAsync();
                }
                finally
                {
                    videoPunchDoneTcs.TrySetResult(punched);
                }

                bool connected = punched;
                if (!connected)
                {
                    if (!relayFallbackAllowed)
                    {
                        ReportStage(Tr("Conn_DirectOnlyNoRelay",
                            "No direct connection possible with the current connection method..."));
                        string directState =
                            skipDirectVideo ? "no usable direct candidates" : "direct connection failed";
                        _log.Warn($"Connection method {connectionMode} forbids the cloud relay ({directState})");
                        return (false, connectionMode == RemoteConnectionMode.DirectOnly
                            ? Tr("Conn_DirectOnlyFailed",
                                "Could not establish a direct connection, and this connection method does not allow the Cloud Relay")
                            : Tr("Conn_PunchOnlyFailed",
                                "Could not establish a peer-to-peer connection, and this connection method does not allow the Cloud Relay"));
                    }

                    if (!skipDirectVideo)
                    {
                        ReportStage(Tr("Conn_SwitchingRelay",
                            "Direct channel unreachable, switching to Cloud Relay..."));
                    }
                    connected = await SwitchToCloudRelayAsync();
                }

                if (!connected)
                {
                    return (false, skipDirectVideo
                        ? Tr("Conn_RelayFailed", "Could not connect to Cloud Relay")
                        : Tr("Conn_PunchFailed", "Failed to establish connection (direct and relay failed)"));
                }

                bool effectiveKcp = bridge.KcpEnabled && transportRoute != 4 && GetEffectiveKcpAllowed();
                NativeMethods.Osmium_SetTransportKcpEnabled(transport, effectiveKcp ? 1 : 0);

                var s = _settings.Settings;
                var profile = _settings.GetSessionProfile(normalizedTarget);
                int fpsPreference = profile is { Fps: not 0 } ? profile.Fps : s.Fps;
                int localRefreshRate = 0;
                if (fpsPreference == OsmiumSettings.LocalDisplayFps)
                {
                    var displays = new OsmiumDisplayInfo[16];
                    NativeMethods.Osmium_EnumDisplays(displays, displays.Length);
                    localRefreshRate = Array.Find(displays, display => display.IsPrimary != 0).RefreshRate;
                }
                int fps = OsmiumSettings.ResolveStreamFps(fpsPreference, localRefreshRate);
                int targetWidth = profile?.TargetWidth ?? s.TargetWidth;
                int targetHeight = profile?.TargetHeight ?? s.TargetHeight;
                bool enableYuv444 = profile?.EnableYuv444 ?? s.EnableYuv444;
                int bitrateKbps = (profile?.AutoAdjustBitrate ?? s.AutoAdjustBitrate)
                    ? OsmiumSettings.GetDefaultBitrateKbps(targetWidth, targetHeight, fps, enableYuv444)
                    : profile?.BitrateKbps > 0 ? profile.BitrateKbps : s.BitrateKbps;
                string micId = profile?.LocalMicDeviceId ?? s.PreferredLocalMicDeviceId;
                var clientCfg = new OsmiumClientConfig
                {
                    WindowTitle = $"Osmium - {challenge.HostName} ({DeviceIdentity.FormatDeviceId(normalizedTarget)})",
                    TargetWidth = targetWidth,
                    TargetHeight = targetHeight,
                    Fps = fps,
                    BitrateKbps = transportRoute == 4
                        ? Math.Min(bitrateKbps, _signaling.RelayBitrateLimitKbps(sessionId))
                        : bitrateKbps,
                    WindowMode = (int)s.WindowMode,
                    CodecPreference = (int)s.VideoCodec,
                    DecoderPreference = (int)s.VideoDecoderMode,
                    CaptureSysKeysMode = (int)s.CaptureSysKeys,
                    EnableVsync = (profile?.EnableVsync ?? s.EnableVsync) ? 1 : 0,
                    EnableHdr = (profile?.EnableHdr ?? s.EnableHdr) ? 1 : 0,
                    EnableYuv444 = enableYuv444 ? 1 : 0,
                    ShowPerformanceOverlay = 0,
                    AbsoluteMouseMode = s.AbsoluteMouseMode ? 1 : 0,
                    MouseMode = (int)(profile?.MouseMode ?? s.PreferredMouseMode),
                    AbsoluteTouchMode = s.AbsoluteTouchMode ? 1 : 0,
                    SwapMouseButtons = s.SwapMouseButtons ? 1 : 0,
                    ReverseScrollDirection = s.ReverseScrollDirection ? 1 : 0,
                    MultiController = s.MultiController ? 1 : 0,
                    SwapFaceButtons = s.SwapFaceButtons ? 1 : 0,
                    GamepadMouse = s.GamepadMouse ? 1 : 0,
                    BackgroundGamepad = s.BackgroundGamepad ? 1 : 0,
                    MuteOnFocusLoss = s.MuteOnFocusLoss ? 1 : 0,
                    KeepAwake = s.KeepAwake ? 1 : 0,
                    EnableVirtualSpeaker = (profile?.VirtualSpeaker ?? s.MuteHostSpeakers) ? 1 : 0,
                    EnableVirtualMic = profile?.VirtualMic == true ? 1 : 0,
                    LocalMicDeviceId = string.IsNullOrWhiteSpace(micId) ? null : micId,
                    PreferredDecoderGpuId = string.IsNullOrWhiteSpace(s.PreferredDecoderGpuId)
                        ? null
                        : s.PreferredDecoderGpuId.Trim()
                };

                ReportStage(transportRoute == 4
                    ? Tr("Conn_VerifyingRelay", "Cloud relay active, verifying access code...")
                    : Tr("Conn_VerifyingDirect", "Direct channel active, verifying access code..."));
                int authRes;
                try
                {
                    int authTimeoutMs = transportRoute == 4
                        ? 10000
                        : (relayFallbackTcs.Task.IsCompleted ? 2500 : 5000);
                    authRes = await Task.Run(
                        () => NativeMethods.Osmium_AuthenticateClient(transport, authTag, in clientCfg, authTimeoutMs),
                        ct);

                    if (authRes == 0 && transportRoute != 4 && relayFallbackAllowed)
                    {
                        if (await SwitchToCloudRelayAsync())
                        {
                            effectiveKcp = false;
                            NativeMethods.Osmium_SetTransportKcpEnabled(transport, 0);
                            clientCfg.BitrateKbps = Math.Min(clientCfg.BitrateKbps,
                                _signaling.RelayBitrateLimitKbps(sessionId));
                            ReportStage(
                                Tr("Conn_VerifyingRelay", "Cloud relay active, verifying access code..."));
                            authRes = await Task.Run(
                                () => NativeMethods.Osmium_AuthenticateClient(transport, authTag, in clientCfg, 10000),
                                ct);
                        }
                    }
                    else if (authRes == 0 && !relayFallbackAllowed)
                    {
                        _log.Warn($"Connection method {connectionMode} forbids the relay fallback after a failed direct handshake");
                    }

                    if (authRes == 1 && bridge.ChatSupported)
                    {
                        chatAesKey = DeriveChatAesKey(aesKey);
                    }
                }
                finally
                {
                    if (aesKey != null)
                    {
                        CryptographicOperations.ZeroMemory(aesKey);
                        aesKey = null;
                    }

                    if (authTag != null)
                    {
                        CryptographicOperations.ZeroMemory(authTag);
                        authTag = null;
                    }
                }

                if (authRes == -1)
                {
                    return (false, Tr("Conn_InvalidCode", "Incorrect access code"));
                }

                if (authRes == 0)
                {
                    return (false, Tr("Conn_AuthTimeout", "Verification timed out"));
                }

                bool isSameAccountSession = !string.IsNullOrWhiteSpace(challenge.SameAccountAuthSecret) ||
                                            _account.FindPeerDevice(normalizedTarget) != null;
                string hostWhom = isSameAccountSession
                    ? _account.ResolveAccountDeviceName(normalizedTarget, challenge.HostName)
                    : challenge.HostName;
                string targetDeviceName = hostWhom;
                if (!isSameAccountSession && !string.IsNullOrWhiteSpace(hostWhom))
                {
                    int sepIdx = hostWhom.IndexOf(" - ", StringComparison.Ordinal);
                    if (sepIdx >= 0 && sepIdx + 3 < hostWhom.Length)
                    {
                        targetDeviceName = hostWhom[(sepIdx + 3)..];
                    }
                }

                if (!isSameAccountSession)
                {
                    _settings.RecordRecentSession(normalizedTarget, hostWhom);
                }
                ReportStage(Tr("Conn_Starting", "Starting remote desktop..."));

                if (transportRoute != 4 && !relayOnly)
                {
                    var (recoveryStunHost, recoveryStunPort) = GetStunEndpoint();
                    NativeMethods.Osmium_ConfigureTransportP2pUpgrade(transport, 1, recoveryStunHost,
                        recoveryStunPort, GetEffectiveRelayUpgradeInitialDelayMs(), GetEffectiveRelayUpgradeIntervalMs());
                    clientRecovery = new DirectRelayRecovery(_signaling, _log, sessionId,
                        SignalingClient.NormalizeServerUrl(s.SignalingServerUrl), sessionToken, transport, 1,
                        GetEffectiveRelayConnectTimeoutMs(), () =>
                        {
                            lock (_clientLock)
                            {
                                if (_clientSessions.TryGetValue(sessionId, out var clientSession))
                                    clientSession.DirectRoute = false;
                            }
                        });
                }

                if (LaunchRemoteSessionAsync != null)
                {
                    string sigUrl = SignalingClient.NormalizeServerUrl(s.SignalingServerUrl);
                    string sigHost = new Uri(sigUrl).Host;
                    string sigIp = sigHost;
                    string controllerWho = isSameAccountSession
                        ? _account.GetEffectiveLocalDeviceName()
                        : (!string.IsNullOrWhiteSpace(_account.CurrentUsername)
                            ? _account.CurrentUsername
                            : (!string.IsNullOrWhiteSpace(challenge.ControllerUserName)
                                ? challenge.ControllerUserName
                                : _account.GetEffectiveLocalDeviceName()));
                    string displayHeader = Tr("Session_WhoControllingWhomFmt", "{0} is controlling {1}", controllerWho,
                        hostWhom);
                    if (!string.IsNullOrWhiteSpace(_signaling.ResolvedServerIp))
                    {
                        sigIp = _signaling.ResolvedServerIp;
                    }

                    var launchArgs = new RemoteSessionLaunchArgs
                    {
                        Transport = transport,
                        SessionId = sessionId,
                        TargetDeviceId = normalizedTarget,
                        HostName = displayHeader,
                        TargetDeviceName = targetDeviceName,
                        TransportRoute = transportRoute,
                        ActiveEndpoint = epSb.ToString(),
                        GetVideoRelayInfo = () => clientRelay?.ConnectionInfo ?? clientRecovery?.ConnectionInfo,
                        GetAudioRelayInfo = () => clientAudioRelay?.ConnectionInfo,
                        SignalingServerUrl = sigUrl,
                        SignalingServerHost = sigHost,
                        SignalingServerIp = sigIp,
                        InitialConfig = clientCfg,
                        KcpEnabled = effectiveKcp,
                        Encrypted = clientEncrypt,
                        ChatSupported = bridge.ChatSupported,
                        OnClientHandleReady = handle =>
                        {
                            bool attachNow = false;
                            lock (audioAttachLock)
                            {
                                activeClientHandleForAudio = handle;
                                if (handle != IntPtr.Zero && audioTransportConnected && !audioTransportAttached &&
                                    audioTransport != IntPtr.Zero)
                                {
                                    audioTransportAttached = true;
                                    attachNow = true;
                                }
                            }

                            if (attachNow)
                            {
                                NativeMethods.Osmium_AttachClientAudioTransport(handle, audioTransport);
                            }
                        }
                    };

                    lock (_clientLock)
                    {
                        if (_clientSessions.TryGetValue(sessionId, out var state))
                        {
                            state.Established = false;
                            state.DirectRoute = transportRoute != 4;
                            state.PeerEnded = false;
                        }
                    }

                    try
                    {
                        if (chatAesKey != null)
                        {
                            var (chatStunHost, chatStunPort) = GetStunEndpoint();
                            if (!string.IsNullOrWhiteSpace(bridge.StunHost) && bridge.StunPort > 0)
                            {
                                chatStunHost = bridge.StunHost;
                                chatStunPort = bridge.StunPort;
                            }

                            var chatContext = new RemoteChatSessionContext
                            {
                                SessionId = sessionId,
                                IsHost = false,
                                PeerDeviceId = normalizedTarget,
                                PeerName = hostWhom,
                                ChatSupported = bridge.ChatSupported,
                                ChatSessionToken16 = DeriveChatSessionToken(sessionToken),
                                ChatAesKey32 = chatAesKey,
                                StunHost = chatStunHost ?? string.Empty,
                                StunPort = chatStunPort,
                                SamePublicNetwork = bridge.SamePublicNetwork
                            };
                            chatAesKey = null;
                            SetActiveChatContext(chatContext);
                        }

                        ReportStreamStarted();
                        await LaunchRemoteSessionAsync(launchArgs);
                    }
                    finally
                    {
                        ClearActiveChatContext(sessionId);
                        launchedSessionHandledEnd = true;
                        bool peerEnded;
                        bool wasEstablished;
                        lock (_clientLock)
                        {
                            bool known = _clientSessions.TryGetValue(sessionId, out var state);
                            peerEnded = known && state!.PeerEnded;
                            wasEstablished = known && state!.Established;
                        }

                        if (!peerEnded)
                        {
                            if (wasEstablished)
                            {
                                await SendClientSessionEndAndAwaitCooldownAsync(sessionId, normalizedTarget,
                                    "Client closed session");
                            }
                            else
                            {
                                await _signaling.SendSessionEndAsync(sessionId, normalizedTarget,
                                    "Client closed before mutual confirmation", role: "client", failed: true);
                            }
                        }
                    }

                    return (true, Tr("Conn_SessionEnded", "Session ended"));
                }

                // Kept as locals (not fields) so concurrent sessions each own their native
                // callbacks; a shared field would drop the delegate of the session started first
                // while its native function pointers were still in use.
                OsmiumClientStartedDelegate startedDelegate = (w, h, codec, dec) =>
                {
                    _log.Info($"Client stream started: {w}x{h} {codec} via {dec}");
                    _ = ConfirmClientSessionAsync(sessionId);
                    ReportStreamStarted();
                };
                OsmiumClientStatsDelegate statsDelegate = (in OsmiumClientStats stats) =>
                {
                    if (stats.TransportRoute == 4 && stats.ReceivedPackets > 0)
                        _signaling.ReportRelayLoss(sessionId, stats.PacketLossPercent);
                    ClientStatsUpdated?.Invoke(stats);
                };
                OsmiumClientEndedDelegate endedDelegate = (code, msg) =>
                {
                    _log.Info($"Client stream ended ({code}): {msg}");
                    ClientSessionEnded?.Invoke(sessionId, msg);
                };

                var callbacks = new OsmiumClientCallbacks
                {
                    OnStarted =
                        System.Runtime.InteropServices.Marshal.GetFunctionPointerForDelegate(startedDelegate),
                    OnStatsUpdated =
                        System.Runtime.InteropServices.Marshal.GetFunctionPointerForDelegate(statsDelegate),
                    OnEnded =
                        System.Runtime.InteropServices.Marshal.GetFunctionPointerForDelegate(endedDelegate),
                    OnLog = IntPtr.Zero,
                    OnStatusJson = IntPtr.Zero
                };

                clientCfg.ShowPerformanceOverlay = s.ShowPerformanceOverlay ? 1 : 0;
                lock (_clientLock)
                {
                    if (_clientSessions.TryGetValue(sessionId, out var state))
                    {
                        state.Established = false;
                        state.DirectRoute = transportRoute != 4;
                        state.PeerEnded = false;
                    }
                }

                try
                {
                    await Task.Run(() => NativeMethods.Osmium_RunClientSession(transport, in clientCfg, in callbacks),
                        CancellationToken.None);
                }
                finally
                {
                    launchedSessionHandledEnd = true;
                    bool wasEstablished;
                    lock (_clientLock)
                    {
                        bool known = _clientSessions.TryGetValue(sessionId, out var state);
                        wasEstablished = known && state!.Established;
                    }

                    if (wasEstablished)
                    {
                        await SendClientSessionEndAndAwaitCooldownAsync(sessionId, normalizedTarget,
                            "Client closed session");
                    }
                    else
                    {
                        await _signaling.SendSessionEndAsync(sessionId, normalizedTarget,
                            "Client closed before mutual confirmation", role: "client", failed: true);
                    }
                }

                return (true, Tr("Conn_SessionEnded", "Session ended"));
            }
            finally
            {
                if (aesKey != null) CryptographicOperations.ZeroMemory(aesKey);
                if (chatAesKey != null) CryptographicOperations.ZeroMemory(chatAesKey);
                if (authTag != null) CryptographicOperations.ZeroMemory(authTag);
                _signaling.ConnectChallengeReceived -= OnChallenge;
                _signaling.BridgeReady -= OnBridgeReady;
                _signaling.CandidateTrickleReceived -= OnCandidateTrickle;
                _signaling.RelayFallbackReceived -= OnRelayFallback;
                _signaling.ConnectRejected -= OnReject;
                lock (trickleLock) { trickleDisposed = true; }
            }
        }
        catch (OperationCanceledException)
        {
            return (false, Tr("Conn_Timeout", "Connection timed out or canceled"));
        }
        catch (Exception ex)
        {
            _log.Error($"ConnectToRemoteAsync error: {ex}");
            return (false, ex.Message);
        }
        finally
        {
            if (bridgeReadyReached && !launchedSessionHandledEnd)
            {
                _ = _signaling.SendSessionEndAsync(sessionId, normalizedTarget,
                    "Client connection failed before session established", role: "client", failed: true);
            }

            try
            {
                audioSetupCts.Cancel();
            }
            catch
            {
            }

            if (audioConnectTask != null)
            {
                try
                {
                    await Task.WhenAny(audioConnectTask, Task.Delay(500));
                }
                catch
                {
                }
            }

            clientRecovery?.Dispose();
            clientRelay?.Dispose();
            ReleaseTransportWhenReady(preTransportTask);
            ReleaseTransportWhenReady(preAudioTransportTask);

            if (audioTransport != IntPtr.Zero)
            {
                IntPtr audioToDestroy = audioTransport;
                audioTransport = IntPtr.Zero;
                if (audioConnectTask != null && !audioConnectTask.IsCompleted)
                {
                    _ = audioConnectTask.ContinueWith(_ =>
                    {
                        clientAudioRelay?.Dispose();
                        NativeMethods.Osmium_DestroyTransport(audioToDestroy);
                    }, TaskScheduler.Default);
                }
                else
                {
                    clientAudioRelay?.Dispose();
                    NativeMethods.Osmium_DestroyTransport(audioToDestroy);
                }
            }
            else
            {
                clientAudioRelay?.Dispose();
            }

            if (transport != IntPtr.Zero)
            {
                NativeMethods.Osmium_DestroyTransport(transport);
            }

            bool noMoreClientSessions;
            lock (_clientLock)
            {
                _clientSessions.Remove(sessionId);
                noMoreClientSessions = _clientSessions.Count == 0;
            }

            if (noMoreClientSessions)
            {
                _ = _signaling.UpdateStatusAsync(_settings.Settings.AllowRemoteControl, _settings.Identity.DeviceName);
            }

            RemoteSessionStateChanged?.Invoke();
        }
    }
}
