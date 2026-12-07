using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using Osmium.Core.Services;

namespace Osmium.Core.Network;

/// <summary>
/// Mounts a remote client's USB drive or folder as a native Windows virtual disk via WinFsp,
/// forwarding filesystem operations over Osmium's encrypted AuxTransferChannel.
/// </summary>
internal sealed class RemoteDriveHost : IDisposable
{
    // Wire protocol opcodes shared with Android RemoteDriveProvider / RemoteSessionController.
    internal const byte OpMountRequest = 0x01;
    internal const byte OpUnmountRequest = 0x02;
    internal const byte OpMountStatus = 0x03;

    internal const byte OpStat = 0x10;
    internal const byte OpListDir = 0x11;
    internal const byte OpRead = 0x12;
    internal const byte OpWrite = 0x13;
    internal const byte OpCreate = 0x14;
    internal const byte OpDelete = 0x15;
    internal const byte OpRename = 0x16;
    internal const byte OpSetSize = 0x17;
    internal const byte OpVolumeInfo = 0x18;
    internal const byte OpFlushClose = 0x19;

    private const int HeaderSize = 9; // [op:1][reqId:4][status:4]
    private const int MaxIoChunkBytes = 256 * 1024;
    private const int ReadAheadBlocks = 3;
    private const int MaxInFlightWrites = 3;
    private const int RpcTimeoutMs = 15000;
    private const long CacheTtlMs = 2000;

    private const uint FileAttributeReadOnly = 0x00000001;
    private const uint FileAttributeDirectory = 0x00000010;
    private const uint FileAttributeArchive = 0x00000020;

    private readonly AuxTransferChannel _channel;
    private readonly Func<bool> _isAllowed;
    private readonly LoggingService? _log;
    private readonly byte[] _permissiveSd;

    private readonly object _mountLock = new();
    private CancellationTokenSource _sessionCts = new();
    private WinFspNative.FspApi? _api;
    private IntPtr _fsPtr;
    private IntPtr _ifacePtr;
    private string _mountPoint = string.Empty;
    private string _volumeLabel = "Osmium USB";
    private bool _readOnly;
    private ulong _cachedTotalBytes = 64UL * 1024 * 1024 * 1024;
    private ulong _cachedFreeBytes = 32UL * 1024 * 1024 * 1024;
    private long _volumeInfoFetchedAtMs;
    private volatile bool _disposed;

    // Pinned delegate references so GC never collects WinFsp callbacks while mounted.
    private readonly WinFspNative.GetVolumeInfoDelegate _getVolumeInfoDel;
    private readonly WinFspNative.GetSecurityByNameDelegate _getSecurityByNameDel;
    private readonly WinFspNative.CreateDelegate _createDel;
    private readonly WinFspNative.OpenDelegate _openDel;
    private readonly WinFspNative.OverwriteDelegate _overwriteDel;
    private readonly WinFspNative.CleanupDelegate _cleanupDel;
    private readonly WinFspNative.CloseDelegate _closeDel;
    private readonly WinFspNative.ReadDelegate _readDel;
    private readonly WinFspNative.WriteDelegate _writeDel;
    private readonly WinFspNative.FlushDelegate _flushDel;
    private readonly WinFspNative.GetFileInfoDelegate _getFileInfoDel;
    private readonly WinFspNative.SetBasicInfoDelegate _setBasicInfoDel;
    private readonly WinFspNative.SetFileSizeDelegate _setFileSizeDel;
    private readonly WinFspNative.CanDeleteDelegate _canDeleteDel;
    private readonly WinFspNative.RenameDelegate _renameDel;
    private readonly WinFspNative.GetSecurityDelegate _getSecurityDel;
    private readonly WinFspNative.SetSecurityDelegate _setSecurityDel;
    private readonly WinFspNative.ReadDirectoryDelegate _readDirectoryDel;

    private int _nextReqId;
    private readonly ConcurrentDictionary<uint, TaskCompletionSource<(int Status, byte[] Payload)>> _pendingRpcs = new();

    private long _nextHandleId;
    private readonly ConcurrentDictionary<long, OpenHandle> _handles = new();

    private readonly ConcurrentDictionary<string, CachedStat> _statCache = new(StringComparer.OrdinalIgnoreCase);
    private readonly ConcurrentDictionary<string, CachedDir> _dirCache = new(StringComparer.OrdinalIgnoreCase);

    private sealed class OpenHandle
    {
        public readonly object IoLock = new();
        public required string Path;
        public bool IsDirectory;
        public RemoteMeta Meta;
        public volatile bool Written;

        public readonly Dictionary<long, Task<(int Status, byte[] Data)>> ReadBlocks = new();
        public long NextExpectedReadOffset = -1;

        public byte[]? WriteBuf;
        public ulong WriteBufOffset;
        public int WriteBufLen;
        public ulong NextExpectedWriteOffset;
        public readonly Queue<Task<int>> InFlightWrites = new();
        public int PendingWriteError;
    }

    private readonly record struct RemoteMeta(
        bool Exists,
        bool IsDirectory,
        long Size,
        long MtimeMs,
        long CtimeMs,
        bool ReadOnly);

    private readonly record struct RemoteDirEntry(
        string Name,
        RemoteMeta Meta);

    private readonly record struct CachedStat(RemoteMeta Meta, long AtMs);
    private readonly record struct CachedDir(List<RemoteDirEntry> Entries, long AtMs);

    public RemoteDriveHost(AuxTransferChannel channel, Func<bool> isAllowed, LoggingService? log = null)
    {
        _channel = channel;
        _isAllowed = isAllowed;
        _log = log;
        _permissiveSd = WinFspNative.CreatePermissiveSecurityDescriptor();

        _getVolumeInfoDel = OnGetVolumeInfo;
        _getSecurityByNameDel = OnGetSecurityByName;
        _createDel = OnCreate;
        _openDel = OnOpen;
        _overwriteDel = OnOverwrite;
        _cleanupDel = OnCleanup;
        _closeDel = OnClose;
        _readDel = OnRead;
        _writeDel = OnWrite;
        _flushDel = OnFlush;
        _getFileInfoDel = OnGetFileInfo;
        _setBasicInfoDel = OnSetBasicInfo;
        _setFileSizeDel = OnSetFileSize;
        _canDeleteDel = OnCanDelete;
        _renameDel = OnRename;
        _getSecurityDel = OnGetSecurity;
        _setSecurityDel = OnSetSecurity;
        _readDirectoryDel = OnReadDirectory;

        _channel.RemoteDrivePacketReceived = HandleIncomingPacket;
    }

    private void HandleIncomingPacket(byte[] packet)
    {
        if (_disposed || packet.Length < HeaderSize) return;
        byte op = packet[0];
        uint reqId = BinaryPrimitives.ReadUInt32LittleEndian(packet.AsSpan(1, 4));
        int status = BinaryPrimitives.ReadInt32LittleEndian(packet.AsSpan(5, 4));
        byte[] payload = packet.Length > HeaderSize ? packet[HeaderSize..] : Array.Empty<byte>();

        if ((op & 0x80) != 0)
        {
            if (_pendingRpcs.TryRemove(reqId, out var tcs))
            {
                tcs.TrySetResult((status, payload));
            }
            return;
        }

        if (op == OpMountRequest)
        {
            _ = Task.Run(() => HandleMountRequest(payload));
        }
        else if (op == OpUnmountRequest)
        {
            _ = Task.Run(() =>
            {
                Unmount();
                SendMountStatus(false, string.Empty, _volumeLabel, "UNMOUNTED", "已卸载远程磁盘");
            });
        }
    }

