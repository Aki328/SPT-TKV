using System;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;

namespace KingLauncher
{
    internal static class LegacyPayload
    {
        private const string ResourceName = "KingLauncher.legacy_payload.zip";
        private const string VersionDirectory = "legacy-20261230-v1";

        public static void Deploy(string gameLauncherDirectory)
        {
            string extracted = EnsureExtracted();
            string payload = Path.Combine(extracted, "payload");
            CopyFile(Path.Combine(payload, "TarkovLauncherBypass.dll"),
                Path.Combine(gameLauncherDirectory, "TarkovLauncherBypass.dll"));
            CopyFile(Path.Combine(payload, "TarkovAddons.dll"),
                Path.Combine(gameLauncherDirectory, "TarkovAddons.dll"));
            CopyDirectory(Path.Combine(payload, "ta"),
                Path.Combine(gameLauncherDirectory, "ta"));
            // Deliberately keep the game's original vk_swiftshader.dll. The old
            // launcher replaced it with its injection proxy, which stops CEF
            // from loading the BsgLauncher login page.
        }

        private static string EnsureExtracted()
        {
            string root = Path.Combine(Path.GetTempPath(), "KingEftLegacy", VersionDirectory);
            string marker = Path.Combine(root, ".ready");
            string bypass = Path.Combine(root, "payload", "TarkovLauncherBypass.dll");
            if (!File.Exists(marker) || !File.Exists(bypass))
            {
                try { if (Directory.Exists(root)) Directory.Delete(root, true); }
                catch { }
                Directory.CreateDirectory(root);
                using (Stream stream = Assembly.GetExecutingAssembly().GetManifestResourceStream(ResourceName))
                {
                    if (stream == null) throw new InvalidOperationException("内嵌旧版 payload 资源缺失");
                    using (ZipArchive archive = new ZipArchive(stream, ZipArchiveMode.Read))
                    {
                        foreach (ZipArchiveEntry entry in archive.Entries)
                        {
                            string target = Path.Combine(root, entry.FullName);
                            if (entry.FullName.EndsWith("/", StringComparison.Ordinal) ||
                                entry.FullName.EndsWith("\\", StringComparison.Ordinal))
                            {
                                Directory.CreateDirectory(target);
                                continue;
                            }
                            Directory.CreateDirectory(Path.GetDirectoryName(target));
                            using (Stream input = entry.Open())
                            using (FileStream output = File.Create(target))
                                input.CopyTo(output);
                        }
                    }
                }
                File.WriteAllText(marker, "ok");
            }
            return root;
        }

        private static void CopyFile(string source, string destination)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(destination));
            File.Copy(source, destination, true);
        }

        private static void CopyDirectory(string source, string destination)
        {
            if (!Directory.Exists(source)) return;
            Directory.CreateDirectory(destination);
            foreach (string directory in Directory.GetDirectories(source, "*", SearchOption.AllDirectories))
            {
                string relative = directory.Substring(source.Length).TrimStart('\\', '/');
                Directory.CreateDirectory(Path.Combine(destination, relative));
            }
            foreach (string file in Directory.GetFiles(source, "*", SearchOption.AllDirectories))
            {
                string relative = file.Substring(source.Length).TrimStart('\\', '/');
                string target = Path.Combine(destination, relative);
                Directory.CreateDirectory(Path.GetDirectoryName(target));
                File.Copy(file, target, true);
            }
        }
    }

    internal static class DllInjector
    {
        private const uint ProcessAllAccess = 0x001F0FFF;
        private const uint MemCommit = 0x1000;
        private const uint MemReserve = 0x2000;
        private const uint MemRelease = 0x8000;
        private const uint PageReadWrite = 0x04;
        private const uint WaitObject0 = 0;

        public static bool Inject(Process process, string dllPath, out string error)
        {
            error = null;
            IntPtr target = IntPtr.Zero;
            IntPtr remote = IntPtr.Zero;
            IntPtr thread = IntPtr.Zero;
            try
            {
                target = OpenProcess(ProcessAllAccess, false, process.Id);
                if (target == IntPtr.Zero)
                {
                    error = "OpenProcess 失败: " + Marshal.GetLastWin32Error();
                    return false;
                }

                byte[] data = Encoding.Unicode.GetBytes(dllPath + "\0");
                remote = VirtualAllocEx(target, IntPtr.Zero, (UIntPtr)(uint)data.Length,
                    MemCommit | MemReserve, PageReadWrite);
                if (remote == IntPtr.Zero)
                {
                    error = "VirtualAllocEx 失败: " + Marshal.GetLastWin32Error();
                    return false;
                }

                UIntPtr written;
                if (!WriteProcessMemory(target, remote, data, (UIntPtr)(uint)data.Length, out written))
                {
                    error = "WriteProcessMemory 失败: " + Marshal.GetLastWin32Error();
                    return false;
                }

                IntPtr kernel32 = GetModuleHandleW("kernel32.dll");
                IntPtr loadLibrary = GetProcAddress(kernel32, "LoadLibraryW");
                if (loadLibrary == IntPtr.Zero)
                {
                    error = "GetProcAddress(LoadLibraryW) 失败";
                    return false;
                }

                uint threadId;
                thread = CreateRemoteThread(target, IntPtr.Zero, UIntPtr.Zero,
                    loadLibrary, remote, 0, out threadId);
                if (thread == IntPtr.Zero)
                {
                    error = "CreateRemoteThread 失败: " + Marshal.GetLastWin32Error();
                    return false;
                }

                uint wait = WaitForSingleObject(thread, 15000);
                if (wait != WaitObject0)
                {
                    error = "等待 LoadLibraryW 超时: " + wait;
                    return false;
                }

                UIntPtr moduleBase;
                if (!GetExitCodeThread(thread, out moduleBase) || moduleBase == UIntPtr.Zero)
                {
                    error = "LoadLibraryW 返回空模块: " + Marshal.GetLastWin32Error();
                    return false;
                }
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
                if (remote != IntPtr.Zero) VirtualFreeEx(target, remote, UIntPtr.Zero, MemRelease);
                if (target != IntPtr.Zero) CloseHandle(target);
            }
        }

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr OpenProcess(uint access, bool inherit, int processId);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr VirtualAllocEx(IntPtr process, IntPtr address,
            UIntPtr size, uint allocationType, uint protect);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool VirtualFreeEx(IntPtr process, IntPtr address,
            UIntPtr size, uint freeType);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool WriteProcessMemory(IntPtr process, IntPtr address,
            byte[] buffer, UIntPtr size, out UIntPtr written);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr CreateRemoteThread(IntPtr process, IntPtr attributes,
            UIntPtr stackSize, IntPtr startAddress, IntPtr parameter, uint flags, out uint threadId);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern uint WaitForSingleObject(IntPtr handle, uint milliseconds);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool GetExitCodeThread(IntPtr thread, out UIntPtr exitCode);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool CloseHandle(IntPtr handle);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
        private static extern IntPtr GetModuleHandleW(string name);

        [DllImport("kernel32.dll", CharSet = CharSet.Ansi, SetLastError = true)]
        private static extern IntPtr GetProcAddress(IntPtr module, string name);
    }
}
