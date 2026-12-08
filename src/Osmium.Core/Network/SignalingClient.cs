using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Net.WebSockets;
using System.Text;
using System.Text.Json;
using Osmium.Core.Models;
using Osmium.Core.Services;

namespace Osmium.Core.Network;

public enum SignalingConnectionState
{
    Disconnected,
    Connecting,
    Connected,
    Error
}

public sealed class IncomingConnectEventArgs : EventArgs
{
    public bool EncryptionRequired
    {
        get;
        init;
    }

    public bool RelayOnly
    {
        get;
        init;
    }

    public required string SessionId
    {
        get;
        init;
    }

    public required string ClientDeviceId
    {
        get;
        init;
    }

    public required string ClientName
    {
        get;
        init;
    }

    public string? ControllerUserId
    {
        get;
        init;
    }

    public string? ControllerUserName
    {
        get;
        init;
    }

    public string? ControllerDeviceName
    {
        get;
        init;
    }

    public string? HostDisplayName
    {
        get;
        init;
    }

    public required string ClientPublicKeyBase64
    {
        get;
        init;
    }

    public bool EnableEncryption
    {
        get;
        init;
    } = true;

    public bool SameAccountVerified
    {
        get;
        init;
    }

    public string? SameAccountAuthSecret
    {
        get;
        init;
    }

    public bool ViewOnlyRequested
    {
        get;
        init;
    }

    public bool WebRtcRequested
    {
        get;
        init;
    }

    public bool ExtendedDisplay
    {
        get;
        init;
    }

    public ExtendedDisplaySpec? ExtendedDisplaySpec
    {
        get;
        init;
    }

    public required string CandidatesJson
    {
        get;
        init;
    }

    public string ObservedClientIp
    {
        get;
        init;
    } = string.Empty;

    public string StunHost
    {
        get;
        init;
    } = string.Empty;

    public ushort StunPort
    {
        get;
        init;
    }
}

public sealed class ExtendedDisplaySpec
{
    public int Width { get; init; } = 1920;
    public int Height { get; init; } = 1080;
    public int RefreshRate { get; init; } = 60;
    public int PhysicalWidthMm { get; init; }
    public int PhysicalHeightMm { get; init; }
    public string InviteId { get; init; } = string.Empty;
}

public sealed class ExtendedDisplayInviteReplyEventArgs : EventArgs
{
    public required string InviteId { get; init; }
    public required string TargetDeviceId { get; init; }
    public string TargetDeviceName { get; init; } = string.Empty;
    public bool Accepted { get; init; }
    public string Code { get; init; } = string.Empty;
    public string Reason { get; init; } = string.Empty;
    public ExtendedDisplaySpec? DisplaySpec { get; init; }
}

public sealed class ConnectChallengeEventArgs : EventArgs
{
    public bool BoundAuth { get; init; }

    public bool EncryptionRequired
    {
        get;
        init;
    }

    public bool RelayOnly
    {
        get;
        init;
    }

    public required string SessionId
    {
        get;
        init;
    }

    public required string HostDeviceId
    {
        get;
        init;
    }

    public required string HostName
    {
        get;
        init;
    }

    public string? ControllerUserName
    {
        get;
        init;
    }

    public required string HostPublicKeyBase64
    {
        get;
        init;
    }

    public required string HostChallengeNonceBase64
    {
        get;
        init;
    }

    public bool EnableEncryption
    {
        get;
        init;
    } = true;

    public string? SameAccountAuthSecret
    {
        get;
        init;
    }

    public string StunHost
    {
        get;
        init;
    } = string.Empty;

    public required ushort StunPort
    {
        get;
        init;
    }
}

public sealed class ConnectAuthEventArgs : EventArgs
{
    public bool BoundAuth { get; init; }

    public required string SessionId
    {
        get;
        init;
    }

    public required string ClientDeviceId
    {
        get;
        init;
    }

    public required string AuthTagBase64
    {
        get;
        init;
    }
}

public sealed class ConnectAuthVerifiedEventArgs : EventArgs
{
    public required string SessionId
    {
        get;
        init;
    }

    public required string HostDeviceId
    {
        get;
        init;
    }

    public bool WebRtc
    {
        get;
        init;
    }

    public string StunHost
    {
        get;
        init;
    } = string.Empty;

    public ushort StunPort
    {
        get;
        init;
    }
}

public sealed class WebRtcSdpEventArgs : EventArgs
{
    public required string SessionId
    {
        get;
        init;
    }

    public string FromDeviceId
    {
        get;
        init;
    } = string.Empty;

    public required string Sdp
    {
        get;
        init;
    }
}

public sealed class WebRtcIceEventArgs : EventArgs
{
    public required string SessionId
    {
        get;
        init;
    }

    public string FromDeviceId
    {
        get;
        init;
    } = string.Empty;

    public required string Candidate
    {
        get;
        init;
    }

    public string? SdpMid
    {
        get;
        init;
    }

    public int SdpMLineIndex
    {
        get;
        init;
    }
}

public sealed class BridgeReadyEventArgs : EventArgs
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

    public required string CandidatesJson
    {
        get;
        init;
    }

    public string AudioCandidatesJson
    {
        get;
        init;
    } = "[]";

    public string StunHost
    {
        get;
        init;
    } = string.Empty;

    public required ushort StunPort
    {
        get;
        init;
    }

    public string RelayToken
    {
        get;
        init;
    } = string.Empty;

    public string RelayPath
    {
        get;
        init;
    } = "/relay";

    public string AudioRelayToken
    {
        get;
        init;
    } = string.Empty;

    public string AudioRelayPath
    {
        get;
        init;
    } = "/relay-audio";

    public bool KcpEnabled
    {
        get;
        init;
    }

    public bool SamePublicNetwork
    {
        get;
        init;
    }

    public bool ChatSupported
    {
        get;
        init;
    }

    public int PunchDelayMs
    {
        get;
        init;
    }
}

public sealed class CandidateTrickleEventArgs : EventArgs
{
    public required string SessionId { get; init; }
    public string FromDeviceId { get; init; } = string.Empty;
    public string Channel { get; init; } = "video";
    public required string CandidateJson { get; init; }
}

public sealed class ChatSignalEventArgs : EventArgs
{
    public required string SessionId
    {
        get;
        init;
    }

    public string FromDeviceId
    {
        get;
        init;
    } = string.Empty;

    public string FromRole
    {
        get;
        init;
    } = string.Empty;

    public required string Action
    {
        get;
        init;
    }

    public string CandidatesJson
    {
        get;
        init;
    } = "[]";

    public string StunHost
    {
        get;
        init;
    } = string.Empty;

    public ushort StunPort
    {
        get;
        init;
    }

    public bool SamePublicNetwork
    {
        get;
        init;
    }

    public int PunchDelayMs
    {
        get;
        init;
    }

    public string Reason
    {
        get;
        init;
    } = string.Empty;
}

