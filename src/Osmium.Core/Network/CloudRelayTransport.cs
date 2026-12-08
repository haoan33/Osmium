using System.Buffers;
using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Net;
using System.Net.Http;
using System.Net.Sockets;
using System.Net.WebSockets;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Threading.Channels;
using Osmium.Core.Interop;
using Osmium.Core.Services;

namespace Osmium.Core.Network;

public sealed record RelayConnectionInfo(string Endpoint, string Location, string NodeLabel, string Isp);

public sealed class CloudRelayTransport : IDisposable
{
    public const int RecoveryTimeoutSeconds = 30;

    private const int MaxPacketBytes = 32768;
    private const int MaxBatchPayloadBytes = 36864;
    private const int DefaultMaxQueuedVideoBytes = 1024 * 1024;
    private const int DefaultMaxSendWindowBytes = 2048 * 1024;
    private const int DefaultSilenceTimeoutMs = 4000;
    private const int MaxQueuedAudioPackets = 8;
    private const int MaxIncomingFrameBytes = 131072;
    private const int SocketBufferBytes = 1024 * 1024;

    private static int s_maxQueuedVideoBytes = DefaultMaxQueuedVideoBytes;
    private static int s_maxSendWindowBytes = DefaultMaxSendWindowBytes;
    private static int s_silenceTimeoutMs = DefaultSilenceTimeoutMs;

    public static void ConfigureAdvancedTuning(int maxQueuedVideoKb, int maxSendWindowKb, int silenceTimeoutMs)
    {
        Volatile.Write(ref s_maxQueuedVideoBytes, Math.Clamp(maxQueuedVideoKb, 128, 2048) * 1024);
        Volatile.Write(ref s_maxSendWindowBytes, Math.Clamp(maxSendWindowKb, 256, 4096) * 1024);
        Volatile.Write(ref s_silenceTimeoutMs, Math.Clamp(silenceTimeoutMs, 2000, 15000));
    }

    private readonly IntPtr _nativeTransport;
    private readonly LoggingService _log;
    private readonly string _relayLabel;
    private ClientWebSocket _ws = CreateSocket();
    private readonly CancellationTokenSource _cts = new();
    private TaskCompletionSource<bool> _peerReadyTcs = new(TaskCreationOptions.RunContinuationsAsynchronously);
    private string? _authenticatedRouteId;

    private readonly ConcurrentQueue<(byte[] Buf, int Len)> _ctrlQueue = new();
    private readonly object _audioQueueLock = new();
    private readonly Queue<(byte[] Buf, int Len)> _audioQueue = new();
    private int _queuedAudioCount;
    private readonly object _videoQueueLock = new();
    private readonly Queue<(byte[] Buf, int Len, int GroupId, long QueuedAt)> _videoQueue = new();
    private RelaySendWindow _sendWindow = new(Volatile.Read(ref s_maxSendWindowBytes));
    private bool _flowControl;
    private bool _isHost;
    private long _lastAckBytes;
    private long _lastAckMs;
    private long _pendingAckBytes;
    private long _receivedAtRouteStart;
    private readonly SemaphoreSlim _sendSignal = new(0, 1);
    private int _signalPending;
    private int _queuedVideoBytes;
    private int _droppedVideoGroupId;
    private int _disposed;

    private long _diagTxBytes;
    private long _diagDropPFrames;
    private long _diagEvictKeyframes;
    private long _diagRxBatches;
    private long _diagRxBytes;
    private long _diagRxOverflows;
    private long _diagPushFails;
    private long _diagMaxSendMs;
    private long _diagLastLogMs;
    private long _lastRelayReceiveMs;

    private OsmiumRelaySendDelegate? _sendDelegate;
    private Task? _sendTask;
    private Task? _recvTask;
    private Task? _routeTask;

    private RelayConnectionInfo? _connectionInfo;
    public RelayConnectionInfo? ConnectionInfo => Volatile.Read(ref _disposed) == 0
        ? Volatile.Read(ref _connectionInfo)
        : null;
    public string EndpointLabel => ConnectionInfo is { Location.Length: > 0 } info
        ? $"{info.Location} ({_relayLabel})"
        : _relayLabel;

    public CloudRelayTransport(IntPtr nativeTransport, string endpointLabel, LoggingService log)
    {
        _nativeTransport = nativeTransport;
        _relayLabel = string.IsNullOrWhiteSpace(endpointLabel) ? "Relay" : endpointLabel;
        _log = log;
    }

    private static ClientWebSocket CreateSocket()
    {
        var socket = new ClientWebSocket();
        socket.Options.KeepAliveInterval = TimeSpan.FromSeconds(15);
        socket.Options.HttpVersion = HttpVersion.Version11;
        socket.Options.HttpVersionPolicy = HttpVersionPolicy.RequestVersionExact;
        socket.Options.DangerousDeflateOptions = null;
        socket.Options.CollectHttpResponseDetails = true;
        return socket;
    }