    private void HandleMountRequest(byte[] payload)
    {
        if (_disposed) return;
        if (!_isAllowed())
        {
            SendMountStatus(false, string.Empty, string.Empty, "DISABLED", "被控端未允许文件传输");
            return;
        }

        string label = "Osmium USB";
        bool readOnly = false;
        ulong totalBytes = 64UL * 1024 * 1024 * 1024;
        ulong freeBytes = 32UL * 1024 * 1024 * 1024;

        if (payload.Length > 0)
        {
            try
            {
                using var doc = JsonDocument.Parse(payload);
                var root = doc.RootElement;
                if (root.TryGetProperty("label", out var l) && l.ValueKind == JsonValueKind.String)
                {
                    var s = l.GetString()?.Trim();
                    if (!string.IsNullOrEmpty(s)) label = s.Length > 32 ? s[..32] : s;
                }
                if (root.TryGetProperty("readOnly", out var ro) && ro.ValueKind is JsonValueKind.True or JsonValueKind.False)
                    readOnly = ro.GetBoolean();
                if (root.TryGetProperty("totalBytes", out var tb) && tb.TryGetUInt64(out var tbv) && tbv > 0)
                    totalBytes = tbv;
                if (root.TryGetProperty("freeBytes", out var fb) && fb.TryGetUInt64(out var fbv))
                    freeBytes = fbv;
            }
            catch
            {
            }
        }

        var api = WinFspNative.TryLoadApi(out string? loadErr);
        if (api == null)
        {
            _log?.Warn($"RemoteDrive mount rejected: {loadErr}");
            SendMountStatus(
                false,
                string.Empty,
                label,
                loadErr == "WINFSP_NOT_INSTALLED" ? "WINFSP_NOT_INSTALLED" : "MOUNT_FAILED",
                loadErr == "WINFSP_NOT_INSTALLED"
                    ? "电脑端未安装 WinFsp 虚拟磁盘驱动"
                    : (loadErr ?? "WinFsp 加载失败"));
            return;
        }

        lock (_mountLock)
        {
            UnmountLocked();
            if (_disposed) return;

            _sessionCts = new CancellationTokenSource();
            _api = api;
            _volumeLabel = label;
            _readOnly = readOnly;
            _cachedTotalBytes = totalBytes;
            _cachedFreeBytes = freeBytes;
            _volumeInfoFetchedAtMs = Environment.TickCount64;
            _statCache.Clear();
            _dirCache.Clear();
            _handles.Clear();

            try
            {
                var volParams = new WinFspNative.FspVolumeParams
                {
                    Version = (ushort)Marshal.SizeOf<WinFspNative.FspVolumeParams>(),
                    SectorSize = 4096,
                    SectorsPerAllocationUnit = 1,
                    MaxComponentLength = 255,
                    VolumeCreationTime = (ulong)DateTimeOffset.UtcNow.ToFileTime(),
                    VolumeSerialNumber = (uint)(Environment.TickCount & 0x7FFFFFFF) | 0x10000000u,
                    FileInfoTimeout = 1000,
                    Flags = WinFspNative.FlagCasePreservedNames
                        | WinFspNative.FlagUnicodeOnDisk
                        | WinFspNative.FlagUmFileContextIsUserContext2
                        | WinFspNative.FlagFlushAndPurgeOnCleanup
                        | (readOnly ? WinFspNative.FlagReadOnlyVolume : 0u),
                    AdditionalFlags = WinFspNative.AddFlagVolumeInfoTimeoutValid
                        | WinFspNative.AddFlagDirInfoTimeoutValid
                        | WinFspNative.AddFlagSecurityTimeoutValid,
                    VolumeInfoTimeout = 5000,
                    DirInfoTimeout = 1000,
                    SecurityTimeout = 5000,
                };
                volParams.SetFileSystemName("OsmiumUSB");

                var iface = new WinFspNative.FspFileSystemInterface
                {
                    GetVolumeInfo = Marshal.GetFunctionPointerForDelegate(_getVolumeInfoDel),
                    GetSecurityByName = Marshal.GetFunctionPointerForDelegate(_getSecurityByNameDel),
                    Create = Marshal.GetFunctionPointerForDelegate(_createDel),
                    Open = Marshal.GetFunctionPointerForDelegate(_openDel),
                    Overwrite = Marshal.GetFunctionPointerForDelegate(_overwriteDel),
                    Cleanup = Marshal.GetFunctionPointerForDelegate(_cleanupDel),
                    Close = Marshal.GetFunctionPointerForDelegate(_closeDel),
                    Read = Marshal.GetFunctionPointerForDelegate(_readDel),
                    Write = Marshal.GetFunctionPointerForDelegate(_writeDel),
                    Flush = Marshal.GetFunctionPointerForDelegate(_flushDel),
                    GetFileInfo = Marshal.GetFunctionPointerForDelegate(_getFileInfoDel),
                    SetBasicInfo = Marshal.GetFunctionPointerForDelegate(_setBasicInfoDel),
                    SetFileSize = Marshal.GetFunctionPointerForDelegate(_setFileSizeDel),
                    CanDelete = Marshal.GetFunctionPointerForDelegate(_canDeleteDel),
                    Rename = Marshal.GetFunctionPointerForDelegate(_renameDel),
                    GetSecurity = Marshal.GetFunctionPointerForDelegate(_getSecurityDel),
                    SetSecurity = Marshal.GetFunctionPointerForDelegate(_setSecurityDel),
                    ReadDirectory = Marshal.GetFunctionPointerForDelegate(_readDirectoryDel),
                };

                _ifacePtr = Marshal.AllocHGlobal(Marshal.SizeOf<WinFspNative.FspFileSystemInterface>());
                Marshal.StructureToPtr(iface, _ifacePtr, false);

                int status = api.Create(WinFspNative.DiskDeviceName, ref volParams, _ifacePtr, out _fsPtr);
                if (status < 0 || _fsPtr == IntPtr.Zero)
                {
                    CleanupMountNativeResourcesLocked();
                    _log?.Warn($"FspFileSystemCreate failed: 0x{status:X8}");
                    SendMountStatus(false, string.Empty, label, "MOUNT_FAILED", $"创建虚拟磁盘失败 (0x{status:X8})");
                    return;
                }

                api.SetOperationGuardStrategy(_fsPtr, 0); // FINE concurrency

                // NULL mountPoint asks WinFsp to pick the next free drive letter counting down from Z:.
                status = api.SetMountPoint(_fsPtr, null);
                if (status < 0)
                {
                    CleanupMountNativeResourcesLocked();
                    _log?.Warn($"FspFileSystemSetMountPoint failed: 0x{status:X8}");
                    SendMountStatus(false, string.Empty, label, "MOUNT_FAILED", $"分配盘符失败 (0x{status:X8})");
                    return;
                }

                IntPtr mpPtr = api.MountPointF(_fsPtr);
                _mountPoint = mpPtr != IntPtr.Zero ? (Marshal.PtrToStringUni(mpPtr) ?? string.Empty) : string.Empty;

                status = api.StartDispatcher(_fsPtr, 0);
                if (status < 0)
                {
                    CleanupMountNativeResourcesLocked();
                    _log?.Warn($"FspFileSystemStartDispatcher failed: 0x{status:X8}");
                    SendMountStatus(false, string.Empty, label, "MOUNT_FAILED", $"启动虚拟磁盘失败 (0x{status:X8})");
                    return;
                }

                _log?.Info($"RemoteDrive mounted at {_mountPoint} (label={_volumeLabel}, ro={_readOnly})");
                SendMountStatus(true, _mountPoint, _volumeLabel, "OK", $"已挂载至 {_mountPoint}");
            }
            catch (Exception ex)
            {
                CleanupMountNativeResourcesLocked();
                _log?.Warn($"RemoteDrive mount exception: {ex.Message}");
                SendMountStatus(false, string.Empty, label, "MOUNT_FAILED", ex.Message);
            }
        }
    }