internal sealed record RelayQueueStatus(string SessionId, string Channel, int Position, int Total);

internal sealed record RelayNodeInfo(string Label, string Location, string Isp, string Address = "");

public sealed class RelayFallbackEventArgs : EventArgs
{
    public string RouteId
    {
        get;
        init;
    } = string.Empty;

    public bool Unavailable
    {
        get;
        init;
    }

    public required string SessionId
    {
        get;
        init;
    }

    public string Channel
    {
        get;
        init;
    } = "video";

    internal RelayNodeInfo? Node { get; init; }
    internal bool Replacement { get; init; }
    internal int InitialBitrateKbps { get; init; }

    public string RelayToken
    {
        get;
        init;
    } = string.Empty;

    public string RelayPath
    {
        get;
        init;
    } = "/relay";

    public string AudioRelayToken
    {
        get;
        init;
    } = string.Empty;

    public string AudioRelayPath
    {
        get;
        init;
    } = "/relay-audio";

    public string FromDeviceId
    {
        get;
        init;
    } = string.Empty;
}

public sealed class SessionEstablishedEventArgs : EventArgs
{
    public required string SessionId
    {
        get;
        init;
    }

    public long StartedAtUnixMs
    {
        get;
        init;
    }

    public string ClientDeviceId
    {
        get;
        init;
    } = string.Empty;

    public string HostDeviceId
    {
        get;
        init;
    } = string.Empty;
}

public sealed class ConnectRejectEventArgs : EventArgs
{
    public required string SessionId
    {
        get;
        init;
    }

    public required string Code
    {
        get;
        init;
    }

    public required string Reason
    {
        get;
        init;
    }

    public int CooldownMs
    {
        get;
        init;
    }

    public AccountChallengeInfo? Challenge
    {
        get;
        init;
    }
}

public sealed class PowerCommandEventArgs : EventArgs
{
    public string CommandId
    {
        get;
        init;
    } = string.Empty;

    public string Action
    {
        get;
        init;
    } = string.Empty;

    public string TargetDeviceId
    {
        get;
        init;
    } = string.Empty;

    public string RequesterUserId
    {
        get;
        init;
    } = string.Empty;

    public string RequesterDeviceId
    {
        get;
        init;
    } = string.Empty;

    public string RequesterDeviceName
    {
        get;
        init;
    } = string.Empty;

    public int DelaySeconds
    {
        get;
        init;
    } = 3;

    public long IssuedAtUnixMs
    {
        get;
        init;
    }
}

public sealed class PowerWolRelayEventArgs : EventArgs
{
    public string CommandId
    {
        get;
        init;
    } = string.Empty;

    public string TargetDeviceId
    {
        get;
        init;
    } = string.Empty;

    public string TargetDeviceName
    {
        get;
        init;
    } = string.Empty;

    public string RequesterUserId
    {
        get;
        init;
    } = string.Empty;

    public string RequesterDeviceId
    {
        get;
        init;
    } = string.Empty;

    public List<string> Macs
    {
        get;
        init;
    } = [];

    public List<string> Broadcasts
    {
        get;
        init;
    } = [];

    public List<int> Ports
    {
        get;
        init;
    } = [9, 7];

    public long IssuedAtUnixMs
    {
        get;
        init;
    }
}

public sealed class QuickLaunchBrowseRequestEventArgs : EventArgs
{
    public string RequestId
    {
        get;
        init;
    } = string.Empty;

    public string RequesterDeviceId
    {
        get;
        init;
    } = string.Empty;

    public string RequesterUserId
    {
        get;
        init;
    } = string.Empty;

    public string Path
    {
        get;
        init;
    } = string.Empty;
}

public sealed class QuickLaunchValidateRequestEventArgs : EventArgs
{
    public string RequestId
    {
        get;
        init;
    } = string.Empty;

    public string RequesterDeviceId
    {
        get;
        init;
    } = string.Empty;

    public string RequesterUserId
    {
        get;
        init;
    } = string.Empty;

    public string Path
    {
        get;
        init;
    } = string.Empty;
}

public sealed class QuickLaunchStartRequestEventArgs : EventArgs
{
    public string RequestId
    {
        get;
        init;
    } = string.Empty;

    public string RequesterDeviceId
    {
        get;
        init;
    } = string.Empty;

    public string RequesterUserId
    {
        get;
        init;
    } = string.Empty;

    public string AppId
    {
        get;
        init;
    } = string.Empty;

    public string ExePath
    {
        get;
        init;
    } = string.Empty;

    public string AppName
    {
        get;
        init;
    } = string.Empty;
}

public sealed partial class SignalingClient : IDisposable
{
    private const int OfflineFailureThreshold = 3;
    private static readonly TimeSpan HeartbeatInterval = TimeSpan.FromSeconds(15);
    private static readonly TimeSpan HeartbeatTimeout = TimeSpan.FromSeconds(5);
    private static readonly TimeSpan HeartbeatRetryDelay = TimeSpan.FromMilliseconds(1500);

    private static readonly TimeSpan ConnectTimeout = TimeSpan.FromSeconds(8);
    private static readonly TimeSpan SendTimeout = TimeSpan.FromSeconds(5);
    private static readonly TimeSpan ReconnectDelay = TimeSpan.FromMilliseconds(1500);
    private const long StaleConnectAbortMinAgeMs = 800;

    private static readonly JsonSerializerOptions JsonOpts = new()
    {
        PropertyNameCaseInsensitive = true
    };

    private readonly LoggingService _log;
    private readonly SemaphoreSlim _sendLock = new(1, 1);
    private readonly object _stateLock = new();
    private readonly object _heartbeatLock = new();
    private readonly object _wakeLock = new();

    private ClientWebSocket? _ws;
    private CancellationTokenSource? _loopCts;
    private Task? _loopTask;
    private CancellationTokenSource? _reconnectDelayWakeCts;
    private CancellationTokenSource? _activeConnectWakeCts;
    private CancellationTokenSource? _heartbeatWakeCts;
    private long _activeConnectStartedTickMs;
    private int _disposed;
    private volatile bool _isTransportRegistered;
    private volatile bool _accountAuthenticated;
    private volatile bool _registerInFlight;
    private int _consecutiveFailures;
    private int _lastSignalingRttMs;
    private TaskCompletionSource<bool>? _pendingRegister;
    private TaskCompletionSource<bool>? _pendingPong;

    private string _serverUrl = "wss://api.osmiumremote.org";
    private string _deviceId = string.Empty;
    private string _deviceSecret = string.Empty;
    private string _pendingFallbackDeviceSecret = string.Empty;
    private readonly string _instanceId = Guid.NewGuid().ToString("N");
    private string _deviceName = Environment.MachineName;
    private bool _allowRemote = true;
    private bool _allowQuickLaunch;
    private string _ltoken = string.Empty;
    private string _registeredLtoken = string.Empty;
    private string _lastRegisterDeviceId = string.Empty;
    private string _previousRegisterDeviceId = string.Empty;
    private string _lastRegisterLtoken = string.Empty;
    private string _rejectedAuthDeviceId = string.Empty;
    private LocalPowerProfile? _powerProfile;