    public static Uri BuildRelayUri(string signalingServerUrl, string relayPath, string sessionId, string role,
        string relayToken, string? routeId = null)
    {
        string rawPath = string.IsNullOrWhiteSpace(relayPath) ? "/relay" : relayPath.Trim();
        string admission = routeId == null
            ? $"token={Uri.EscapeDataString(relayToken)}"
            : $"routeId={Uri.EscapeDataString(routeId)}";
        string query =
            $"sessionId={Uri.EscapeDataString(sessionId)}&role={Uri.EscapeDataString(role)}&{admission}&flow=1";

        if (Uri.TryCreate(rawPath, UriKind.Absolute, out var absUri) &&
            (string.Equals(absUri.Scheme, "ws", StringComparison.OrdinalIgnoreCase) ||
             string.Equals(absUri.Scheme, "wss", StringComparison.OrdinalIgnoreCase) ||
             string.Equals(absUri.Scheme, "http", StringComparison.OrdinalIgnoreCase) ||
             string.Equals(absUri.Scheme, "https", StringComparison.OrdinalIgnoreCase)))
        {
            string wsScheme = string.Equals(absUri.Scheme, "http", StringComparison.OrdinalIgnoreCase) ||
                              string.Equals(absUri.Scheme, "ws", StringComparison.OrdinalIgnoreCase)
                ? "ws"
                : "wss";
            var absBuilder = new UriBuilder(absUri)
            {
                Scheme = wsScheme,
                Path = string.IsNullOrWhiteSpace(absUri.AbsolutePath) || absUri.AbsolutePath == "/"
                    ? "/relay"
                    : absUri.AbsolutePath,
                Query = query
            };
            if (absUri.IsDefaultPort) absBuilder.Port = -1;
            return absBuilder.Uri;
        }

        string normalized = SignalingClient.NormalizeServerUrl(signalingServerUrl);
        var baseUri = new Uri(normalized);
        string path = rawPath.StartsWith('/') ? rawPath : "/" + rawPath;

        var ub = new UriBuilder(baseUri)
        {
            Path = path,
            Query = query
        };
        return ub.Uri;
    }

    public async Task<bool> ConnectAndBindAsync(
        Uri relayUri,
        byte[] sessionToken16,
        int localRole,
        int peerReadyTimeoutMs,
        CancellationToken ct,
        SignalingClient? signaling = null,
        RelayFallbackEventArgs? allocation = null)
    {
        bool ok;
        if (signaling == null || allocation == null || string.IsNullOrEmpty(allocation.RouteId))
        {
            ok = await ConnectPathAsync(relayUri, sessionToken16, localRole, peerReadyTimeoutMs, ct, _cts.Token);
        }
        else
        {
            var ready = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            _routeTask = FollowAllocationsAsync(signaling, allocation, sessionToken16, localRole, peerReadyTimeoutMs,
                ready, ct);
            ok = await ready.Task;
        }

        return ok;
    }

    private async Task FollowAllocationsAsync(SignalingClient signaling, RelayFallbackEventArgs first,
        byte[] sessionToken, int localRole, int timeoutMs, TaskCompletionSource<bool> ready, CancellationToken startup)
    {
        var updates = Channel.CreateBounded<RelayFallbackEventArgs>(new BoundedChannelOptions(8)
        {
            FullMode = BoundedChannelFullMode.DropOldest, SingleReader = true
        });

        void OnRoute(RelayFallbackEventArgs update)
        {
            if (update.SessionId.Equals(first.SessionId, StringComparison.OrdinalIgnoreCase) &&
                update.Channel == first.Channel)
                updates.Writer.TryWrite(update);
        }

        signaling.RelayFallbackReceived += OnRoute;
        using var sessionLifetime = CancellationTokenSource.CreateLinkedTokenSource(_cts.Token);
        void OnSessionEnded(string sessionId, string _, string __)
        {
            if (!sessionId.Equals(first.SessionId, StringComparison.OrdinalIgnoreCase)) return;
            try { sessionLifetime.Cancel(); } catch (ObjectDisposedException) { }
        }
        signaling.SessionEnded += OnSessionEnded;
        PreparedRelay? prepared = null;
        try
        {
            using var initialCancellation = startup.Register(() => ready.TrySetResult(false));
            var seen = new HashSet<string>();
            var route = signaling.LatestRelayRoute(first);
            bool wasConnected = false;
            while (!sessionLifetime.IsCancellationRequested && !route.Unavailable && seen.Add(route.RouteId))
            {
                using var lifetime = CancellationTokenSource.CreateLinkedTokenSource(sessionLifetime.Token);
                var path = route.Channel == "audio" ? route.AudioRelayPath : route.RelayPath;
                var ticket = route.Channel == "audio" ? route.AudioRelayToken : route.RelayToken;
                var next = NextRouteAsync(updates.Reader, seen, lifetime.Token);
                string failureReason = "unknown";
                if (Uri.TryCreate(path, UriKind.Absolute, out var endpoint) && endpoint.Scheme == "wss" &&
                    !string.IsNullOrEmpty(ticket))
                {
                    var uri = BuildRelayUri("", path, route.SessionId, localRole == 2 ? "host" : "client", ticket,
                        route.RouteId);
                    bool? preparedFlow = prepared?.FlowControl;
                    prepared = null;
                    var opening = ConnectPathAsync(uri, sessionToken, localRole, timeoutMs, lifetime.Token,
                        lifetime.Token, signaling, route, ticket, preparedFlow);
                    if (await Task.WhenAny(opening, next) == opening && await opening)
                    {
                        wasConnected = true;
                        ready.TrySetResult(true);
                        if (route.Replacement) signaling.ActivatePreparedRelay(route);
                        await ReportRouteAsync(signaling, route, "ready");
                        Task watchdog = WaitForRelaySilenceAsync(lifetime.Token);
                        Task ended = await Task.WhenAny(_recvTask!, _sendTask!, next, watchdog);
                        while (ended == next && await next is { Replacement: true } replacement)
                        {
                            using var preparation = CancellationTokenSource.CreateLinkedTokenSource(lifetime.Token);
                            var openingReplacement = PrepareReplacementAsync(replacement, signaling, localRole, preparation.Token);
                            var completed = await Task.WhenAny(openingReplacement, _recvTask!, _sendTask!, watchdog);
                            if (completed != openingReplacement) preparation.Cancel();
                            prepared = await openingReplacement;
                            if (prepared != null)
                            {
                                if (await signaling.WaitForRelaySwitchCommitAsync(replacement, lifetime.Token)) break;
                                prepared.Socket.Dispose();
                                prepared = null;
                            }

                            seen.Add(replacement.RouteId);
                            await ReportRouteAsync(signaling, replacement, "failed");
                            next = NextRouteAsync(updates.Reader, seen, lifetime.Token);
                            if (completed != openingReplacement) { ended = completed; break; }
                            ended = await Task.WhenAny(_recvTask!, _sendTask!, next, watchdog);
                        }
                        failureReason = ended == watchdog ? "media_timeout" :
                            _ws.CloseStatus == WebSocketCloseStatus.NormalClosure ? "transport_closed" : "relay_unreachable";
                    }

                    lifetime.Cancel();
                    _ws.Abort();
                    await opening;
                    Volatile.Write(ref _connectionInfo, null);
                    if (_recvTask != null && _sendTask != null)
                        await Task.WhenAll(_recvTask, _sendTask);
                }

                lifetime.Cancel();
                RelayFallbackEventArgs? queued = await next;
                if (wasConnected && (queued == null || queued.Unavailable) && !sessionLifetime.IsCancellationRequested)
                {
                    queued = await RecoverRelayAsync(signaling, route, updates.Reader, seen, failureReason, sessionLifetime.Token);
                }
                else if (queued == null && !sessionLifetime.IsCancellationRequested)
                {
                    await ReportRouteAsync(signaling, route, "failed");
                    using var wait = CancellationTokenSource.CreateLinkedTokenSource(sessionLifetime.Token);
                    try
                    {
                        queued = await signaling.WaitForRelayAllocationAsync(
                            NextRouteAsync(updates.Reader, seen, wait.Token), route.SessionId, route.Channel,
                            wait.Token);
                    }
                    catch (TimeoutException)
                    {
                    }
                    finally
                    {
                        wait.Cancel();
                    }
                }

                if (queued == null) break;

                _ws.Dispose();
                _ws = CreateSocket();
                _recvTask = _sendTask = null;
                _authenticatedRouteId = null;
                _peerReadyTcs = new(TaskCreationOptions.RunContinuationsAsynchronously);
                Volatile.Write(ref _flowControl, false);
                _sendWindow = new(Volatile.Read(ref s_maxSendWindowBytes));
                _lastAckMs = _lastAckBytes = 0;
                _receivedAtRouteStart = Interlocked.Read(ref _diagRxBytes);
                Interlocked.Exchange(ref _pendingAckBytes, 0);
                DrainAndReturnPooledQueues();
                route = queued;
            }
        }
        catch (OperationCanceledException)
        {
        }
        finally
        {
            Volatile.Write(ref _connectionInfo, null);
            prepared?.Socket.Dispose();
            signaling.SessionEnded -= OnSessionEnded;
            signaling.RelayFallbackReceived -= OnRoute;
            ready.TrySetResult(false);
        }
    }