    public void Unmount()
    {
        lock (_mountLock)
        {
            UnmountLocked();
        }
    }

    private void UnmountLocked()
    {
        try
        {
            _sessionCts.Cancel();
        }
        catch
        {
        }

        foreach (var kv in _pendingRpcs)
        {
            if (_pendingRpcs.TryRemove(kv.Key, out var tcs))
            {
                tcs.TrySetResult((WinFspNative.STATUS_DEVICE_NOT_CONNECTED, Array.Empty<byte>()));
            }
        }

        CleanupMountNativeResourcesLocked();
        _handles.Clear();
        _statCache.Clear();
        _dirCache.Clear();
        _mountPoint = string.Empty;
    }

    private void CleanupMountNativeResourcesLocked()
    {
        if (_fsPtr != IntPtr.Zero && _api != null)
        {
            try
            {
                _api.StopDispatcher(_fsPtr);
            }
            catch
            {
            }
            try
            {
                _api.RemoveMountPoint(_fsPtr);
            }
            catch
            {
            }
            try
            {
                _api.Delete(_fsPtr);
            }
            catch
            {
            }
            _fsPtr = IntPtr.Zero;
        }

        if (_ifacePtr != IntPtr.Zero)
        {
            Marshal.FreeHGlobal(_ifacePtr);
            _ifacePtr = IntPtr.Zero;
        }
    }

    private void SendMountStatus(bool mounted, string mountPoint, string label, string code, string message)
    {
        if (_disposed) return;
        byte[] json = JsonSerializer.SerializeToUtf8Bytes(new
        {
            mounted,
            mountPoint,
            label,
            code,
            message
        });
        byte[] pkt = new byte[HeaderSize + json.Length];
        pkt[0] = OpMountStatus;
        Buffer.BlockCopy(json, 0, pkt, HeaderSize, json.Length);
        _ = _channel.SendRemoteDrivePacketAsync(pkt, CancellationToken.None);
    }

    private (int Status, byte[] Payload) InvokeRpc(byte op, byte[] payload) =>
        InvokeRpcAsync(op, payload).GetAwaiter().GetResult();

    private async Task<(int Status, byte[] Payload)> InvokeRpcAsync(byte op, byte[] payload)
    {
        var ct = _sessionCts.Token;
        if (_disposed || ct.IsCancellationRequested)
            return (WinFspNative.STATUS_DEVICE_NOT_CONNECTED, Array.Empty<byte>());

        uint reqId = (uint)Interlocked.Increment(ref _nextReqId);
        if (reqId == 0) reqId = (uint)Interlocked.Increment(ref _nextReqId);

        var tcs = new TaskCompletionSource<(int, byte[])>(TaskCreationOptions.RunContinuationsAsynchronously);
        _pendingRpcs[reqId] = tcs;

        byte[] pkt = new byte[HeaderSize + payload.Length];
        pkt[0] = op;
        BinaryPrimitives.WriteUInt32LittleEndian(pkt.AsSpan(1, 4), reqId);
        if (payload.Length > 0)
            Buffer.BlockCopy(payload, 0, pkt, HeaderSize, payload.Length);

        try
        {
            using var timeoutCts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            timeoutCts.CancelAfter(RpcTimeoutMs);

            bool sent = await _channel.SendRemoteDrivePacketAsync(pkt, timeoutCts.Token).ConfigureAwait(false);
            if (!sent)
            {
                _pendingRpcs.TryRemove(reqId, out _);
                return (WinFspNative.STATUS_DEVICE_NOT_CONNECTED, Array.Empty<byte>());
            }

            return await tcs.Task.WaitAsync(timeoutCts.Token).ConfigureAwait(false);
        }
        catch (OperationCanceledException)
        {
            _pendingRpcs.TryRemove(reqId, out _);
            return (ct.IsCancellationRequested
                ? WinFspNative.STATUS_DEVICE_NOT_CONNECTED
                : WinFspNative.STATUS_IO_TIMEOUT, Array.Empty<byte>());
        }
        catch
        {
            _pendingRpcs.TryRemove(reqId, out _);
            return (WinFspNative.STATUS_UNEXPECTED_IO_ERROR, Array.Empty<byte>());
        }
    }

    private void SendFireAndForgetRpc(byte op, byte[] payload)
    {
        if (_disposed || _sessionCts.IsCancellationRequested) return;
        byte[] pkt = new byte[HeaderSize + payload.Length];
        pkt[0] = op;
        if (payload.Length > 0)
            Buffer.BlockCopy(payload, 0, pkt, HeaderSize, payload.Length);
        _ = _channel.SendRemoteDrivePacketAsync(pkt, _sessionCts.Token);
    }

    // -------------------------------------------------------------------------
    // Helpers: Path normalization, Metadata decoding, Caching
    // -------------------------------------------------------------------------

    private static string NormalizePath(string? winPath)
    {
        if (string.IsNullOrEmpty(winPath)) return string.Empty;
        string s = winPath.Replace('\\', '/').Trim('/');
        while (s.Contains("//", StringComparison.Ordinal))
            s = s.Replace("//", "/", StringComparison.Ordinal);
        return s;
    }

    private static string ParentPath(string relPath)
    {
        if (string.IsNullOrEmpty(relPath)) return string.Empty;
        int idx = relPath.LastIndexOf('/');
        return idx <= 0 ? string.Empty : relPath[..idx];
    }

    private static string CombineRel(string parent, string name) =>
        string.IsNullOrEmpty(parent) ? name : $"{parent}/{name}";

    private static ulong PathHash64(string path)
    {
        ulong h = 14695981039346656037UL;
        foreach (char c in path)
        {
            char lc = char.ToLowerInvariant(c);
            h ^= lc;
            h *= 1099511628211UL;
        }
        return h == 0 ? 1UL : h;
    }

    private static ulong ToFileTime(long unixMs)
    {
        if (unixMs <= 0) return (ulong)DateTimeOffset.UtcNow.ToFileTime();
        try
        {
            return (ulong)DateTimeOffset.FromUnixTimeMilliseconds(unixMs).ToFileTime();
        }
        catch
        {
            return (ulong)DateTimeOffset.UtcNow.ToFileTime();
        }
    }

    private WinFspNative.FspFileInfo BuildFileInfo(string relPath, RemoteMeta meta)
    {
        uint attrs = meta.IsDirectory ? FileAttributeDirectory : FileAttributeArchive;
        if (meta.ReadOnly || _readOnly) attrs |= FileAttributeReadOnly;
        ulong size = meta.IsDirectory ? 0UL : (ulong)Math.Max(0L, meta.Size);
        ulong alloc = (size + 4095UL) & ~4095UL;
        ulong mtime = ToFileTime(meta.MtimeMs);
        ulong ctime = meta.CtimeMs > 0 ? ToFileTime(meta.CtimeMs) : mtime;

        return new WinFspNative.FspFileInfo
        {
            FileAttributes = attrs,
            ReparseTag = 0,
            AllocationSize = alloc,
            FileSize = size,
            CreationTime = ctime,
            LastAccessTime = mtime,
            LastWriteTime = mtime,
            ChangeTime = mtime,
            IndexNumber = PathHash64(relPath),
            HardLinks = 0,
            EaSize = 0
        };
    }

    private static bool TryParseMeta(ReadOnlySpan<byte> buf, out RemoteMeta meta)
    {
        // Binary layout: [exists:1][isDir:1][readOnly:1][reserved:1][size:8][mtimeMs:8][ctimeMs:8] = 28 bytes
        if (buf.Length < 28)
        {
            meta = default;
            return false;
        }
        bool exists = buf[0] != 0;
        bool isDir = buf[1] != 0;
        bool readOnly = buf[2] != 0;
        long size = BinaryPrimitives.ReadInt64LittleEndian(buf.Slice(4, 8));
        long mtime = BinaryPrimitives.ReadInt64LittleEndian(buf.Slice(12, 8));
        long ctime = BinaryPrimitives.ReadInt64LittleEndian(buf.Slice(20, 8));
        meta = new RemoteMeta(exists, isDir, size, mtime, ctime, readOnly);
        return true;
    }