    public bool IsAccountAuthenticated => _isTransportRegistered && _accountAuthenticated;

    public bool IsDeviceIdRejectedForAuth(string? deviceId)
    {
        string normalized = DeviceIdentity.NormalizeDeviceId(deviceId);
        return !string.IsNullOrEmpty(normalized) &&
               string.Equals(normalized, _rejectedAuthDeviceId, StringComparison.Ordinal);
    }

    public void ClearRejectedAuthDeviceId()
    {
        _rejectedAuthDeviceId = string.Empty;
    }

    public SignalingConnectionState State
    {
        get;
        private set;
    } = SignalingConnectionState.Disconnected;

    public bool EncryptionRequired
    {
        get;
        private set;
    }

    public string AdvertisedStunHost
    {
        get;
        private set;
    } = string.Empty;

    public ushort AdvertisedStunPort
    {
        get;
        private set;
    } = 3478;

    public string ObservedPublicIp
    {
        get;
        private set;
    } = string.Empty;

    public string ResolvedServerIp
    {
        get;
        private set;
    } = string.Empty;

    public string LastError
    {
        get;
        private set;
    } = string.Empty;

    public event Action<SignalingConnectionState, string>? StateChanged;
    public event Action? Registered;
    private bool _guestControllerPolicy;
    public bool GuestControllerEnabled => _isTransportRegistered && _guestControllerPolicy;
    public event Action? ServicePolicyChanged;

    private void SetGuestControllerPolicy(bool enabled)
    {
        if (_guestControllerPolicy == enabled) return;
        _guestControllerPolicy = enabled;
        ServicePolicyChanged?.Invoke();
    }

    public event Action<bool>? AccountAuthStatusChanged;
    public event Action<string, string?>? DeviceIdReassigned;
    public event Action<IncomingConnectEventArgs>? IncomingConnect;
    public event Action<ConnectChallengeEventArgs>? ConnectChallengeReceived;
    public event Action<ConnectAuthEventArgs>? ConnectAuthReceived;
    public event Action<ConnectAuthVerifiedEventArgs>? ConnectAuthVerified;
    public event Action<BridgeReadyEventArgs>? BridgeReady;
    public event Action<CandidateTrickleEventArgs>? CandidateTrickleReceived;
    public event Action<ChatSignalEventArgs>? ChatSignalReceived;
    public event Action<ExtendedDisplayInviteReplyEventArgs>? ExtendedDisplayInviteReplyReceived;
    public event Action<IReadOnlyList<ServerAnnouncement>>? AnnouncementsPushed;
    public event Action<RelayFallbackEventArgs>? RelayFallbackReceived;
    public event Action<string>? RelayBitrateChanged;
    private readonly object _relaySessionLock = new();
    private readonly Dictionary<string, int> _relaySessions = new(StringComparer.OrdinalIgnoreCase);

    private readonly System.Collections.Concurrent.ConcurrentDictionary<string, (string Route, int Kbps)>
        _relayBitrates =
            new(StringComparer.OrdinalIgnoreCase);
    private readonly System.Collections.Concurrent.ConcurrentDictionary<string, long> _relayLossReports =
        new(StringComparer.OrdinalIgnoreCase);
    private readonly System.Collections.Concurrent.ConcurrentDictionary<(string, string, string),
        (string Reason, long At)> _relayFailures = new();

    private event Action<RelayQueueStatus>? RelayQueueUpdated;

    private readonly System.Collections.Concurrent.ConcurrentDictionary<(string, string),
        (RelayQueueStatus Status, long Received)> _relayQueues = new();

    private readonly System.Collections.Concurrent.ConcurrentDictionary<(string, string),
        (RelayFallbackEventArgs Route, long Received)> _recentRelayRoutes = new();

    private readonly System.Collections.Concurrent.ConcurrentDictionary<(string, string, string),
        TaskCompletionSource<bool>> _relayProofChecks = new();

    internal RelayFallbackEventArgs LatestRelayRoute(RelayFallbackEventArgs route) =>
        _recentRelayRoutes.TryGetValue((route.SessionId.ToUpperInvariant(), route.Channel), out var entry) &&
        Environment.TickCount64 - entry.Received < 60_000
            ? entry.Route
            : route;

    public event Action<SessionEstablishedEventArgs>? SessionEstablishedReceived;
    public event Action<ConnectRejectEventArgs>? ConnectRejected;
    public event Action<int, string>? ConnectCooldownUpdated;
    public event Action<string, string, string>? SessionEnded;


    public const string PeerOfflineReason = "PEER_SIGNALING_OFFLINE";
    public event Action<string, string>? SignalingErrorReceived;
    public event Action<IReadOnlyList<AccountDeviceDto>>? AccountDevicesSyncReceived;
    public event Action<string>? AccountRevokedReceived;
    public event Action<PowerCommandEventArgs>? PowerCommandReceived;
    public event Action<PowerWolRelayEventArgs>? PowerWolRelayReceived;
    public event Action? QuickLaunchAppsSyncReceived;
    public event Action<QuickLaunchBrowseRequestEventArgs>? QuickLaunchBrowseRequestReceived;
    public event Action<QuickLaunchValidateRequestEventArgs>? QuickLaunchValidateRequestReceived;
    public event Action<QuickLaunchStartRequestEventArgs>? QuickLaunchStartRequestReceived;
    public event Action<string, string>? QuickLaunchCancelReceived;
    public event Action<QuickLaunchBrowseResult>? QuickLaunchBrowseResponseReceived;
    public event Action<QuickLaunchValidateResult>? QuickLaunchValidateResponseReceived;
    public event Action<QuickLaunchStartResponse>? QuickLaunchStartResponseReceived;
    public event Action<WebRtcSdpEventArgs>? WebRtcOfferReceived;
    public event Action<WebRtcSdpEventArgs>? WebRtcAnswerReceived;
    public event Action<WebRtcIceEventArgs>? WebRtcIceReceived;
    public event Action? NetworkAddressUpdated;

    public SignalingClient(LoggingService log)
    {
        _log = log;
        NetworkChange.NetworkAvailabilityChanged += OnNetworkAvailabilityChanged;
        NetworkChange.NetworkAddressChanged += OnNetworkAddressChanged;
    }

