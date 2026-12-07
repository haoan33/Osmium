using System.Diagnostics;
using System.Net.Http;
using System.Runtime.InteropServices;
using Microsoft.Win32;

namespace Osmium.Core.Services;

/// <summary>
/// Dynamic runtime P/Invoke loader and ABI bindings for WinFsp (winfsp-x64.dll / winfsp-a64.dll).
/// Loads WinFsp from its installed directory without requiring compile-time SDK dependencies.
/// </summary>
public static class WinFspNative
{
    public const string LatestMsiUrl =
        "https://github.com/winfsp/winfsp/releases/download/v2.2/winfsp-2.2.26323.msi";

    public const string DiskDeviceName = "WinFsp.Disk";
    public const string NetDeviceName = "WinFsp.Net";

    // NTSTATUS codes used by WinFsp callbacks.
    public const int STATUS_SUCCESS = 0x00000000;
    public const int STATUS_END_OF_FILE = unchecked((int)0xC0000011);
    public const int STATUS_INVALID_PARAMETER = unchecked((int)0xC000000D);
    public const int STATUS_NO_SUCH_FILE = unchecked((int)0xC000000F);
    public const int STATUS_ACCESS_DENIED = unchecked((int)0xC0000022);
    public const int STATUS_BUFFER_TOO_SMALL = unchecked((int)0xC0000023);
    public const int STATUS_OBJECT_NAME_INVALID = unchecked((int)0xC0000033);
    public const int STATUS_OBJECT_NAME_NOT_FOUND = unchecked((int)0xC0000034);
    public const int STATUS_OBJECT_NAME_COLLISION = unchecked((int)0xC0000035);
    public const int STATUS_OBJECT_PATH_NOT_FOUND = unchecked((int)0xC000003A);
    public const int STATUS_DISK_FULL = unchecked((int)0xC000007F);
    public const int STATUS_NOT_A_DIRECTORY = unchecked((int)0xC0000103);
    public const int STATUS_FILE_IS_A_DIRECTORY = unchecked((int)0xC00000BA);
    public const int STATUS_DIRECTORY_NOT_EMPTY = unchecked((int)0xC0000101);
    public const int STATUS_MEDIA_WRITE_PROTECTED = unchecked((int)0xC00000A2);
    public const int STATUS_DEVICE_NOT_CONNECTED = unchecked((int)0xC000009D);
    public const int STATUS_IO_TIMEOUT = unchecked((int)0xC00000B5);
    public const int STATUS_UNEXPECTED_IO_ERROR = unchecked((int)0xC00000E9);
    public const int STATUS_NOT_IMPLEMENTED = unchecked((int)0xC0000002);

    // WinFsp Cleanup flags.
    public const uint FspCleanupDelete = 0x01;
    public const uint FspCleanupSetAllocationSize = 0x02;
    public const uint FspCleanupSetArchiveBit = 0x10;
    public const uint FspCleanupSetLastAccessTime = 0x20;
    public const uint FspCleanupSetLastWriteTime = 0x40;
    public const uint FspCleanupSetChangeTime = 0x80;

    // File create options.
    public const uint FILE_DIRECTORY_FILE = 0x00000001;
    public const uint FILE_NON_DIRECTORY_FILE = 0x00000040;

    // VolumeParams flags.
    public const uint FlagCaseSensitiveSearch = 0x00000001;
    public const uint FlagCasePreservedNames = 0x00000002;
    public const uint FlagUnicodeOnDisk = 0x00000004;
    public const uint FlagReadOnlyVolume = 0x00000200;
    public const uint FlagFlushAndPurgeOnCleanup = 0x00004000;
    public const uint FlagUmFileContextIsUserContext2 = 0x00010000;
    public const uint FlagSupportsPosixUnlinkRename = 0x20000000;

    public const uint AddFlagVolumeInfoTimeoutValid = 0x00000001;
    public const uint AddFlagDirInfoTimeoutValid = 0x00000002;
    public const uint AddFlagSecurityTimeoutValid = 0x00000004;

    private static readonly object LoadLock = new();
    private static IntPtr _moduleHandle;
    private static FspApi? _api;

    public static string ExpectedDllName => RuntimeInformation.ProcessArchitecture switch
    {
        Architecture.Arm64 => "winfsp-a64.dll",
        Architecture.X86 => "winfsp-x86.dll",
        _ => "winfsp-x64.dll"
    };

    public static bool IsWinFspInstalled(out string? dllPath)
    {
        dllPath = FindWinFspDllPath();
        return !string.IsNullOrEmpty(dllPath) && File.Exists(dllPath);
    }

