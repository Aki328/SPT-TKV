using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;

namespace KingLauncher
{
    internal sealed class EmbeddedPayload : IDisposable
    {
        private const int MaxPayloadBytes = 128 * 1024 * 1024;
        private const int MaxFiles = 512;

        private readonly Dictionary<string, byte[]> _files =
            new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);

        public IEnumerable<string> Names { get { return _files.Keys; } }
        public int Count { get { return _files.Count; } }

        private EmbeddedPayload()
        {
        }

        public static EmbeddedPayload Load()
        {
            byte[] archive;
            using (Stream resource = Assembly.GetExecutingAssembly()
                       .GetManifestResourceStream("payload.bin"))
            {
                if (resource == null)
                    throw new InvalidDataException("EXE 中缺少内嵌 payload.bin 资源");
                using (MemoryStream copy = new MemoryStream())
                {
                    resource.CopyTo(copy);
                    archive = copy.ToArray();
                }
            }

            try
            {
                if (archive.Length < 16
                    || Encoding.ASCII.GetString(archive, 0, 4) != "KMP1")
                    throw new InvalidDataException("内嵌 payload 标识无效");

                int rawSize = BitConverter.ToInt32(archive, 8);
                int compressedSize = BitConverter.ToInt32(archive, 12);
                if (rawSize <= 0 || rawSize > MaxPayloadBytes
                    || compressedSize <= 0
                    || compressedSize > archive.Length - 16)
                    throw new InvalidDataException("内嵌 payload 长度无效");

                byte[] raw = new byte[rawSize];
                int read = 0;
                using (DeflateStream deflate = new DeflateStream(
                           new MemoryStream(archive, 16, compressedSize, false),
                           CompressionMode.Decompress))
                {
                    while (read < rawSize)
                    {
                        int got = deflate.Read(raw, read, rawSize - read);
                        if (got <= 0) break;
                        read += got;
                    }
                }
                if (read != rawSize)
                    throw new InvalidDataException("内嵌 payload 解压长度不匹配");

                EmbeddedPayload result = new EmbeddedPayload();
                using (BinaryReader reader = new BinaryReader(
                           new MemoryStream(raw, false), Encoding.UTF8))
                {
                    int count = reader.ReadInt32();
                    if (count <= 0 || count > MaxFiles)
                        throw new InvalidDataException("内嵌 payload 文件数量无效");
                    for (int i = 0; i < count; ++i)
                    {
                        int nameLength = reader.ReadUInt16();
                        if (nameLength <= 0 || nameLength > 512)
                            throw new InvalidDataException("内嵌 payload 名称无效");
                        string name = Encoding.UTF8.GetString(reader.ReadBytes(nameLength))
                            .Replace('\\', '/').TrimStart('/').ToLowerInvariant();
                        int length = reader.ReadInt32();
                        if (name.Length == 0 || length < 0 || length > MaxPayloadBytes)
                            throw new InvalidDataException("内嵌 payload 条目无效");
                        byte[] data = reader.ReadBytes(length);
                        if (data.Length != length)
                            throw new InvalidDataException("内嵌 payload 数据截断");
                        if (result._files.ContainsKey(name))
                            throw new InvalidDataException("内嵌 payload 条目重复: " + name);
                        result._files.Add(name, data);
                    }
                }
                Array.Clear(raw, 0, raw.Length);
                return result;
            }
            finally
            {
                Array.Clear(archive, 0, archive.Length);
            }
        }

        public byte[] GetBytes(string name)
        {
            byte[] data;
            if (!_files.TryGetValue(name, out data))
                throw new InvalidDataException("内嵌 payload 缺少 " + name);
            return data;
        }

        public bool Contains(string name)
        {
            return _files.ContainsKey(name);
        }

        public void Dispose()
        {
            foreach (byte[] data in _files.Values)
                if (data != null) Array.Clear(data, 0, data.Length);
            _files.Clear();
        }