    public static string NormalizeServerUrl(string? raw)
    {
        if (string.IsNullOrWhiteSpace(raw))
        {
            return "wss://api.osmiumremote.org";
        }

        string trimmed = raw.Trim();
        if (trimmed.StartsWith("https://", StringComparison.OrdinalIgnoreCase))
        {
            trimmed = "wss://" + trimmed["https://".Length..];
        }
        else if (trimmed.StartsWith("http://", StringComparison.OrdinalIgnoreCase))
        {
            trimmed = "ws://" + trimmed["http://".Length..];
        }
        else if (!trimmed.StartsWith("wss://", StringComparison.OrdinalIgnoreCase) &&
                 !trimmed.StartsWith("ws://", StringComparison.OrdinalIgnoreCase))
        {
            trimmed = "wss://" + trimmed;
        }

        return trimmed.TrimEnd('/');
    }

    public void Start(string serverUrl, string deviceId, string deviceName, bool allowRemote, string? ltoken = null,
        LocalPowerProfile? powerProfile = null, bool allowQuickLaunch = false, string? deviceSecret = null)
    {
        StopInternal(resetState: false);
        _serverUrl = NormalizeServerUrl(serverUrl);
        _deviceId = deviceId;
        if (deviceSecret != null) _deviceSecret = deviceSecret;
        _deviceName = deviceName;
        _allowRemote = allowRemote;
        _allowQuickLaunch = allowQuickLaunch;
        if (ltoken != null) _ltoken = ltoken;
        if (powerProfile != null) _powerProfile = powerProfile;
        _accountAuthenticated = false;
        _registerInFlight = false;
        _registeredLtoken = string.Empty;
        _lastRegisterDeviceId = string.Empty;
        _previousRegisterDeviceId = string.Empty;
        _lastRegisterLtoken = string.Empty;

        var cts = new CancellationTokenSource();
        _loopCts = cts;
        _loopTask = Task.Run(() => RunLoopAsync(cts));
    }

    public void UpdateDeviceIdentity(string deviceId, string? deviceSecret = null, string? ltoken = null)
    {
        string normalized = DeviceIdentity.NormalizeDeviceId(deviceId);
        if (normalized.Length is < 6 or > 12) return;
        bool idChanged = !string.Equals(_deviceId, normalized, StringComparison.Ordinal);
        _deviceId = normalized;
        if (!string.IsNullOrWhiteSpace(deviceSecret))
        {
            _deviceSecret = deviceSecret.Trim();
        }

        if (idChanged && ltoken != null)
        {
            _ltoken = ltoken;
        }

        if (idChanged)
        {
            _accountAuthenticated = false;
            if (_isTransportRegistered)
            {
                _ = ReRegisterActiveSocketAsync();
            }
        }
    }

    private async Task ReRegisterActiveSocketAsync()
    {
        var ws = _ws;
        if (ws == null || ws.State != WebSocketState.Open) return;
        var profile = _powerProfile;
        string reqDeviceId = _deviceId;
        string reqLtoken = _ltoken;
        _registerInFlight = true;
        _accountAuthenticated = false;
        _previousRegisterDeviceId = _lastRegisterDeviceId;
        _lastRegisterDeviceId = reqDeviceId;
        _lastRegisterLtoken = reqLtoken;
        _registeredLtoken = reqLtoken;
        _pendingFallbackDeviceSecret = DeviceIdentity.GenerateDeviceSecret();
        bool sent = await SendJsonAsync(ws, new
        {
            type = "register",
            deviceId = reqDeviceId,
            deviceSecret = _deviceSecret,
            fallbackDeviceSecret = _pendingFallbackDeviceSecret,
            instanceId = _instanceId,
            supportsDeviceIdReassign = true,
            deviceName = _deviceName,
            allowRemote = _allowRemote,
            allowQuickLaunch = _allowQuickLaunch,
            clientVersion = AppVersionInfo.Current,
            osVersion = Environment.OSVersion.VersionString,
            ltoken = reqLtoken,
            powerProfile = profile == null
                ? null
                : new
                {
                    allowRemotePower = profile.AllowRemotePower,
                    wolMacs = profile.AllowRemotePower ? profile.MacAddresses : new List<string>(),
                    wolBroadcasts = profile.AllowRemotePower ? profile.BroadcastAddresses : new List<string>(),
                    wolReady = profile.AllowRemotePower && profile.WolReady
                }
        }, CancellationToken.None);
        if (!sent)
        {
            _registerInFlight = false;
        }
    }

    public void Stop()
    {
        StopInternal(resetState: true);
    }

    private void StopInternal(bool resetState)
    {
        _isTransportRegistered = false;
        _accountAuthenticated = false;
        _registerInFlight = false;
        CompletePendingRegister(false);
        CompletePendingPong(false);

        var oldCts = Interlocked.Exchange(ref _loopCts, null);
        var oldWs = Interlocked.Exchange(ref _ws, null);

        try
        {
            oldCts?.Cancel();
            oldWs?.Abort();
        }
        catch
        {
        }

        if (resetState)
        {
            Interlocked.Exchange(ref _consecutiveFailures, 0);
            SetState(SignalingConnectionState.Disconnected, "Stopped");
        }
    }

    public async Task UpdateAuthTokenAsync(string? ltoken)
    {
        string next = ltoken ?? string.Empty;
        if (string.Equals(next, _ltoken, StringComparison.Ordinal) &&
            _isTransportRegistered &&
            (string.IsNullOrEmpty(next)
                ? !_accountAuthenticated
                : (string.Equals(next, _registeredLtoken, StringComparison.Ordinal) &&
                   (_accountAuthenticated || _registerInFlight))))
        {
            return;
        }

        _ltoken = next;
        if (string.IsNullOrEmpty(next))
        {
            _accountAuthenticated = false;
            _rejectedAuthDeviceId = string.Empty;
        }

        if (!_isTransportRegistered || _registerInFlight)
        {
            return;
        }

        _registeredLtoken = next;
        await SendJsonAsync(new
        {
            type = "auth_update",
            ltoken = next
        });
    }

    public async Task<bool> WaitForAccountAuthAsync(TimeSpan timeout, CancellationToken ct = default)
    {
        if (IsAccountAuthenticated) return true;
        if (State != SignalingConnectionState.Connected) return false;

        var tcs = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);

        void OnAuthChanged(bool authed)
        {
            if (authed || !string.IsNullOrEmpty(_rejectedAuthDeviceId))
            {
                tcs.TrySetResult(authed);
            }
        }