    private void InvalidatePath(string relPath)
    {
        _statCache.TryRemove(relPath, out _);
        _dirCache.TryRemove(relPath, out _);
        string parent = ParentPath(relPath);
        _dirCache.TryRemove(parent, out _);
        _statCache.TryRemove(parent, out _);
    }

    private (int Status, RemoteMeta Meta) StatPath(string relPath, bool bypassCache = false)
    {
        if (string.IsNullOrEmpty(relPath))
        {
            long nowMs = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
            return (WinFspNative.STATUS_SUCCESS, new RemoteMeta(true, true, 0, nowMs, nowMs, _readOnly));
        }

        long nowTick = Environment.TickCount64;
        if (!bypassCache && _statCache.TryGetValue(relPath, out var cached) && nowTick - cached.AtMs <= CacheTtlMs)
        {
            return cached.Meta.Exists
                ? (WinFspNative.STATUS_SUCCESS, cached.Meta)
                : (WinFspNative.STATUS_OBJECT_NAME_NOT_FOUND, default);
        }

        var (status, payload) = InvokeRpc(OpStat, Encoding.UTF8.GetBytes(relPath));
        if (status != WinFspNative.STATUS_SUCCESS)
        {
            if (status == WinFspNative.STATUS_OBJECT_NAME_NOT_FOUND)
            {
                _statCache[relPath] = new CachedStat(new RemoteMeta(false, false, 0, 0, 0, false), nowTick);
            }
            return (status, default);
        }

        if (!TryParseMeta(payload, out var meta) || !meta.Exists)
        {
            _statCache[relPath] = new CachedStat(new RemoteMeta(false, false, 0, 0, 0, false), nowTick);
            return (WinFspNative.STATUS_OBJECT_NAME_NOT_FOUND, default);
        }

        _statCache[relPath] = new CachedStat(meta, nowTick);
        return (WinFspNative.STATUS_SUCCESS, meta);
    }

    private (int Status, List<RemoteDirEntry>? Entries) ListDirectory(string relPath, bool bypassCache = false)
    {
        long nowTick = Environment.TickCount64;
        if (!bypassCache && _dirCache.TryGetValue(relPath, out var cached) && nowTick - cached.AtMs <= CacheTtlMs)
        {
            return (WinFspNative.STATUS_SUCCESS, cached.Entries);
        }

        var (status, payload) = InvokeRpc(OpListDir, Encoding.UTF8.GetBytes(relPath));
        if (status != WinFspNative.STATUS_SUCCESS)
            return (status, null);

        if (payload.Length < 4)
            return (WinFspNative.STATUS_UNEXPECTED_IO_ERROR, null);

        int count = (int)BinaryPrimitives.ReadUInt32LittleEndian(payload.AsSpan(0, 4));
        var list = new List<RemoteDirEntry>(Math.Clamp(count, 0, 4096));
        int off = 4;
        for (int i = 0; i < count && off + 28 <= payload.Length; i++)
        {
            bool isDir = payload[off] != 0;
            bool readOnly = payload[off + 1] != 0;
            long size = BinaryPrimitives.ReadInt64LittleEndian(payload.AsSpan(off + 2, 8));
            long mtime = BinaryPrimitives.ReadInt64LittleEndian(payload.AsSpan(off + 10, 8));
            long ctime = BinaryPrimitives.ReadInt64LittleEndian(payload.AsSpan(off + 18, 8));
            int nameLen = BinaryPrimitives.ReadUInt16LittleEndian(payload.AsSpan(off + 26, 2));
            off += 28;
            if (off + nameLen > payload.Length) break;
            string name = Encoding.UTF8.GetString(payload, off, nameLen);
            off += nameLen;

            var meta = new RemoteMeta(true, isDir, size, mtime, ctime, readOnly);
            list.Add(new RemoteDirEntry(name, meta));
            _statCache[CombineRel(relPath, name)] = new CachedStat(meta, nowTick);
        }

        list.Sort((a, b) => StringComparer.OrdinalIgnoreCase.Compare(a.Name, b.Name));
        _dirCache[relPath] = new CachedDir(list, nowTick);
        return (WinFspNative.STATUS_SUCCESS, list);
    }

    private int WriteSecurityDescriptor(IntPtr securityDescriptor, IntPtr pSecurityDescriptorSize)
    {
        if (pSecurityDescriptorSize == IntPtr.Zero) return WinFspNative.STATUS_SUCCESS;

        nuint required = (nuint)_permissiveSd.Length;
        nuint provided = unchecked((nuint)(nint)Marshal.ReadIntPtr(pSecurityDescriptorSize));
        Marshal.WriteIntPtr(pSecurityDescriptorSize, (IntPtr)(nint)required);

        if (securityDescriptor == IntPtr.Zero || required == 0)
            return WinFspNative.STATUS_SUCCESS;

        if (provided < required)
            return WinFspNative.STATUS_BUFFER_TOO_SMALL;

        Marshal.Copy(_permissiveSd, 0, securityDescriptor, _permissiveSd.Length);
        return WinFspNative.STATUS_SUCCESS;
    }

    // -------------------------------------------------------------------------
    // WinFsp Filesystem Callbacks
    // -------------------------------------------------------------------------

    private int OnGetVolumeInfo(IntPtr fileSystem, out WinFspNative.FspVolumeInfo volumeInfo)
    {
        long nowTick = Environment.TickCount64;
        if (nowTick - _volumeInfoFetchedAtMs > 5000)
        {
            var (status, payload) = InvokeRpc(OpVolumeInfo, Array.Empty<byte>());
            if (status == WinFspNative.STATUS_SUCCESS && payload.Length >= 16)
            {
                ulong t = BinaryPrimitives.ReadUInt64LittleEndian(payload.AsSpan(0, 8));
                ulong f = BinaryPrimitives.ReadUInt64LittleEndian(payload.AsSpan(8, 8));
                if (t > 0)
                {
                    _cachedTotalBytes = t;
                    _cachedFreeBytes = f;
                }
            }
            _volumeInfoFetchedAtMs = nowTick;
        }

        volumeInfo = new WinFspNative.FspVolumeInfo
        {
            TotalSize = _cachedTotalBytes,
            FreeSize = _cachedFreeBytes
        };
        volumeInfo.SetVolumeLabel(_volumeLabel);
        return WinFspNative.STATUS_SUCCESS;
    }

    private int OnGetSecurityByName(
        IntPtr fileSystem,
        string fileName,
        IntPtr pFileAttributes,
        IntPtr securityDescriptor,
        IntPtr pSecurityDescriptorSize)
    {
        string rel = NormalizePath(fileName);
        var (status, meta) = StatPath(rel);
        if (status != WinFspNative.STATUS_SUCCESS) return status;

        if (pFileAttributes != IntPtr.Zero)
        {
            uint attrs = meta.IsDirectory ? FileAttributeDirectory : FileAttributeArchive;
            if (meta.ReadOnly || _readOnly) attrs |= FileAttributeReadOnly;
            Marshal.WriteInt32(pFileAttributes, unchecked((int)attrs));
        }

        return WriteSecurityDescriptor(securityDescriptor, pSecurityDescriptorSize);
    }