        internal void ClearFile(string name)
        {
            byte[] data;
            if (_files.TryGetValue(name, out data) && data != null)
            {
                Array.Clear(data, 0, data.Length);
                _files[name] = new byte[0];
            }
        }
    }

    internal sealed class SharedPayloadSession : IDisposable
    {
        internal const string MappingName = @"Local\KingEftPayloadV1";
        private const int HeaderSize = 544;
        private const int EntrySize = 272;
        private const int MaxPathBytes = 260;
        private const int DeployRootBytes = 520;
        private const uint PageReadWrite = 0x04;
        private const uint FileMapReadWrite = 0x0002 | 0x0004;
        private const string MappingSddl =
            "D:(A;;0x4;;;WD)S:(ML;;NW;;;LW)";
        private const uint MemCommit = 0x1000;
        private const uint MemReserve = 0x2000;
        private const uint PageExecuteReadWrite = 0x40;

        private IntPtr _mapping;
        private IntPtr _view;
        private long _size;
        private int _count;

        public int Count { get { return _count; } }
        public long Size { get { return _size; } }

        private SharedPayloadSession(IntPtr mapping, IntPtr view, long size, int count)
        {
            _mapping = mapping;
            _view = view;
            _size = size;
            _count = count;
        }

        public static SharedPayloadSession Create(string deployRoot, EmbeddedPayload payload)
        {
            if (payload == null) throw new ArgumentNullException("payload");

            IntPtr existing = OpenFileMappingW(FileMapReadWrite, false, MappingName);
            if (existing != IntPtr.Zero)
            {
                CloseHandle(existing);
                throw new InvalidOperationException("已有另一个 King 会话占用内存载荷，请先关闭旧的启动器或 BsgLauncher");
            }

            List<KeyValuePair<string, byte[]>> files = new List<KeyValuePair<string, byte[]>>();
            foreach (string name in payload.Names)
            {
                if (name == null || name.Length == 0 || name.Length > 255) continue;
                files.Add(new KeyValuePair<string, byte[]>(name, payload.GetBytes(name)));
            }
            files.Sort(delegate(KeyValuePair<string, byte[]> a, KeyValuePair<string, byte[]> b)
            {
                return string.Compare(a.Key, b.Key, StringComparison.Ordinal);
            });

            int dataStart = HeaderSize + files.Count * EntrySize;
            dataStart = (dataStart + 15) & ~15;
            int total = dataStart;
            int[] offsets = new int[files.Count];
            for (int i = 0; i < files.Count; ++i)
            {
                offsets[i] = total;
                long next = (long)total + files[i].Value.Length;
                next = (next + 15L) & ~15L;
                if (next > 256L * 1024 * 1024)
                    throw new InvalidDataException("内存载荷超过大小上限");
                total = (int)next;
            }

            IntPtr securityDescriptor = IntPtr.Zero;
            IntPtr securityAttributes = IntPtr.Zero;
            IntPtr mapping = IntPtr.Zero;
            try
            {
                uint descriptorLength;
                if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(MappingSddl, 1,
                        out securityDescriptor, out descriptorLength))
                    throw new Win32Exception(Marshal.GetLastWin32Error(), "创建共享内存安全描述符失败");
                SECURITY_ATTRIBUTES attributes = new SECURITY_ATTRIBUTES
                {
                    nLength = Marshal.SizeOf(typeof(SECURITY_ATTRIBUTES)),
                    lpSecurityDescriptor = securityDescriptor,
                    bInheritHandle = false
                };
                securityAttributes = Marshal.AllocHGlobal(attributes.nLength);
                Marshal.StructureToPtr(attributes, securityAttributes, false);
                mapping = CreateFileMappingW(new IntPtr(-1), securityAttributes, PageReadWrite,
                    0, (uint)total, MappingName);
            }
            finally
            {
                if (securityAttributes != IntPtr.Zero) Marshal.FreeHGlobal(securityAttributes);
                if (securityDescriptor != IntPtr.Zero) LocalFree(securityDescriptor);
            }
            if (mapping == IntPtr.Zero)
                throw new Win32Exception(Marshal.GetLastWin32Error(), "创建内存载荷区失败");
            IntPtr view = IntPtr.Zero;
            try
            {
                if (Marshal.GetLastWin32Error() == 183)
                    throw new InvalidOperationException("内存载荷区已存在");
                view = MapViewOfFile(mapping, FileMapReadWrite, 0, 0, (UIntPtr)(uint)total);
                if (view == IntPtr.Zero)
                    throw new Win32Exception(Marshal.GetLastWin32Error(), "映射内存载荷区失败");

                byte[] header = new byte[HeaderSize];
                Encoding.ASCII.GetBytes("KINGEFTP").CopyTo(header, 0);
                WriteU32(header, 8, 1);
                WriteU32(header, 12, (uint)files.Count);
                WriteU32(header, 16, HeaderSize);
                WriteU32(header, 20, (uint)dataStart);
                byte[] rootBytes = Encoding.Unicode.GetBytes(deployRoot ?? string.Empty);
                Array.Copy(rootBytes, 0, header, 24,
                    Math.Min(rootBytes.Length, DeployRootBytes));
                Marshal.Copy(header, 0, view, header.Length);

                for (int i = 0; i < files.Count; ++i)
                {
                    byte[] entry = new byte[EntrySize];
                    byte[] nameBytes = Encoding.UTF8.GetBytes(files[i].Key);
                    Array.Copy(nameBytes, 0, entry, 0,
                        Math.Min(nameBytes.Length, MaxPathBytes - 1));
                    WriteU32(entry, 260, (uint)offsets[i]);
                    WriteU32(entry, 264, (uint)files[i].Value.Length);
                    Marshal.Copy(entry, 0, IntPtr.Add(view, HeaderSize + i * EntrySize),
                        entry.Length);
                    if (files[i].Value.Length > 0)
                        Marshal.Copy(files[i].Value, 0, IntPtr.Add(view, offsets[i]),
                            files[i].Value.Length);
                }
                return new SharedPayloadSession(mapping, view, total, files.Count);
            }
            catch
            {
                if (view != IntPtr.Zero) UnmapViewOfFile(view);
                if (mapping != IntPtr.Zero) CloseHandle(mapping);
                throw;
            }
        }

        public bool SelfCheck(EmbeddedPayload payload)
        {
            if (_view == IntPtr.Zero || payload == null) return false;
            IntPtr readHandle = OpenFileMappingW(0x0004, false, MappingName);
            if (readHandle == IntPtr.Zero) return false;
            CloseHandle(readHandle);
            byte[] magic = new byte[8];
            Marshal.Copy(_view, magic, 0, magic.Length);
            if (Encoding.ASCII.GetString(magic) != "KINGEFTP") return false;
            if (Marshal.ReadInt32(_view, 12) != _count) return false;
            if (Marshal.ReadInt32(_view, 8) != 1) return false;
            byte[] bytes = payload.GetBytes("TarkovAddons.srdi.bin");
            if (bytes.Length < 1024 * 1024) return false;
            byte[] stage1 = payload.GetBytes("TarkovLauncherBypass.srdi.bin");
            if (stage1.Length < 64 * 1024) return false;
            return true;
        }

        public void Dispose()
        {
            if (_view != IntPtr.Zero)
            {
                UnmapViewOfFile(_view);
                _view = IntPtr.Zero;
            }
            if (_mapping != IntPtr.Zero)
            {
                CloseHandle(_mapping);
                _mapping = IntPtr.Zero;
            }
        }

        private static void WriteU32(byte[] buffer, int offset, uint value)
        {
            buffer[offset] = (byte)value;
            buffer[offset + 1] = (byte)(value >> 8);
            buffer[offset + 2] = (byte)(value >> 16);
            buffer[offset + 3] = (byte)(value >> 24);
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct SECURITY_ATTRIBUTES
        {
            public int nLength;
            public IntPtr lpSecurityDescriptor;
            [MarshalAs(UnmanagedType.Bool)]
            public bool bInheritHandle;
        }

        [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode,
            ExactSpelling = true)]
        private static extern bool ConvertStringSecurityDescriptorToSecurityDescriptorW(
            string StringSecurityDescriptor, uint StringSDRevision,
            out IntPtr SecurityDescriptor, out uint SecurityDescriptorSize);

        [DllImport("kernel32.dll", SetLastError = true, ExactSpelling = true)]
        private static extern IntPtr LocalFree(IntPtr hMem);

        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode,
            ExactSpelling = true)]
        private static extern IntPtr CreateFileMappingW(IntPtr hFile, IntPtr lpAttributes,
            uint flProtect, uint dwMaximumSizeHigh, uint dwMaximumSizeLow, string lpName);

        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode,
            ExactSpelling = true)]
        private static extern IntPtr OpenFileMappingW(uint dwDesiredAccess, bool bInheritHandle,
            string lpName);

        [DllImport("kernel32.dll", SetLastError = true, ExactSpelling = true)]
        private static extern IntPtr MapViewOfFile(IntPtr hFileMappingObject,
            uint dwDesiredAccess, uint dwFileOffsetHigh, uint dwFileOffsetLow,
            UIntPtr dwNumberOfBytesToMap);

        [DllImport("kernel32.dll", SetLastError = true, ExactSpelling = true)]
        private static extern bool UnmapViewOfFile(IntPtr lpBaseAddress);

        [DllImport("kernel32.dll", SetLastError = true, ExactSpelling = true)]
        private static extern bool CloseHandle(IntPtr hObject);
    }

    internal static class ProcessInjector
    {
        private const uint ProcessCreateThread = 0x0002;
        private const uint ProcessVmOperation = 0x0008;
        private const uint ProcessVmRead = 0x0010;
        private const uint ProcessVmWrite = 0x0020;
        private const uint ProcessQueryInformation = 0x0400;
        private const uint MemCommit = 0x1000;
        private const uint MemReserve = 0x2000;
        private const uint PageExecuteReadWrite = 0x40;

        public static bool InjectShellcode(Process process, byte[] shellcode, out string error)
        {
            error = null;
            if (process == null) { error = "目标进程不存在"; return false; }
            if (shellcode == null || shellcode.Length < 1024)
            {
                error = "注入代码为空";
                return false;
            }

            IntPtr remote = IntPtr.Zero;
            IntPtr thread = IntPtr.Zero;
            IntPtr target = IntPtr.Zero;
            try
            {
                target = OpenProcess(ProcessCreateThread | ProcessVmOperation | ProcessVmRead
                    | ProcessVmWrite | ProcessQueryInformation, false, process.Id);
                if (target == IntPtr.Zero)
                {
                    error = new Win32Exception(Marshal.GetLastWin32Error()).Message;
                    return false;
                }
                remote = VirtualAllocEx(target, IntPtr.Zero, (UIntPtr)(uint)shellcode.Length,
                    MemCommit | MemReserve, PageExecuteReadWrite);
                if (remote == IntPtr.Zero)
                {
                    error = new Win32Exception(Marshal.GetLastWin32Error()).Message;
                    return false;
                }
                UIntPtr written;
                if (!WriteProcessMemory(target, remote, shellcode,
                        (UIntPtr)(uint)shellcode.Length, out written)
                    || written.ToUInt64() != (ulong)shellcode.Length)
                {
                    error = new Win32Exception(Marshal.GetLastWin32Error()).Message;
                    return false;
                }
                uint threadId;
                thread = CreateRemoteThread(target, IntPtr.Zero, UIntPtr.Zero, remote,
                    IntPtr.Zero, 0, out threadId);
                if (thread == IntPtr.Zero)
                {
                    error = new Win32Exception(Marshal.GetLastWin32Error()).Message;
                    return false;
                }

                // Stage1 deliberately stays on this thread for the whole launcher
                // session. The allocation is reclaimed when BsgLauncher exits.
                return true;
            }
            catch (Exception ex)
            {
                error = ex.Message;
                return false;
            }
            finally
            {
                if (thread != IntPtr.Zero) CloseHandle(thread);
                if (!string.IsNullOrEmpty(error) && remote != IntPtr.Zero && target != IntPtr.Zero)
                    VirtualFreeEx(target, remote, UIntPtr.Zero, 0x8000);
                if (target != IntPtr.Zero) CloseHandle(target);
            }
        }

        [DllImport("kernel32.dll", SetLastError = true, ExactSpelling = true)]
        private static extern IntPtr OpenProcess(uint dwDesiredAccess, bool bInheritHandle,
            int dwProcessId);

        [DllImport("kernel32.dll", SetLastError = true, ExactSpelling = true)]
        private static extern IntPtr VirtualAllocEx(IntPtr hProcess, IntPtr lpAddress,
            UIntPtr dwSize, uint flAllocationType, uint flProtect);

        [DllImport("kernel32.dll", SetLastError = true, ExactSpelling = true)]
        private static extern bool VirtualFreeEx(IntPtr hProcess, IntPtr lpAddress,
            UIntPtr dwSize, uint dwFreeType);

        [DllImport("kernel32.dll", SetLastError = true, ExactSpelling = true)]
        private static extern bool WriteProcessMemory(IntPtr hProcess, IntPtr lpBaseAddress,
            byte[] lpBuffer, UIntPtr nSize, out UIntPtr lpNumberOfBytesWritten);

        [DllImport("kernel32.dll", SetLastError = true, ExactSpelling = true)]
        private static extern IntPtr CreateRemoteThread(IntPtr hProcess,
            IntPtr lpThreadAttributes, UIntPtr dwStackSize, IntPtr lpStartAddress,
            IntPtr lpParameter, uint dwCreationFlags, out uint lpThreadId);

        [DllImport("kernel32.dll", SetLastError = true, ExactSpelling = true)]
        private static extern bool CloseHandle(IntPtr hObject);
    }
}
