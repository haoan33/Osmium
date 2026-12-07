using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using Osmium.Core.Interop;
using Osmium.Core.Models;
using Osmium.Core.Services;

namespace Osmium.Core.Network;

public sealed partial class P2PCoordinator : IDisposable
{
    private void OnIncomingConnect(IncomingConnectEventArgs args)
    {
        _ = Task.Run(() => HandleIncomingConnectAsync(args));
    }

    private async Task HandleIncomingConnectAsync(IncomingConnectEventArgs args)
    {
        if (args.ExtendedDisplay)
        {
            await HandleIncomingExtendedDisplayConnectAsync(args);
            return;
        }

        try
        {
            if (!EffectiveAllowRemoteControl)
            {
                await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId, "REMOTE_DISABLED",
                    "Host disabled remote control");
                return;
            }

            if (HasActiveHostPipeline)
            {
                await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId, "HOST_BUSY",
                    "Another remote control session is already active");
                return;
            }

            bool relayOnly = _settings.Settings.RelayOnly || args.RelayOnly;
            // The host enforces its own connection method too: unless it allows the relay, it will
            // neither honour an explicit relay request nor bind a relay when the controller falls
            // back, so "direct only" really means no relay traffic on this machine.
            var hostMode = _settings.Settings.ConnectionMode;
            bool hostRelayAllowed = hostMode is RemoteConnectionMode.Auto or RemoteConnectionMode.RelayOnly;
            if (args.RelayOnly && !hostRelayAllowed)
            {
                await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId, "RELAY_NOT_ALLOWED",
                    "Host connection method does not allow the Cloud Relay");
                return;
            }

            bool hostEncrypt = args.EncryptionRequired || _settings.Settings.EnableEncryption;
            if (args.EnableEncryption != hostEncrypt)
            {
                await _signaling.SendConnectRejectAsync(
                    args.SessionId,
                    args.ClientDeviceId,
                    "ENCRYPTION_MISMATCH",
                    "Encryption setting mismatch between host and controller");
                return;
            }

            if (!args.SameAccountVerified && _settings.Settings.RequireApprovalDialog &&
                ConfirmIncomingConnectionAsync != null)
            {
                bool allowed = await ConfirmIncomingConnectionAsync(args);
                if (!allowed)
                {
                    await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId, "USER_DECLINED",
                        "Host user declined connection");
                    return;
                }

                if (!EffectiveAllowRemoteControl)
                {
                    await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId, "REMOTE_DISABLED",
                        "Host disabled remote control");
                    return;
                }
            }

            byte[] sessionToken = Convert.FromHexString(args.SessionId);
            if (sessionToken.Length != 16)
            {
                await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId, "BAD_TOKEN",
                    "Invalid session token");
                return;
            }

            using var hostEcdh = ECDiffieHellman.Create(ECCurve.NamedCurves.nistP256);
            byte[] hostPubBytes = hostEcdh.PublicKey.ExportSubjectPublicKeyInfo();
            byte[] challengeNonce = RandomNumberGenerator.GetBytes(16);
            byte[] clientPubBytes = Convert.FromBase64String(args.ClientPublicKeyBase64);

            var id = _settings.Identity;
            string primaryCode = args.SameAccountVerified && !string.IsNullOrWhiteSpace(args.SameAccountAuthSecret)
                ? args.SameAccountAuthSecret
                : id.TemporaryAccessCode;
            byte[] tempTag =
                ComputeAccessAuthTag(primaryCode, sessionToken, challengeNonce, clientPubBytes, hostPubBytes);
            bool hasFixed = id.UseFixedAccessCode && !string.IsNullOrWhiteSpace(id.FixedAccessCode);
            byte[] fixedTag = hasFixed
                ? ComputeAccessAuthTag(id.FixedAccessCode, sessionToken, challengeNonce, clientPubBytes, hostPubBytes)
                : new byte[32];
            byte[] audioSessionToken = DeriveAudioSessionToken(sessionToken);
            byte[]? aesKey = null;
            byte[]? chatAesKey = null;
            IntPtr transport = IntPtr.Zero;
            IntPtr audioTransport = IntPtr.Zero;
            Task<(IntPtr Handle, string CandidatesJson)>? preTransportTask = null;
            Task<(IntPtr Handle, string CandidatesJson)>? preAudioTransportTask = null;
            CloudRelayTransport? hostRelay = null;
            CloudRelayTransport? hostAudioRelay = null;
            CancellationTokenSource? hostAudioCts = null;
            Task? hostAudioTask = null;
            var hostAudioAttachLock = new object();
            IntPtr activeHostHandleForAudio = IntPtr.Zero;
            bool audioTransportReady = false;
            bool audioTransportAttached = false;
            WebRtcPeerTransport? hostWebRtc = null;
            bool startedHost = false;

            var authTcs =
                new TaskCompletionSource<ConnectAuthEventArgs>(TaskCreationOptions.RunContinuationsAsynchronously);
            var bridgeReadyTcs =
                new TaskCompletionSource<BridgeReadyEventArgs>(TaskCreationOptions.RunContinuationsAsynchronously);
            var relayFallbackTcs =
                new TaskCompletionSource<RelayFallbackEventArgs>(TaskCreationOptions.RunContinuationsAsynchronously);
            var webrtcOfferTcs =
                new TaskCompletionSource<WebRtcSdpEventArgs>(TaskCreationOptions.RunContinuationsAsynchronously);
            var earlyWebRtcIce = new List<WebRtcIceEventArgs>();
            var earlyIceLock = new object();

            void OnAuth(ConnectAuthEventArgs a)
            {
                if (a.SessionId == args.SessionId) authTcs.TrySetResult(a);
            }

            void OnBridgeReady(BridgeReadyEventArgs br)
            {
                if (br.SessionId == args.SessionId) bridgeReadyTcs.TrySetResult(br);
            }

            void OnRelayFallback(RelayFallbackEventArgs rf)
            {
                if (rf.SessionId == args.SessionId &&
                    !string.Equals(rf.Channel, "audio", StringComparison.OrdinalIgnoreCase))
                {
                    relayFallbackTcs.TrySetResult(rf);
                }
            }

            void OnWebRtcOffer(WebRtcSdpEventArgs offer)
            {
                if (offer.SessionId == args.SessionId) webrtcOfferTcs.TrySetResult(offer);
            }

            void OnWebRtcIce(WebRtcIceEventArgs ice)
            {
                if (ice.SessionId != args.SessionId) return;
                WebRtcPeerTransport? rtc;
                lock (earlyIceLock)
                {
                    rtc = hostWebRtc;
                    if (rtc == null)
                    {
                        earlyWebRtcIce.Add(ice);
                        return;
                    }
                }

                rtc.AddRemoteIceCandidate(ice.Candidate, ice.SdpMid, ice.SdpMLineIndex);
            }

            var trickleLock = new object();
            bool trickleDisposed = false;

            void OnCandidateTrickle(CandidateTrickleEventArgs t)
            {
                if (t.SessionId != args.SessionId || string.IsNullOrWhiteSpace(t.CandidateJson)) return;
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

            _signaling.ConnectAuthReceived += OnAuth;
            _signaling.BridgeReady += OnBridgeReady;
            _signaling.CandidateTrickleReceived += OnCandidateTrickle;
            _signaling.RelayFallbackReceived += OnRelayFallback;
            _signaling.WebRtcOfferReceived += OnWebRtcOffer;
            _signaling.WebRtcIceReceived += OnWebRtcIce;

            int transportRoute = 0;
            var epSb = new StringBuilder(128);
            OsmiumClientConfig negotiatedProfile;
            bool bridgeReadyReached = false;
            bool chatSupported = false;
            string chatStunHost = string.Empty;
            ushort chatStunPort = 0;
            bool chatSamePublicNetwork = false;
            try
            {
                await _signaling.SendConnectChallengeAsync(
                    args.SessionId,
                    args.ClientDeviceId,
                    Convert.ToBase64String(hostPubBytes),
                    Convert.ToBase64String(challengeNonce),
                    hostEncrypt,
                    relayOnly: relayOnly);

                var (stunHost, stunPort) = relayOnly ? (null, (ushort)0) : GetStunEndpoint();
                if (!relayOnly && _settings.Settings.StunPortOverride <= 0 &&
                    !string.IsNullOrWhiteSpace(args.StunHost) && args.StunPort > 0)
                {
                    (stunHost, stunPort) = (args.StunHost, args.StunPort);
                }

                preTransportTask = Task.Run(() => CreateSessionTransport(stunHost, stunPort));
                preAudioTransportTask = preTransportTask.ContinueWith(
                    _ => CreateSessionTransport(stunHost, stunPort),
                    TaskScheduler.Default);

                ConnectAuthEventArgs authMsg;
                using (var authTimeout = new CancellationTokenSource(TimeSpan.FromSeconds(15)))
                using (authTimeout.Token.Register(() => authTcs.TrySetCanceled()))
                {
                    try
                    {
                        authMsg = await authTcs.Task;
                    }
                    catch (OperationCanceledException)
                    {
                        _log.Warn($"Timed out waiting for access code auth from {args.ClientDeviceId}");
                        return;
                    }
                }

                byte[] receivedTag;
                try
                {
                    receivedTag = Convert.FromBase64String(authMsg.AuthTagBase64);
                }
                catch
                {
                    await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId, "INVALID_ACCESS_CODE",
                        "Invalid remote access code");
                    return;
                }

                byte[] expectedTemp = tempTag;
                byte[] expectedFixed = fixedTag;
                if (authMsg.BoundAuth)
                {
                    aesKey = DeriveSessionAesKey(hostEcdh, clientPubBytes, sessionToken);
                    expectedTemp = BindSignalingAuthTag(aesKey, tempTag);
                    if (hasFixed) expectedFixed = BindSignalingAuthTag(aesKey, fixedTag);
                }
                bool tagMatched = receivedTag.Length == 32 &&
                                  (CryptographicOperations.FixedTimeEquals(receivedTag, expectedTemp) ||
                                   (hasFixed && CryptographicOperations.FixedTimeEquals(receivedTag, expectedFixed)));
                if (!tagMatched)
                {
                    _log.Warn($"Rejected incoming connection from {args.ClientDeviceId}: invalid access code");
                    await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId, "INVALID_ACCESS_CODE",
                        "Invalid remote access code");
                    return;
                }

                string localCandidatesJson;
                string localAudioCandidatesJson;
                using (var probeTimeout = new CancellationTokenSource(GetEffectiveProbeTimeout()))
                {
                    var videoProbe = preTransportTask;
                    preTransportTask = null;
                    (transport, localCandidatesJson) =
                        await CompleteTransportProbeAsync(videoProbe, relayOnly, probeTimeout.Token);
                    var audioProbe = preAudioTransportTask;
                    preAudioTransportTask = null;
                    (audioTransport, localAudioCandidatesJson) =
                        await CompleteTransportProbeAsync(audioProbe, relayOnly, probeTimeout.Token);
                }

                if (transport == IntPtr.Zero)
                {
                    await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId, "TRANSPORT_ERROR",
                        "Host failed to bind UDP socket");
                    return;
                }


                if (!await _signaling.SendConnectAuthVerifiedAsync(
                        args.SessionId,
                        args.ClientDeviceId,
                        AppVersionInfo.Current,
                        args.WebRtcRequested ? null : (relayOnly ? "[]" : localCandidatesJson),
                        args.WebRtcRequested ? null : (relayOnly ? "[]" : localAudioCandidatesJson)))
                {
                    return;
                }

                bool reliableUnderlying = false;
                if (args.WebRtcRequested)
                {
                    if (relayOnly)
                    {
                        await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId,
                            "TRANSPORT_ERROR", "Cloud relay only mode does not support WebRTC clients");
                        return;
                    }

                    bridgeReadyReached = true;
                    aesKey ??= DeriveSessionAesKey(hostEcdh, clientPubBytes, sessionToken);
                    if (audioTransport != IntPtr.Zero)
                    {
                        byte[] audioAesKey = DeriveAudioAesKey(aesKey);
                        try
                        {
                            NativeMethods.Osmium_SetTransportEncryption(audioTransport, hostEncrypt ? 1 : 0);
                            if (hostEncrypt)
                            {
                                NativeMethods.Osmium_SetTransportKey(audioTransport, audioAesKey);
                            }

                            NativeMethods.Osmium_SetTransportKcpEnabled(audioTransport, 0);
                        }
                        finally
                        {
                            CryptographicOperations.ZeroMemory(audioAesKey);
                        }
                    }

                    string rtcStunHost = !string.IsNullOrWhiteSpace(args.StunHost)
                        ? args.StunHost
                        : (stunHost ?? string.Empty);
                    ushort rtcStunPort = args.StunPort > 0 ? args.StunPort : stunPort;

                    var rtc = new WebRtcPeerTransport(transport, audioTransport, _signaling, args.SessionId, _log);
                    if (!rtc.InitializePeerConnection(rtcStunHost, rtcStunPort, sessionToken, audioSessionToken))
                    {
                        rtc.Dispose();
                        await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId, "TRANSPORT_ERROR",
                            "Host failed to initialize WebRTC transport");
                        return;
                    }

                    audioTransportReady = audioTransport != IntPtr.Zero;

                    List<WebRtcIceEventArgs> bufferedIce;
                    lock (earlyIceLock)
                    {
                        hostWebRtc = rtc;
                        bufferedIce = [.. earlyWebRtcIce];
                        earlyWebRtcIce.Clear();
                    }

                    foreach (var ice in bufferedIce)
                    {
                        rtc.AddRemoteIceCandidate(ice.Candidate, ice.SdpMid, ice.SdpMLineIndex);
                    }

                    WebRtcSdpEventArgs offer;
                    using (var offerTimeout = new CancellationTokenSource(TimeSpan.FromSeconds(18)))
                    using (offerTimeout.Token.Register(() => webrtcOfferTcs.TrySetCanceled()))
                    {
                        try
                        {
                            offer = await webrtcOfferTcs.Task;
                        }
                        catch (OperationCanceledException)
                        {
                            _log.Warn($"Timed out waiting for WebRTC offer for session {args.SessionId}");
                            return;
                        }
                    }

                    string? answerSdp = await rtc.HandleRemoteOfferAndCreateAnswerAsync(offer.Sdp);
                    if (string.IsNullOrWhiteSpace(answerSdp))
                    {
                        await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId, "TRANSPORT_ERROR",
                            "Host failed to generate WebRTC answer");
                        return;
                    }

                    await _signaling.SendWebRtcAnswerAsync(args.SessionId, answerSdp);

                    bool rtcReady = await rtc.WaitForChannelsReadyAsync(18000, CancellationToken.None);
                    if (!rtcReady)
                    {
                        _log.Warn($"WebRTC P2P channels failed to open for session {args.SessionId}");
                        return;
                    }

                    transportRoute = 3;
                    reliableUnderlying = true;
                    epSb.Clear();
                    epSb.Append(rtc.EndpointLabel);

                    NativeMethods.Osmium_SetTransportEncryption(transport, hostEncrypt ? 1 : 0);
                    if (hostEncrypt)
                    {
                        NativeMethods.Osmium_SetTransportKey(transport, aesKey);
                    }

                    NativeMethods.Osmium_SetTransportKcpEnabled(transport, 0);

                    int rtcAuthOk = NativeMethods.Osmium_WaitClientAuthHost(
                        transport,
                        tempTag,
                        fixedTag,
                        hasFixed ? 1 : 0,
                        12000,
                        out negotiatedProfile);

                    CryptographicOperations.ZeroMemory(aesKey);
                    aesKey = null;

                    if (rtcAuthOk != 1)
                    {
                        _log.Warn(
                            $"Rejected incoming WebRTC connection from {args.ClientDeviceId}: tunnel auth failed or timed out");
                        await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId,
                            "INVALID_ACCESS_CODE",
                            "Tunnel access code verification failed");
                        return;
                    }
                }
                else
                {
                    BridgeReadyEventArgs bridge;
                    using (var bridgeTimeout = new CancellationTokenSource(TimeSpan.FromSeconds(18)))
                    using (bridgeTimeout.Token.Register(() => bridgeReadyTcs.TrySetCanceled()))
                    {
                        try
                        {
                            while (!bridgeReadyTcs.Task.IsCompleted && !bridgeTimeout.IsCancellationRequested)
                            {
                                using var retryDelayCts =
                                    CancellationTokenSource.CreateLinkedTokenSource(bridgeTimeout.Token);
                                var retryDelay = Task.Delay(TimeSpan.FromSeconds(4), retryDelayCts.Token);
                                var step = await Task.WhenAny(bridgeReadyTcs.Task, retryDelay);
                                if (step == bridgeReadyTcs.Task)
                                {
                                    retryDelayCts.Cancel();
                                    break;
                                }

                                if (!bridgeTimeout.IsCancellationRequested)
                                {
                                    if (!await _signaling.SendBridgeCandidatesAsync(
                                            args.SessionId,
                                            relayOnly ? "[]" : localCandidatesJson,
                                            relayOnly ? "[]" : localAudioCandidatesJson,
                                            bridgeTimeout.Token)) return;
                                }
                            }

                            bridge = await bridgeReadyTcs.Task;
                            bridgeReadyReached = true;
                        }
                        catch (OperationCanceledException)
                        {
                            _log.Warn($"Timed out waiting for bridge candidates for session {args.SessionId}");
                            return;
                        }
                    }

                    aesKey ??= DeriveSessionAesKey(hostEcdh, clientPubBytes, sessionToken);
                    chatSupported = bridge.ChatSupported;
                    chatStunHost = !string.IsNullOrWhiteSpace(bridge.StunHost) ? bridge.StunHost : (stunHost ?? string.Empty);
                    chatStunPort = bridge.StunPort > 0 ? bridge.StunPort : stunPort;
                    chatSamePublicNetwork = bridge.SamePublicNetwork;

                    string? customRelayEndpoint = ExtractCustomRelayEndpoint(bridge.CandidatesJson, out string peerCandidatesJson);
                    if (!string.IsNullOrEmpty(customRelayEndpoint))
                    {
                        _log.Info($"Client requested custom Aliyun relay: {customRelayEndpoint}");
                    }

                    NativeMethods.Osmium_SetNatPunchConservative(_settings.Settings.ConservativeNatPunch ? 1 : 0);
                    NativeMethods.Osmium_SetTransportPunchHint(transport, bridge.PunchDelayMs,
                        bridge.SamePublicNetwork ? 1 : 0);
                    if (audioTransport != IntPtr.Zero)
                    {
                        NativeMethods.Osmium_SetTransportPunchHint(audioTransport, 0, bridge.SamePublicNetwork ? 1 : 0);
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
                            NativeMethods.Osmium_SetTransportEncryption(audioTransport, hostEncrypt ? 1 : 0);
                            if (hostEncrypt)
                            {
                                NativeMethods.Osmium_SetTransportKey(audioTransport, audioAesKey);
                            }

                            NativeMethods.Osmium_SetTransportKcpEnabled(audioTransport, 0);
                        }
                        finally
                        {
                            CryptographicOperations.ZeroMemory(audioAesKey);
                        }

                        hostAudioCts = new CancellationTokenSource();
                        CancellationToken audioCt = hostAudioCts.Token;
                        string sidForAudio = args.SessionId;
                        IntPtr audioTxLocal = audioTransport;
                        hostAudioTask = Task.Run(async () =>
                        {
                            var audioFbTcs = new TaskCompletionSource<RelayFallbackEventArgs>(
                                TaskCreationOptions.RunContinuationsAsynchronously);

                            void OnAudioFb(RelayFallbackEventArgs rf)
                            {
                                if (rf.SessionId == sidForAudio &&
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
                                int aRoute = 0;
                                var aEpSb = new StringBuilder(128);
                                int aPunchOk = 0;
                                bool skipDirectAudio =
                                    relayOnly || localAudioCandidatesJson == "[]" ||
                                    string.IsNullOrWhiteSpace(bridge.AudioCandidatesJson) ||
                                    bridge.AudioCandidatesJson == "[]" || (bothHardSym && !videoDirectSucceeded);
                                if (bothHardSym && !videoDirectSucceeded && !relayOnly)
                                {
                                    _log.Info(
                                        "Host skipping direct audio punch after failed double-hard-symmetric video punch to avoid extra router NAT pressure");
                                }

                                int maxAudioAttempts = bothHardSym ? 1 : GetEffectiveP2pMaxAttempts();
                                int audioPunchTimeoutMs = GetEffectiveP2pPunchTimeoutMs();
                                if (!skipDirectAudio)
                                {
                                    for (int aAttempt = 1;
                                         aAttempt <= maxAudioAttempts && !audioCt.IsCancellationRequested;
                                         aAttempt++)
                                    {
                                        aEpSb.Clear();
                                        aPunchOk = NativeMethods.Osmium_ConnectPeerP2P(
                                            audioTxLocal,
                                            audioSessionToken,
                                            2,
                                            bridge.AudioCandidatesJson,
                                            audioPunchTimeoutMs,
                                            out aRoute,
                                            aEpSb,
                                            aEpSb.Capacity);
                                        if (aPunchOk != 0 || audioFbTcs.Task.IsCompleted) break;
                                    }
                                }

                                bool aReady = aPunchOk != 0;
                                if (!aReady && !hostRelayAllowed)
                                {
                                    _log.Info("Host independent audio skipped: connection method forbids the Cloud Relay");
                                }

                                if (!aReady && hostRelayAllowed && !audioCt.IsCancellationRequested)
                                {
                                    RelayFallbackEventArgs? allocation = null;
                                    string arToken;
                                    string arPath;
                                    string audioRelayLabel;
                                    if (!string.IsNullOrEmpty(customRelayEndpoint))
                                    {
                                        arToken = CustomAliyunRelayToken;
                                        arPath = $"{customRelayEndpoint}/relay-audio";
                                        audioRelayLabel = "Aliyun Audio Relay";
                                    }
                                    else
                                    {
                                        try
                                        {
                                            if (!skipDirectAudio || string.IsNullOrWhiteSpace(bridge.AudioRelayToken))
                                            {
                                                await _signaling.SendRelayFallbackAsync(sidForAudio, "audio");
                                            }
                                        }
                                        catch
                                        {
                                        }

                                        arToken = bridge.AudioRelayToken;
                                        arPath = string.IsNullOrWhiteSpace(bridge.AudioRelayPath)
                                            ? "/relay-audio"
                                            : bridge.AudioRelayPath;
                                        audioRelayLabel = "Audio Relay";
                                        if (string.IsNullOrWhiteSpace(arToken))
                                        {
                                            try
                                            {
                                                var rf = allocation = await _signaling.WaitForRelayAllocationAsync(
                                                    audioFbTcs.Task, sidForAudio, "audio", audioCt);
                                                arToken = rf.AudioRelayToken;
                                                if (!string.IsNullOrWhiteSpace(rf.AudioRelayPath))
                                                    arPath = rf.AudioRelayPath;
                                            }
                                            catch
                                            {
                                            }
                                        }
                                    }

                                    if (!string.IsNullOrWhiteSpace(arToken) && !audioCt.IsCancellationRequested)
                                    {
                                        string sigNorm = SignalingClient.NormalizeServerUrl(
                                            _settings.Settings.SignalingServerUrl);
                                        var relayUri = CloudRelayTransport.BuildRelayUri(
                                            sigNorm, arPath, sidForAudio, "host", arToken);
                                        var aRelay = new CloudRelayTransport(audioTxLocal, audioRelayLabel, _log);
                                        bool relayOk = await aRelay.ConnectAndBindAsync(
                                            relayUri, audioSessionToken, 2, GetEffectiveRelayConnectTimeoutMs(), audioCt, _signaling, allocation);
                                        if (relayOk && !audioCt.IsCancellationRequested)
                                        {
                                            lock (_hostLock)
                                            {
                                                if (_activeHostAudioTransport == audioTxLocal)
                                                {
                                                    _activeHostAudioRelay = aRelay;
                                                }
                                                else
                                                {
                                                    hostAudioRelay = aRelay;
                                                }
                                            }

                                            aReady = true;
                                            _log.Info($"Host independent audio connected via {arPath}");
                                        }
                                        else
                                        {
                                            aRelay.Dispose();
                                        }
                                    }
                                }
                                else if (aReady)
                                {
                                    _log.Info($"Host independent audio connected direct (route={aRoute}, ep={aEpSb})");
                                }

                                if (aReady && !audioCt.IsCancellationRequested)
                                {
                                    IntPtr attachTarget = IntPtr.Zero;
                                    lock (hostAudioAttachLock)
                                    {
                                        audioTransportReady = true;
                                        if (activeHostHandleForAudio != IntPtr.Zero && !audioTransportAttached)
                                        {
                                            attachTarget = activeHostHandleForAudio;
                                            audioTransportAttached = true;
                                        }
                                    }

                                    if (attachTarget != IntPtr.Zero)
                                    {
                                        _hostNativeHandleLock.EnterReadLock();
                                        try
                                        {
                                            bool stillActive;
                                            lock (_hostLock) stillActive = (_activeHostHandle == attachTarget);
                                            if (stillActive)
                                            {
                                                NativeMethods.Osmium_AttachHostAudioTransport(attachTarget,
                                                    audioTxLocal);
                                            }
                                        }
                                        finally
                                        {
                                            _hostNativeHandleLock.ExitReadLock();
                                        }
                                    }
                                }
                            }
                            catch (Exception ex)
                            {
                                _log.Warn($"Host independent audio setup failed (video unaffected): {ex.Message}");
                            }
                            finally
                            {
                                _signaling.RelayFallbackReceived -= OnAudioFb;
                            }
                        }, CancellationToken.None);
                    }

                    bool skipDirectVideo = relayOnly || localCandidatesJson == "[]" ||
                                           string.IsNullOrWhiteSpace(peerCandidatesJson) ||
                                           peerCandidatesJson == "[]";
                    int maxDirectAttempts = GetEffectiveP2pMaxAttempts();
                    int p2pPunchTimeoutMs = GetEffectiveP2pPunchTimeoutMs();
                    async Task<bool> TryDirectVideoAsync()
                    {
                        int punchOk = 0;
                        for (int attempt = 1; !skipDirectVideo && attempt <= maxDirectAttempts; attempt++)
                        {
                            if (attempt > 1)
                            {
                                string? refreshed = await Task.Run(
                                    () => RefreshTransportCandidates(transport, stunHost, stunPort));
                                if (!string.IsNullOrWhiteSpace(refreshed) && refreshed != "[]")
                                {
                                    localCandidatesJson = refreshed;
                                }
                                try
                                {
                                    await _signaling.SendBridgeCandidatesAsync(args.SessionId, localCandidatesJson,
                                        localAudioCandidatesJson);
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
                                2,
                                peerCandidatesJson,
                                p2pPunchTimeoutMs,
                                out transportRoute,
                                epSb,
                                epSb.Capacity));

                            if (punchOk != 0)
                            {
                                _log.Info(
                                    $"Host video direct P2P succeeded (attempt={attempt}, route={transportRoute}, ep={epSb})");
                                break;
                            }

                            if (Environment.TickCount64 - attemptStartMs < 200 || relayFallbackTcs.Task.IsCompleted)
                            {
                                break;
                            }
                        }
                        return punchOk != 0;
                    }

                    NativeMethods.Osmium_SetTransportEncryption(transport, hostEncrypt ? 1 : 0);
                    if (hostEncrypt)
                    {
                        NativeMethods.Osmium_SetTransportKey(transport, aesKey);
                    }

                    async Task<bool> SwitchHostToCloudRelayAsync()
                    {
                        if (!hostRelayAllowed)
                        {
                            _log.Warn(
                                $"Host connection method {hostMode} forbids the Cloud Relay; ending session {args.SessionId}");
                            _ = _signaling.SendSessionEndAsync(args.SessionId, args.ClientDeviceId,
                                "HOST_RELAY_BLOCKED", role: "host");
                            return false;
                        }

                        RelayFallbackEventArgs? allocation = null;
                        string rToken;
                        string rPath;
                        string relayLabel;
                        if (!string.IsNullOrEmpty(customRelayEndpoint))
                        {
                            rToken = CustomAliyunRelayToken;
                            rPath = $"{customRelayEndpoint}/relay";
                            relayLabel = "Aliyun Relay";
                        }
                        else
                        {
                            try
                            {
                                if (string.IsNullOrWhiteSpace(bridge.RelayToken) && !relayFallbackTcs.Task.IsCompleted)
                                {
                                    await _signaling.SendRelayFallbackAsync(args.SessionId);
                                }
                            }
                            catch
                            {
                            }

                            rToken = bridge.RelayToken;
                            rPath = string.IsNullOrWhiteSpace(bridge.RelayPath) ? "/relay" : bridge.RelayPath;
                            relayLabel = "Relay";
                            if (string.IsNullOrWhiteSpace(rToken))
                            {
                                try
                                {
                                    var rf = allocation = await _signaling.WaitForRelayAllocationAsync(
                                        relayFallbackTcs.Task, args.SessionId, "video", CancellationToken.None);
                                    rToken = rf.RelayToken;
                                    if (!string.IsNullOrWhiteSpace(rf.RelayPath)) rPath = rf.RelayPath;
                                }
                                catch
                                {
                                }
                            }
                        }

                        if (string.IsNullOrWhiteSpace(rToken)) return false;

                        hostRelay?.Dispose();
                        string sigNorm = SignalingClient.NormalizeServerUrl(_settings.Settings.SignalingServerUrl);
                        var relayUri =
                            CloudRelayTransport.BuildRelayUri(sigNorm, rPath, args.SessionId, "host", rToken);
                        hostRelay = new CloudRelayTransport(transport, relayLabel, _log);
                        bool relayOk = await hostRelay.ConnectAndBindAsync(relayUri, sessionToken, 2,
                            GetEffectiveRelayConnectTimeoutMs(), CancellationToken.None, _signaling, allocation);
                        if (!relayOk)
                        {
                            hostRelay.Dispose();
                            hostRelay = null;
                            return false;
                        }

                        transportRoute = 4;
                        epSb.Clear();
                        epSb.Append(hostRelay.EndpointLabel);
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

                    bool connected = punched || await SwitchHostToCloudRelayAsync();

                    if (!connected)
                    {
                        _log.Warn(skipDirectVideo
                            ? $"Host failed to connect to Cloud Relay for {args.ClientDeviceId}"
                            : $"Host failed both direct P2P and Cloud Relay for {args.ClientDeviceId}");
                        return;
                    }

                    bool effectiveKcp = bridge.KcpEnabled && transportRoute != 4 && GetEffectiveKcpAllowed();
                    NativeMethods.Osmium_SetTransportKcpEnabled(transport, effectiveKcp ? 1 : 0);

                    int hostAuthTimeoutMs = transportRoute == 4
                        ? 12000
                        : (relayFallbackTcs.Task.IsCompleted ? 2500 : 5500);
                    int authOk = NativeMethods.Osmium_WaitClientAuthHost(
                        transport,
                        tempTag,
                        fixedTag,
                        hasFixed ? 1 : 0,
                        hostAuthTimeoutMs,
                        out negotiatedProfile);

                    if (authOk != 1 && transportRoute != 4)
                    {
                        if (await SwitchHostToCloudRelayAsync())
                        {
                            effectiveKcp = false;
                            NativeMethods.Osmium_SetTransportKcpEnabled(transport, 0);
                            authOk = NativeMethods.Osmium_WaitClientAuthHost(
                                transport,
                                tempTag,
                                fixedTag,
                                hasFixed ? 1 : 0,
                                12000,
                                out negotiatedProfile);
                        }
                    }

                    if (authOk == 1 && chatSupported)
                    {
                        chatAesKey = DeriveChatAesKey(aesKey);
                    }

                    CryptographicOperations.ZeroMemory(aesKey);
                    aesKey = null;

                    if (authOk != 1)
                    {
                        _log.Warn(
                            $"Rejected incoming connection from {args.ClientDeviceId}: tunnel auth failed or timed out");
                        await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId,
                            "INVALID_ACCESS_CODE",
                            "Tunnel access code verification failed");
                        return;
                    }

                    reliableUnderlying = transportRoute == 4 || effectiveKcp;
                }

                var s = _settings.Settings;
                bool viewOnly = args.ViewOnlyRequested;
                _hostViewOnlySession = viewOnly;
                _hostRemoteSharedClipboardEnabled = false;
                _hostRemoteFileTransferEnabled = false;
                _hostRemoteFileTransferDirection = (int)FileTransferDirection.Bidirectional;
                _hostRemoteMaxFileTransferMb = 256;
                _hostRemoteMaxClipboardMb = 16;
                Volatile.Write(ref _lastHostWrittenClipboardSeq, -1);
                _lastHostSyncedClipboardHash = null;

                _ = Task.Run(() => WindowsClipboardHelper.CleanupOldStagingDirs(TimeSpan.FromHours(6)));

                var hostCfg = new OsmiumHostConfig
                {
                    DisplayIndex = s.HostDisplayIndex,
                    MaxWidth = s.HostMaxWidth,
                    MaxHeight = s.HostMaxHeight,
                    MaxFps = s.HostLimitVideoRates ? s.HostMaxFps : 0,
                    MaxBitrateKbps = s.HostLimitVideoRates ? s.HostMaxBitrateKbps : 0,
                    RelayMaxBitrateKbps = GetEffectiveRelayMaxBitrateKbps(),
                    CodecPreference = (int)s.HostCodec,
                    EncoderPreference = (int)s.HostEncoderMode,
                    CaptureAudio = s.HostCaptureAudio ? 1 : 0,
                    AllowInputControl = (!viewOnly && s.HostAllowInputControl) ? 1 : 0,
                    CaptureCursor = s.HostCaptureCursor ? 1 : 0,
                    AllowRemoteDriverMgmt = (!viewOnly && s.HostAllowRemoteDriverMgmt) ? 1 : 0,
                    RequireLocalDriverConfirm = s.HostRequireDriverConfirm ? 1 : 0,
                    PreferredEncoderGpuId = string.IsNullOrWhiteSpace(s.PreferredEncoderGpuId)
                        ? null
                        : s.PreferredEncoderGpuId.Trim()
                };

                AuxTransferChannel? auxChannel = new AuxTransferChannel(
                    isController: false,
                    sendRaw: (data, len) =>
                    {
                        _hostNativeHandleLock.EnterReadLock();
                        try
                        {
                            IntPtr h;
                            lock (_hostLock) h = _activeHostHandle;
                            if (h == IntPtr.Zero) return false;
                            return NativeMethods.Osmium_HostSendAuxData(h, data, len) != 0;
                        }
                        finally
                        {
                            _hostNativeHandleLock.ExitReadLock();
                        }
                    },
                    log: _log,
                    reliableUnderlyingTransport: reliableUnderlying);

                if (hostEncrypt && !viewOnly && ConfirmPortMappingAsync is { } confirmMapping)
                {
                    string peer = string.IsNullOrWhiteSpace(args.ClientName)
                        ? DeviceIdentity.FormatDeviceId(args.ClientDeviceId)
                        : args.ClientName;
                    auxChannel.EnablePortMappingHost((address, port, cancellation) =>
                        confirmMapping(peer, address, port, cancellation));
                }

                auxChannel.GetHostAllowsFileTransfer = () =>
                    !_hostViewOnlySession && _settings.Settings.HostAllowFileTransfer;

                int fileRoute = transportRoute;
                bool WorkspaceAllowed() => !_hostViewOnlySession && _settings.Settings.HostAllowFileTransfer &&
                                           _hostRemoteFileTransferEnabled;
                if (hostEncrypt && !viewOnly)
                {
                    auxChannel.EnableFileWorkspaceHost(
                        () => Volatile.Read(ref fileRoute) is >= 1 and <= 3,
                        () => WorkspaceAllowed() && (FileTransferDirection)_hostRemoteFileTransferDirection !=
                            FileTransferDirection.HostToControllerOnly,
                        () => WorkspaceAllowed() && (FileTransferDirection)_hostRemoteFileTransferDirection !=
                            FileTransferDirection.ControllerToHostOnly);
                }

                if (!viewOnly)
                {
                    auxChannel.EnableRemoteDriveHost(() => !_hostViewOnlySession && _settings.Settings.HostAllowFileTransfer);
                }

                auxChannel.ValidateIncomingTransfer = (type, totalBytes) =>
                {
                    if (_hostViewOnlySession) return AuxTransferRejectReason.Disabled;

                    if (type is AuxTransferType.ClipboardText or AuxTransferType.ClipboardImage)
                    {
                        long maxClip = (long)Math.Clamp(_hostRemoteMaxClipboardMb, 1, 64) * 1024 * 1024 + 65536;
                        return totalBytes <= maxClip
                            ? AuxTransferRejectReason.None
                            : AuxTransferRejectReason.TooLarge;
                    }

                    if (type == AuxTransferType.FileBatch)
                    {
                        if (!_settings.Settings.HostAllowFileTransfer || !_hostRemoteFileTransferEnabled)
                            return AuxTransferRejectReason.Disabled;

                        var dir = (FileTransferDirection)_hostRemoteFileTransferDirection;
                        if (dir == FileTransferDirection.HostToControllerOnly)
                            return AuxTransferRejectReason.DirectionNotAllowed;

                        long maxFiles = (long)Math.Clamp(_hostRemoteMaxFileTransferMb, 1, 4096) * 1024 * 1024 +
                                        4L * 1024 * 1024;
                        return totalBytes <= maxFiles
                            ? AuxTransferRejectReason.None
                            : AuxTransferRejectReason.TooLarge;
                    }

                    return AuxTransferRejectReason.Disabled;
                };

                auxChannel.RemoteFeatureConfigReceived += cfg =>
                {
                    _hostRemoteSharedClipboardEnabled = cfg.SharedClipboardEnabled;
                    _hostRemoteFileTransferEnabled = cfg.FileTransferEnabled;
                    _hostRemoteFileTransferDirection = (int)cfg.FileTransferDirection;
                    _hostRemoteMaxFileTransferMb = Math.Clamp(cfg.MaxFileTransferMb, 1, 4096);
                    _hostRemoteMaxClipboardMb = Math.Clamp(cfg.MaxClipboardMb, 1, 64);
                    if (!cfg.FileTransferEnabled)
                    {
                        auxChannel.CancelAllFileTransfers();
                    }
                    _ = Task.Run(() => auxChannel.PublishWindowsFileClipboard());
                };

                auxChannel.ClipboardTextReceived += text =>
                {
                    if (_hostViewOnlySession) return;
                    _lastHostSyncedClipboardHash = SHA256.HashData(Encoding.UTF8.GetBytes(text));
                    WindowsClipboardHelper.TrySetText(text,
                        seq => Volatile.Write(ref _lastHostWrittenClipboardSeq, seq));
                };

                auxChannel.ClipboardImageReceived += dibBytes =>
                {
                    if (_hostViewOnlySession) return;
                    _lastHostSyncedClipboardHash = SHA256.HashData(dibBytes);
                    WindowsClipboardHelper.TrySetDib(dibBytes,
                        seq => Volatile.Write(ref _lastHostWrittenClipboardSeq, seq));
                };

                auxChannel.AttachWindowsFileClipboard(
                    () => !_hostViewOnlySession && _hostRemoteFileTransferEnabled &&
                          _settings.Settings.HostAllowFileTransfer &&
                          (FileTransferDirection)_hostRemoteFileTransferDirection is
                              FileTransferDirection.Bidirectional or FileTransferDirection.HostToControllerOnly
                        ? (long)Math.Clamp(_hostRemoteMaxFileTransferMb, 1, 4096) * 1024 * 1024
                        : 0,
                    seq => Volatile.Write(ref _lastHostWrittenClipboardSeq, seq));

                _hostStatsDelegate = (in OsmiumHostStats stats) =>
                {
                    if (stats.TransportRoute > 0) Volatile.Write(ref fileRoute, stats.TransportRoute);
                    HostStatsUpdated?.Invoke(stats);
                };
                _hostEndedDelegate = (code, msg) =>
                {
                    _log.Info($"Host session ended ({code}): {msg}");
                    _ = Task.Run(() => StopHostSession(notifyPeer: true, notifyEndedReason: msg));
                };
                _hostDriverConfirmDelegate = actionType =>
                {
                    if (ConfirmDriverActionAsync == null) return 0;
                    try
                    {
                        bool isInstall = actionType == 1;
                        var task = ConfirmDriverActionAsync(isInstall, args.ClientName);
                        if (task.Wait(45000))
                        {
                            return task.Result ? 1 : 0;
                        }

                        return 0;
                    }
                    catch
                    {
                        return 0;
                    }
                };
                _hostAuxDataDelegate = (dataPtr, length) =>
                {
                    if (dataPtr == IntPtr.Zero || length <= 0) return;
                    var ch = Volatile.Read(ref _hostAuxChannel);
                    if (ch == null) return;
                    byte[] copy = new byte[length];
                    System.Runtime.InteropServices.Marshal.Copy(dataPtr, copy, 0, length);
                    ch.HandleIncomingPacket(copy);
                };

                var callbacks = new OsmiumHostCallbacks
                {
                    OnStatsUpdated =
                        System.Runtime.InteropServices.Marshal.GetFunctionPointerForDelegate(_hostStatsDelegate),
                    OnEnded = System.Runtime.InteropServices.Marshal.GetFunctionPointerForDelegate(_hostEndedDelegate),
                    OnLog = IntPtr.Zero,
                    OnConfirmDriverAction =
                        System.Runtime.InteropServices.Marshal
                            .GetFunctionPointerForDelegate(_hostDriverConfirmDelegate),
                    OnAuxData =
                        System.Runtime.InteropServices.Marshal.GetFunctionPointerForDelegate(_hostAuxDataDelegate)
                };

                if (!EffectiveAllowRemoteControl)
                {
                    auxChannel.Dispose();
                    await _signaling.SendConnectRejectAsync(args.SessionId, args.ClientDeviceId, "REMOTE_DISABLED",
                        "Host disabled remote control");
                    return;
                }

                Volatile.Write(ref _hostAuxChannel, auxChannel);
                if (NativeMethods.Osmium_StartHostSession(transport, in hostCfg, in negotiatedProfile, in callbacks,
                        out IntPtr hostHandle) == 0)
                {
                    Interlocked.Exchange(ref _hostAuxChannel, null)?.Dispose();
                    return;
                }

                if (s.HostAllowPrivacyScreen && hostCfg.AllowInputControl != 0)
                {
                    string? wallpaper = s.HostUsePrivacyWallpaper
                        ? Path.Combine(_settings.DataDirectory, WindowsWallpaperHelper.PrivacyWallpaperFileName)
                        : null;
                    try
                    {
                        NativeMethods.Osmium_HostAllowPrivacyScreen(hostHandle, wallpaper);
                    }
                    catch (EntryPointNotFoundException)
                    {
                        _log.Warn("Privacy screen unavailable in the installed native engine");
                    }
                }

                bool isSameAccount = args.SameAccountVerified ||
                                     (_account.IsLoggedIn &&
                                      !string.IsNullOrWhiteSpace(args.ControllerUserId) &&
                                      string.Equals(args.ControllerUserId, _account.CurrentUserId,
                                          StringComparison.OrdinalIgnoreCase));

                string rawControllerDev = !string.IsNullOrWhiteSpace(args.ControllerDeviceName)
                    ? args.ControllerDeviceName
                    : args.ClientName;
                string controllerDeviceName = isSameAccount
                    ? _account.ResolveAccountDeviceName(args.ClientDeviceId, rawControllerDev)
                    : rawControllerDev;
                string localDeviceName = _account.GetEffectiveLocalDeviceName();

                string controllerDisplay = isSameAccount
                    ? controllerDeviceName
                    : (!string.IsNullOrWhiteSpace(args.ControllerUserName) ? args.ControllerUserName : args.ClientName);
                string localHostDisplay = isSameAccount
                    ? localDeviceName
                    : (!string.IsNullOrWhiteSpace(_account.CurrentUsername)
                        ? _account.CurrentUsername
                        : localDeviceName);

                var activeInfo = new HostSessionActiveInfo
                {
                    SessionId = args.SessionId,
                    PeerDeviceId = args.ClientDeviceId,
                    PeerName = controllerDisplay,
                    ControllerUserId = args.ControllerUserId,
                    ControllerDeviceName = controllerDeviceName,
                    IsSameAccount = isSameAccount,
                    ControllerDisplayName = controllerDisplay,
                    HostDisplayName = localHostDisplay,
                    ActiveEndpoint = epSb.ToString(),
                    TransportRoute = transportRoute,
                    ChatSupported = chatSupported
                };

                if (chatAesKey != null)
                {
                    var (fallbackStunHost, fallbackStunPort) = GetStunEndpoint();
                    var chatContext = new RemoteChatSessionContext
                    {
                        SessionId = args.SessionId,
                        IsHost = true,
                        PeerDeviceId = args.ClientDeviceId,
                        PeerName = controllerDisplay,
                        ChatSupported = chatSupported,
                        ChatSessionToken16 = DeriveChatSessionToken(sessionToken),
                        ChatAesKey32 = chatAesKey,
                        StunHost = !string.IsNullOrWhiteSpace(chatStunHost) ? chatStunHost : (fallbackStunHost ?? string.Empty),
                        StunPort = chatStunPort > 0 ? chatStunPort : fallbackStunPort,
                        SamePublicNetwork = chatSamePublicNetwork
                    };
                    chatAesKey = null;
                    SetActiveChatContext(chatContext);
                }

                startedHost = true;
                var confirmWatchdogCts = new CancellationTokenSource();
                lock (_hostLock)
                {
                    _activeHostHandle = hostHandle;
                    _activeHostTransport = transport;
                    _activeHostAudioTransport = audioTransport;
                    _activeHostRelay = hostRelay;
                    if (transportRoute is >= 1 and <= 3 && !relayOnly)
                    {
                        var (recoveryStunHost, recoveryStunPort) = GetStunEndpoint();
                        NativeMethods.Osmium_ConfigureTransportP2pUpgrade(transport, 1, recoveryStunHost,
                            recoveryStunPort, GetEffectiveRelayUpgradeInitialDelayMs(), GetEffectiveRelayUpgradeIntervalMs());
                        _activeHostRecovery = new DirectRelayRecovery(_signaling, _log, args.SessionId,
                            SignalingClient.NormalizeServerUrl(_settings.Settings.SignalingServerUrl), sessionToken,
                            transport, 2, GetEffectiveRelayConnectTimeoutMs(), () => { });
                    }
                    if (hostAudioRelay != null && _activeHostAudioRelay == null)
                    {
                        _activeHostAudioRelay = hostAudioRelay;
                    }

                    _activeHostAudioCts = hostAudioCts;
                    _activeHostAudioTask = hostAudioTask;
                    _activeHostWebRtc = hostWebRtc;
                    _activeHostSessionId = args.SessionId;
                    _activeHostPeerId = args.ClientDeviceId;
                    _hostSessionEstablished = false;
                    _pendingHostSessionInfo = activeInfo;
                    _pendingHostRefreshTempCode = !args.SameAccountVerified &&
                                                  _settings.Identity.RefreshPolicy !=
                                                  AccessCodeRefreshPolicy.ManualOnly;
                    _hostConfirmTimeoutCts?.Cancel();
                    _hostConfirmTimeoutCts?.Dispose();
                    _hostConfirmTimeoutCts = confirmWatchdogCts;
                    HostSessionStartedAtUtc = null;
                    ActiveHostSessionInfo = null;
                }


                bool attachAudioNow = false;
                lock (hostAudioAttachLock)
                {
                    activeHostHandleForAudio = hostHandle;
                    if (audioTransportReady && !audioTransportAttached && audioTransport != IntPtr.Zero)
                    {
                        audioTransportAttached = true;
                        attachAudioNow = true;
                    }
                }

                if (attachAudioNow)
                {
                    _hostNativeHandleLock.EnterReadLock();
                    try
                    {
                        bool stillActive;
                        lock (_hostLock) stillActive = (_activeHostHandle == hostHandle);
                        if (stillActive)
                        {
                            NativeMethods.Osmium_AttachHostAudioTransport(hostHandle, audioTransport);
                        }
                    }
                    finally
                    {
                        _hostNativeHandleLock.ExitReadLock();
                    }
                }

                string confirmSid = args.SessionId;
                await _signaling.SendSessionConfirmAsync(confirmSid);

                _ = Task.Run(async () =>
                {
                    try
                    {
                        await Task.Delay(TimeSpan.FromSeconds(2), confirmWatchdogCts.Token);
                        bool stillPending;
                        lock (_hostLock)
                        {
                            stillPending = _activeHostHandle != IntPtr.Zero &&
                                           !_hostSessionEstablished &&
                                           string.Equals(_activeHostSessionId, confirmSid, StringComparison.Ordinal);
                        }

                        if (stillPending)
                        {
                            await _signaling.SendSessionConfirmAsync(confirmSid);
                        }

                        await Task.Delay(TimeSpan.FromSeconds(13), confirmWatchdogCts.Token);
                        bool timedOut;
                        lock (_hostLock)
                        {
                            timedOut = _activeHostHandle != IntPtr.Zero &&
                                       !_hostSessionEstablished &&
                                       string.Equals(_activeHostSessionId, confirmSid, StringComparison.Ordinal);
                        }

                        if (timedOut)
                        {
                            _log.Warn(
                                $"Host session {confirmSid} timed out waiting for controller mutual confirmation");
                            StopHostSession(notifyPeer: true, notifyEndedReason: "Mutual confirmation timed out");
                        }
                    }
                    catch (OperationCanceledException)
                    {
                    }
                    catch
                    {
                    }
                });
            }
            finally
            {
                _signaling.ConnectAuthReceived -= OnAuth;
                _signaling.BridgeReady -= OnBridgeReady;
                _signaling.CandidateTrickleReceived -= OnCandidateTrickle;
                _signaling.RelayFallbackReceived -= OnRelayFallback;
                _signaling.WebRtcOfferReceived -= OnWebRtcOffer;
                _signaling.WebRtcIceReceived -= OnWebRtcIce;
                lock (trickleLock) { trickleDisposed = true; }
                if (aesKey != null) CryptographicOperations.ZeroMemory(aesKey);
                if (chatAesKey != null) CryptographicOperations.ZeroMemory(chatAesKey);
                CryptographicOperations.ZeroMemory(tempTag);
                CryptographicOperations.ZeroMemory(fixedTag);
                if (!startedHost)
                {
                    ClearActiveChatContext(args.SessionId);
                    if (bridgeReadyReached)
                    {
                        _ = _signaling.SendSessionEndAsync(args.SessionId, args.ClientDeviceId,
                            "Host failed to establish session", role: "host", failed: true);
                    }

                    ReleaseTransportWhenReady(preTransportTask);
                    ReleaseTransportWhenReady(preAudioTransportTask);

                    try
                    {
                        hostAudioCts?.Cancel();
                    }
                    catch
                    {
                    }

                    if (audioTransport != IntPtr.Zero)
                    {
                        IntPtr audioToDestroy = audioTransport;
                        var audioRelayToDispose = hostAudioRelay;
                        var audioCtsToDispose = hostAudioCts;
                        if (hostAudioTask != null && !hostAudioTask.IsCompleted)
                        {
                            _ = hostAudioTask.ContinueWith(_ =>
                            {
                                audioRelayToDispose?.Dispose();
                                audioCtsToDispose?.Dispose();
                                NativeMethods.Osmium_DestroyTransport(audioToDestroy);
                            }, TaskScheduler.Default);
                        }
                        else
                        {
                            audioRelayToDispose?.Dispose();
                            audioCtsToDispose?.Dispose();
                            NativeMethods.Osmium_DestroyTransport(audioToDestroy);
                        }
                    }
                    else
                    {
                        hostAudioRelay?.Dispose();
                        hostAudioCts?.Dispose();
                    }

                    if (transport != IntPtr.Zero)
                    {
                        Interlocked.Exchange(ref _hostAuxChannel, null)?.Dispose();
                        hostRelay?.Dispose();
                        hostWebRtc?.Dispose();
                        NativeMethods.Osmium_DestroyTransport(transport);
                    }
                }
            }
        }
        catch (Exception ex)
        {
            _log.Error($"HandleIncomingConnectAsync error: {ex}");
        }
    }

    private void OnSignalingSessionEstablished(SessionEstablishedEventArgs args)
    {
        if (string.IsNullOrWhiteSpace(args.SessionId)) return;

        HostSessionActiveInfo? confirmedHostInfo = null;
        bool shouldRefreshTempCode = false;
        AuxTransferChannel? auxCh = null;
        CancellationTokenSource? confirmCts = null;

        lock (_hostLock)
        {
            if (_activeHostHandle != IntPtr.Zero &&
                !_hostSessionEstablished &&
                string.Equals(_activeHostSessionId, args.SessionId, StringComparison.Ordinal))
            {
                _hostSessionEstablished = true;
                confirmedHostInfo = _pendingHostSessionInfo;
                _pendingHostSessionInfo = null;
                shouldRefreshTempCode = _pendingHostRefreshTempCode;
                _pendingHostRefreshTempCode = false;
                confirmCts = _hostConfirmTimeoutCts;
                _hostConfirmTimeoutCts = null;
                HostSessionStartedAtUtc = DateTimeOffset.UtcNow;
                ActiveHostSessionInfo = confirmedHostInfo;
                auxCh = Volatile.Read(ref _hostAuxChannel);
            }
        }

        if (confirmedHostInfo != null)
        {
            if (confirmCts != null)
            {
                try
                {
                    confirmCts.Cancel();
                }
                catch
                {
                }

                confirmCts.Dispose();
            }

            if (auxCh != null)
            {
                StartHostClipboardWatcher(auxCh);
                SendHostDesktopWallpaper(auxCh);
            }

            if (shouldRefreshTempCode)
            {
                _settings.RefreshTemporaryAccessCode();
            }

            _log.Info($"Host session mutually confirmed by both peers: {args.SessionId}");
            HostSessionStarted?.Invoke(confirmedHostInfo);
            RemoteSessionStateChanged?.Invoke();
        }

        bool matchesClient = false;
        lock (_clientLock)
        {
            if (!string.IsNullOrEmpty(args.SessionId) &&
                _clientSessions.TryGetValue(args.SessionId, out var clientState))
            {
                clientState.Established = true;
                matchesClient = true;
            }
        }

        if (matchesClient)
        {
            _log.Info($"Client session mutually confirmed by both peers: {args.SessionId}");
            ClientSessionEstablished?.Invoke(args.SessionId, args.StartedAtUnixMs);
        }
    }

    private void OnSignalingSessionEnded(string sessionId, string fromDeviceId, string reason)
    {
        if (HandleExtendedDisplaySignalingSessionEnded(sessionId, reason))
        {
            return;
        }

        bool peerSignalingOffline = string.Equals(reason, SignalingClient.PeerOfflineReason, StringComparison.Ordinal);

        bool matchesHost;
        bool hostDirect;
        lock (_hostLock)
        {
            matchesHost = _activeHostHandle != IntPtr.Zero &&
                          !string.IsNullOrEmpty(sessionId) &&
                          string.Equals(_activeHostSessionId, sessionId, StringComparison.Ordinal);
            hostDirect = _activeHostRelay == null && _activeHostWebRtc == null &&
                         _activeHostRecovery?.ConnectionInfo == null;
        }

        if (matchesHost && peerSignalingOffline && hostDirect)
        {
            _log.Info($"Peer signaling dropped ({sessionId}); keeping direct media session alive");
            matchesHost = false;
        }

        if (matchesHost)
        {
            _log.Info($"Peer signaled session_end ({sessionId}): {reason}");
            _ = Task.Run(() => StopHostSession(notifyPeer: false, notifyEndedReason: reason));
        }

        bool matchesClient = false;
        ClientSessionState? endedClientState = null;
        string clientEndReason;
        lock (_clientLock)
        {
            matchesClient = !string.IsNullOrEmpty(sessionId) &&
                            _clientSessions.TryGetValue(sessionId, out endedClientState);
            if (matchesClient && peerSignalingOffline && endedClientState!.DirectRoute)
            {
                _log.Info($"Host signaling dropped ({sessionId}); keeping direct media session alive");
                matchesClient = false;
            }

            if (matchesClient)
            {
                endedClientState!.PeerEnded = true;
            }
        }

        if (matchesClient)
        {
            clientEndReason = string.IsNullOrWhiteSpace(reason) ? "Host ended the session" : reason;
            _log.Info($"Host signaled session_end ({sessionId}): {clientEndReason}");
            ClientSessionEnded?.Invoke(sessionId, clientEndReason);
        }
    }

    public void StopHostSession() => StopHostSession(notifyPeer: true, notifyEndedReason: "Host stopped session");

    public void StopHostSession(string reason) => StopHostSession(notifyPeer: true,
        notifyEndedReason: string.IsNullOrWhiteSpace(reason) ? "Host stopped session" : reason);

    private void SendHostDesktopWallpaper(AuxTransferChannel channel)
    {
        _ = Task.Run(async () =>
        {
            try
            {
                byte[]? jpeg = await WindowsWallpaperHelper.TryGetCompressedWallpaperJpegAsync();
                if (jpeg == null || jpeg.Length == 0) return;
                if (!ReferenceEquals(Volatile.Read(ref _hostAuxChannel), channel)) return;
                channel.SendDesktopWallpaper(jpeg);
            }
            catch (Exception ex)
            {
                _log.Warn($"SendHostDesktopWallpaper failed: {ex.Message}");
            }
        });
    }

    private void StartHostClipboardWatcher(AuxTransferChannel channel)
    {
        StopHostClipboardWatcher();
        var cts = new CancellationTokenSource();
        Volatile.Write(ref _hostClipboardWatchCts, cts);
        CancellationToken ct = cts.Token;

        _ = Task.Run(async () =>
        {
            uint? lastSeq = null;
            while (!ct.IsCancellationRequested)
            {
                try
                {
                    await Task.Delay(200, ct);
                }
                catch (OperationCanceledException)
                {
                    break;
                }

                uint curSeq = WindowsClipboardHelper.GetSequenceNumber();
                if (curSeq == lastSeq) continue;
                lastSeq = curSeq;

                long writtenSeq = Volatile.Read(ref _lastHostWrittenClipboardSeq);
                if (writtenSeq >= 0 && curSeq == (uint)writtenSeq) continue;

                if (_hostViewOnlySession) continue;

                if (channel.PublishWindowsFileClipboard()) continue;

                if (!_hostRemoteSharedClipboardEnabled) continue;

                try
                {
                    await Task.Delay(40, ct);
                }
                catch (OperationCanceledException)
                {
                    break;
                }

                long maxClipBytes = (long)Math.Clamp(_hostRemoteMaxClipboardMb, 1, 64) * 1024 * 1024;

                if (WindowsClipboardHelper.HasUnicodeText() &&
                    WindowsClipboardHelper.TryReadText(out string text) &&
                    text.Length > 0)
                {
                    byte[] hash = SHA256.HashData(Encoding.UTF8.GetBytes(text));
                    if (_lastHostSyncedClipboardHash != null &&
                        hash.AsSpan().SequenceEqual(_lastHostSyncedClipboardHash))
                    {
                        continue;
                    }

                    _lastHostSyncedClipboardHash = hash;
                    channel.SendClipboardText(text, maxClipBytes);
                    continue;
                }

                if (WindowsClipboardHelper.HasDibImage() &&
                    WindowsClipboardHelper.TryReadDib(64 * 1024 * 1024, out byte[] dibBytes))
                {
                    byte[] hash = SHA256.HashData(dibBytes);
                    if (_lastHostSyncedClipboardHash != null &&
                        hash.AsSpan().SequenceEqual(_lastHostSyncedClipboardHash))
                    {
                        continue;
                    }

                    _lastHostSyncedClipboardHash = hash;
                    channel.SendClipboardImageDib(dibBytes, maxClipBytes);
                }
            }
        }, ct);
    }

    private void StopHostClipboardWatcher()
    {
        var cts = Interlocked.Exchange(ref _hostClipboardWatchCts, null);
        if (cts != null)
        {
            try
            {
                cts.Cancel();
            }
            catch
            {
            }

            cts.Dispose();
        }
    }

    private void StopHostSession(bool notifyPeer, string notifyEndedReason)
    {
        IntPtr handle;
        IntPtr transport;
        IntPtr audioTransport;
        CloudRelayTransport? hostRelay;
        DirectRelayRecovery? hostRecovery;
        CloudRelayTransport? hostAudioRelay;
        CancellationTokenSource? hostAudioCts;
        Task? hostAudioTask;
        WebRtcPeerTransport? hostWebRtc;
        CancellationTokenSource? confirmCts;
        string? sid;
        string? peerId;
        bool hadSession;
        bool wasEstablished;
        lock (_hostLock)
        {
            handle = _activeHostHandle;
            transport = _activeHostTransport;
            audioTransport = _activeHostAudioTransport;
            hostRelay = _activeHostRelay;
            hostRecovery = _activeHostRecovery;
            hostAudioRelay = _activeHostAudioRelay;
            hostAudioCts = _activeHostAudioCts;
            hostAudioTask = _activeHostAudioTask;
            hostWebRtc = _activeHostWebRtc;
            confirmCts = _hostConfirmTimeoutCts;
            sid = _activeHostSessionId;
            peerId = _activeHostPeerId;
            wasEstablished = _hostSessionEstablished;
            hadSession = handle != IntPtr.Zero || transport != IntPtr.Zero || audioTransport != IntPtr.Zero ||
                         hostRelay != null || hostAudioRelay != null || hostWebRtc != null;
            _activeHostHandle = IntPtr.Zero;
            _activeHostTransport = IntPtr.Zero;
            _activeHostAudioTransport = IntPtr.Zero;
            _activeHostRelay = null;
            _activeHostRecovery = null;
            _activeHostAudioRelay = null;
            _activeHostAudioCts = null;
            _activeHostAudioTask = null;
            _activeHostWebRtc = null;
            _hostConfirmTimeoutCts = null;
            _activeHostSessionId = null;
            _activeHostPeerId = null;
            _hostSessionEstablished = false;
            _pendingHostSessionInfo = null;
            _pendingHostRefreshTempCode = false;
            HostSessionStartedAtUtc = null;
            ActiveHostSessionInfo = null;
        }

        if (confirmCts != null)
        {
            try
            {
                confirmCts.Cancel();
            }
            catch
            {
            }

            confirmCts.Dispose();
        }

        if (hostAudioCts != null)
        {
            try
            {
                hostAudioCts.Cancel();
            }
            catch
            {
            }
        }

        if (!hadSession)
        {
            hostAudioCts?.Dispose();
            if (!string.IsNullOrEmpty(sid)) ClearActiveChatContext(sid);
            return;
        }

        ClearActiveChatContext(sid);
        StopHostClipboardWatcher();
        Interlocked.Exchange(ref _hostAuxChannel, null)?.Dispose();

        if (handle != IntPtr.Zero)
        {
            _hostNativeHandleLock.EnterWriteLock();
            _hostNativeHandleLock.ExitWriteLock();

            try
            {
                NativeMethods.Osmium_StopHostSession(handle);
            }
            catch (Exception ex)
            {
                _log.Error($"Osmium_StopHostSession failed: {ex}");
            }
        }

        hostRecovery?.Dispose();
        hostRelay?.Dispose();
        hostWebRtc?.Dispose();

        if (audioTransport != IntPtr.Zero)
        {
            if (hostAudioTask != null && !hostAudioTask.IsCompleted)
            {
                _ = hostAudioTask.ContinueWith(_ =>
                {
                    hostAudioRelay?.Dispose();
                    hostAudioCts?.Dispose();
                    NativeMethods.Osmium_DestroyTransport(audioTransport);
                }, TaskScheduler.Default);
            }
            else
            {
                hostAudioRelay?.Dispose();
                hostAudioCts?.Dispose();
                NativeMethods.Osmium_DestroyTransport(audioTransport);
            }
        }
        else
        {
            hostAudioRelay?.Dispose();
            hostAudioCts?.Dispose();
        }

        if (transport != IntPtr.Zero)
        {
            NativeMethods.Osmium_DestroyTransport(transport);
        }

        if (notifyPeer && !string.IsNullOrEmpty(sid) && !string.IsNullOrEmpty(peerId))
        {
            _ = _signaling.SendSessionEndAsync(sid, peerId, notifyEndedReason, role: "host", failed: !wasEstablished);
        }

        if (wasEstablished)
        {
            HostSessionEnded?.Invoke(notifyEndedReason);
            RemoteSessionStateChanged?.Invoke();
        }
    }

    private const string CustomAliyunRelayToken = "5430dc21030a5c8bcab5a6e6d5482004";
    private const string CustomRelayMarkerType = "osmium-relay";

    private static string? ExtractCustomRelayEndpoint(string? candidatesJson, out string filteredCandidatesJson)
    {
        filteredCandidatesJson = string.IsNullOrWhiteSpace(candidatesJson) ? "[]" : candidatesJson;
        if (string.IsNullOrWhiteSpace(candidatesJson) || candidatesJson.Trim() == "[]") return null;

        try
        {
            using var doc = JsonDocument.Parse(candidatesJson);
            if (doc.RootElement.ValueKind != JsonValueKind.Array) return null;

            string? customEndpoint = null;
            var kept = new List<JsonElement>();
            foreach (var item in doc.RootElement.EnumerateArray())
            {
                if (item.ValueKind == JsonValueKind.Object &&
                    item.TryGetProperty("type", out var typeProp) &&
                    string.Equals(typeProp.GetString(), CustomRelayMarkerType, StringComparison.OrdinalIgnoreCase))
                {
                    if (customEndpoint == null &&
                        item.TryGetProperty("ip", out var ipProp) &&
                        item.TryGetProperty("port", out var portProp) &&
                        IPAddress.TryParse(ipProp.GetString(), out var ipAddr) &&
                        ipAddr.AddressFamily == AddressFamily.InterNetwork &&
                        portProp.TryGetInt32(out int port) &&
                        port is >= 1 and <= 65535)
                    {
                        customEndpoint = $"ws://{ipAddr}:{port}";
                    }
                    continue;
                }
                kept.Add(item.Clone());
            }

            if (customEndpoint != null)
            {
                filteredCandidatesJson = kept.Count == 0 ? "[]" : JsonSerializer.Serialize(kept);
            }
            return customEndpoint;
        }
        catch
        {
            return null;
        }
    }

    public void StopClientSession() => NativeMethods.Osmium_StopClientSession();
    public void ToggleClientOverlay() => NativeMethods.Osmium_ToggleClientOverlay();

    public void Dispose()
    {
        _signaling.IncomingConnect -= OnIncomingConnect;
        _signaling.SessionEnded -= OnSignalingSessionEnded;
        _signaling.SessionEstablishedReceived -= OnSignalingSessionEstablished;
        _signaling.ConnectCooldownUpdated -= OnSignalingConnectCooldownUpdated;
        ClearActiveChatContext(null);
        DisconnectAllExtendedDisplays(notifyPeers: true);
        StopHostSession();
    }
}