    private async Task WaitForRelaySilenceAsync(CancellationToken ct)
    {
        int silenceTimeoutMs = Volatile.Read(ref s_silenceTimeoutMs);
        while (Environment.TickCount64 - Interlocked.Read(ref _lastRelayReceiveMs) < silenceTimeoutMs)
            await Task.Delay(500, ct);
        _log.Warn($"Cloud relay is no longer receiving data ({_relayLabel}); requesting a replacement.");
    }

    private static async Task<RelayFallbackEventArgs?> RecoverRelayAsync(SignalingClient signaling,
        RelayFallbackEventArgs failed, ChannelReader<RelayFallbackEventArgs> updates, HashSet<string> seen, string reason,
        CancellationToken ct)
    {
        using var recovery = CancellationTokenSource.CreateLinkedTokenSource(ct);
        recovery.CancelAfter(TimeSpan.FromSeconds(RecoveryTimeoutSeconds));
        var next = NextRouteAsync(updates, seen, recovery.Token, ignoreUnavailable: true);
        while (!next.IsCompleted && !recovery.IsCancellationRequested)
        {
            if (signaling.State == SignalingConnectionState.Connected)
            {
                await signaling.SendRelayRouteStatusAsync(failed, "failed", recovery.Token, reason);
                if (!next.IsCompleted)
                    await signaling.SendRelayFallbackAsync(failed.SessionId, failed.Channel, recovery.Token);
            }
            await Task.WhenAny(next, Task.Delay(2500, recovery.Token));
        }
        return await next;
    }

    private static async Task<RelayFallbackEventArgs?> NextRouteAsync(ChannelReader<RelayFallbackEventArgs> updates,
        HashSet<string> seen, CancellationToken ct, bool ignoreUnavailable = false)
    {
        try
        {
            while (await updates.WaitToReadAsync(ct))
                if (updates.TryRead(out var route) && (route.Unavailable ? !ignoreUnavailable :
                                                       (!string.IsNullOrEmpty(route.RouteId) &&
                                                        !seen.Contains(route.RouteId))))
                    return route;
        }
        catch (OperationCanceledException) when (ct.IsCancellationRequested)
        {
        }

        return null;
    }

    private static async Task ReportRouteAsync(SignalingClient signaling, RelayFallbackEventArgs route, string status)
    {
        try
        {
            await signaling.SendRelayRouteStatusAsync(route, status).WaitAsync(TimeSpan.FromSeconds(2));
        }
        catch
        {
        }
    }