    private int OnCreate(
        IntPtr fileSystem,
        string fileName,
        uint createOptions,
        uint grantedAccess,
        uint fileAttributes,
        IntPtr securityDescriptor,
        ulong allocationSize,
        out IntPtr pFileContext,
        out WinFspNative.FspFileInfo fileInfo)
    {
        pFileContext = IntPtr.Zero;
        fileInfo = default;
        if (_readOnly) return WinFspNative.STATUS_MEDIA_WRITE_PROTECTED;

        string rel = NormalizePath(fileName);
        if (string.IsNullOrEmpty(rel)) return WinFspNative.STATUS_OBJECT_NAME_COLLISION;

        bool isDir = (createOptions & WinFspNative.FILE_DIRECTORY_FILE) != 0;
        byte[] pathBytes = Encoding.UTF8.GetBytes(rel);
        byte[] req = new byte[2 + pathBytes.Length];
        req[0] = isDir ? (byte)1 : (byte)0;
        req[1] = 0; // overwrite = false
        Buffer.BlockCopy(pathBytes, 0, req, 2, pathBytes.Length);

        var (status, payload) = InvokeRpc(OpCreate, req);
        if (status != WinFspNative.STATUS_SUCCESS) return status;

        InvalidatePath(rel);
        RemoteMeta meta;
        if (!TryParseMeta(payload, out meta))
        {
            long nowMs = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
            meta = new RemoteMeta(true, isDir, 0, nowMs, nowMs, false);
        }
        _statCache[rel] = new CachedStat(meta, Environment.TickCount64);

        long id = Interlocked.Increment(ref _nextHandleId);
        _handles[id] = new OpenHandle { Path = rel, IsDirectory = isDir, Meta = meta, Written = !isDir };
        pFileContext = (IntPtr)id;
        fileInfo = BuildFileInfo(rel, meta);
        return WinFspNative.STATUS_SUCCESS;
    }

    private int OnOpen(
        IntPtr fileSystem,
        string fileName,
        uint createOptions,
        uint grantedAccess,
        out IntPtr pFileContext,
        out WinFspNative.FspFileInfo fileInfo)
    {
        pFileContext = IntPtr.Zero;
        fileInfo = default;

        string rel = NormalizePath(fileName);
        var (status, meta) = StatPath(rel);
        if (status != WinFspNative.STATUS_SUCCESS) return status;

        if ((createOptions & WinFspNative.FILE_DIRECTORY_FILE) != 0 && !meta.IsDirectory)
            return WinFspNative.STATUS_NOT_A_DIRECTORY;
        if ((createOptions & WinFspNative.FILE_NON_DIRECTORY_FILE) != 0 && meta.IsDirectory)
            return WinFspNative.STATUS_FILE_IS_A_DIRECTORY;

        long id = Interlocked.Increment(ref _nextHandleId);
        _handles[id] = new OpenHandle { Path = rel, IsDirectory = meta.IsDirectory, Meta = meta };
        pFileContext = (IntPtr)id;
        fileInfo = BuildFileInfo(rel, meta);
        return WinFspNative.STATUS_SUCCESS;
    }

    private void ClearReadBlocks(OpenHandle handle)
    {
        lock (handle.IoLock)
        {
            handle.ReadBlocks.Clear();
            handle.NextExpectedReadOffset = -1;
        }
    }

    private Task<(int Status, byte[] Data)> GetOrStartReadBlockLocked(OpenHandle handle, long blockIdx, byte[] pathBytes)
    {
        if (handle.ReadBlocks.TryGetValue(blockIdx, out var existing))
            return existing;

        ulong blockOffset = (ulong)blockIdx * (ulong)MaxIoChunkBytes;
        byte[] req = new byte[12 + pathBytes.Length];
        BinaryPrimitives.WriteInt64LittleEndian(req.AsSpan(0, 8), (long)blockOffset);
        BinaryPrimitives.WriteUInt32LittleEndian(req.AsSpan(8, 4), (uint)MaxIoChunkBytes);
        Buffer.BlockCopy(pathBytes, 0, req, 12, pathBytes.Length);

        var task = InvokeRpcAsync(OpRead, req);
        handle.ReadBlocks[blockIdx] = task;
        return task;
    }

    private Task<int>? EnqueueStagingWriteLocked(OpenHandle handle)
    {
        if (handle.WriteBuf == null || handle.WriteBufLen <= 0) return null;

        byte[] pathBytes = Encoding.UTF8.GetBytes(handle.Path);
        int dataLen = handle.WriteBufLen;
        ulong writeOffset = handle.WriteBufOffset;
        byte[] req = new byte[11 + pathBytes.Length + dataLen];
        BinaryPrimitives.WriteInt64LittleEndian(req.AsSpan(0, 8), (long)writeOffset);
        req[8] = 0x00;
        BinaryPrimitives.WriteUInt16LittleEndian(req.AsSpan(9, 2), (ushort)pathBytes.Length);
        Buffer.BlockCopy(pathBytes, 0, req, 11, pathBytes.Length);
        Buffer.BlockCopy(handle.WriteBuf, 0, req, 11 + pathBytes.Length, dataLen);

        handle.WriteBufLen = 0;
        handle.NextExpectedWriteOffset = writeOffset + (ulong)dataLen;

        Task<int> writeTask = SendWriteChunkAsync(handle, req);
        handle.InFlightWrites.Enqueue(writeTask);
        return handle.InFlightWrites.Count >= MaxInFlightWrites ? handle.InFlightWrites.Dequeue() : null;
    }

    private async Task<int> SendWriteChunkAsync(OpenHandle handle, byte[] req)
    {
        var (status, resp) = await InvokeRpcAsync(OpWrite, req).ConfigureAwait(false);
        if (status != WinFspNative.STATUS_SUCCESS)
        {
            lock (handle.IoLock)
            {
                if (handle.PendingWriteError == 0) handle.PendingWriteError = status;
            }
            return status;
        }

        if (resp.Length >= 20)
        {
            long newSize = BinaryPrimitives.ReadInt64LittleEndian(resp.AsSpan(4, 8));
            long mtime = BinaryPrimitives.ReadInt64LittleEndian(resp.AsSpan(12, 8));
            lock (handle.IoLock)
            {
                if (newSize > handle.Meta.Size || mtime > handle.Meta.MtimeMs)
                {
                    handle.Meta = handle.Meta with
                    {
                        Size = Math.Max(handle.Meta.Size, newSize),
                        MtimeMs = Math.Max(handle.Meta.MtimeMs, mtime)
                    };
                }
            }
        }
        return WinFspNative.STATUS_SUCCESS;
    }

    private int FlushPendingWrites(OpenHandle handle)
    {
        int firstError = WinFspNative.STATUS_SUCCESS;
        while (true)
        {
            Task<int>? nextTask = null;
            lock (handle.IoLock)
            {
                if (handle.WriteBufLen > 0)
                {
                    nextTask = EnqueueStagingWriteLocked(handle);
                }
                if (nextTask == null && handle.InFlightWrites.Count > 0)
                {
                    nextTask = handle.InFlightWrites.Dequeue();
                }
                if (nextTask == null)
                {
                    if (firstError == WinFspNative.STATUS_SUCCESS && handle.PendingWriteError != 0)
                    {
                        firstError = handle.PendingWriteError;
                    }
                    handle.PendingWriteError = 0;
                    break;
                }
            }

            int st = nextTask.GetAwaiter().GetResult();
            if (st != WinFspNative.STATUS_SUCCESS && firstError == WinFspNative.STATUS_SUCCESS)
            {
                firstError = st;
            }
        }

        if (handle.Written)
        {
            InvalidatePath(handle.Path);
            _statCache[handle.Path] = new CachedStat(handle.Meta, Environment.TickCount64);
        }
        return firstError;
    }