    public static string? FindWinFspDllPath()
    {
        string dllName = ExpectedDllName;

        string[] regPaths =
        [
            @"HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\WinFsp",
            @"HKEY_LOCAL_MACHINE\SOFTWARE\WinFsp"
        ];
        foreach (string regPath in regPaths)
        {
            try
            {
                if (Registry.GetValue(regPath, "InstallDir", null) is string installDir &&
                    !string.IsNullOrWhiteSpace(installDir))
                {
                    string candidate = Path.Combine(installDir, "bin", dllName);
                    if (File.Exists(candidate)) return candidate;
                }
            }
            catch
            {
            }
        }

        string pf86 = Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86);
        if (!string.IsNullOrWhiteSpace(pf86))
        {
            string candidate = Path.Combine(pf86, "WinFsp", "bin", dllName);
            if (File.Exists(candidate)) return candidate;
        }

        string pf = Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles);
        if (!string.IsNullOrWhiteSpace(pf))
        {
            string candidate = Path.Combine(pf, "WinFsp", "bin", dllName);
            if (File.Exists(candidate)) return candidate;
        }

        return null;
    }

    internal static FspApi? TryLoadApi(out string? error)
    {
        lock (LoadLock)
        {
            if (_api != null)
            {
                error = null;
                return _api;
            }

            string? path = FindWinFspDllPath();
            if (string.IsNullOrEmpty(path))
            {
                error = "WINFSP_NOT_INSTALLED";
                return null;
            }

            try
            {
                _moduleHandle = NativeLibrary.Load(path);
                _api = new FspApi(_moduleHandle);
                error = null;
                return _api;
            }
            catch (Exception ex)
            {
                if (_moduleHandle != IntPtr.Zero)
                {
                    NativeLibrary.Free(_moduleHandle);
                    _moduleHandle = IntPtr.Zero;
                }
                error = $"Failed to load WinFsp ({path}): {ex.Message}";
                return null;
            }
        }
    }

    /// <summary>
    /// Downloads the official signed WinFsp MSI installer and runs it silently with UAC elevation.
    /// </summary>
    public static async Task<(bool Success, string Message)> InstallWinFspAsync(
        CancellationToken cancellationToken = default)
    {
        string tempMsi = Path.Combine(Path.GetTempPath(), $"osmium-winfsp-{Environment.ProcessId}.msi");
        try
        {
            using var http = new HttpClient { Timeout = TimeSpan.FromMinutes(3) };
            http.DefaultRequestHeaders.UserAgent.ParseAdd("Osmium-Host/1.5");
            using var resp = await http.GetAsync(LatestMsiUrl, HttpCompletionOption.ResponseHeadersRead, cancellationToken)
                .ConfigureAwait(false);
            resp.EnsureSuccessStatusCode();
            await using (var fs = File.Create(tempMsi))
            {
                await resp.Content.CopyToAsync(fs, cancellationToken).ConfigureAwait(false);
            }

            var psi = new ProcessStartInfo
            {
                FileName = "msiexec.exe",
                Arguments = $"/i \"{tempMsi}\" /qn /norestart",
                UseShellExecute = true,
                Verb = "runas"
            };
            using var proc = Process.Start(psi);
            if (proc == null)
                return (false, "无法启动 WinFsp 安装程序");

            await proc.WaitForExitAsync(cancellationToken).ConfigureAwait(false);
            if (proc.ExitCode is 0 or 3010)
            {
                if (IsWinFspInstalled(out _))
                {
                    return (true, proc.ExitCode == 3010
                        ? "WinFsp 已安装完成（建议稍后重启以生效）"
                        : "WinFsp 虚拟磁盘驱动安装成功");
                }
            }

            return (false, $"WinFsp 安装退出码: {proc.ExitCode}");
        }
        catch (System.ComponentModel.Win32Exception ex) when (ex.NativeErrorCode == 1223)
        {
            return (false, "已取消管理员授权");
        }
        catch (Exception ex)
        {
            return (false, $"安装失败: {ex.Message}");
        }
        finally
        {
            try
            {
                if (File.Exists(tempMsi)) File.Delete(tempMsi);
            }
            catch
            {
            }
        }
    }

    /// <summary>
    /// Builds a self-relative Windows security descriptor granting Everyone Full Control: D:(A;;FA;;;WD).
    /// </summary>
    public static byte[] CreatePermissiveSecurityDescriptor()
    {
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                "O:BAG:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;WD)",
                1,
                out IntPtr sdPtr,
                out uint sdLen) || sdPtr == IntPtr.Zero || sdLen == 0)
        {
            return Array.Empty<byte>();
        }

        try
        {
            byte[] result = new byte[sdLen];
            Marshal.Copy(sdPtr, result, 0, (int)sdLen);
            return result;
        }
        finally
        {
            LocalFree(sdPtr);
        }
    }

    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool ConvertStringSecurityDescriptorToSecurityDescriptorW(
        string stringSecurityDescriptor,
        uint stringSDRevision,
        out IntPtr securityDescriptor,
        out uint securityDescriptorSize);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr LocalFree(IntPtr hMem);

    // -------------------------------------------------------------------------
    // Exact WinFsp C ABI Structs (verified against inc/winfsp/fsctl.h)
    // -------------------------------------------------------------------------

    [StructLayout(LayoutKind.Sequential)]
    public unsafe struct FspVolumeParams
    {
        public ushort Version;
        public ushort SectorSize;
        public ushort SectorsPerAllocationUnit;
        public ushort MaxComponentLength;
        public ulong VolumeCreationTime;
        public uint VolumeSerialNumber;
        public uint TransactTimeout;
        public uint IrpTimeout;
        public uint IrpCapacity;
        public uint FileInfoTimeout;
        public uint Flags;
        public fixed ushort Prefix[192];
        public fixed ushort FileSystemName[16];
        public uint AdditionalFlags;
        public uint VolumeInfoTimeout;
        public uint DirInfoTimeout;
        public uint SecurityTimeout;
        public uint StreamInfoTimeout;
        public uint EaTimeout;
        public uint FsextControlCode;
        public uint Reserved32;
        public fixed ulong Reserved64[2];

        public void SetFileSystemName(string name)
        {
            int len = Math.Min(name.Length, 15);
            for (int i = 0; i < len; i++) FileSystemName[i] = name[i];
            FileSystemName[len] = 0;
        }
    }

    [StructLayout(LayoutKind.Sequential)]
    public unsafe struct FspVolumeInfo
    {
        public ulong TotalSize;
        public ulong FreeSize;
        public ushort VolumeLabelLength;
        public fixed ushort VolumeLabel[32];

        public void SetVolumeLabel(string label)
        {
            int len = Math.Min(label.Length, 32);
            for (int i = 0; i < len; i++) VolumeLabel[i] = label[i];
            VolumeLabelLength = (ushort)(len * 2);
        }
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct FspFileInfo
    {
        public uint FileAttributes;
        public uint ReparseTag;
        public ulong AllocationSize;
        public ulong FileSize;
        public ulong CreationTime;
        public ulong LastAccessTime;
        public ulong LastWriteTime;
        public ulong ChangeTime;
        public ulong IndexNumber;
        public uint HardLinks;
        public uint EaSize;
    }

    [StructLayout(LayoutKind.Sequential)]
    public unsafe struct FspDirInfoHeader
    {
        public ushort Size;
        public FspFileInfo FileInfo;
        public fixed byte Padding[24];
    }

    // Callback delegate types matching FSP_FILE_SYSTEM_INTERFACE (CDECL/STDCALL on x64 are unified).
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int GetVolumeInfoDelegate(IntPtr fileSystem, out FspVolumeInfo volumeInfo);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int GetSecurityByNameDelegate(
        IntPtr fileSystem,
        [MarshalAs(UnmanagedType.LPWStr)] string fileName,
        IntPtr pFileAttributes,
        IntPtr securityDescriptor,
        IntPtr pSecurityDescriptorSize);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int CreateDelegate(
        IntPtr fileSystem,
        [MarshalAs(UnmanagedType.LPWStr)] string fileName,
        uint createOptions,
        uint grantedAccess,
        uint fileAttributes,
        IntPtr securityDescriptor,
        ulong allocationSize,
        out IntPtr pFileContext,
        out FspFileInfo fileInfo);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int OpenDelegate(
        IntPtr fileSystem,
        [MarshalAs(UnmanagedType.LPWStr)] string fileName,
        uint createOptions,
        uint grantedAccess,
        out IntPtr pFileContext,
        out FspFileInfo fileInfo);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int OverwriteDelegate(
        IntPtr fileSystem,
        IntPtr fileContext,
        uint fileAttributes,
        [MarshalAs(UnmanagedType.U1)] bool replaceFileAttributes,
        ulong allocationSize,
        out FspFileInfo fileInfo);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate void CleanupDelegate(
        IntPtr fileSystem,
        IntPtr fileContext,
        [MarshalAs(UnmanagedType.LPWStr)] string? fileName,
        uint flags);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate void CloseDelegate(IntPtr fileSystem, IntPtr fileContext);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int ReadDelegate(
        IntPtr fileSystem,
        IntPtr fileContext,
        IntPtr buffer,
        ulong offset,
        uint length,
        out uint pBytesTransferred);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int WriteDelegate(
        IntPtr fileSystem,
        IntPtr fileContext,
        IntPtr buffer,
        ulong offset,
        uint length,
        [MarshalAs(UnmanagedType.U1)] bool writeToEndOfFile,
        [MarshalAs(UnmanagedType.U1)] bool constrainedIo,
        out uint pBytesTransferred,
        out FspFileInfo fileInfo);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int FlushDelegate(
        IntPtr fileSystem,
        IntPtr fileContext,
        out FspFileInfo fileInfo);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int GetFileInfoDelegate(
        IntPtr fileSystem,
        IntPtr fileContext,
        out FspFileInfo fileInfo);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int SetBasicInfoDelegate(
        IntPtr fileSystem,
        IntPtr fileContext,
        uint fileAttributes,
        ulong creationTime,
        ulong lastAccessTime,
        ulong lastWriteTime,
        ulong changeTime,
        out FspFileInfo fileInfo);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int SetFileSizeDelegate(
        IntPtr fileSystem,
        IntPtr fileContext,
        ulong newSize,
        [MarshalAs(UnmanagedType.U1)] bool setAllocationSize,
        out FspFileInfo fileInfo);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int CanDeleteDelegate(
        IntPtr fileSystem,
        IntPtr fileContext,
        [MarshalAs(UnmanagedType.LPWStr)] string fileName);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int RenameDelegate(
        IntPtr fileSystem,
        IntPtr fileContext,
        [MarshalAs(UnmanagedType.LPWStr)] string fileName,
        [MarshalAs(UnmanagedType.LPWStr)] string newFileName,
        [MarshalAs(UnmanagedType.U1)] bool replaceIfExists);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int GetSecurityDelegate(
        IntPtr fileSystem,
        IntPtr fileContext,
        IntPtr securityDescriptor,
        IntPtr pSecurityDescriptorSize);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int SetSecurityDelegate(
        IntPtr fileSystem,
        IntPtr fileContext,
        uint securityInformation,
        IntPtr modificationDescriptor);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    public delegate int ReadDirectoryDelegate(
        IntPtr fileSystem,
        IntPtr fileContext,
        [MarshalAs(UnmanagedType.LPWStr)] string? pattern,
        [MarshalAs(UnmanagedType.LPWStr)] string? marker,
        IntPtr buffer,
        uint length,
        out uint pBytesTransferred);

    [StructLayout(LayoutKind.Sequential)]
    public struct FspFileSystemInterface
    {
        public IntPtr GetVolumeInfo;
        public IntPtr SetVolumeLabel;
        public IntPtr GetSecurityByName;
        public IntPtr Create;
        public IntPtr Open;
        public IntPtr Overwrite;
        public IntPtr Cleanup;
        public IntPtr Close;
        public IntPtr Read;
        public IntPtr Write;
        public IntPtr Flush;
        public IntPtr GetFileInfo;
        public IntPtr SetBasicInfo;
        public IntPtr SetFileSize;
        public IntPtr CanDelete;
        public IntPtr Rename;
        public IntPtr GetSecurity;
        public IntPtr SetSecurity;
        public IntPtr ReadDirectory;
        public IntPtr ResolveReparsePoints;
        public IntPtr GetReparsePoint;
        public IntPtr SetReparsePoint;
        public IntPtr DeleteReparsePoint;
        public IntPtr GetStreamInfo;
        public IntPtr GetDirInfoByName;
        public IntPtr Control;
        public IntPtr SetDelete;
        public IntPtr CreateEx;
        public IntPtr OverwriteEx;
        public IntPtr GetEa;
        public IntPtr SetEa;
        public IntPtr Obsolete0;
        public IntPtr DispatcherStopped;
        public IntPtr Reserved00;
        public IntPtr Reserved01;
        public IntPtr Reserved02;
        public IntPtr Reserved03;
        public IntPtr Reserved04;
        public IntPtr Reserved05;
        public IntPtr Reserved06;
        public IntPtr Reserved07;
        public IntPtr Reserved08;
        public IntPtr Reserved09;
        public IntPtr Reserved10;
        public IntPtr Reserved11;
        public IntPtr Reserved12;
        public IntPtr Reserved13;
        public IntPtr Reserved14;
        public IntPtr Reserved15;
        public IntPtr Reserved16;
        public IntPtr Reserved17;
        public IntPtr Reserved18;
        public IntPtr Reserved19;
        public IntPtr Reserved20;
        public IntPtr Reserved21;
        public IntPtr Reserved22;
        public IntPtr Reserved23;
        public IntPtr Reserved24;
        public IntPtr Reserved25;
        public IntPtr Reserved26;
        public IntPtr Reserved27;
        public IntPtr Reserved28;
        public IntPtr Reserved29;
        public IntPtr Reserved30;
    }

    internal sealed class FspApi
    {
        [UnmanagedFunctionPointer(CallingConvention.StdCall)]
        public delegate int FspFileSystemCreateDelegate(
            [MarshalAs(UnmanagedType.LPWStr)] string devicePath,
            ref FspVolumeParams volumeParams,
            IntPtr iface,
            out IntPtr fileSystem);

        [UnmanagedFunctionPointer(CallingConvention.StdCall)]
        public delegate void FspFileSystemDeleteDelegate(IntPtr fileSystem);

        [UnmanagedFunctionPointer(CallingConvention.StdCall)]
        public delegate int FspFileSystemSetMountPointDelegate(
            IntPtr fileSystem,
            [MarshalAs(UnmanagedType.LPWStr)] string? mountPoint);

        [UnmanagedFunctionPointer(CallingConvention.StdCall)]
        public delegate void FspFileSystemRemoveMountPointDelegate(IntPtr fileSystem);

        [UnmanagedFunctionPointer(CallingConvention.StdCall)]
        public delegate int FspFileSystemStartDispatcherDelegate(IntPtr fileSystem, uint threadCount);

        [UnmanagedFunctionPointer(CallingConvention.StdCall)]
        public delegate void FspFileSystemStopDispatcherDelegate(IntPtr fileSystem);

        [UnmanagedFunctionPointer(CallingConvention.StdCall)]
        public delegate IntPtr FspFileSystemMountPointFDelegate(IntPtr fileSystem);

        [UnmanagedFunctionPointer(CallingConvention.StdCall)]
        [return: MarshalAs(UnmanagedType.U1)]
        public delegate bool FspFileSystemAddDirInfoDelegate(
            IntPtr dirInfo,
            IntPtr buffer,
            uint length,
            ref uint pBytesTransferred);

        [UnmanagedFunctionPointer(CallingConvention.StdCall)]
        public delegate void FspFileSystemSetOperationGuardStrategyDelegate(
            IntPtr fileSystem,
            int strategy);

        public FspFileSystemCreateDelegate Create { get; }
        public FspFileSystemDeleteDelegate Delete { get; }
        public FspFileSystemSetMountPointDelegate SetMountPoint { get; }
        public FspFileSystemRemoveMountPointDelegate RemoveMountPoint { get; }
        public FspFileSystemStartDispatcherDelegate StartDispatcher { get; }
        public FspFileSystemStopDispatcherDelegate StopDispatcher { get; }
        public FspFileSystemMountPointFDelegate MountPointF { get; }
        public FspFileSystemAddDirInfoDelegate AddDirInfo { get; }
        public FspFileSystemSetOperationGuardStrategyDelegate SetOperationGuardStrategy { get; }

        public FspApi(IntPtr module)
        {
            Create = Load<FspFileSystemCreateDelegate>(module, "FspFileSystemCreate");
            Delete = Load<FspFileSystemDeleteDelegate>(module, "FspFileSystemDelete");
            SetMountPoint = Load<FspFileSystemSetMountPointDelegate>(module, "FspFileSystemSetMountPoint");
            RemoveMountPoint = Load<FspFileSystemRemoveMountPointDelegate>(module, "FspFileSystemRemoveMountPoint");
            StartDispatcher = Load<FspFileSystemStartDispatcherDelegate>(module, "FspFileSystemStartDispatcher");
            StopDispatcher = Load<FspFileSystemStopDispatcherDelegate>(module, "FspFileSystemStopDispatcher");
            MountPointF = Load<FspFileSystemMountPointFDelegate>(module, "FspFileSystemMountPointF");
            AddDirInfo = Load<FspFileSystemAddDirInfoDelegate>(module, "FspFileSystemAddDirInfo");
            SetOperationGuardStrategy = Load<FspFileSystemSetOperationGuardStrategyDelegate>(
                module, "FspFileSystemSetOperationGuardStrategyF");
        }

        private static T Load<T>(IntPtr module, string name) where T : Delegate
        {
            IntPtr addr = NativeLibrary.GetExport(module, name);
            return Marshal.GetDelegateForFunctionPointer<T>(addr);
        }
    }
}