    private async Task<bool> ConnectPathAsync(Uri relayUri, byte[] sessionToken16, int localRole,
        int peerReadyTimeoutMs, CancellationToken ct, CancellationToken connectionLifetime,
        SignalingClient? signaling = null, RelayFallbackEventArgs? allocation = null, string? ticket = null,
        bool? preparedFlow = null)
    {
        try
        {
            using var linked = CancellationTokenSource.CreateLinkedTokenSource(ct, _cts.Token);
            _isHost = localRole == 2;
            if (preparedFlow == null)
            {
                await OpenRelaySocketAsync(_ws, relayUri, allocation, ticket, linked.Token);
                if (allocation != null)
                {
                    using var verification = CancellationTokenSource.CreateLinkedTokenSource(linked.Token);
                    verification.CancelAfter(TimeSpan.FromSeconds(15));
                    if (!await AuthenticateNodeAsync(_ws, signaling!, allocation, verification.Token)) return false;
                }
            }
            _authenticatedRouteId = allocation?.RouteId;

            bool BindNative()
            {
                if (_sendDelegate != null) return true;
                _sendDelegate = OnNativeSendRelay;
                if (NativeMethods.Osmium_EnableTransportRelay(
                        _nativeTransport,
                        sessionToken16,
                        localRole,
                        _sendDelegate,
                        _relayLabel) == 0)
                {
                    _sendDelegate = null;
                    _log.Warn("Osmium_EnableTransportRelay returned 0");
                    return false;
                }
                return true;
            }

            if (preparedFlow is bool flowControl)
            {
                Volatile.Write(ref _flowControl, flowControl);
                if (!CompletePeerReady(BindNative)) return false;
            }
            _recvTask = Task.Run(() => ReceiveLoopAsync(BindNative, connectionLifetime));
            _sendTask = Task.Run(async () =>
            {
                try
                {
                    if (allocation == null || await _peerReadyTcs.Task.WaitAsync(connectionLifetime))
                        await SendLoopAsync(connectionLifetime);
                }
                catch (OperationCanceledException) when (connectionLifetime.IsCancellationRequested)
                {
                }
            });
            SignalSendLoop();

            using var peerTimeout =
                new CancellationTokenSource(TimeSpan.FromMilliseconds(Math.Max(2000, peerReadyTimeoutMs)));
            using var waitLinked = CancellationTokenSource.CreateLinkedTokenSource(linked.Token, peerTimeout.Token);
            using var reg = waitLinked.Token.Register(() => _peerReadyTcs.TrySetResult(false));

            bool ready = await _peerReadyTcs.Task;
            if (!ready)
            {
                _log.Warn(RelayDiagnostics.FormatFailure(relayUri, localRole, "peer_ready_timeout",
                    _ws.HttpStatusCode, _ws.HttpResponseHeaders, null));
                return false;
            }

            var node = allocation?.Node;
            var info = new RelayConnectionInfo($"{relayUri.Scheme}://{relayUri.Host}:{relayUri.Port}",
                node?.Location ?? string.Empty, node?.Label ?? string.Empty, node?.Isp ?? string.Empty);
            Volatile.Write(ref _connectionInfo, info);
            _log.Info($"CloudRelayTransport connected ({(localRole == 2 ? "host" : "client")}): " +
                      $"{EndpointLabel}, endpoint={info.Endpoint}, node={info.NodeLabel}, isp={info.Isp}");
            return true;
        }
        catch (Exception ex)
        {
            _log.Warn(RelayDiagnostics.FormatFailure(relayUri, localRole, "connect",
                _ws.HttpStatusCode, _ws.HttpResponseHeaders, ex));
            return false;
        }
    }

    private static async Task OpenRelaySocketAsync(ClientWebSocket webSocket, Uri relayUri,
        RelayFallbackEventArgs? allocation, string? ticket, CancellationToken ct)
    {
        using var connectTimeout = new CancellationTokenSource(TimeSpan.FromSeconds(8));
        using var connectLinked =
            CancellationTokenSource.CreateLinkedTokenSource(ct, connectTimeout.Token);
        var verifiedRelayIp = IPAddress.TryParse(allocation?.Node?.Address, out var address) &&
                              address.AddressFamily == AddressFamily.InterNetwork ? address : null;

        using var handler = new SocketsHttpHandler
        {
            Proxy = LocalProxyPolicy.Instance,
            UseProxy = verifiedRelayIp == null && !IPAddress.TryParse(relayUri.Host, out _),
            AllowAutoRedirect = allocation == null,
            ConnectCallback = async (context, token) =>
            {
                string host = context.DnsEndPoint.Host;
                int port = context.DnsEndPoint.Port;
                if (verifiedRelayIp != null)
                {
                    if (!string.Equals(host, relayUri.IdnHost, StringComparison.OrdinalIgnoreCase) || port != relayUri.Port)
                        throw new InvalidOperationException("Relay endpoint changed");
                    var relaySocket = new Socket(AddressFamily.InterNetwork, SocketType.Stream, ProtocolType.Tcp)
                    {
                        NoDelay = true,
                        SendBufferSize = SocketBufferBytes,
                        ReceiveBufferSize = SocketBufferBytes
                    };
                    try
                    {
                        await relaySocket.ConnectAsync(verifiedRelayIp, port, token);
                        return new NetworkStream(relaySocket, ownsSocket: true);
                    }
                    catch
                    {
                        relaySocket.Dispose();
                        throw;
                    }
                }
                Socket socket;
                try
                {
                    IPAddress[] v4Addrs;
                    if (IPAddress.TryParse(host, out var parsed))
                    {
                        v4Addrs = parsed.AddressFamily == AddressFamily.InterNetwork ? [parsed] : [];
                    }
                    else
                    {
                        v4Addrs = await Dns.GetHostAddressesAsync(host, AddressFamily.InterNetwork, token);
                    }

                    if (v4Addrs.Length > 0)
                    {
                        socket = await StaggeredTcpConnect.ConnectAsync(v4Addrs, port,
                            () => new Socket(AddressFamily.InterNetwork, SocketType.Stream, ProtocolType.Tcp)
                            {
                                NoDelay = true,
                                SendBufferSize = SocketBufferBytes,
                                ReceiveBufferSize = SocketBufferBytes
                            }, token);
                        return new NetworkStream(socket, ownsSocket: true);
                    }
                }
                catch when (!token.IsCancellationRequested)
                {
                }

                socket = new Socket(SocketType.Stream, ProtocolType.Tcp)
                {
                    NoDelay = true,
                    SendBufferSize = SocketBufferBytes,
                    ReceiveBufferSize = SocketBufferBytes
                };
                try
                {
                    await socket.ConnectAsync(context.DnsEndPoint, token);
                    return new NetworkStream(socket, ownsSocket: true);
                }
                catch
                {
                    socket.Dispose();
                    throw;
                }
            }
        };
        using var invoker = new HttpMessageInvoker(handler);

        if (allocation != null) webSocket.Options.SetRequestHeader("Authorization", $"Bearer {ticket}");
        await webSocket.ConnectAsync(relayUri, invoker, connectLinked.Token);
    }