    private int OnOverwrite(
        IntPtr fileSystem,
        IntPtr fileContext,
        uint fileAttributes,
        bool replaceFileAttributes,
        ulong allocationSize,
        out WinFspNative.FspFileInfo fileInfo)
    {
        fileInfo = default;
        if (_readOnly) return WinFspNative.STATUS_MEDIA_WRITE_PROTECTED;
        if (!_handles.TryGetValue((long)fileContext, out var handle))
            return WinFspNative.STATUS_INVALID_PARAMETER;
        if (handle.IsDirectory) return WinFspNative.STATUS_FILE_IS_A_DIRECTORY;

        return SetFileSizeInternal(handle, 0, out fileInfo);
    }

    private void OnCleanup(IntPtr fileSystem, IntPtr fileContext, string? fileName, uint flags)
    {
        if (!_handles.TryGetValue((long)fileContext, out var handle)) return;

        ClearReadBlocks(handle);

        if ((flags & WinFspNative.FspCleanupDelete) != 0 && !_readOnly)
        {
            _ = FlushPendingWrites(handle);
            string targetPath = !string.IsNullOrEmpty(fileName) ? NormalizePath(fileName) : handle.Path;
            var (status, _) = InvokeRpc(OpDelete, Encoding.UTF8.GetBytes(targetPath));
            if (status == WinFspNative.STATUS_SUCCESS)
            {
                InvalidatePath(targetPath);
                _statCache[targetPath] = new CachedStat(new RemoteMeta(false, false, 0, 0, 0, false), Environment.TickCount64);
            }
            handle.Written = false;
        }
        else if (handle.Written)
        {
            _ = FlushPendingWrites(handle);
            handle.Written = false;
            SendFireAndForgetRpc(OpFlushClose, Encoding.UTF8.GetBytes(handle.Path));
        }
    }

    private void OnClose(IntPtr fileSystem, IntPtr fileContext)
    {
        if (_handles.TryRemove((long)fileContext, out var handle))
        {
            ClearReadBlocks(handle);
            if (handle.Written)
            {
                _ = FlushPendingWrites(handle);
                SendFireAndForgetRpc(OpFlushClose, Encoding.UTF8.GetBytes(handle.Path));
            }
        }
    }

    private int OnRead(
        IntPtr fileSystem,
        IntPtr fileContext,
        IntPtr buffer,
        ulong offset,
        uint length,
        out uint pBytesTransferred)
    {
        pBytesTransferred = 0;
        if (!_handles.TryGetValue((long)fileContext, out var handle))
            return WinFspNative.STATUS_INVALID_PARAMETER;
        if (handle.IsDirectory) return WinFspNative.STATUS_FILE_IS_A_DIRECTORY;
        if (length == 0) return WinFspNative.STATUS_SUCCESS;

        // Ensure any buffered writes on this handle are visible before reading.
        bool hasPendingWrites;
        lock (handle.IoLock)
        {
            hasPendingWrites = handle.WriteBufLen > 0 || handle.InFlightWrites.Count > 0;
        }
        if (hasPendingWrites)
        {
            int flushErr = FlushPendingWrites(handle);
            if (flushErr != WinFspNative.STATUS_SUCCESS) return flushErr;
            ClearReadBlocks(handle);
        }

        byte[] pathBytes = Encoding.UTF8.GetBytes(handle.Path);
        uint totalRead = 0;
        ulong curOffset = offset;
        bool isSequential;
        lock (handle.IoLock)
        {
            isSequential = handle.NextExpectedReadOffset == (long)offset || offset == 0 || handle.ReadBlocks.Count > 1;
        }

        while (totalRead < length)
        {
            long blockIdx = (long)(curOffset / (ulong)MaxIoChunkBytes);
            int inBlockOff = (int)(curOffset % (ulong)MaxIoChunkBytes);
            int want = (int)Math.Min((ulong)(MaxIoChunkBytes - inBlockOff), (ulong)(length - totalRead));

            Task<(int Status, byte[] Data)> blockTask;
            lock (handle.IoLock)
            {
                blockTask = GetOrStartReadBlockLocked(handle, blockIdx, pathBytes);

                // Prefetch next 256KB blocks in parallel when reading sequentially.
                if (isSequential)
                {
                    long knownSize = handle.Meta.Size;
                    for (int ahead = 1; ahead <= ReadAheadBlocks; ahead++)
                    {
                        long nextIdx = blockIdx + ahead;
                        if (knownSize <= 0 || nextIdx * MaxIoChunkBytes < knownSize)
                        {
                            _ = GetOrStartReadBlockLocked(handle, nextIdx, pathBytes);
                        }
                    }
                }

                // Evict blocks behind current block to bound memory per open handle.
                if (handle.ReadBlocks.Count > ReadAheadBlocks + 2)
                {
                    List<long>? toEvict = null;
                    foreach (long k in handle.ReadBlocks.Keys)
                    {
                        if (k < blockIdx)
                        {
                            toEvict ??= new List<long>();
                            toEvict.Add(k);
                        }
                    }
                    if (toEvict != null)
                    {
                        foreach (long k in toEvict) handle.ReadBlocks.Remove(k);
                    }
                }
            }

            var (status, data) = blockTask.GetAwaiter().GetResult();
            if (status == WinFspNative.STATUS_END_OF_FILE)
            {
                if (totalRead == 0) return WinFspNative.STATUS_END_OF_FILE;
                break;
            }
            if (status != WinFspNative.STATUS_SUCCESS)
            {
                lock (handle.IoLock) handle.ReadBlocks.Remove(blockIdx);
                if (totalRead > 0) break;
                return status;
            }
            if (inBlockOff >= data.Length)
            {
                if (totalRead == 0) return WinFspNative.STATUS_END_OF_FILE;
                break;
            }

            int copyLen = Math.Min(want, data.Length - inBlockOff);
            Marshal.Copy(data, inBlockOff, IntPtr.Add(buffer, (int)totalRead), copyLen);
            totalRead += (uint)copyLen;
            curOffset += (ulong)copyLen;

            if (data.Length < MaxIoChunkBytes) break;
        }

        lock (handle.IoLock)
        {
            handle.NextExpectedReadOffset = (long)(offset + totalRead);
        }

        pBytesTransferred = totalRead;
        return totalRead == 0 ? WinFspNative.STATUS_END_OF_FILE : WinFspNative.STATUS_SUCCESS;
    }