        AccountAuthStatusChanged += OnAuthChanged;
        try
        {
            if (IsAccountAuthenticated) return true;
            if (!string.IsNullOrEmpty(_rejectedAuthDeviceId)) return false;
            using var timeoutCts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            timeoutCts.CancelAfter(timeout);
            using var reg = timeoutCts.Token.Register(() => tcs.TrySetResult(false));
            return await tcs.Task;
        }
        finally
        {
            AccountAuthStatusChanged -= OnAuthChanged;
        }
    }

    public async Task UpdateStatusAsync(bool allowRemote, string deviceName, LocalPowerProfile? powerProfile = null,
        bool? allowQuickLaunch = null)
    {
        _allowRemote = allowRemote;
        _deviceName = deviceName;
        if (powerProfile != null) _powerProfile = powerProfile;
        if (allowQuickLaunch.HasValue) _allowQuickLaunch = allowQuickLaunch.Value;
        if (!_isTransportRegistered) return;

        var profile = _powerProfile;
        await SendJsonAsync(new
        {
            type = "update_status",
            allowRemote,
            allowQuickLaunch = _allowQuickLaunch,
            deviceName,
            powerProfile = profile == null
                ? null
                : new
                {
                    allowRemotePower = profile.AllowRemotePower,
                    wolMacs = profile.AllowRemotePower ? profile.MacAddresses : new List<string>(),
                    wolBroadcasts = profile.AllowRemotePower ? profile.BroadcastAddresses : new List<string>(),
                    wolReady = profile.AllowRemotePower && profile.WolReady
                }
        });
    }

    public async Task SendConnectRequestAsync(
        string sessionId,
        string targetDeviceId,
        string clientPublicKeyBase64,
        string candidatesJson,
        bool enableEncryption = true,
        string? ltoken = null,
        bool sameAccountConnect = false,
        bool viewOnly = false,
        bool relayOnly = false)
    {
        using var candDoc = JsonDocument.Parse(string.IsNullOrWhiteSpace(candidatesJson) ? "[]" : candidatesJson);
        await SendJsonAsync(new
        {
            type = "connect_request",
            sessionId,
            targetDeviceId,
            clientName = _deviceName,
            clientPublicKey = clientPublicKeyBase64,
            boundAuth = true,
            enableEncryption,
            ltoken = string.IsNullOrWhiteSpace(ltoken) ? _ltoken : ltoken,
            sameAccountConnect,
            viewOnly,
            relayOnly,
            candidates = candDoc.RootElement
        });
    }

    public async Task SendConnectChallengeAsync(
        string sessionId,
        string targetClientDeviceId,
        string hostPublicKeyBase64,
        string hostChallengeNonceBase64,
        bool enableEncryption = true,
        bool webrtcSupported = true,
        bool relayOnly = false)
    {
        await SendJsonAsync(new
        {
            type = "connect_challenge",
            sessionId,
            targetClientDeviceId,
            hostPublicKey = hostPublicKeyBase64,
            hostChallengeNonce = hostChallengeNonceBase64,
            boundAuth = true,
            enableEncryption,
            webrtcSupported,
            relayOnly
        });
    }

    public async Task SendWebRtcAnswerAsync(string sessionId, string sdp)
    {
        if (!_isTransportRegistered || string.IsNullOrWhiteSpace(sessionId) || string.IsNullOrWhiteSpace(sdp)) return;
        await SendJsonAsync(new
        {
            type = "webrtc_answer",
            sessionId,
            sdp
        });
    }

    public async Task SendWebRtcIceAsync(string sessionId, string candidate, string? sdpMid, int sdpMLineIndex)
    {
        if (!_isTransportRegistered || string.IsNullOrWhiteSpace(sessionId) ||
            string.IsNullOrWhiteSpace(candidate)) return;
        await SendJsonAsync(new
        {
            type = "webrtc_ice",
            sessionId,
            candidate,
            sdpMid,
            sdpMLineIndex
        });
    }

    private static readonly string[] LocalTransportCaps =
        ["kcp-v1", "audio-sep-v2", "community-relay-v2", "community-relay-queue", "community-relay-recovery",
         "community-relay-quality-v1", "community-relay-path-v1", "community-relay-overlap-v1", "chat-v1"];

    public async Task<bool> SendConnectAuthAsync(
        string sessionId,
        string targetDeviceId,
        string authTagBase64,
        string? candidatesJson = null,
        string? audioCandidatesJson = null,
        CancellationToken ct = default)
    {
        if (candidatesJson == null)
        {
            return await SendJsonAsync(new
            {
                type = "connect_auth",
                sessionId,
                targetDeviceId,
                authTag = authTagBase64
            }, ct);
        }

        using var candDoc = JsonDocument.Parse(string.IsNullOrWhiteSpace(candidatesJson) ? "[]" : candidatesJson);
        using var audioCandDoc =
            JsonDocument.Parse(string.IsNullOrWhiteSpace(audioCandidatesJson) ? "[]" : audioCandidatesJson);
        return await SendJsonAsync(new
        {
            type = "connect_auth",
            sessionId,
            targetDeviceId,
            authTag = authTagBase64,
            candidates = candDoc.RootElement,
            audioCandidates = audioCandDoc.RootElement,
            transportCaps = LocalTransportCaps
        }, ct);
    }

    public async Task<bool> SendConnectAuthVerifiedAsync(
        string sessionId,
        string targetClientDeviceId,
        string hostVersion,
        string? candidatesJson = null,
        string? audioCandidatesJson = null,
        CancellationToken ct = default)
    {
        if (candidatesJson == null)
        {
            return await SendJsonAsync(new
            {
                type = "connect_auth_verified",
                sessionId,
                targetClientDeviceId,
                hostVersion
            }, ct);
        }

        using var candDoc = JsonDocument.Parse(string.IsNullOrWhiteSpace(candidatesJson) ? "[]" : candidatesJson);
        using var audioCandDoc =
            JsonDocument.Parse(string.IsNullOrWhiteSpace(audioCandidatesJson) ? "[]" : audioCandidatesJson);
        return await SendJsonAsync(new
        {
            type = "connect_auth_verified",
            sessionId,
            targetClientDeviceId,
            hostVersion,
            candidates = candDoc.RootElement,
            audioCandidates = audioCandDoc.RootElement,
            transportCaps = LocalTransportCaps
        }, ct);
    }

    public async Task<bool> SendBridgeCandidatesAsync(string sessionId, string candidatesJson,
        string? audioCandidatesJson = null, CancellationToken ct = default)
    {
        using var candDoc = JsonDocument.Parse(string.IsNullOrWhiteSpace(candidatesJson) ? "[]" : candidatesJson);
        using var audioCandDoc =
            JsonDocument.Parse(string.IsNullOrWhiteSpace(audioCandidatesJson) ? "[]" : audioCandidatesJson);
        return await SendJsonAsync(new
        {
            type = "bridge_candidates",
            sessionId,
            candidates = candDoc.RootElement,
            audioCandidates = audioCandDoc.RootElement,
            transportCaps = LocalTransportCaps
        }, ct);
    }

    public async Task SendRelayFallbackAsync(string sessionId, string channel = "video",
        CancellationToken ct = default)
    {
        channel = channel == "audio" ? "audio" : "video";
        if (!HoldRelayChannel(sessionId, channel))
        {
            RelayFallbackReceived?.Invoke(new RelayFallbackEventArgs
                { SessionId = sessionId, Channel = channel, Unavailable = true });
            return;
        }

        if (!await SendJsonAsync(new
            {
                type = "relay_fallback",
                sessionId,
                channel
            }, ct)) ReleaseRelayChannel(sessionId, channel);
    }

    public int RelayBitrateLimitKbps(string sessionId) =>
        _relayBitrates.TryGetValue(sessionId, out var current) ? current.Kbps : 50000;

    internal void ActivatePreparedRelay(RelayFallbackEventArgs route)
    {
        _recentRelayRoutes[(route.SessionId.ToUpperInvariant(), route.Channel)] = (route, Environment.TickCount64);
        if (route.Channel == "video" && route.InitialBitrateKbps > 0)
            SetRelayBitrate(route.SessionId, route.RouteId, route.InitialBitrateKbps, true);
    }

    private void SetRelayBitrate(string sessionId, string routeId, int kbps, bool initial)
    {
        if (kbps is < 1 or > 100_000 || string.IsNullOrEmpty(routeId)) return;
        if (_relayBitrates.TryGetValue(sessionId, out var current))
        {
            if (!initial && current.Route != routeId || current == (routeId, kbps)) return;
        }
        else if (!initial) return;

        _relayBitrates[sessionId] = (routeId, kbps);
        RelayBitrateChanged?.Invoke(sessionId);
    }

    private bool HoldRelayChannel(string sid, string channel)
    {
        if (sid.Length != 32) return false;
        lock (_relaySessionLock)
        {
            if (!_relaySessions.TryGetValue(sid, out int current) && _relaySessions.Count >= 10) return false;
            _relaySessions[sid] = current | (channel == "audio" ? 2 : 1);
            return true;
        }
    }

    private void ReleaseRelayChannel(string sid, string? channel = null)
    {
        lock (_relaySessionLock)
        {
            if (!_relaySessions.TryGetValue(sid, out int current)) return;
            int remaining = channel == "audio" ? current & ~2 : channel == "video" ? current & ~1 : 0;
            if (remaining == 0) _relaySessions.Remove(sid);
            else _relaySessions[sid] = remaining;
        }

        if (channel != "audio")
        {
            _relayBitrates.TryRemove(sid, out _);
            _relayLossReports.TryRemove(sid, out _);
        }
    }

    internal async Task<T> WaitForRelayAllocationAsync<T>(Task<T> offer, string sessionId, string channel,
        CancellationToken ct, Action<RelayQueueStatus>? showQueue = null)
    {
        using var lifetime = CancellationTokenSource.CreateLinkedTokenSource(ct);
        var queued = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        string sid = sessionId.ToUpperInvariant();
        var key = (sid, channel);

        void OnQueue(RelayQueueStatus status)
        {
            if (status.SessionId != sid || status.Channel != channel || offer.IsCompleted) return;
            queued.TrySetResult();
            showQueue?.Invoke(status);
        }

        void OnEnd(string ended, string _, string __)
        {
            if (ended.Equals(sid, StringComparison.OrdinalIgnoreCase)) lifetime.Cancel();
        }

        RelayQueueUpdated += OnQueue;
        SessionEnded += OnEnd;
        try
        {
            if (_relayQueues.TryGetValue(key, out var current) && Environment.TickCount64 - current.Received < 135_000)
                OnQueue(current.Status);
            var next = await Task.WhenAny(offer, queued.Task)
                .WaitAsync(TimeSpan.FromSeconds(12), lifetime.Token);
            if (next == offer) return await offer;
            return await offer.WaitAsync(TimeSpan.FromSeconds(135), lifetime.Token);
        }
        finally
        {
            SessionEnded -= OnEnd;
            RelayQueueUpdated -= OnQueue;
        }
    }

    internal Task SendRelayRouteStatusAsync(RelayFallbackEventArgs route, string status, CancellationToken ct = default,
        string? reason = null)
    {
        if (status == "failed" && reason != null)
        {
            long now = Environment.TickCount64;
            foreach (var entry in _relayFailures)
                if (now - entry.Value.At >= 30_000) _relayFailures.TryRemove(entry.Key, out _);
            if (_relayFailures.Count < 512)
                _relayFailures.TryAdd((route.SessionId, route.Channel, route.RouteId), (reason, now));
        }
        return SendJsonAsync(new
        {
            type = "relay_route_status", sessionId = route.SessionId, channel = route.Channel,
            routeId = route.RouteId, status
        }, ct);
    }

    internal void ReportRelayLoss(string sessionId, double loss)
    {
        if (!double.IsFinite(loss) || !_relayBitrates.TryGetValue(sessionId, out var relay)) return;
        long now = Environment.TickCount64;
        if (_relayLossReports.TryGetValue(sessionId, out long previous) && now - previous < 2000) return;
        _relayLossReports[sessionId] = now;
        _ = SendJsonAsync(new
        {
            type = "relay_route_status", sessionId, channel = "video", routeId = relay.Route,
            status = "quality", loss = Math.Clamp(loss, 0, 100)
        });
    }

    private readonly SemaphoreSlim _relayPathProbeGate = new(1, 1);
    private long _nextRelayPathProbeAt;
    private event Action<string, string, string>? RelaySwitchCommit;

    private void RequestRelayPathProbe(bool immediate = false)
    {
        long now = Environment.TickCount64;
        if (!immediate && now < Interlocked.Read(ref _nextRelayPathProbeAt)) return;
        Interlocked.Exchange(ref _nextRelayPathProbeAt, now + 35_000 + Random.Shared.Next(10_001));
        _ = SendJsonAsync(new { type = "relay_path_request" });
    }

    internal async Task<bool> WaitForRelaySwitchCommitAsync(RelayFallbackEventArgs route, CancellationToken ct)
    {
        var signal = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        void Commit(string sessionId, string channel, string routeId)
        {
            if (route.SessionId == sessionId && route.Channel == channel && route.RouteId == routeId)
                signal.TrySetResult(true);
        }
        RelaySwitchCommit += Commit;
        try
        {
            await SendRelayRouteStatusAsync(route, "prepared", ct);
            return await signal.Task.WaitAsync(TimeSpan.FromSeconds(7), ct);
        }
        catch (Exception ex) when (ex is OperationCanceledException or TimeoutException)
        {
            return false;
        }
        finally
        {
            RelaySwitchCommit -= Commit;
        }
    }

    private async Task ReplyToRelayPathProbeAsync(JsonElement message, ClientWebSocket? signalingSocket)
    {
        if (signalingSocket == null || !await _relayPathProbeGate.WaitAsync(0)) return;
        try
        {
            string? probeId = message.GetProperty("probeId").GetString();
            var candidates = message.GetProperty("candidates");
            if (!Guid.TryParseExact(probeId, "D", out _) ||
                candidates.GetArrayLength() is < 1 or > 3) return;
            var results = await Task.WhenAll(candidates.EnumerateArray().Select(MeasureRelayPathAsync));
            if (ReferenceEquals(_ws, signalingSocket))
                await SendJsonAsync(signalingSocket, new { type = "relay_path_result", probeId, results });
        }
        catch (Exception ex) when (ex is InvalidOperationException or KeyNotFoundException or JsonException
                                   or OperationCanceledException or HttpRequestException)
        {
        }
        finally
        {
            _relayPathProbeGate.Release();
        }
    }

    private static async Task<int[]> MeasureRelayPathAsync(JsonElement candidate)
    {
        int[] measurements = new int[2];
        if (!Uri.TryCreate(candidate.GetProperty("url").GetString(), UriKind.Absolute, out var endpoint) ||
            endpoint.Scheme != Uri.UriSchemeHttps || endpoint.AbsolutePath != "/relay" ||
            endpoint.UserInfo.Length != 0 || endpoint.Query.Length != 0 || endpoint.Fragment.Length != 0 ||
            !IPAddress.TryParse(candidate.GetProperty("address").GetString(), out var ip) ||
            ip.AddressFamily != AddressFamily.InterNetwork) return measurements;
        byte[] bytes = ip.GetAddressBytes();
        if (bytes[0] is 0 or 10 or 127 or >= 224 || bytes[0] == 169 && bytes[1] == 254 ||
            bytes[0] == 192 && bytes[1] == 168 || bytes[0] == 172 && bytes[1] is >= 16 and <= 31 ||
            bytes[0] == 100 && bytes[1] is >= 64 and <= 127) return measurements;
        for (int i = 0; i < measurements.Length; i++)
        {
            using var timeout = new CancellationTokenSource(TimeSpan.FromMilliseconds(1500));
            CancellationToken ct = timeout.Token;
            using var socket = new Socket(AddressFamily.InterNetwork, SocketType.Stream, ProtocolType.Tcp) { NoDelay = true };
            long start = Environment.TickCount64;
            try
            {
                await socket.ConnectAsync(ip, endpoint.Port, ct);
                int tcpRtt = (int)Math.Clamp(Environment.TickCount64 - start, 1, 2500);
                using var wire = new NetworkStream(socket, ownsSocket: false);
                using var tls = new System.Net.Security.SslStream(wire);
                await tls.AuthenticateAsClientAsync(new System.Net.Security.SslClientAuthenticationOptions
                    { TargetHost = endpoint.IdnHost }, ct);
                string nonce = Convert.ToHexString(System.Security.Cryptography.RandomNumberGenerator.GetBytes(8))
                    .ToLowerInvariant();
                byte[] request = Encoding.ASCII.GetBytes($"HEAD /relay-ping?n={nonce} HTTP/1.1\r\nHost: {endpoint.Authority}\r\nConnection: close\r\n\r\n");
                start = Environment.TickCount64;
                await tls.WriteAsync(request, ct);
                byte[] buffer = new byte[2048];
                int size = 0;
                while (size < buffer.Length)
                {
                    int read = await tls.ReadAsync(buffer.AsMemory(size), ct);
                    if (read == 0) break;
                    size += read;
                    string headers = Encoding.ASCII.GetString(buffer, 0, size);
                    int end = headers.IndexOf("\r\n\r\n", StringComparison.Ordinal);
                    if (end < 0) continue;
                    string[] lines = headers[..end].Split("\r\n");
                    if (lines[0].StartsWith("HTTP/1.1 404 ", StringComparison.Ordinal)) measurements[i] = tcpRtt;
                    else if (lines[0].StartsWith("HTTP/1.1 204 ", StringComparison.Ordinal) &&
                             lines.Skip(1).Any(line => line.Equals($"X-Osmium-Pong: {nonce}", StringComparison.OrdinalIgnoreCase)))
                        measurements[i] = (int)Math.Clamp(Environment.TickCount64 - start, 1, 2500);
                    break;
                }
            }
            catch (Exception ex) when (ex is IOException or SocketException or System.Security.Authentication.AuthenticationException
                                       or OperationCanceledException)
            {
            }
        }
        return measurements;
    }

    private async Task ReplyToRelayDiagnosisAsync(string sessionId, string channel, string routeId)
    {
        if (!_relayFailures.TryRemove((sessionId, channel, routeId), out var report) ||
            Environment.TickCount64 - report.At >= 30_000) return;
        await SendJsonAsync(new
        {
            type = "relay_route_status", sessionId, channel, routeId, status = "diagnosis", reason = report.Reason
        }).ConfigureAwait(false);
    }

    public Task<bool> SendChatSignalAsync(
        string sessionId,
        string action,
        string? candidatesJson = null,
        string? reason = null,
        CancellationToken ct = default)
    {
        if (action is "open" or "accept")
        {
            using var candDoc = JsonDocument.Parse(string.IsNullOrWhiteSpace(candidatesJson) ? "[]" : candidatesJson);
            return SendJsonAsync(new
            {
                type = "chat_signal",
                sessionId,
                action,
                candidates = candDoc.RootElement
            }, ct);
        }

        if (action == "reject")
        {
            return SendJsonAsync(new
            {
                type = "chat_signal",
                sessionId,
                action,
                reason = string.IsNullOrWhiteSpace(reason) ? "REJECTED" : reason
            }, ct);
        }

        return SendJsonAsync(new
        {
            type = "chat_signal",
            sessionId,
            action
        }, ct);
    }

    public Task<bool> SendExtendedDisplayInviteAsync(
        string inviteId,
        string targetDeviceId,
        string hostDeviceName,
        CancellationToken ct = default)
    {
        return SendJsonAsync(new
        {
            type = "extended_display_invite",
            inviteId,
            targetDeviceId = DeviceIdentity.NormalizeDeviceId(targetDeviceId),
            hostDeviceName
        }, ct);
    }

    internal async Task<bool> VerifyRelayProofAsync(RelayFallbackEventArgs route, string proof, CancellationToken ct)
    {
        if (!Uri.TryCreate(_serverUrl, UriKind.Absolute, out var server) || server.Scheme != "wss") return false;
        var key = (route.SessionId.ToUpperInvariant(), route.Channel, route.RouteId);
        var completion = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        if (!_relayProofChecks.TryAdd(key, completion)) return false;
        try
        {
            return await SendJsonAsync(new
                   {
                       type = "relay_auth_verify", sessionId = route.SessionId,
                       channel = route.Channel, routeId = route.RouteId, proof
                   }, ct) &&
                   await completion.Task.WaitAsync(ct);
        }
        finally
        {
            _relayProofChecks.TryRemove(key, out _);
        }
    }

    public async Task SendSessionConfirmAsync(string sessionId)
    {
        if (!_isTransportRegistered || string.IsNullOrWhiteSpace(sessionId)) return;
        await SendJsonAsync(new
        {
            type = "session_confirm",
            sessionId
        });
    }

    public async Task SendConnectAcceptAsync(
        string sessionId,
        string targetClientDeviceId,
        string hostPublicKeyBase64,
        string hostChallengeNonceBase64,
        string candidatesJson,
        bool enableEncryption = true)
    {
        using var candDoc = JsonDocument.Parse(string.IsNullOrWhiteSpace(candidatesJson) ? "[]" : candidatesJson);
        await SendJsonAsync(new
        {
            type = "connect_accept",
            sessionId,
            targetClientDeviceId,
            accepted = true,
            hostPublicKey = hostPublicKeyBase64,
            hostChallengeNonce = hostChallengeNonceBase64,
            enableEncryption,
            candidates = candDoc.RootElement
        });
    }

    public async Task SendConnectRejectAsync(string sessionId, string targetClientDeviceId, string code, string reason)
    {
        await SendJsonAsync(new
        {
            type = "connect_reject",
            sessionId,
            targetClientDeviceId,
            code,
            reason
        });
    }

    public async Task SendSessionEndAsync(string sessionId, string targetDeviceId, string reason, string? role = null,
        bool failed = false)
    {
        ReleaseRelayChannel(sessionId);
        if (!_isTransportRegistered) return;
        await SendJsonAsync(new
        {
            type = "session_end",
            sessionId,
            targetDeviceId,
            reason,
            role,
            failed
        });
    }

    public async Task SendAccountForceDisconnectAsync(string targetHostDeviceId)
    {
        if (!_isTransportRegistered) return;
        await SendJsonAsync(new
        {
            type = "account_force_disconnect",
            targetHostDeviceId = DeviceIdentity.NormalizeDeviceId(targetHostDeviceId)
        });
    }

    public async Task SendAccountBlacklistUserAsync(string targetHostDeviceId)
    {
        if (!_isTransportRegistered) return;
        await SendJsonAsync(new
        {
            type = "account_blacklist_user",
            targetHostDeviceId = DeviceIdentity.NormalizeDeviceId(targetHostDeviceId)
        });
    }

    public Task<bool> SendQuickLaunchBrowseRequestAsync(string requestId, string targetDeviceId, string path)
    {
        if (!_isTransportRegistered) return Task.FromResult(false);
        return SendJsonAsync(new
        {
            type = "quick_launch_browse_req",
            requestId,
            targetDeviceId = DeviceIdentity.NormalizeDeviceId(targetDeviceId),
            path = path ?? string.Empty
        });
    }

    public Task<bool> SendQuickLaunchBrowseResponseAsync(string requesterDeviceId, QuickLaunchBrowseResult res)
    {
        if (!_isTransportRegistered) return Task.FromResult(false);
        return SendJsonAsync(new
        {
            type = "quick_launch_browse_res",
            requestId = res.RequestId,
            requesterDeviceId = DeviceIdentity.NormalizeDeviceId(requesterDeviceId),
            ok = res.Ok,
            code = res.Code,
            reason = res.Reason,
            currentPath = res.CurrentPath,
            parentPath = res.ParentPath,
            directories = res.Directories,
            executables = res.Executables
        });
    }

    public Task<bool> SendQuickLaunchValidateRequestAsync(string requestId, string targetDeviceId, string path)
    {
        if (!_isTransportRegistered) return Task.FromResult(false);
        return SendJsonAsync(new
        {
            type = "quick_launch_validate_req",
            requestId,
            targetDeviceId = DeviceIdentity.NormalizeDeviceId(targetDeviceId),
            path = path ?? string.Empty
        });
    }

    public Task<bool> SendQuickLaunchValidateResponseAsync(string requesterDeviceId, QuickLaunchValidateResult res)
    {
        if (!_isTransportRegistered) return Task.FromResult(false);
        return SendJsonAsync(new
        {
            type = "quick_launch_validate_res",
            requestId = res.RequestId,
            requesterDeviceId = DeviceIdentity.NormalizeDeviceId(requesterDeviceId),
            ok = res.Ok,
            code = res.Code,
            reason = res.Reason,
            needsExeSelection = res.NeedsExeSelection,
            directoryPath = res.DirectoryPath,
            resolvedExePath = res.ResolvedExePath,
            suggestedName = res.SuggestedName,
            iconData = res.IconData,
            candidates = res.Candidates
        });
    }

    public Task<bool> SendQuickLaunchStartRequestAsync(
        string requestId,
        string targetDeviceId,
        string appId,
        string exePath,
        string appName)
    {
        if (!_isTransportRegistered) return Task.FromResult(false);
        return SendJsonAsync(new
        {
            type = "quick_launch_start_req",
            requestId,
            targetDeviceId = DeviceIdentity.NormalizeDeviceId(targetDeviceId),
            appId = appId ?? string.Empty,
            exePath = exePath ?? string.Empty,
            appName = appName ?? string.Empty
        });
    }

    public Task<bool> SendQuickLaunchStartResponseAsync(string requesterDeviceId, QuickLaunchStartResponse res)
    {
        if (!_isTransportRegistered) return Task.FromResult(false);
        return SendJsonAsync(new
        {
            type = "quick_launch_start_res",
            requestId = res.RequestId,
            requesterDeviceId = DeviceIdentity.NormalizeDeviceId(requesterDeviceId),
            status = res.Status,
            ok = res.Ok,
            code = res.Code,
            reason = res.Reason,
            pid = res.Pid
        });
    }

    public Task<bool> SendQuickLaunchCancelAsync(string requestId, string targetDeviceId)
    {
        if (!_isTransportRegistered) return Task.FromResult(false);
        return SendJsonAsync(new
        {
            type = "quick_launch_cancel",
            requestId,
            targetDeviceId = DeviceIdentity.NormalizeDeviceId(targetDeviceId)
        });
    }

    private Task<bool> SendJsonAsync(object payload, CancellationToken ct = default)
        => SendJsonAsync(_ws, payload, ct);

    private async Task<bool> SendJsonAsync(ClientWebSocket? ws, object payload, CancellationToken ct = default)
    {
        if (ws == null || ws.State != WebSocketState.Open) return false;

        string json = JsonSerializer.Serialize(payload);
        byte[] bytes = Encoding.UTF8.GetBytes(json);

        using var sendTimeoutCts = CancellationTokenSource.CreateLinkedTokenSource(ct);
        sendTimeoutCts.CancelAfter(SendTimeout);
        CancellationToken sendToken = sendTimeoutCts.Token;

        bool lockAcquired = false;
        try
        {
            await _sendLock.WaitAsync(sendToken);
            lockAcquired = true;

            if (ws.State == WebSocketState.Open)
            {
                await ws.SendAsync(bytes, WebSocketMessageType.Text, true, sendToken);
                return true;
            }

            return false;
        }
        catch (OperationCanceledException) when (ct.IsCancellationRequested)
        {
            throw;
        }
        catch
        {
            try
            {
                ws.Abort();
            }
            catch
            {
            }

            return false;
        }
        finally
        {
            if (lockAcquired)
            {
                _sendLock.Release();
            }
        }
    }
}