    private sealed record PreparedRelay(ClientWebSocket Socket, bool FlowControl, RelayFallbackEventArgs Route);

    private async Task<PreparedRelay?> PrepareReplacementAsync(RelayFallbackEventArgs route,
        SignalingClient signaling, int localRole, CancellationToken ct)
    {
        var path = route.Channel == "audio" ? route.AudioRelayPath : route.RelayPath;
        var ticket = route.Channel == "audio" ? route.AudioRelayToken : route.RelayToken;
        if (!Uri.TryCreate(path, UriKind.Absolute, out var address) || address.Scheme != "wss" ||
            string.IsNullOrEmpty(ticket)) return null;
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(ct);
        timeout.CancelAfter(TimeSpan.FromSeconds(10));
        var socket = CreateSocket();
        bool prepared = false;
        try
        {
            var uri = BuildRelayUri("", path, route.SessionId, localRole == 2 ? "host" : "client", ticket, route.RouteId);
            await OpenRelaySocketAsync(socket, uri, route, ticket, timeout.Token);
            if (!await AuthenticateNodeAsync(socket, signaling, route, timeout.Token)) return null;

            var buffer = new byte[512];
            int size = 0;
            while (size < buffer.Length)
            {
                var part = await socket.ReceiveAsync(buffer.AsMemory(size), timeout.Token);
                if (part.MessageType != WebSocketMessageType.Text) return null;
                size += part.Count;
                if (!part.EndOfMessage) continue;
                using var json = JsonDocument.Parse(buffer.AsMemory(0, size));
                var message = json.RootElement;
                if (message.GetProperty("type").GetString() != "relay_peer_ready" ||
                    message.GetProperty("routeId").GetString() != route.RouteId) return null;
                prepared = true;
                return new PreparedRelay(socket, message.TryGetProperty("flowControl", out var flow) &&
                    flow.ValueKind == JsonValueKind.True, route);
            }
        }
        catch (Exception ex) when (ex is WebSocketException or IOException or OperationCanceledException or
                                   HttpRequestException or JsonException or InvalidOperationException or KeyNotFoundException)
        {
        }
        finally
        {
            if (!prepared) socket.Dispose();
        }
        return null;
    }

    private static async Task<bool> AuthenticateNodeAsync(ClientWebSocket socket, SignalingClient signaling, RelayFallbackEventArgs route,
        CancellationToken ct)
    {
        var challenge = new byte[512];
        int length = 0;
        while (length < challenge.Length)
        {
            var result = await socket.ReceiveAsync(challenge.AsMemory(length), ct);
            if (result.MessageType != WebSocketMessageType.Text) return false;
            length += result.Count;
            if (!result.EndOfMessage) continue;
            using var json = JsonDocument.Parse(challenge.AsMemory(0, length));
            var root = json.RootElement;
            if (root.GetProperty("type").GetString() != "relay_auth_challenge" ||
                root.GetProperty("routeId").GetString() != route.RouteId) return false;
            var proof = root.GetProperty("proof").GetString();
            return proof?.Length == 64 && await signaling.VerifyRelayProofAsync(route, proof, ct);
        }

        return false;
    }

    private int OnNativeSendRelay(IntPtr dataPtr, int length, int dropGroupId)
    {
        if (Volatile.Read(ref _disposed) != 0 || dataPtr == IntPtr.Zero || length <= 0 || length > MaxPacketBytes)
        {
            return 0;
        }

        if (_ws.State != WebSocketState.Open)
        {
            return 0;
        }


        if (dropGroupId == 0)
        {
            byte[] rented = ArrayPool<byte>.Shared.Rent(length);
            Marshal.Copy(dataPtr, rented, 0, length);
            _ctrlQueue.Enqueue((rented, length));
        }
        else if (dropGroupId == -1)
        {
            byte[] rentedAudio = ArrayPool<byte>.Shared.Rent(length);
            Marshal.Copy(dataPtr, rentedAudio, 0, length);
            lock (_audioQueueLock)
            {
                while (_audioQueue.Count >= MaxQueuedAudioPackets)
                {
                    var staleAudio = _audioQueue.Dequeue();
                    ArrayPool<byte>.Shared.Return(staleAudio.Buf);
                }

                _audioQueue.Enqueue((rentedAudio, length));
                Volatile.Write(ref _queuedAudioCount, _audioQueue.Count);
            }
        }
        else
        {
            bool isKeyframe = dropGroupId <= -2;
            if (!isKeyframe && dropGroupId == Volatile.Read(ref _droppedVideoGroupId))
            {
                return 1;
            }

            lock (_videoQueueLock)
            {
                if (!isKeyframe && dropGroupId == _droppedVideoGroupId)
                {
                    return 1;
                }

                int maxQueuedVideoBytes = Volatile.Read(ref s_maxQueuedVideoBytes);
                int byteLimit = isKeyframe ? maxQueuedVideoBytes * 2 : maxQueuedVideoBytes;
                while (_queuedVideoBytes + length > byteLimit && _videoQueue.Count > 0)
                {
                    int targetGroup = _videoQueue.Peek().GroupId;
                    bool targetIsKeyframe = targetGroup <= -2;


                    if (targetIsKeyframe && (!isKeyframe || targetGroup == dropGroupId))
                    {
                        if (!isKeyframe)
                        {
                            Volatile.Write(ref _droppedVideoGroupId, dropGroupId);
                            return 1;
                        }

                        break;
                    }

                    if (!targetIsKeyframe)
                    {
                        Volatile.Write(ref _droppedVideoGroupId, targetGroup);
                        Interlocked.Increment(ref _diagDropPFrames);
                    }
                    else
                    {
                        long ev = Interlocked.Increment(ref _diagEvictKeyframes);
                        if (ev <= 5 || (ev % 20) == 0)
                        {
                            _log.Warn(
                                $"CloudRelayTransport evicted queued keyframe group={targetGroup} for incoming group={dropGroupId} (evicts={ev}, queuedBytes={_queuedVideoBytes})");
                        }
                    }

                    while (_videoQueue.Count > 0 && _videoQueue.Peek().GroupId == targetGroup)
                    {
                        var stale = _videoQueue.Dequeue();
                        _queuedVideoBytes -= stale.Len;
                        ArrayPool<byte>.Shared.Return(stale.Buf);
                    }

                    if (targetGroup == dropGroupId)
                    {
                        return 1;
                    }
                }

                byte[] rentedVideo = ArrayPool<byte>.Shared.Rent(length);
                Marshal.Copy(dataPtr, rentedVideo, 0, length);
                _queuedVideoBytes += length;
                _videoQueue.Enqueue((rentedVideo, length, dropGroupId, Environment.TickCount64));
            }
        }

        SignalSendLoop();
        return 1;
    }