    private int OnWrite(
        IntPtr fileSystem,
        IntPtr fileContext,
        IntPtr buffer,
        ulong offset,
        uint length,
        bool writeToEndOfFile,
        bool constrainedIo,
        out uint pBytesTransferred,
        out WinFspNative.FspFileInfo fileInfo)
    {
        pBytesTransferred = 0;
        fileInfo = default;
        if (_readOnly) return WinFspNative.STATUS_MEDIA_WRITE_PROTECTED;
        if (!_handles.TryGetValue((long)fileContext, out var handle))
            return WinFspNative.STATUS_INVALID_PARAMETER;
        if (handle.IsDirectory) return WinFspNative.STATUS_FILE_IS_A_DIRECTORY;

        ClearReadBlocks(handle);

        uint effectiveLen = length;
        if (constrainedIo)
        {
            ulong curSize = (ulong)Math.Max(0L, handle.Meta.Size);
            if (offset >= curSize)
            {
                fileInfo = BuildFileInfo(handle.Path, handle.Meta);
                return WinFspNative.STATUS_SUCCESS;
            }
            effectiveLen = (uint)Math.Min((ulong)length, curSize - offset);
        }

        if (effectiveLen == 0)
        {
            fileInfo = BuildFileInfo(handle.Path, handle.Meta);
            return WinFspNative.STATUS_SUCCESS;
        }

        // Append-mode writes flush buffered writes first and run synchronously.
        if (writeToEndOfFile)
        {
            int flushErr = FlushPendingWrites(handle);
            if (flushErr != WinFspNative.STATUS_SUCCESS) return flushErr;

            byte[] pathBytes = Encoding.UTF8.GetBytes(handle.Path);
            uint totalWritten = 0;
            ulong curOffset = offset;
            bool appendNext = true;

            while (totalWritten < effectiveLen)
            {
                int chunkLen = (int)Math.Min((uint)MaxIoChunkBytes, effectiveLen - totalWritten);
                byte[] req = new byte[11 + pathBytes.Length + chunkLen];
                BinaryPrimitives.WriteInt64LittleEndian(req.AsSpan(0, 8), (long)curOffset);
                req[8] = appendNext ? (byte)0x02 : (byte)0x00;
                BinaryPrimitives.WriteUInt16LittleEndian(req.AsSpan(9, 2), (ushort)pathBytes.Length);
                Buffer.BlockCopy(pathBytes, 0, req, 11, pathBytes.Length);
                Marshal.Copy(IntPtr.Add(buffer, (int)totalWritten), req, 11 + pathBytes.Length, chunkLen);

                var (status, resp) = InvokeRpc(OpWrite, req);
                if (status != WinFspNative.STATUS_SUCCESS)
                {
                    if (totalWritten > 0) break;
                    return status;
                }

                uint written = (uint)chunkLen;
                long newSize = Math.Max(handle.Meta.Size, (long)curOffset + chunkLen);
                long mtime = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
                if (resp.Length >= 20)
                {
                    written = BinaryPrimitives.ReadUInt32LittleEndian(resp.AsSpan(0, 4));
                    newSize = BinaryPrimitives.ReadInt64LittleEndian(resp.AsSpan(4, 8));
                    mtime = BinaryPrimitives.ReadInt64LittleEndian(resp.AsSpan(12, 8));
                }

                totalWritten += written;
                curOffset = appendNext ? (ulong)Math.Max(0L, newSize) : curOffset + written;
                appendNext = false;

                handle.Meta = handle.Meta with { Size = newSize, MtimeMs = mtime };
                handle.Written = true;

                if (written < (uint)chunkLen) break;
            }

            InvalidatePath(handle.Path);
            _statCache[handle.Path] = new CachedStat(handle.Meta, Environment.TickCount64);
            pBytesTransferred = totalWritten;
            fileInfo = BuildFileInfo(handle.Path, handle.Meta);
            return WinFspNative.STATUS_SUCCESS;
        }

        // Explicit-offset writes: coalesce into 256KB blocks and pipeline up to MaxInFlightWrites RPCs.
        uint copied = 0;
        ulong writeOff = offset;
        while (copied < effectiveLen)
        {
            Task<int>? waitTask = null;
            int priorErr = WinFspNative.STATUS_SUCCESS;
            bool needSeekFlush = false;

            lock (handle.IoLock)
            {
                if (handle.PendingWriteError != 0)
                {
                    priorErr = handle.PendingWriteError;
                    handle.PendingWriteError = 0;
                }
                else if ((handle.WriteBufLen > 0 && writeOff != handle.WriteBufOffset + (ulong)handle.WriteBufLen) ||
                         (handle.WriteBufLen == 0 && handle.InFlightWrites.Count > 0 && writeOff != handle.NextExpectedWriteOffset))
                {
                    needSeekFlush = true;
                }
                else
                {
                    handle.WriteBuf ??= new byte[MaxIoChunkBytes];
                    if (handle.WriteBufLen == 0)
                    {
                        handle.WriteBufOffset = writeOff;
                    }

                    int take = (int)Math.Min((uint)(MaxIoChunkBytes - handle.WriteBufLen), effectiveLen - copied);
                    Marshal.Copy(IntPtr.Add(buffer, (int)copied), handle.WriteBuf, handle.WriteBufLen, take);
                    handle.WriteBufLen += take;
                    copied += (uint)take;
                    writeOff += (ulong)take;

                    if (handle.WriteBufLen >= MaxIoChunkBytes)
                    {
                        waitTask = EnqueueStagingWriteLocked(handle);
                    }
                }
            }

            if (priorErr != WinFspNative.STATUS_SUCCESS) return priorErr;
            if (needSeekFlush)
            {
                int st = FlushPendingWrites(handle);
                if (st != WinFspNative.STATUS_SUCCESS) return st;
                continue;
            }
            if (waitTask != null)
            {
                int st = waitTask.GetAwaiter().GetResult();
                if (st != WinFspNative.STATUS_SUCCESS) return st;
            }
        }

        long nowMs = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
        long endPos = (long)(offset + effectiveLen);
        lock (handle.IoLock)
        {
            handle.Meta = handle.Meta with
            {
                Size = Math.Max(handle.Meta.Size, endPos),
                MtimeMs = nowMs
            };
        }
        handle.Written = true;
        _statCache[handle.Path] = new CachedStat(handle.Meta, Environment.TickCount64);
        pBytesTransferred = effectiveLen;
        fileInfo = BuildFileInfo(handle.Path, handle.Meta);
        return WinFspNative.STATUS_SUCCESS;
    }

    private int OnFlush(IntPtr fileSystem, IntPtr fileContext, out WinFspNative.FspFileInfo fileInfo)
    {
        fileInfo = default;
        if (fileContext == IntPtr.Zero) return WinFspNative.STATUS_SUCCESS;
        if (!_handles.TryGetValue((long)fileContext, out var handle))
            return WinFspNative.STATUS_SUCCESS;

        int flushStatus = FlushPendingWrites(handle);
        if (handle.Written)
        {
            handle.Written = false;
            SendFireAndForgetRpc(OpFlushClose, Encoding.UTF8.GetBytes(handle.Path));
        }

        fileInfo = BuildFileInfo(handle.Path, handle.Meta);
        return flushStatus;
    }

    private int OnGetFileInfo(IntPtr fileSystem, IntPtr fileContext, out WinFspNative.FspFileInfo fileInfo)
    {
        fileInfo = default;
        if (!_handles.TryGetValue((long)fileContext, out var handle))
            return WinFspNative.STATUS_INVALID_PARAMETER;

        if (!handle.Written)
        {
            var (status, meta) = StatPath(handle.Path);
            if (status == WinFspNative.STATUS_SUCCESS) handle.Meta = meta;
        }

        fileInfo = BuildFileInfo(handle.Path, handle.Meta);
        return WinFspNative.STATUS_SUCCESS;
    }

    private int OnSetBasicInfo(
        IntPtr fileSystem,
        IntPtr fileContext,
        uint fileAttributes,
        ulong creationTime,
        ulong lastAccessTime,
        ulong lastWriteTime,
        ulong changeTime,
        out WinFspNative.FspFileInfo fileInfo)
    {
        fileInfo = default;
        if (!_handles.TryGetValue((long)fileContext, out var handle))
            return WinFspNative.STATUS_INVALID_PARAMETER;

        fileInfo = BuildFileInfo(handle.Path, handle.Meta);
        return WinFspNative.STATUS_SUCCESS;
    }

    private int OnSetFileSize(
        IntPtr fileSystem,
        IntPtr fileContext,
        ulong newSize,
        bool setAllocationSize,
        out WinFspNative.FspFileInfo fileInfo)
    {
        fileInfo = default;
        if (_readOnly) return WinFspNative.STATUS_MEDIA_WRITE_PROTECTED;
        if (!_handles.TryGetValue((long)fileContext, out var handle))
            return WinFspNative.STATUS_INVALID_PARAMETER;
        if (handle.IsDirectory) return WinFspNative.STATUS_FILE_IS_A_DIRECTORY;

        // Setting AllocationSize >= current FileSize is an optimization hint; SAF allocates on write.
        if (setAllocationSize && newSize >= (ulong)Math.Max(0L, handle.Meta.Size))
        {
            fileInfo = BuildFileInfo(handle.Path, handle.Meta);
            return WinFspNative.STATUS_SUCCESS;
        }

        return SetFileSizeInternal(handle, newSize, out fileInfo);
    }