    private void SignalSendLoop()
    {
        if (Interlocked.Exchange(ref _signalPending, 1) == 0)
        {
            try
            {
                _sendSignal.Release();
            }
            catch (ObjectDisposedException)
            {
            }
        }
    }

    private bool TryDequeueAudioPacket(out (byte[] Buf, int Len) item)
    {
        if (Volatile.Read(ref _queuedAudioCount) == 0)
        {
            item = default;
            return false;
        }

        lock (_audioQueueLock)
        {
            if (_audioQueue.Count > 0)
            {
                item = _audioQueue.Dequeue();
                Volatile.Write(ref _queuedAudioCount, _audioQueue.Count);
                return true;
            }

            Volatile.Write(ref _queuedAudioCount, 0);
        }

        item = default;
        return false;
    }

    private bool TryDequeueVideoChunk(int available, out (byte[] Buf, int Len) item)
    {
        lock (_videoQueueLock)
        {
            while (_videoQueue.TryPeek(out var next))
            {
                if (next.GroupId > 0 && (next.GroupId == _droppedVideoGroupId ||
                                         (Volatile.Read(ref _flowControl) &&
                                          Environment.TickCount64 - next.QueuedAt > 300)))
                {
                    _videoQueue.Dequeue();
                    _queuedVideoBytes -= next.Len;
                    if (next.GroupId != _droppedVideoGroupId)
                    {
                        Volatile.Write(ref _droppedVideoGroupId, next.GroupId);
                        Interlocked.Increment(ref _diagDropPFrames);
                    }

                    ArrayPool<byte>.Shared.Return(next.Buf);
                    continue;
                }

                if (next.Len + 2 > available) break;
                _videoQueue.Dequeue();
                _queuedVideoBytes -= next.Len;
                item = (next.Buf, next.Len);
                return true;
            }
        }

        item = default;
        return false;
    }

    private async Task SendLoopAsync(CancellationToken ct)
    {
        byte[] batchBuf = new byte[MaxBatchPayloadBytes + MaxPacketBytes + 16];

        async Task SendBatchAsync(int length)
        {
            _sendWindow.Sent(length);
            long start = Environment.TickCount64;
            await _ws.SendAsync(new ArraySegment<byte>(batchBuf, 0, length), WebSocketMessageType.Binary, true, ct);
            Interlocked.Add(ref _diagTxBytes, length);
            Volatile.Write(ref _diagMaxSendMs,
                Math.Max(Volatile.Read(ref _diagMaxSendMs), Environment.TickCount64 - start));
            MaybeLogRelayDiag(start);
        }

        try
        {
            while (!ct.IsCancellationRequested && _ws.State == WebSocketState.Open)
            {
                await _sendSignal.WaitAsync(ct);
                Interlocked.Exchange(ref _signalPending, 0);

                while (!ct.IsCancellationRequested && _ws.State == WebSocketState.Open)
                {
                    long ack = Interlocked.Exchange(ref _pendingAckBytes, 0);
                    if (ack != 0)
                    {
                        byte[] text =
                            Encoding.UTF8.GetBytes(
                                FormattableString.Invariant($"{{\"type\":\"relay_ack\",\"bytes\":{ack}}}"));
                        await _ws.SendAsync(new ArraySegment<byte>(text), WebSocketMessageType.Text, true, ct);
                    }

                    int offset = 0;


                    while (_ctrlQueue.TryDequeue(out var ctrl))
                    {
                        try
                        {
                            int needed = 2 + ctrl.Len;
                            if (offset > 0 && offset + needed > MaxBatchPayloadBytes)
                            {
                                await SendBatchAsync(offset);
                                offset = 0;
                            }

                            BinaryPrimitives.WriteUInt16LittleEndian(batchBuf.AsSpan(offset, 2), (ushort)ctrl.Len);
                            Buffer.BlockCopy(ctrl.Buf, 0, batchBuf, offset + 2, ctrl.Len);
                            offset += needed;
                        }
                        finally
                        {
                            ArrayPool<byte>.Shared.Return(ctrl.Buf);
                        }

                        if (offset >= MaxBatchPayloadBytes)
                        {
                            break;
                        }
                    }


                    while (offset < MaxBatchPayloadBytes && TryDequeueAudioPacket(out var aud))
                    {
                        try
                        {
                            int needed = 2 + aud.Len;
                            if (offset > 0 && offset + needed > MaxBatchPayloadBytes)
                            {
                                await SendBatchAsync(offset);
                                offset = 0;
                            }

                            BinaryPrimitives.WriteUInt16LittleEndian(batchBuf.AsSpan(offset, 2), (ushort)aud.Len);
                            Buffer.BlockCopy(aud.Buf, 0, batchBuf, offset + 2, aud.Len);
                            offset += needed;
                        }
                        finally
                        {
                            ArrayPool<byte>.Shared.Return(aud.Buf);
                        }
                    }


                    while (offset < MaxBatchPayloadBytes &&
                           _ctrlQueue.IsEmpty &&
                           Volatile.Read(ref _queuedAudioCount) == 0 &&
                           TryDequeueVideoChunk(Volatile.Read(ref _flowControl) && _isHost
                               ? Math.Min(MaxBatchPayloadBytes, _sendWindow.Available) - offset
                               : int.MaxValue, out var vid))
                    {
                        try
                        {
                            int needed = 2 + vid.Len;
                            if (offset > 0 && offset + needed > MaxBatchPayloadBytes)
                            {
                                await SendBatchAsync(offset);
                                offset = 0;
                            }

                            BinaryPrimitives.WriteUInt16LittleEndian(batchBuf.AsSpan(offset, 2), (ushort)vid.Len);
                            Buffer.BlockCopy(vid.Buf, 0, batchBuf, offset + 2, vid.Len);
                            offset += needed;
                        }
                        finally
                        {
                            ArrayPool<byte>.Shared.Return(vid.Buf);
                        }

                        if (!_ctrlQueue.IsEmpty || Volatile.Read(ref _queuedAudioCount) > 0)
                        {
                            break;
                        }
                    }

                    if (offset == 0)
                    {
                        break;
                    }

                    await SendBatchAsync(offset);
                }
            }
        }
        catch (OperationCanceledException)
        {
        }
        catch (Exception ex)
        {
            if (Volatile.Read(ref _disposed) == 0)
            {
                _log.Warn($"CloudRelayTransport send loop ended: {ex.Message}");
            }
        }
    }

    private async Task ReceiveLoopAsync(Func<bool> bindNative, CancellationToken ct)
    {
        byte[] recvBuf = new byte[65536];
        using var frameMs = new MemoryStream(65536);
        Interlocked.Exchange(ref _lastRelayReceiveMs, Environment.TickCount64);
        try
        {
            while (!ct.IsCancellationRequested && _ws.State == WebSocketState.Open)
            {
                WebSocketReceiveResult result = await _ws.ReceiveAsync(new ArraySegment<byte>(recvBuf), ct);
                Interlocked.Exchange(ref _lastRelayReceiveMs, Environment.TickCount64);
                if (result.MessageType == WebSocketMessageType.Close)
                {
                    _peerReadyTcs.TrySetResult(false);
                    return;
                }

                if (result.EndOfMessage)
                {
                    if (result.MessageType == WebSocketMessageType.Binary && result.Count >= 10)
                    {
                        if (_authenticatedRouteId != null &&
                            (!_peerReadyTcs.Task.IsCompletedSuccessfully || !_peerReadyTcs.Task.Result)) return;
                        if (!CompletePeerReady(bindNative)) return;
                        Interlocked.Increment(ref _diagRxBatches);
                        RecordReceivedBatch(result.Count);
                        if (Volatile.Read(ref _disposed) == 0)
                        {
                            if (NativeMethods.Osmium_PushTransportRelayBatch(_nativeTransport, recvBuf, result.Count) ==
                                0)
                            {
                                Interlocked.Increment(ref _diagPushFails);
                            }
                        }

                        MaybeLogRelayDiag(Environment.TickCount64);
                    }
                    else if (result.MessageType == WebSocketMessageType.Text && result.Count > 0)
                    {
                        string text = Encoding.UTF8.GetString(recvBuf, 0, result.Count);
                        HandleControlText(text, bindNative);
                    }

                    continue;
                }

                frameMs.SetLength(0);
                bool overflowed = false;
                if (result.Count > 0)
                {
                    frameMs.Write(recvBuf, 0, result.Count);
                }

                while (!result.EndOfMessage)
                {
                    result = await _ws.ReceiveAsync(new ArraySegment<byte>(recvBuf), ct);
                    Interlocked.Exchange(ref _lastRelayReceiveMs, Environment.TickCount64);
                    if (result.MessageType == WebSocketMessageType.Close)
                    {
                        _peerReadyTcs.TrySetResult(false);
                        return;
                    }

                    if (!overflowed)
                    {
                        if (frameMs.Length + result.Count > MaxIncomingFrameBytes)
                        {
                            overflowed = true;
                            frameMs.SetLength(0);
                        }
                        else if (result.Count > 0)
                        {
                            frameMs.Write(recvBuf, 0, result.Count);
                        }
                    }
                }

                if (overflowed)
                {
                    long ov = Interlocked.Increment(ref _diagRxOverflows);
                    if (ov <= 5 || (ov % 20) == 0)
                    {
                        _log.Warn(
                            $"CloudRelayTransport incoming WS frame exceeded {MaxIncomingFrameBytes} bytes (overflows={ov})");
                    }

                    continue;
                }

                if (result.MessageType == WebSocketMessageType.Text)
                {
                    if (frameMs.Length > 0)
                    {
                        string text = Encoding.UTF8.GetString(frameMs.GetBuffer(), 0, (int)frameMs.Length);
                        HandleControlText(text, bindNative);
                    }

                    continue;
                }

                if (result.MessageType == WebSocketMessageType.Binary && frameMs.Length >= 10)
                {
                    if (_authenticatedRouteId != null &&
                        (!_peerReadyTcs.Task.IsCompletedSuccessfully || !_peerReadyTcs.Task.Result)) return;
                    if (!CompletePeerReady(bindNative)) return;
                    Interlocked.Increment(ref _diagRxBatches);
                    RecordReceivedBatch((int)frameMs.Length);
                    if (Volatile.Read(ref _disposed) == 0)
                    {
                        if (NativeMethods.Osmium_PushTransportRelayBatch(_nativeTransport, frameMs.GetBuffer(),
                                (int)frameMs.Length) == 0)
                        {
                            Interlocked.Increment(ref _diagPushFails);
                        }
                    }

                    MaybeLogRelayDiag(Environment.TickCount64);
                }
            }
        }
        catch (OperationCanceledException)
        {
        }
        catch (Exception ex)
        {
            if (Volatile.Read(ref _disposed) == 0)
            {
                _log.Warn($"CloudRelayTransport receive loop ended: {ex.Message}");
            }
        }
        finally
        {
            _peerReadyTcs.TrySetResult(false);
        }
    }