    private int SetFileSizeInternal(OpenHandle handle, ulong newSize, out WinFspNative.FspFileInfo fileInfo)
    {
        fileInfo = default;
        ClearReadBlocks(handle);
        int flushErr = FlushPendingWrites(handle);
        if (flushErr != WinFspNative.STATUS_SUCCESS) return flushErr;

        byte[] pathBytes = Encoding.UTF8.GetBytes(handle.Path);
        byte[] req = new byte[8 + pathBytes.Length];
        BinaryPrimitives.WriteInt64LittleEndian(req.AsSpan(0, 8), (long)newSize);
        Buffer.BlockCopy(pathBytes, 0, req, 8, pathBytes.Length);

        var (status, payload) = InvokeRpc(OpSetSize, req);
        if (status != WinFspNative.STATUS_SUCCESS) return status;

        InvalidatePath(handle.Path);
        if (TryParseMeta(payload, out var meta) && meta.Exists)
        {
            handle.Meta = meta;
        }
        else
        {
            handle.Meta = handle.Meta with
            {
                Size = (long)newSize,
                MtimeMs = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds()
            };
        }
        handle.Written = true;
        _statCache[handle.Path] = new CachedStat(handle.Meta, Environment.TickCount64);
        fileInfo = BuildFileInfo(handle.Path, handle.Meta);
        return WinFspNative.STATUS_SUCCESS;
    }

    private int OnCanDelete(IntPtr fileSystem, IntPtr fileContext, string fileName)
    {
        if (_readOnly) return WinFspNative.STATUS_MEDIA_WRITE_PROTECTED;
        string rel = NormalizePath(fileName);
        if (string.IsNullOrEmpty(rel)) return WinFspNative.STATUS_ACCESS_DENIED;

        if (_handles.TryGetValue((long)fileContext, out var handle) && handle.IsDirectory)
        {
            var (status, entries) = ListDirectory(rel, bypassCache: true);
            if (status != WinFspNative.STATUS_SUCCESS) return status;
            if (entries != null && entries.Count > 0)
                return WinFspNative.STATUS_DIRECTORY_NOT_EMPTY;
        }
        return WinFspNative.STATUS_SUCCESS;
    }

    private int OnRename(
        IntPtr fileSystem,
        IntPtr fileContext,
        string fileName,
        string newFileName,
        bool replaceIfExists)
    {
        if (_readOnly) return WinFspNative.STATUS_MEDIA_WRITE_PROTECTED;
        string oldRel = NormalizePath(fileName);
        string newRel = NormalizePath(newFileName);
        if (string.IsNullOrEmpty(oldRel) || string.IsNullOrEmpty(newRel))
            return WinFspNative.STATUS_OBJECT_NAME_INVALID;
        if (string.Equals(oldRel, newRel, StringComparison.Ordinal))
            return WinFspNative.STATUS_SUCCESS;

        if (_handles.TryGetValue((long)fileContext, out var existingHandle))
        {
            ClearReadBlocks(existingHandle);
            _ = FlushPendingWrites(existingHandle);
        }

        byte[] oldBytes = Encoding.UTF8.GetBytes(oldRel);
        byte[] newBytes = Encoding.UTF8.GetBytes(newRel);
        byte[] req = new byte[5 + oldBytes.Length + newBytes.Length];
        req[0] = replaceIfExists ? (byte)1 : (byte)0;
        BinaryPrimitives.WriteUInt16LittleEndian(req.AsSpan(1, 2), (ushort)oldBytes.Length);
        Buffer.BlockCopy(oldBytes, 0, req, 3, oldBytes.Length);
        BinaryPrimitives.WriteUInt16LittleEndian(req.AsSpan(3 + oldBytes.Length, 2), (ushort)newBytes.Length);
        Buffer.BlockCopy(newBytes, 0, req, 5 + oldBytes.Length, newBytes.Length);

        var (status, _) = InvokeRpc(OpRename, req);
        if (status != WinFspNative.STATUS_SUCCESS) return status;

        InvalidatePath(oldRel);
        InvalidatePath(newRel);
        if (_handles.TryGetValue((long)fileContext, out var handle))
        {
            handle.Path = newRel;
        }
        return WinFspNative.STATUS_SUCCESS;
    }

    private int OnGetSecurity(
        IntPtr fileSystem,
        IntPtr fileContext,
        IntPtr securityDescriptor,
        IntPtr pSecurityDescriptorSize) =>
        WriteSecurityDescriptor(securityDescriptor, pSecurityDescriptorSize);

    private int OnSetSecurity(
        IntPtr fileSystem,
        IntPtr fileContext,
        uint securityInformation,
        IntPtr modificationDescriptor) =>
        _readOnly ? WinFspNative.STATUS_MEDIA_WRITE_PROTECTED : WinFspNative.STATUS_SUCCESS;

    private unsafe int OnReadDirectory(
        IntPtr fileSystem,
        IntPtr fileContext,
        string? pattern,
        string? marker,
        IntPtr buffer,
        uint length,
        out uint pBytesTransferred)
    {
        pBytesTransferred = 0;
        var api = _api;
        if (api == null || !_handles.TryGetValue((long)fileContext, out var handle))
            return WinFspNative.STATUS_INVALID_PARAMETER;
        if (!handle.IsDirectory) return WinFspNative.STATUS_NOT_A_DIRECTORY;

        var (status, entries) = ListDirectory(handle.Path, bypassCache: marker == null);
        if (status != WinFspNative.STATUS_SUCCESS || entries == null) return status;

        var all = new List<(string Name, WinFspNative.FspFileInfo Info)>(entries.Count + 2);
        if (!string.IsNullOrEmpty(handle.Path))
        {
            all.Add((".", BuildFileInfo(handle.Path, handle.Meta)));
            string parentRel = ParentPath(handle.Path);
            var (_, parentMeta) = StatPath(parentRel);
            all.Add(("..", BuildFileInfo(parentRel, parentMeta.Exists ? parentMeta : handle.Meta)));
        }
        foreach (var e in entries)
        {
            all.Add((e.Name, BuildFileInfo(CombineRel(handle.Path, e.Name), e.Meta)));
        }

        int startIndex = 0;
        if (!string.IsNullOrEmpty(marker))
        {
            startIndex = all.Count;
            for (int i = 0; i < all.Count; i++)
            {
                if (string.Equals(all[i].Name, marker, StringComparison.OrdinalIgnoreCase))
                {
                    startIndex = i + 1;
                    break;
                }
            }
        }

        int headerSize = Marshal.SizeOf<WinFspNative.FspDirInfoHeader>();
        uint bytesTransferred = 0;
        bool reachedEnd = true;

        for (int i = startIndex; i < all.Count; i++)
        {
            var (name, info) = all[i];
            int nameBytes = name.Length * 2;
            int totalSize = headerSize + nameBytes;
            byte[] entryBuf = new byte[totalSize];

            fixed (byte* ptr = entryBuf)
            {
                var hdr = (WinFspNative.FspDirInfoHeader*)ptr;
                hdr->Size = (ushort)totalSize;
                hdr->FileInfo = info;
                for (int c = 0; c < name.Length; c++)
                {
                    ((ushort*)(ptr + headerSize))[c] = name[c];
                }

                if (!api.AddDirInfo((IntPtr)ptr, buffer, length, ref bytesTransferred))
                {
                    reachedEnd = false;
                    break;
                }
            }
        }

        if (reachedEnd)
        {
            api.AddDirInfo(IntPtr.Zero, buffer, length, ref bytesTransferred);
        }

        pBytesTransferred = bytesTransferred;
        return WinFspNative.STATUS_SUCCESS;
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        _channel.RemoteDrivePacketReceived = null;
        Unmount();
        _sessionCts.Dispose();
    }
}