    private void RecordReceivedBatch(int bytes)
    {
        long received = Interlocked.Add(ref _diagRxBytes, bytes) - _receivedAtRouteStart;
        if (_isHost || !Volatile.Read(ref _flowControl)) return;
        long now = Environment.TickCount64;
        if (now - _lastAckMs < 20 && received - _lastAckBytes < 32 * 1024) return;
        _lastAckMs = now;
        _lastAckBytes = received;
        Interlocked.Exchange(ref _pendingAckBytes, received);
        SignalSendLoop();
    }

    private void MaybeLogRelayDiag(long nowMs)
    {
        long prev = Volatile.Read(ref _diagLastLogMs);
        if (prev != 0 && nowMs - prev < 2000) return;
        if (Interlocked.CompareExchange(ref _diagLastLogMs, nowMs, prev) != prev) return;

        long txBytes = Interlocked.Read(ref _diagTxBytes);
        long rxBytes = Interlocked.Read(ref _diagRxBytes);
        long rxBatches = Interlocked.Read(ref _diagRxBatches);
        long dropP = Interlocked.Read(ref _diagDropPFrames);
        long evictK = Interlocked.Read(ref _diagEvictKeyframes);
        long ov = Interlocked.Read(ref _diagRxOverflows);
        long pushFails = Interlocked.Read(ref _diagPushFails);
        long maxSendMs = Interlocked.Exchange(ref _diagMaxSendMs, 0);
        int qBytes = Volatile.Read(ref _queuedVideoBytes);
        _log.Info(
            $"CloudRelay diag ({EndpointLabel}): txBytes={txBytes}, rxBytes={rxBytes} (batches={rxBatches}), qVidB={qBytes}, flow={Volatile.Read(ref _flowControl)}, inFlight={(_isHost && Volatile.Read(ref _flowControl) ? _sendWindow.InFlight : 0)}, maxSendMs={maxSendMs}, dropP={dropP}, evictKey={evictK}, rxOverflow={ov}, pushFail={pushFails}");
    }

    private bool CompletePeerReady(Func<bool> bindNative)
    {
        if (_peerReadyTcs.Task.IsCompletedSuccessfully) return _peerReadyTcs.Task.Result;
        _peerReadyTcs.TrySetResult(Volatile.Read(ref _disposed) == 0 && bindNative());
        return _peerReadyTcs.Task.Result;
    }

    private void HandleControlText(string text, Func<bool> bindNative)
    {
        try
        {
            using var doc = JsonDocument.Parse(text);
            var root = doc.RootElement;
            if (!root.TryGetProperty("type", out var type)) return;
            if (type.GetString() == "relay_peer_ready")
            {
                if (_authenticatedRouteId != null && (!root.TryGetProperty("routeId", out var readyRoute) ||
                                                      readyRoute.GetString() != _authenticatedRouteId)) return;
                Volatile.Write(ref _flowControl,
                    root.TryGetProperty("flowControl", out var flow) && flow.ValueKind == JsonValueKind.True);
                CompletePeerReady(bindNative);
            }
            else if (_isHost && Volatile.Read(ref _flowControl) && type.GetString() == "relay_ack" &&
                     root.TryGetProperty("bytes", out var bytes) && bytes.TryGetInt64(out long received) &&
                     _sendWindow.Acknowledge(received, Environment.TickCount64))
            {
                SignalSendLoop();
            }
        }
        catch
        {
        }
    }

    private void DrainAndReturnPooledQueues()
    {
        while (_ctrlQueue.TryDequeue(out var hi))
        {
            ArrayPool<byte>.Shared.Return(hi.Buf);
        }

        lock (_audioQueueLock)
        {
            while (_audioQueue.Count > 0)
            {
                var aud = _audioQueue.Dequeue();
                ArrayPool<byte>.Shared.Return(aud.Buf);
            }

            Volatile.Write(ref _queuedAudioCount, 0);
        }

        lock (_videoQueueLock)
        {
            while (_videoQueue.Count > 0)
            {
                var vid = _videoQueue.Dequeue();
                _queuedVideoBytes -= vid.Len;
                ArrayPool<byte>.Shared.Return(vid.Buf);
            }

            _queuedVideoBytes = 0;
        }
    }

    public void Dispose()
    {
        if (Interlocked.Exchange(ref _disposed, 1) != 0) return;
        Volatile.Write(ref _connectionInfo, null);
        _peerReadyTcs.TrySetResult(false);

        try
        {
            _cts.Cancel();
        }
        catch
        {
        }

        try
        {
            if (_ws.State == WebSocketState.Open || _ws.State == WebSocketState.CloseReceived)
            {
                _ws.Abort();
            }
        }
        catch
        {
        }

        try
        {
            _routeTask?.Wait(3500);
        }
        catch
        {
        }

        try
        {
            _recvTask?.Wait(300);
        }
        catch
        {
        }

        try
        {
            _sendTask?.Wait(300);
        }
        catch
        {
        }

        DrainAndReturnPooledQueues();
        _ws.Dispose();
        _sendSignal.Dispose();
        _cts.Dispose();
        _sendDelegate = null;
    }
}
