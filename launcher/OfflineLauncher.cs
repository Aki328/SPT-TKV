using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using Microsoft.Win32;
using System.Text.RegularExpressions;

namespace KingLauncher
{
    internal static class Program
    {
        [STAThread]
        private static int Main(string[] args)
        {
            if (args.Any(a => string.Equals(a, "--self-test", StringComparison.OrdinalIgnoreCase)))
            {
                try
                {
                    return LauncherSelfTest.Run();
                }
                catch (Exception ex)
                {
                    Console.Error.WriteLine(ex.ToString());
                    return 99;
                }
            }

            // EFT 1.4.0.49629 crashes in NVIDIA's Smooth Motion runtime
            // (NvPresent64!NVP_Init_Vulkan, c0000409). The game's own vendor
            // note recommends turning Smooth Motion off for EFT; do it for the
            // EFT profile only, before BsgLauncher can start the game.
            NvidiaSmoothMotion.DisableForEft();
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            // Keep the login and the existing launcher in one message loop so
            // closing the login form during the cross-fade does not terminate
            // the process before the main window is visible.
            Application.Run(new LauncherApplicationContext());
            return 0;
        }
    }

    internal sealed class BackupEntry
    {
        public string Target;
        public string Backup;
        public bool Existed;
    }

    internal static class ActiveSession
    {
        internal static string OverrideRoot;

        private static string RootDir()
        {
            if (!string.IsNullOrEmpty(OverrideRoot)) return OverrideRoot;
            string local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            if (string.IsNullOrEmpty(local)) local = Path.GetTempPath();
            return Path.Combine(local, "king-launcher");
        }

        private static string MarkerPath()
        {
            return Path.Combine(RootDir(), "active-session.txt");
        }

        public static bool Exists()
        {
            return File.Exists(MarkerPath());
        }

        public static void Save(string gameRoot, string backupRoot)
        {
            string root = RootDir();
            Directory.CreateDirectory(root);
            File.WriteAllText(MarkerPath(), gameRoot + Environment.NewLine + backupRoot + Environment.NewLine);
        }

        public static bool TryLoad(out string gameRoot, out string backupRoot)
        {
            gameRoot = null;
            backupRoot = null;
            try
            {
                string marker = MarkerPath();
                if (!File.Exists(marker)) return false;
                string[] lines = File.ReadAllLines(marker);
                if (lines.Length < 2) return false;
                gameRoot = lines[0].Trim();
                backupRoot = lines[1].Trim();
                return gameRoot.Length > 0 && backupRoot.Length > 0;
            }
            catch
            {
                return false;
            }
        }

        public static void Clear()
        {
            try
            {
                string marker = MarkerPath();
                if (File.Exists(marker)) File.Delete(marker);
            }
            catch { }
        }
    }

    internal sealed class OfflineSession : IDisposable
    {
        private readonly string _gameRoot;
        private readonly string _payloadRoot;
        private readonly string _backupRoot;
        private readonly List<BackupEntry> _entries = new List<BackupEntry>();
        private bool _restored;

        public string GameRoot { get { return _gameRoot; } }
        public string PayloadRoot { get { return _payloadRoot; } }
        public string BackupRoot { get { return _backupRoot; } }

        public OfflineSession(string gameRoot, string payloadRoot)
        {
            _gameRoot = Path.GetFullPath(gameRoot);
            _payloadRoot = Path.GetFullPath(payloadRoot);
            _backupRoot = Path.Combine(Path.GetTempPath(), "TarkovOfflineLab",
                DateTime.UtcNow.ToString("yyyyMMdd-HHmmss-fff"));
        }

        public void StagePayload()
        {
            if (!Directory.Exists(_payloadRoot))
                throw new DirectoryNotFoundException("payload 目录不存在: " + _payloadRoot);

            Directory.CreateDirectory(_backupRoot);
            // Write the marker before touching game files so a crash halfway through
            // the mount can be recovered by the next launcher start.
            ActiveSession.Save(_gameRoot, _backupRoot);

            foreach (string source in Directory.GetFiles(_payloadRoot, "*", SearchOption.AllDirectories))
            {
                string relative = source.Substring(_payloadRoot.Length)
                    .TrimStart(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
                if (!ShouldStage(relative)) continue;

                string target = CombineUnderRoot(_gameRoot, relative);
                string backup = CombineUnderRoot(_backupRoot, relative + ".original");
                string targetDir = Path.GetDirectoryName(target);
                string backupDir = Path.GetDirectoryName(backup);
                Directory.CreateDirectory(targetDir);
                Directory.CreateDirectory(backupDir);

                bool existed = File.Exists(target);
                string beforeHash = existed ? Sha256(target) : "<missing>";
                File.AppendAllText(Path.Combine(_backupRoot, "sha256-before.txt"),
                    beforeHash + " *" + relative + Environment.NewLine);

                if (existed)
                {
                    CopyWithRetry(target, backup);
                }

                _entries.Add(new BackupEntry { Target = target, Backup = backup, Existed = existed });
                CopyWithRetry(source, target);
            }
        }

        public bool Restore(out string error)
        {
            error = null;
            if (_restored) return true;

            List<string> errors = new List<string>();
            for (int i = _entries.Count - 1; i >= 0; --i)
            {
                BackupEntry entry = _entries[i];
                try
                {
                    if (entry.Existed && File.Exists(entry.Backup))
                    {
                        CopyWithRetry(entry.Backup, entry.Target);
                    }
                    else if (!entry.Existed && File.Exists(entry.Target))
                    {
                        if ((File.GetAttributes(entry.Target) & FileAttributes.ReadOnly) != 0)
                            File.SetAttributes(entry.Target, FileAttributes.Normal);
                        File.Delete(entry.Target);
                    }
                    else if (entry.Existed)
                    {
                        errors.Add("缺少原始文件备份: " + entry.Target);
                    }
                }
                catch (Exception ex)
                {
                    errors.Add(ex.Message);
                    try
                    {
                        File.AppendAllText(Path.Combine(_backupRoot, "restore-errors.log"),
                            DateTime.Now + " " + ex + Environment.NewLine);
                    }
                    catch { }
                }
            }

            if (errors.Count > 0)
            {
                error = string.Join("; ", errors.ToArray());
                return false;
            }

            _restored = true;
            return true;
        }

        public void Restore()
        {
            string error;
            Restore(out error);
        }

        public void Dispose()
        {
            Restore();
        }

        public static bool RestoreFromBackup(string gameRoot, string backupRoot, out string error)
        {
            error = null;
            try
            {
                string manifest = Path.Combine(backupRoot, "sha256-before.txt");
                if (!File.Exists(manifest))
                {
                    error = "找不到备份清单: " + manifest;
                    return false;
                }

                string[] lines = File.ReadAllLines(manifest);
                List<string> errors = new List<string>();
                for (int i = lines.Length - 1; i >= 0; --i)
                {
                    string line = lines[i];
                    if (string.IsNullOrEmpty(line)) continue;

                    int sep = line.IndexOf(" *", StringComparison.Ordinal);
                    if (sep < 0)
                    {
                        errors.Add("无效的恢复清单行: " + line);
                        continue;
                    }

                    string beforeHash = line.Substring(0, sep);
                    string relative = line.Substring(sep + 2);
                    try
                    {
                        string target = CombineUnderRoot(gameRoot, relative);
                        if (beforeHash == "<missing>")
                        {
                            if (File.Exists(target))
                            {
                                if ((File.GetAttributes(target) & FileAttributes.ReadOnly) != 0)
                                    File.SetAttributes(target, FileAttributes.Normal);
                                File.Delete(target);
                            }
                        }
                        else
                        {
                            string original = CombineUnderRoot(backupRoot, relative + ".original");
                            if (!File.Exists(original))
                            {
                                errors.Add("缺少原始文件备份: " + relative);
                                continue;
                            }
                            string targetDir = Path.GetDirectoryName(target);
                            if (!string.IsNullOrEmpty(targetDir)) Directory.CreateDirectory(targetDir);
                            CopyWithRetry(original, target);
                        }
                    }
                    catch (Exception ex)
                    {
                        errors.Add(relative + ": " + ex.Message);
                    }
                }

                if (errors.Count > 0)
                {
                    error = string.Join("; ", errors.ToArray());
                    try
                    {
                        File.AppendAllText(Path.Combine(backupRoot, "restore-errors.log"),
                            DateTime.Now + " " + error + Environment.NewLine);
                    }
                    catch { }
                    return false;
                }

                RemoveEmptyTaDirectories(gameRoot);
                return true;
            }
            catch (Exception ex)
            {
                error = ex.Message;
                return false;
            }
        }

        private static void RemoveEmptyTaDirectories(string gameRoot)
        {
            try
            {
                string taDir = Path.Combine(gameRoot, "ta");
                if (!Directory.Exists(taDir)) return;
                string[] directories = Directory.GetDirectories(taDir, "*", SearchOption.AllDirectories);
                Array.Sort(directories, delegate(string a, string b)
                {
                    return b.Length.CompareTo(a.Length);
                });
                foreach (string dir in directories)
                {
                    if (Directory.GetFileSystemEntries(dir).Length == 0)
                        Directory.Delete(dir, false);
                }
                if (Directory.GetFileSystemEntries(taDir).Length == 0)
                    Directory.Delete(taDir, false);
            }
            catch { }
        }

        internal static string CombineUnderRoot(string root, string relative)
        {
            string fullRoot = Path.GetFullPath(root)
                .TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            string full = Path.GetFullPath(Path.Combine(fullRoot, relative));
            if (!full.StartsWith(fullRoot + Path.DirectorySeparatorChar,
                    StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("路径超出目标目录: " + relative);
            return full;
        }

        private static bool ShouldStage(string relative)
        {
            string normalized = relative.Replace('/', '\\');
            string name = Path.GetFileName(normalized);
            string extension = Path.GetExtension(normalized);
            if (string.Equals(extension, ".pdb", StringComparison.OrdinalIgnoreCase) ||
                string.Equals(extension, ".map", StringComparison.OrdinalIgnoreCase) ||
                string.Equals(extension, ".log", StringComparison.OrdinalIgnoreCase) ||
                string.Equals(extension, ".md", StringComparison.OrdinalIgnoreCase) ||
                string.Equals(extension, ".original", StringComparison.OrdinalIgnoreCase))
                return false;

            if (normalized.StartsWith("ta\\", StringComparison.OrdinalIgnoreCase))
                return true;

            return string.Equals(name, "TarkovAddons.dll", StringComparison.OrdinalIgnoreCase) ||
                   string.Equals(name, "TarkovLauncherBypass.dll", StringComparison.OrdinalIgnoreCase) ||
                   string.Equals(name, "vk_swiftshader.dll", StringComparison.OrdinalIgnoreCase);
        }

        private static void CopyWithRetry(string source, string destination)
        {
            Exception last = null;
            for (int attempt = 0; attempt < 6; ++attempt)
            {
                try
                {
                    if (File.Exists(destination))
                    {
                        FileAttributes attributes = File.GetAttributes(destination);
                        if ((attributes & FileAttributes.ReadOnly) != 0)
                            File.SetAttributes(destination, attributes & ~FileAttributes.ReadOnly);
                    }
                    File.Copy(source, destination, true);
                    return;
                }
                catch (IOException ex)
                {
                    last = ex;
                }
                catch (UnauthorizedAccessException ex)
                {
                    last = ex;
                }
                Thread.Sleep(250);
            }
            throw new IOException("文件写入失败: " + destination, last);
        }

        private static string Sha256(string path)
        {
            using (SHA256 sha = SHA256.Create())
            using (FileStream stream = File.OpenRead(path))
            {
                return BitConverter.ToString(sha.ComputeHash(stream))
                    .Replace("-", string.Empty).ToLowerInvariant();
            }
        }
    }

    internal static class GamePaths
    {
        public static string FindBsgLauncher()
        {
            HashSet<string> seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (string candidate in EnumerateCandidates())
            {
                if (string.IsNullOrEmpty(candidate)) continue;
                string full = null;
                try { full = Path.GetFullPath(candidate); } catch { continue; }
                if (string.IsNullOrEmpty(full) || !seen.Add(full)) continue;
                try { if (File.Exists(full)) return full; } catch { }
            }
            return null;
        }

        private static IEnumerable<string> EnumerateCandidates()
        {
            foreach (string p in ExpandRoot(Environment.GetEnvironmentVariable("TA_GAME_ROOT"))) yield return p;

            Process[] processes = null;
            try { processes = Process.GetProcessesByName("BsgLauncher"); } catch { }
            if (processes != null)
            {
                foreach (Process process in processes)
                {
                    string path = null;
                    try { path = process.MainModule.FileName; }
                    catch { }
                    finally { process.Dispose(); }
                    if (!string.IsNullOrEmpty(path)) yield return path;
                }
            }

            foreach (string p in RegistryCandidates()) yield return p;
            foreach (string p in SteamLibraryCandidates()) yield return p;
            foreach (string p in CommonCandidates()) yield return p;
            foreach (string p in LocalCandidates()) yield return p;
        }

        private static IEnumerable<string> ExpandRoot(string root)
        {
            if (string.IsNullOrWhiteSpace(root)) yield break;
            root = root.Trim().Trim('"');
            if (File.Exists(root)) { yield return root; yield break; }
            string[] relative = new string[]
            {
                "BsgLauncher.exe",
                "launcher\\BsgLauncher.exe",
                "build\\BsgLauncher.exe",
                "..\\launcher\\BsgLauncher.exe",
                "..\\BsgLauncher.exe"
            };
            foreach (string rel in relative)
            {
                string path = null;
                try { path = Path.Combine(root, rel); } catch { }
                if (!string.IsNullOrEmpty(path)) yield return path;
            }
        }

        private static IEnumerable<string> LauncherPathsUnder(string gameRoot)
        {
            if (string.IsNullOrWhiteSpace(gameRoot)) yield break;
            string[] relative = new string[]
            {
                "launcher\\BsgLauncher.exe",
                "BsgLauncher.exe",
                "build\\BsgLauncher.exe",
                "..\\launcher\\BsgLauncher.exe",
                "..\\BsgLauncher.exe"
            };
            foreach (string rel in relative)
            {
                string path = null;
                try { path = Path.Combine(gameRoot, rel); } catch { }
                if (!string.IsNullOrEmpty(path)) yield return path;
            }
        }

        private static IEnumerable<string> RegistryCandidates()
        {
            string[] roots = new string[]
            {
                @"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall",
                @"SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall",
                @"SOFTWARE\Battlestate Games",
                @"SOFTWARE\WOW6432Node\Battlestate Games"
            };
            RegistryHive[] hives = new RegistryHive[] { RegistryHive.LocalMachine, RegistryHive.CurrentUser };
            RegistryView[] views = new RegistryView[] { RegistryView.Registry64, RegistryView.Registry32 };
            foreach (RegistryHive hive in hives)
            {
                foreach (RegistryView view in views)
                {
                    RegistryKey baseKey = null;
                    try { baseKey = RegistryKey.OpenBaseKey(hive, view); } catch { }
                    if (baseKey == null) continue;
                    using (baseKey)
                    {
                        foreach (string root in roots)
                        {
                            RegistryKey key = null;
                            try { key = baseKey.OpenSubKey(root); } catch { }
                            if (key == null) continue;
                            using (key)
                            {
                                string[] names = null;
                                try { names = key.GetSubKeyNames(); } catch { }
                                if (names == null) continue;
                                foreach (string name in names)
                                {
                                    RegistryKey sub = null;
                                    try { sub = key.OpenSubKey(name); } catch { }
                                    if (sub == null) continue;
                                    using (sub)
                                    {
                                        string display = SafeString(sub.GetValue("DisplayName"));
                                        string publisher = SafeString(sub.GetValue("Publisher"));
                                        bool match = ContainsAny(display, "tarkov", "battlestate", "bsg") ||
                                                     ContainsAny(publisher, "tarkov", "battlestate", "bsg") ||
                                                     ContainsAny(name, "tarkov", "battlestate", "bsg");
                                        if (!match) continue;

                                        string location = SafeString(sub.GetValue("InstallLocation"));
                                        if (!string.IsNullOrEmpty(location))
                                        {
                                            foreach (string p in ExpandRoot(location)) yield return p;
                                            string parent = null;
                                            try { parent = Path.GetDirectoryName(location.TrimEnd('\\')); } catch { }
                                            foreach (string p in ExpandRoot(parent)) yield return p;
                                        }

                                        string icon = CleanExecutablePath(SafeString(sub.GetValue("DisplayIcon")));
                                        if (!string.IsNullOrEmpty(icon))
                                        {
                                            yield return icon;
                                            string iconDir = null;
                                            try { iconDir = Path.GetDirectoryName(icon); } catch { }
                                            string parent = null;
                                            if (!string.IsNullOrEmpty(iconDir))
                                            {
                                                try { parent = Path.GetDirectoryName(iconDir); } catch { }
                                            }
                                            foreach (string p in ExpandRoot(parent)) yield return p;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        private static IEnumerable<string> SteamLibraryCandidates()
        {
            HashSet<string> steamRoots = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            AddSteamRoot(steamRoots, ReadRegistryValue(RegistryHive.CurrentUser, RegistryView.Registry64, @"Software\Valve\Steam", "SteamPath"));
            AddSteamRoot(steamRoots, ReadRegistryValue(RegistryHive.CurrentUser, RegistryView.Registry32, @"Software\Valve\Steam", "SteamPath"));
            AddSteamRoot(steamRoots, ReadRegistryValue(RegistryHive.LocalMachine, RegistryView.Registry64, @"SOFTWARE\Valve\Steam", "InstallPath"));
            AddSteamRoot(steamRoots, ReadRegistryValue(RegistryHive.LocalMachine, RegistryView.Registry64, @"SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath"));
            AddSteamRoot(steamRoots, ReadRegistryValue(RegistryHive.LocalMachine, RegistryView.Registry32, @"SOFTWARE\Valve\Steam", "InstallPath"));
            AddSteamRoot(steamRoots, ReadRegistryValue(RegistryHive.LocalMachine, RegistryView.Registry32, @"SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath"));

            string[] envRoots = new string[]
            {
                Environment.GetEnvironmentVariable("ProgramFiles(x86)"),
                Environment.GetEnvironmentVariable("ProgramFiles"),
                Environment.GetEnvironmentVariable("LOCALAPPDATA")
            };
            foreach (string root in envRoots)
            {
                if (!string.IsNullOrWhiteSpace(root))
                {
                    AddSteamRoot(steamRoots, Path.Combine(root, "Steam"));
                }
            }

            foreach (string steamRoot in steamRoots)
            {
                string gameRoot = null;
                try { gameRoot = Path.Combine(steamRoot, "steamapps", "common", "Escape from Tarkov"); } catch { }
                foreach (string p in LauncherPathsUnder(gameRoot)) yield return p;

                string vdf = null;
                try { vdf = Path.Combine(steamRoot, "steamapps", "libraryfolders.vdf"); } catch { }
                foreach (string library in ReadSteamLibraryPaths(vdf))
                {
                    string libraryGameRoot = null;
                    try
                    {
                        string trimmed = library.TrimEnd('\\', '/');
                        if (trimmed.EndsWith("steamapps", StringComparison.OrdinalIgnoreCase))
                            libraryGameRoot = Path.Combine(trimmed, "common", "Escape from Tarkov");
                        else if (trimmed.EndsWith("common", StringComparison.OrdinalIgnoreCase))
                            libraryGameRoot = Path.Combine(trimmed, "Escape from Tarkov");
                        else
                            libraryGameRoot = Path.Combine(trimmed, "steamapps", "common", "Escape from Tarkov");
                    }
                    catch { }
                    foreach (string p in LauncherPathsUnder(libraryGameRoot)) yield return p;
                }
            }
        }

        private static void AddSteamRoot(HashSet<string> roots, string value)
        {
            if (string.IsNullOrWhiteSpace(value)) return;
            try
            {
                string normalized = value.Trim().Trim('"').Replace('/', '\\').TrimEnd('\\');
                if (!string.IsNullOrEmpty(normalized)) roots.Add(normalized);
            }
            catch { }
        }

        private static string ReadRegistryValue(RegistryHive hive, RegistryView view, string path, string name)
        {
            try
            {
                using (RegistryKey baseKey = RegistryKey.OpenBaseKey(hive, view))
                using (RegistryKey key = baseKey.OpenSubKey(path))
                {
                    if (key == null) return null;
                    return SafeString(key.GetValue(name));
                }
            }
            catch { return null; }
        }

        private static IEnumerable<string> ReadSteamLibraryPaths(string vdf)
        {
            if (string.IsNullOrWhiteSpace(vdf) || !File.Exists(vdf)) yield break;
            string text = null;
            try { text = File.ReadAllText(vdf); } catch { }
            if (text == null) yield break;

            foreach (Match match in Regex.Matches(text, @"""path""\s*""([^""]+)"""))
            {
                string value = CleanSteamPath(match.Groups[1].Value);
                if (!string.IsNullOrEmpty(value)) yield return value;
            }
            foreach (Match match in Regex.Matches(text, @"^\s*""\d+""\s*""([^""]+)""", RegexOptions.Multiline))
            {
                string value = CleanSteamPath(match.Groups[1].Value);
                if (!string.IsNullOrEmpty(value) && (value.IndexOf(":", StringComparison.Ordinal) >= 0 || value.StartsWith("\\\\", StringComparison.Ordinal)))
                    yield return value;
            }
        }

        private static string CleanSteamPath(string value)
        {
            if (string.IsNullOrWhiteSpace(value)) return null;
            try { return value.Replace("\\\\", "\\").Trim(); } catch { return null; }
        }

        private static IEnumerable<string> CommonCandidates()
        {
            foreach (DriveInfo drive in DriveInfo.GetDrives())
            {
                string driveRoot = null;
                try
                {
                    if (drive.DriveType != DriveType.Fixed || !drive.IsReady) continue;
                    driveRoot = drive.RootDirectory.FullName.TrimEnd('\\');
                }
                catch { continue; }
                if (string.IsNullOrEmpty(driveRoot)) continue;

                string[] relative = new string[]
                {
                    "steam\\steamapps\\common\\Escape from Tarkov",
                    "Steam\\steamapps\\common\\Escape from Tarkov",
                    "SteamLibrary\\steamapps\\common\\Escape from Tarkov",
                    "Games\\Steam\\steamapps\\common\\Escape from Tarkov",
                    "Games\\SteamLibrary\\steamapps\\common\\Escape from Tarkov",
                    "steamapps\\common\\Escape from Tarkov",
                    "Battlestate Games\\Escape from Tarkov",
                    "Battlestate Games\\BsgLauncher",
                    "Battlestate Games\\EFT",
                    "Games\\Escape from Tarkov"
                };
                foreach (string rel in relative)
                {
                    string gameRoot = null;
                    try { gameRoot = Path.Combine(driveRoot, rel); } catch { }
                    foreach (string p in LauncherPathsUnder(gameRoot)) yield return p;
                }
            }

            string[] envRoots = new string[]
            {
                Environment.GetEnvironmentVariable("ProgramFiles"),
                Environment.GetEnvironmentVariable("ProgramFiles(x86)"),
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData)
            };
            foreach (string root in envRoots)
            {
                if (string.IsNullOrWhiteSpace(root)) continue;
                string[] relative = new string[]
                {
                    "Battlestate Games\\Escape from Tarkov",
                    "Battlestate Games\\BsgLauncher",
                    "Steam\\steamapps\\common\\Escape from Tarkov"
                };
                foreach (string rel in relative)
                {
                    string gameRoot = null;
                    try { gameRoot = Path.Combine(root, rel); } catch { }
                    foreach (string p in LauncherPathsUnder(gameRoot)) yield return p;
                }
            }
        }

        private static IEnumerable<string> LocalCandidates()
        {
            string baseDir = null;
            try { baseDir = AppDomain.CurrentDomain.BaseDirectory; } catch { }
            foreach (string p in LauncherPathsUnder(baseDir)) yield return p;
            string current = null;
            try { current = Environment.CurrentDirectory; } catch { }
            foreach (string p in LauncherPathsUnder(current)) yield return p;
        }

        private static string CleanExecutablePath(string value)
        {
            if (string.IsNullOrWhiteSpace(value)) return null;
            string text = value.Trim().Trim('"');
            int comma = text.LastIndexOf(',');
            if (comma > 0) text = text.Substring(0, comma).Trim().Trim('"');
            return text.EndsWith(".exe", StringComparison.OrdinalIgnoreCase) ? text : null;
        }

        private static string SafeString(object value)
        {
            return value == null ? null : Convert.ToString(value).Trim();
        }

        private static bool ContainsAny(string text, params string[] needles)
        {
            if (string.IsNullOrEmpty(text)) return false;
            string lower = text.ToLowerInvariant();
            foreach (string needle in needles)
            {
                if (!string.IsNullOrEmpty(needle) && lower.IndexOf(needle, StringComparison.Ordinal) >= 0)
                    return true;
            }
            return false;
        }
    }

    internal static class BsgProcesses
    {
        public static List<Process> Find(string launcherPath)
        {
            List<Process> result = new List<Process>();
            foreach (Process process in Process.GetProcessesByName("BsgLauncher"))
            {
                bool include = true;
                try
                {
                    string path = process.MainModule.FileName;
                    if (!string.IsNullOrEmpty(path) &&
                        !string.Equals(Path.GetFullPath(path), Path.GetFullPath(launcherPath),
                            StringComparison.OrdinalIgnoreCase))
                        include = false;
                }
                catch { }
                if (include)
                    result.Add(process);
                else
                    process.Dispose();
            }
            return result;
        }

        public static bool Any(string launcherPath)
        {
            List<Process> processes = Find(launcherPath);
            bool any = processes.Count > 0;
            foreach (Process process in processes) process.Dispose();
            return any;
        }

        public static void Inspect(string launcherPath, out bool any, out bool gameWindow)
        {
            List<Process> processes = Find(launcherPath);
            any = processes.Count > 0;
            gameWindow = false;
            foreach (Process process in processes)
            {
                try
                {
                    process.Refresh();
                    if (process.MainWindowHandle != IntPtr.Zero)
                    {
                        string title = process.MainWindowTitle ?? string.Empty;
                        // The startup window is titled "Login". The actual launcher
                        // page (with the Play button) has a different title, so a
                        // closing Login window cannot be mistaken for the end of a
                        // mounted game session.
                        if (title.IndexOf("login", StringComparison.OrdinalIgnoreCase) < 0)
                            gameWindow = true;
                    }
                }
                catch { }
                finally
                {
                    process.Dispose();
                }
            }
        }

        public static void KillAll(string launcherPath)
        {
            List<Process> processes = Find(launcherPath);
            foreach (Process process in processes)
            {
                try
                {
                    if (!process.HasExited) process.Kill();
                }
                catch { }
                finally
                {
                    process.Dispose();
                }
            }
        }
    }

    internal static class GameProcesses
    {
        private static readonly string[] Names = { "EscapeFromTarkov", "EscapeFromTarkov_BE" };

        public static bool Any()
        {
            foreach (string name in Names)
            {
                Process[] processes = Process.GetProcessesByName(name);
                try
                {
                    if (processes.Length > 0) return true;
                }
                finally
                {
                    foreach (Process process in processes) process.Dispose();
                }
            }
            return false;
        }
    }

    internal sealed class ArtworkPanel : Panel
    {
        private const byte OverflowAlphaThreshold = 160;
        private static readonly string[] TickerMessages =
        {
            "我现在什么也不缺了",
            "经过努力与汗水后能看见常人看不见的东西",
            "玩了这个高兴得十年不玩游戏了！",
            "高敏手感好",
            "斗宗强者"
        };
        private static readonly string[] IntroLeadParagraphs =
        {
            "被 Boss 折磨得气得差点去见尼基塔浮木了吗？",
            "我看你骨骼惊奇，这里有个魔法赠与你"
        };
        private const string IntroFeatureText =
            "King 是给 PVE 版准备的作弊启动器 | " +
            "经过磨练的人，屏幕上能看见更多常人看不见的东西 | " +
            "物资、撤离点、玩家和 Boss 一眼看穿 | " +
            "任务、等级、装备和藏身处一键安排 | " +
            "无敌、无限弹药、无后坐力随时待命 | " +
            "别人进图是求生，你进图是体验当 Boss | " +
            "别人压枪靠手，你压枪靠设置";
        private const float TickerSpeed = 46f;
        private const int TickerAlpha = 238;
        private const float IntroLeadLineHeight = 36f;
        private const float IntroFeatureLineHeight = 30f;
        private const float IntroLeadGap = 12f;
        private const float IntroTopOffset = 142f;
        private const float IntroFigureGap = 10f;
        private const float IntroRightMargin = 28f;
        private const int IntroAlphaThreshold = 160;
        private const float OuterCornerRadius = 26f;

        private struct IntroToken
        {
            public string Text;
        }

        private struct IntroRun
        {
            public string Text;
            public float Width;
        }

        private sealed class IntroTextLine
        {
            public readonly List<IntroRun> Runs = new List<IntroRun>();
            public float X;
            public float Y;
            public float Width;
            public float GapExtra;
            public bool Lead;
        }

        private Image _image;
        private readonly Rectangle _box;
        private readonly Rectangle _imageRect;
        private readonly Rectangle _marqueeRect;
        private readonly List<IntroTextLine> _introLines = new List<IntroTextLine>();
        private readonly string _tickerText;
        private readonly float _tickerWidth;
        private readonly Font _tickerFont;
        private readonly StringFormat _tickerFormat;
        private readonly SolidBrush _tickerBrush;
        private readonly Font _introLeadFont;
        private readonly Font _introFont;
        private readonly StringFormat _introFormat;
        private readonly SolidBrush _introLeadBrush;
        private readonly SolidBrush _introBrush;
        private readonly System.Windows.Forms.Timer _tickerTimer;
        private readonly Stopwatch _tickerClock;
        private double _tickerOffset;

        public ArtworkPanel(Image image, Rectangle box, Rectangle imageBox, int shiftX, int shiftY)
        {
            _image = image;
            _box = box;
            if (image != null)
            {
                float scale = Math.Min((float)imageBox.Width / image.Width,
                    (float)imageBox.Height / image.Height);
                int width = Math.Max(1, (int)Math.Round(image.Width * scale));
                int height = Math.Max(1, (int)Math.Round(image.Height * scale));
                int x = imageBox.X + (imageBox.Width - width) / 2 + shiftX;
                int y = imageBox.Y + (imageBox.Height - height) / 2 + shiftY;
                _imageRect = new Rectangle(x, y, width, height);
            }

            _marqueeRect = new Rectangle(box.Left + 26, box.Top + 16, Math.Max(0, box.Width - 52), 52);
            _tickerText = string.Join("   ·   ", TickerMessages) + "   ·   ";
            _tickerFont = new Font("Microsoft YaHei UI", 16f, FontStyle.Bold, GraphicsUnit.Point);
            _tickerFormat = new StringFormat
            {
                Alignment = StringAlignment.Near,
                LineAlignment = StringAlignment.Center,
                Trimming = StringTrimming.None,
                FormatFlags = StringFormatFlags.NoWrap | StringFormatFlags.NoClip
                    | StringFormatFlags.MeasureTrailingSpaces
            };
            _tickerBrush = new SolidBrush(Color.FromArgb(TickerAlpha, 205, 236, 226));
            _introLeadFont = new Font("Microsoft YaHei UI", 14.25f, FontStyle.Bold, GraphicsUnit.Point);
            _introFont = new Font("Microsoft YaHei UI", 11.75f, FontStyle.Regular, GraphicsUnit.Point);
            _introFormat = new StringFormat(StringFormat.GenericTypographic);
            _introFormat.Alignment = StringAlignment.Near;
            _introFormat.LineAlignment = StringAlignment.Near;
            _introFormat.Trimming = StringTrimming.None;
            _introFormat.FormatFlags |= StringFormatFlags.NoWrap;
            _introLeadBrush = new SolidBrush(Color.FromArgb(244, 216, 242, 234));
            _introBrush = new SolidBrush(Color.FromArgb(232, 198, 220, 214));
            using (Bitmap scratch = new Bitmap(1, 1))
            using (Graphics measure = Graphics.FromImage(scratch))
            {
                _tickerWidth = Math.Max(1f, measure.MeasureString(_tickerText, _tickerFont,
                    new SizeF(100000f, _marqueeRect.Height), _tickerFormat).Width);
                BuildIntroLayout(measure);
            }
            _tickerClock = new Stopwatch();
            _tickerTimer = new System.Windows.Forms.Timer { Interval = 33 };
            _tickerTimer.Tick += delegate { AdvanceTicker(); };

            BackColor = Color.FromArgb(10, 13, 16);
            SetStyle(ControlStyles.AllPaintingInWmPaint |
                     ControlStyles.OptimizedDoubleBuffer |
                     ControlStyles.UserPaint |
                     ControlStyles.ResizeRedraw, true);
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            base.OnPaint(e);
            using (LinearGradientBrush brush = new LinearGradientBrush(_box,
                Color.FromArgb(8, 14, 18), Color.FromArgb(19, 67, 70), 35f))
                e.Graphics.FillRectangle(brush, _box);

            Graphics graphics = e.Graphics;
            if (_image != null)
            {
                graphics.InterpolationMode = InterpolationMode.HighQualityBicubic;
                graphics.PixelOffsetMode = PixelOffsetMode.HighQuality;
                graphics.CompositingQuality = CompositingQuality.HighQuality;
                graphics.DrawImage(_image, _imageRect);
            }
            DrawMarquee(graphics);
            DrawIntro(graphics);
        }

        private void AdvanceTicker()
        {
            if (_marqueeRect.Width <= 0 || _marqueeRect.Height <= 0) return;
            _tickerOffset += _tickerClock.Elapsed.TotalSeconds * TickerSpeed;
            _tickerClock.Restart();
            double cycleWidth = _tickerWidth;
            _tickerOffset %= cycleWidth;
            Invalidate(_marqueeRect);
        }

        private void DrawMarquee(Graphics graphics)
        {
            if (_marqueeRect.Width <= 0 || _marqueeRect.Height <= 0) return;
            double cycleWidth = _tickerWidth;
            if (cycleWidth <= 0.0) return;
            GraphicsState state = graphics.Save();
            try
            {
                graphics.SetClip(_marqueeRect);
                graphics.TextRenderingHint = System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
                float x = _marqueeRect.Right - (float)_tickerOffset;
                // Keep the previous copy alive on the left of the clip window.
                // Without it, resetting offset to zero removes the tail for one
                // frame and the marquee visibly jumps.
                while (x - (float)cycleWidth + _tickerWidth > _marqueeRect.Left)
                    x -= (float)cycleWidth;
                for (; x < _marqueeRect.Right; x += (float)cycleWidth)
                {
                    if (x + _tickerWidth > _marqueeRect.Left)
                    {
                        RectangleF textRect = new RectangleF(x, _marqueeRect.Top,
                            _tickerWidth + 64f, _marqueeRect.Height);
                        graphics.DrawString(_tickerText, _tickerFont, _tickerBrush,
                            textRect, _tickerFormat);
                    }
                }
            }
            finally
            {
                graphics.Restore(state);
            }
        }

        private void DrawIntro(Graphics graphics)
        {
            if (_introLines.Count == 0) return;
            GraphicsState state = graphics.Save();
            try
            {
                graphics.SetClip(_box);
                graphics.TextRenderingHint = System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
                foreach (IntroTextLine line in _introLines)
                {
                    Font font = line.Lead ? _introLeadFont : _introFont;
                    SolidBrush brush = line.Lead ? _introLeadBrush : _introBrush;
                    float x = line.X;
                    for (int r = 0; r < line.Runs.Count; ++r)
                    {
                        IntroRun run = line.Runs[r];
                        graphics.DrawString(run.Text, font, brush,
                            new PointF(x, line.Y), _introFormat);
                        x += run.Width;
                        if (r + 1 < line.Runs.Count) x += line.GapExtra;
                    }
                }
            }
            finally
            {
                graphics.Restore(state);
            }
        }

        private void BuildIntroLayout(Graphics measure)
        {
            _introLines.Clear();
            float bottom = _box.Bottom - 10f;
            float y = _box.Top + IntroTopOffset;
            float maxRight = _box.Right - IntroRightMargin;

            foreach (string markup in IntroLeadParagraphs)
            {
                List<IntroToken> tokens = new List<IntroToken>(IntroRichTokens(markup));
                IntroTextLine line = BuildIntroLine(tokens, _introLeadFont, measure, true, false, 0f);
                float minLeft = IntroLeftForBand(y, IntroLeadLineHeight);
                float available = (float)Math.Max(40.0, maxRight - minLeft);
                // Lead lines share the body's right edge, but stay inside the
                // silhouette band when the line is too wide to right-align.
                line.X = (float)Math.Max(minLeft, maxRight - line.Width);
                line.Y = y;
                _introLines.Add(line);
                y += IntroLeadLineHeight;
            }
            y += IntroLeadGap;

            Font font = _introFont;
            float lineHeight = IntroFeatureLineHeight;
            List<string> segments = new List<string>();
            foreach (string raw in IntroFeatureText.Split('|'))
            {
                string text = IntroDisplayText(raw);
                if (text.Length > 0) segments.Add(text);
            }

            int segmentIndex = 0;
            while (segmentIndex < segments.Count && y + lineHeight <= bottom)
            {
                float currentMinLeft = IntroLeftForBand(y, lineHeight);
                float currentAvailable = (float)Math.Max(40.0, maxRight - currentMinLeft);
                string segment = segments[segmentIndex];
                string display = segment + (segmentIndex + 1 < segments.Count ? " |" : string.Empty);
                if (MeasureIntroText(display, font, measure) > currentAvailable)
                {
                    y += lineHeight;
                    continue;
                }
                List<IntroToken> tokens = new List<IntroToken>(IntroRichTokens(display));
                IntroTextLine completed = BuildIntroLine(tokens, font, measure, false,
                    false, 0f);
                completed.Y = y;
                completed.X = (float)Math.Max(currentMinLeft, maxRight - completed.Width);
                _introLines.Add(completed);
                ++segmentIndex;
                y += lineHeight;
            }
        }

        private IntroTextLine BuildIntroLine(List<IntroToken> tokens, Font font,
            Graphics measure, bool lead, bool justify, float available)
        {
            IntroTextLine line = new IntroTextLine { Lead = lead };
            if (tokens.Count == 0) return line;
            StringBuilder text = new StringBuilder();
            for (int i = 0; i < tokens.Count; ++i)
                text.Append(tokens[i].Text);
            string lineText = text.ToString().Trim();
            if (lineText.Length == 0) return line;
            if (!justify)
            {
                AddIntroRun(line, lineText, font, measure);
                return line;
            }
            List<string> units = IntroLayoutUnits(lineText);
            float total = 0f;
            foreach (string unit in units)
            {
                IntroRun run = new IntroRun
                {
                    Text = unit,
                    Width = MeasureIntroText(unit, font, measure)
                };
                line.Runs.Add(run);
                total += run.Width;
            }
            line.GapExtra = units.Count > 1
                ? (float)Math.Max(0.0, available - total) / (units.Count - 1)
                : 0f;
            line.Width = total + line.GapExtra * Math.Max(0, units.Count - 1);
            return line;
        }

        private static List<string> IntroLayoutUnits(string text)
        {
            List<string> units = new List<string>();
            int i = 0;
            while (i < text.Length)
            {
                char c = text[i];
                if (char.IsWhiteSpace(c))
                {
                    while (i < text.Length && char.IsWhiteSpace(text[i])) ++i;
                    units.Add(" ");
                }
                else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                    || (c >= '0' && c <= '9'))
                {
                    int start = i;
                    while (i < text.Length &&
                        ((text[i] >= 'A' && text[i] <= 'Z')
                        || (text[i] >= 'a' && text[i] <= 'z')
                        || (text[i] >= '0' && text[i] <= '9'))) ++i;
                    units.Add(text.Substring(start, i - start));
                }
                else
                {
                    units.Add(text.Substring(i, 1));
                    ++i;
                }
            }
            return units;
        }

        private void AddIntroRun(IntroTextLine line, string text, Font font, Graphics measure)
        {
            IntroRun run = new IntroRun
            {
                Text = text,
                Width = MeasureIntroText(text, font, measure)
            };
            line.Runs.Add(run);
            line.Width += run.Width;
        }

        private float MeasureIntroText(string text, Font font, Graphics measure)
        {
            if (string.IsNullOrEmpty(text)) return 0f;
            return measure.MeasureString(text, font, new SizeF(100000f, 400f),
                _introFormat).Width;
        }

        private static string IntroDisplayText(string text)
        {
            StringBuilder builder = new StringBuilder();
            foreach (IntroToken token in IntroRichTokens(text))
                builder.Append(token.Text);
            return builder.ToString().Trim();
        }

        private float IntroLeftForBand(float y, float lineHeight)
        {
            float edge = _box.Left;
            Bitmap bitmap = _image as Bitmap;
            if (bitmap != null && !_imageRect.IsEmpty)
            {
                int sy0 = (int)Math.Floor((y - _imageRect.Top)
                    * bitmap.Height / (float)_imageRect.Height);
                int sy1 = (int)Math.Ceiling((y + lineHeight - 1f - _imageRect.Top)
                    * bitmap.Height / (float)_imageRect.Height);
                sy0 = Math.Max(0, Math.Min(bitmap.Height - 1, sy0));
                sy1 = Math.Max(0, Math.Min(bitmap.Height - 1, sy1));
                for (int sy = sy0; sy <= sy1; ++sy)
                {
                    for (int sx = bitmap.Width - 1; sx >= 0; --sx)
                    {
                        if (bitmap.GetPixel(sx, sy).A < IntroAlphaThreshold) continue;
                        float px = _imageRect.Left + (sx + 1) * _imageRect.Width
                            / (float)bitmap.Width;
                        if (px > edge) edge = px;
                        break;
                    }
                }
            }
            float left = (float)Math.Ceiling(edge + IntroFigureGap);
            left = Math.Max(left, _box.Left + 8f);
            float limit = _box.Right - IntroRightMargin - 80f;
            if (left > limit) left = Math.Max(_box.Left + 8f, limit);
            return left;
        }

        private static IEnumerable<IntroToken> IntroRichTokens(string text)
        {
            int i = 0;
            while (i < text.Length)
            {
                char c = text[i];
                if (char.IsWhiteSpace(c) || "，。、；：,.;:!".IndexOf(c) >= 0)
                {
                    while (i < text.Length && (char.IsWhiteSpace(text[i])
                        || "，。、；：,.;:!".IndexOf(text[i]) >= 0)) ++i;
                    yield return new IntroToken { Text = " " };
                    continue;
                }
                int start = i;
                if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                    || (c >= '0' && c <= '9'))
                {
                    while (i < text.Length &&
                        ((text[i] >= 'A' && text[i] <= 'Z')
                        || (text[i] >= 'a' && text[i] <= 'z')
                        || (text[i] >= '0' && text[i] <= '9'))) ++i;
                    yield return new IntroToken { Text = text.Substring(start, i - start) };
                }
                else
                {
                    ++i;
                    yield return new IntroToken { Text = text.Substring(start, 1) };
                }
            }
        }

        public Region CreateWindowRegion(Rectangle visibleRect)
        {
            using (GraphicsPath path = new GraphicsPath())
            {
                AddRoundedRectangle(path, visibleRect, OuterCornerRadius);
                if (_image != null && !_imageRect.IsEmpty)
                    AddOverflowOutline(path, visibleRect);
                return new Region(path);
            }
        }

        private static void AddRoundedRectangle(GraphicsPath path, RectangleF rect, float radius)
        {
            float diameter = Math.Min(radius * 2f, Math.Min(rect.Width, rect.Height));
            path.AddArc(rect.X, rect.Y, diameter, diameter, 180f, 90f);
            path.AddArc(rect.Right - diameter, rect.Y, diameter, diameter, 270f, 90f);
            path.AddArc(rect.Right - diameter, rect.Bottom - diameter, diameter, diameter, 0f, 90f);
            path.AddArc(rect.X, rect.Bottom - diameter, diameter, diameter, 90f, 90f);
            path.CloseFigure();
        }

        private static bool InsideRoundedRect(int x, int y, Rectangle rect, float radius)
        {
            if (x < rect.Left || x >= rect.Right || y < rect.Top || y >= rect.Bottom)
                return false;
            bool left = x < rect.Left + radius;
            bool right = x > rect.Right - radius;
            bool top = y < rect.Top + radius;
            bool bottom = y > rect.Bottom - radius;
            if ((!left && !right) || (!top && !bottom))
                return true;
            float cx = left ? rect.Left + radius : rect.Right - radius;
            float cy = top ? rect.Top + radius : rect.Bottom - radius;
            float dx = x + 0.5f - cx;
            float dy = y + 0.5f - cy;
            return dx * dx + dy * dy <= radius * radius;
        }

        private void AddOverflowOutline(GraphicsPath path, Rectangle visibleRect)
        {
            Bitmap source = _image as Bitmap;
            Bitmap converted = null;
            try
            {
                if (source == null || source.PixelFormat != PixelFormat.Format32bppArgb)
                {
                    converted = new Bitmap(source != null ? source.Width : _image.Width,
                        source != null ? source.Height : _image.Height,
                        PixelFormat.Format32bppArgb);
                    using (Graphics graphics = Graphics.FromImage(converted))
                        graphics.DrawImage(_image, 0, 0, converted.Width, converted.Height);
                    source = converted;
                }

                Rectangle lockRect = new Rectangle(0, 0, source.Width, source.Height);
                BitmapData data = source.LockBits(lockRect, ImageLockMode.ReadOnly,
                    PixelFormat.Format32bppArgb);
                try
                {
                    byte[] pixels = new byte[data.Stride * source.Height];
                    Marshal.Copy(data.Scan0, pixels, 0, pixels.Length);

                    for (int y = _imageRect.Top; y < _imageRect.Bottom; ++y)
                    {
                        int sourceY = (y - _imageRect.Top) * source.Height / _imageRect.Height;
                        if (sourceY >= source.Height) sourceY = source.Height - 1;
                        int sourceRow = sourceY * data.Stride;
                        bool inRun = false;
                        int runStart = 0;

                        for (int x = _imageRect.Left; x <= _imageRect.Right; ++x)
                        {
                            bool included = false;
                            if (x < _imageRect.Right
                                && !InsideRoundedRect(x, y, visibleRect, OuterCornerRadius))
                            {
                                int sourceX = (x - _imageRect.Left) * source.Width / _imageRect.Width;
                                if (sourceX >= source.Width) sourceX = source.Width - 1;
                                included = pixels[sourceRow + sourceX * 4 + 3] >= OverflowAlphaThreshold;
                            }

                            if (included && !inRun)
                            {
                                runStart = x;
                                inRun = true;
                            }
                            else if (!included && inRun)
                            {
                                path.AddRectangle(new Rectangle(runStart, y, x - runStart, 1));
                                inRun = false;
                            }
                        }
                    }
                }
                finally
                {
                    source.UnlockBits(data);
                }
            }
            finally
            {
                if (converted != null) converted.Dispose();
            }
        }

        protected override void OnHandleCreated(EventArgs e)
        {
            base.OnHandleCreated(e);
            _tickerClock.Restart();
            _tickerTimer.Start();
        }

        protected override void OnHandleDestroyed(EventArgs e)
        {
            _tickerTimer.Stop();
            base.OnHandleDestroyed(e);
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing)
            {
                _tickerTimer.Stop();
                _tickerTimer.Dispose();
                _tickerFont.Dispose();
                _tickerFormat.Dispose();
                _tickerBrush.Dispose();
                _introLeadFont.Dispose();
                _introFont.Dispose();
                _introFormat.Dispose();
                _introLeadBrush.Dispose();
                _introBrush.Dispose();
                Image image = _image;
                _image = null;
                if (image != null) image.Dispose();
            }
            base.Dispose(disposing);
        }
    }

    internal sealed class RightImagePanel : Panel
    {
        private const int ImageWidth = 330;
        private const int ImageRightMargin = 0;
        private const int LeftScrimWidth = 290;
        private const int BottomScrimTop = 455;
        private Image _image;

        public RightImagePanel(Image image)
        {
            _image = image;
            SetStyle(ControlStyles.AllPaintingInWmPaint |
                     ControlStyles.OptimizedDoubleBuffer |
                     ControlStyles.UserPaint |
                     ControlStyles.ResizeRedraw, true);
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            base.OnPaint(e);
            if (_image == null) return;

            Graphics graphics = e.Graphics;
            int width = Math.Min(ImageWidth, Math.Max(1, ClientSize.Width - ImageRightMargin));
            int height = Math.Max(1, (int)Math.Round(
                (double)_image.Height * width / _image.Width));
            int x = ClientSize.Width - width - ImageRightMargin;
            int y = ClientSize.Height - height;

            graphics.InterpolationMode = InterpolationMode.HighQualityBicubic;
            graphics.PixelOffsetMode = PixelOffsetMode.HighQuality;
            graphics.CompositingQuality = CompositingQuality.HighQuality;
            graphics.DrawImage(_image, new Rectangle(x, y, width, height));

            // These scrims sit above the artwork but below every child control.
            // The left one keeps the status and note text readable over the arm;
            // the bottom one grounds the figure behind the exit button.
            Color surface = Color.FromArgb(18, 23, 29);
            int leftWidth = Math.Min(LeftScrimWidth, ClientSize.Width);
            if (leftWidth > 0 && ClientSize.Height > 0)
            {
                using (LinearGradientBrush left = new LinearGradientBrush(
                    new Rectangle(0, 0, leftWidth, ClientSize.Height),
                    Color.FromArgb(225, surface), Color.FromArgb(0, surface),
                    LinearGradientMode.Horizontal))
                    graphics.FillRectangle(left, 0, 0, leftWidth, ClientSize.Height);
            }

            int bottomHeight = ClientSize.Height - BottomScrimTop;
            if (bottomHeight > 0)
            {
                using (LinearGradientBrush bottom = new LinearGradientBrush(
                    new Rectangle(0, BottomScrimTop, ClientSize.Width, bottomHeight),
                    Color.FromArgb(0, surface), Color.FromArgb(170, surface),
                    LinearGradientMode.Vertical))
                    graphics.FillRectangle(bottom, 0, BottomScrimTop,
                        ClientSize.Width, bottomHeight);
            }
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing)
            {
                Image image = _image;
                _image = null;
                if (image != null) image.Dispose();
            }
            base.Dispose(disposing);
        }
    }

    internal static class NativeMethods
    {
        [DllImport("user32.dll", SetLastError = false)]
        internal static extern bool SystemParametersInfo(uint action, uint param,
            ref int value, uint flags);
    }

    internal static class TransitionSettings
    {
        // A slower 900 ms cross-fade gives the two surfaces time to overlap
        // naturally instead of feeling like an instant window swap.
        public const int DurationMs = 900;
        public const int MainStaggerMs = 180;
        public const float LoginExitScale = 0.96f;
        public const float MainEnterScale = 1.04f;

        public static bool AnimationsEnabled
        {
            get
            {
                string disabled = Environment.GetEnvironmentVariable("KING_DISABLE_ANIMATIONS");
                if (string.Equals(disabled, "1", StringComparison.OrdinalIgnoreCase)
                    || string.Equals(disabled, "true", StringComparison.OrdinalIgnoreCase))
                    return false;

                // SPI_GETCLIENTAREAANIMATION (0x1042) is the Windows "reduce
                // motion" preference. If it is unavailable, keep animations on.
                try
                {
                    int enabled = 1;
                    if (NativeMethods.SystemParametersInfo(0x1042, 0, ref enabled, 0))
                        return enabled != 0;
                }
                catch { }
                return true;
            }
        }

        public static float EaseOutCubic(float t)
        {
            if (t <= 0f) return 0f;
            if (t >= 1f) return 1f;
            float inv = 1f - t;
            // Quartic ease-out is intentionally a little softer than the
            // previous cubic curve while keeping the requested ease-out feel.
            return 1f - inv * inv * inv * inv;
        }

        public static Rectangle ScaleAroundCenter(Rectangle bounds, float scale)
        {
            int width = Math.Max(1, (int)Math.Round(bounds.Width * scale));
            int height = Math.Max(1, (int)Math.Round(bounds.Height * scale));
            return new Rectangle(bounds.Left + (bounds.Width - width) / 2,
                bounds.Top + (bounds.Height - height) / 2, width, height);
        }

        public static bool IsReducedMotion()
        {
            return !AnimationsEnabled;
        }
    }

    internal sealed class LauncherApplicationContext : ApplicationContext
    {
        private LoginForm _login;
        private KingForm _main;
        private readonly LoginMusic _music = new LoginMusic();
        private bool _transitioning;

        public LauncherApplicationContext()
        {
            _login = new LoginForm();
            _login.LoginSucceeded += LoginSucceeded;
            _login.FormClosed += LoginClosed;
            _login.Show();
        }

        private void LoginSucceeded(object sender, EventArgs e)
        {
            if (_transitioning) return;
            _transitioning = true;

            if (_main == null || _main.IsDisposed)
            {
                _main = new KingForm();
                _main.FormClosed += MainClosed;
                _main.ReturnToMainRequested += ReturnToLogin;
            }
            MainForm = _main;
            // Set opacity before Show() so the main window never flashes at
            // full opacity. OnShown still starts the existing worker thread.
            _main.Opacity = 0d;
            _main.Show();
            _main.PrepareForTransitionIn();
            _main.BeginTransitionIn(TransitionSettings.MainStaggerMs);

            if (!LauncherPreferences.SuppressLaunchMusic)
                _music.PlayOnce();

            _login.BeginTransitionOut(delegate
            {
                _login.Hide();
                _login.Close();
                _transitioning = false;
            });
        }

        private void ReturnToLogin(object sender, EventArgs e)
        {
            if (_transitioning || _main == null) return;
            _transitioning = true;
            _main.Hide();
            _login = new LoginForm();
            _login.LoginSucceeded += LoginSucceeded;
            _login.FormClosed += LoginClosed;
            _login.Show();
            _login.Activate();
            _transitioning = false;
        }

        private void LoginClosed(object sender, FormClosedEventArgs e)
        {
            if (_main == null && !_transitioning)
            {
                _music.Dispose();
                ExitThread();
            }
            else if (_main != null && !_main.Visible && !_transitioning)
            {
                _main.Show();
                _main.Activate();
            }
        }

        private void MainClosed(object sender, FormClosedEventArgs e)
        {
            _music.Dispose();
            if (_login != null && !_login.IsDisposed) _login.Close();
            ExitThread();
        }
    }

    internal sealed class GlassCardPanel : Panel
    {
        public GlassCardPanel()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint
                | ControlStyles.OptimizedDoubleBuffer | ControlStyles.SupportsTransparentBackColor, true);
            BackColor = Color.Transparent;
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            base.OnPaint(e);
            e.Graphics.SmoothingMode = SmoothingMode.AntiAlias;
            Rectangle card = new Rectangle(10, 10, Width - 21, Height - 21);
            using (GraphicsPath path = RoundedPath(card, 22))
            using (SolidBrush shadow = new SolidBrush(Color.FromArgb(95, 0, 0, 0)))
                e.Graphics.FillPath(shadow, path);
            card = new Rectangle(6, 6, Width - 13, Height - 13);
            using (GraphicsPath path = RoundedPath(card, 22))
            using (SolidBrush fill = new SolidBrush(Color.FromArgb(232, 20, 29, 35)))
                e.Graphics.FillPath(fill, path);
            using (GraphicsPath path = RoundedPath(card, 22))
            using (Pen edge = new Pen(Color.FromArgb(78, 112, 119), 1f))
                e.Graphics.DrawPath(edge, path);
        }

        private static GraphicsPath RoundedPath(Rectangle rect, int radius)
        {
            GraphicsPath path = new GraphicsPath();
            int d = radius * 2;
            path.AddArc(rect.Left, rect.Top, d, d, 180, 90);
            path.AddArc(rect.Right - d, rect.Top, d, d, 270, 90);
            path.AddArc(rect.Right - d, rect.Bottom - d, d, d, 0, 90);
            path.AddArc(rect.Left, rect.Bottom - d, d, d, 90, 90);
            path.CloseFigure();
            return path;
        }
    }

    internal sealed class RoundedInputPanel : Panel
    {
        public RoundedInputPanel()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint
                | ControlStyles.OptimizedDoubleBuffer, true);
            BackColor = Color.FromArgb(210, 25, 37, 43);
            Padding = new Padding(14, 8, 14, 6);
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            e.Graphics.SmoothingMode = SmoothingMode.AntiAlias;
            using (GraphicsPath path = new GraphicsPath())
            using (Pen pen = new Pen(Color.FromArgb(80, 99, 111), 1f))
            {
                int d = 16;
                path.AddArc(0, 0, d, d, 180, 90);
                path.AddArc(Width - d - 1, 0, d, d, 270, 90);
                path.AddArc(Width - d - 1, Height - d - 1, d, d, 0, 90);
                path.AddArc(0, Height - d - 1, d, d, 90, 90);
                path.CloseFigure();
                using (SolidBrush fill = new SolidBrush(BackColor))
                    e.Graphics.FillPath(fill, path);
                e.Graphics.DrawPath(pen, path);
            }
            base.OnPaint(e);
        }
    }

    internal sealed class LoginMusic : IDisposable
    {
        private const string Alias = "king_login_music";
        private readonly System.Windows.Forms.Timer _fadeTimer = new System.Windows.Forms.Timer();
        private readonly System.Windows.Forms.Timer _endTimer = new System.Windows.Forms.Timer();
        private string _tempPath;
        private DateTime _fadeStart;
        private int _fadeFrom;
        private int _fadeTo;
        private int _fadeDuration;
        private int _currentVolume;
        private bool _opened;
        private bool _played;
        private int _lengthMs;
        private DateTime _playStart;
        private Action _fadeCompleted;

        [DllImport("winmm.dll", CharSet = CharSet.Unicode)]
        private static extern int mciSendString(string command, StringBuilder returnValue,
            int returnLength, IntPtr callback);

        public LoginMusic()
        {
            _fadeTimer.Interval = 15;
            _fadeTimer.Tick += FadeTick;
            _endTimer.Interval = 50;
            _endTimer.Tick += EndTick;
        }

        public void PlayOnce()
        {
            if (_opened || _played) return;
            _played = true;
            if (!EnsureEmbeddedFile()) return;
            int result = mciSendString("open \"" + _tempPath + "\" type mpegvideo alias " + Alias,
                null, 0, IntPtr.Zero);
            if (result != 0) return;
            _opened = true;
            _currentVolume = 0;
            mciSendString("setaudio " + Alias + " volume to 0", null, 0, IntPtr.Zero);
            // Deliberately omit "repeat": this sound is one-shot per launcher run.
            mciSendString("play " + Alias, null, 0, IntPtr.Zero);
            _lengthMs = QueryLengthMs();
            _playStart = DateTime.UtcNow;
            if (_lengthMs > 900) _endTimer.Start();
            BeginFade(0, 1000, 1200, null);
        }

        public void FadeOut(int duration, Action completed)
        {
            if (!_opened)
            {
                if (completed != null) completed();
                return;
            }
            BeginFade(_currentVolume, 0, Math.Max(1, duration), delegate
            {
                _endTimer.Stop();
                mciSendString("stop " + Alias, null, 0, IntPtr.Zero);
                mciSendString("close " + Alias, null, 0, IntPtr.Zero);
                _opened = false;
                DeleteTempFile();
                if (completed != null) completed();
            });
        }

        public void Dispose()
        {
            _fadeTimer.Stop();
            _endTimer.Stop();
            if (_opened)
            {
                mciSendString("stop " + Alias, null, 0, IntPtr.Zero);
                mciSendString("close " + Alias, null, 0, IntPtr.Zero);
                _opened = false;
            }
            DeleteTempFile();
            _fadeTimer.Dispose();
            _endTimer.Dispose();
        }

        private int QueryLengthMs()
        {
            try
            {
                StringBuilder result = new StringBuilder(64);
                if (mciSendString("status " + Alias + " length", result,
                    result.Capacity, IntPtr.Zero) == 0)
                {
                    int length;
                    if (int.TryParse(result.ToString(), out length)) return length;
                }
            }
            catch { }
            return 0;
        }

        private void EndTick(object sender, EventArgs e)
        {
            if (!_opened || _lengthMs <= 0) return;
            double elapsed = (DateTime.UtcNow - _playStart).TotalMilliseconds;
            if (elapsed >= Math.Max(0, _lengthMs - 900))
            {
                _endTimer.Stop();
                FadeOut(900, null);
            }
        }

        private bool EnsureEmbeddedFile()
        {
            try
            {
                using (Stream input = Assembly.GetExecutingAssembly()
                    .GetManifestResourceStream("login_music.mp3"))
                {
                    if (input == null) return false;
                    _tempPath = Path.Combine(Path.GetTempPath(),
                        "king-login-music-" + Guid.NewGuid().ToString("N") + ".mp3");
                    using (FileStream output = new FileStream(_tempPath, FileMode.CreateNew,
                        FileAccess.Write, FileShare.Read))
                        input.CopyTo(output);
                    return true;
                }
            }
            catch
            {
                DeleteTempFile();
                return false;
            }
        }

        private void DeleteTempFile()
        {
            if (string.IsNullOrEmpty(_tempPath)) return;
            try { if (File.Exists(_tempPath)) File.Delete(_tempPath); }
            catch { }
            _tempPath = null;
        }

        private void BeginFade(int from, int to, int duration, Action completed)
        {
            _fadeFrom = from;
            _fadeTo = to;
            _fadeDuration = duration;
            _fadeCompleted = completed;
            _fadeStart = DateTime.UtcNow;
            _fadeTimer.Start();
        }

        private void FadeTick(object sender, EventArgs e)
        {
            float t = (float)(DateTime.UtcNow - _fadeStart).TotalMilliseconds / _fadeDuration;
            if (t > 1f) t = 1f;
            float eased = TransitionSettings.EaseOutCubic(t);
            int volume = (int)Math.Round(_fadeFrom + (_fadeTo - _fadeFrom) * eased);
            _currentVolume = volume;
            mciSendString("setaudio " + Alias + " volume to " + volume, null, 0, IntPtr.Zero);
            if (t >= 1f)
            {
                _fadeTimer.Stop();
                Action completed = _fadeCompleted;
                _fadeCompleted = null;
                if (completed != null) completed();
            }
        }
    }

    internal sealed class LoginForm : Form
    {
        private readonly Label _error = new Label();
        private readonly Button _login = new Button();
        private readonly System.Windows.Forms.Timer _transitionTimer = new System.Windows.Forms.Timer();
        private DateTime _transitionStart;
        private Rectangle _transitionBounds;
        private float _transitionStartScale;
        private float _transitionEndScale;
        private Action _transitionCompleted;
        private bool _animating;

        public event EventHandler LoginSucceeded;

        public LoginForm()
        {
            Text = "king 登录";
            Icon = LoadApplicationIcon();
            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.CenterScreen;
            ClientSize = new Size(560, 390);
            BackColor = Color.FromArgb(8, 16, 21);
            DoubleBuffered = true;
            KeyPreview = true;
            AcceptButton = _login;
            _transitionTimer.Interval = 10;
            _transitionTimer.Tick += TransitionTick;
            BuildUi();
        }

        private void BuildUi()
        {
            GlassCardPanel card = new GlassCardPanel
            {
                Location = new Point(62, 50),
                Size = new Size(436, 290),
                Anchor = AnchorStyles.None
            };
            Controls.Add(card);

            Label title = new Label
            {
                Text = "欢迎回来",
                AutoSize = true,
                ForeColor = Color.FromArgb(231, 240, 242),
                Font = new Font("Segoe UI Semibold", 23f),
                Location = new Point(35, 28),
                BackColor = Color.Transparent
            };
            card.Controls.Add(title);

            Label subtitle = new Label
            {
                Text = "KING  ·  OFFLINE LAUNCHER",
                AutoSize = true,
                ForeColor = Color.FromArgb(95, 211, 196),
                Font = new Font("Segoe UI Semibold", 9f),
                Location = new Point(39, 70),
                BackColor = Color.Transparent
            };
            card.Controls.Add(subtitle);

            _error.AutoSize = false;
            _error.Size = new Size(358, 52);
            _error.Location = new Point(39, 120);
            _error.ForeColor = Color.FromArgb(153, 177, 183);
            _error.Font = new Font("Segoe UI", 9.5f);
            _error.BackColor = Color.Transparent;
            _error.Text = "本地离线启动器已准备就绪\n点击下方按钮进入主界面";
            card.Controls.Add(_error);

            _login.Text = "进入启动器";
            _login.FlatStyle = FlatStyle.Flat;
            _login.FlatAppearance.BorderSize = 0;
            _login.BackColor = Color.FromArgb(59, 171, 160);
            _login.ForeColor = Color.FromArgb(8, 21, 25);
            _login.Font = new Font("Segoe UI Semibold", 10f);
            _login.Location = new Point(39, 205);
            _login.Size = new Size(358, 42);
            _login.Cursor = Cursors.Hand;
            _login.Click += LoginClick;
            card.Controls.Add(_login);

        }

        private void LoginClick(object sender, EventArgs e)
        {
            if (_animating) return;
            _animating = true;
            _login.Enabled = false;
            _error.Text = "正在进入启动器…";
            EventHandler handler = LoginSucceeded;
            if (handler != null) handler(this, EventArgs.Empty);
        }

        internal void BeginTransitionOut(Action completed)
        {
            _transitionCompleted = completed;
            if (!TransitionSettings.AnimationsEnabled)
            {
                completed();
                return;
            }
            _transitionStart = DateTime.UtcNow;
            _transitionBounds = Bounds;
            _transitionStartScale = 1f;
            _transitionEndScale = TransitionSettings.LoginExitScale;
            _transitionTimer.Start();
        }

        private void TransitionTick(object sender, EventArgs e)
        {
            float t = (float)(DateTime.UtcNow - _transitionStart).TotalMilliseconds / TransitionSettings.DurationMs;
            if (t > 1f) t = 1f;
            float eased = TransitionSettings.EaseOutCubic(t);
            float scale = _transitionStartScale + (_transitionEndScale - _transitionStartScale) * eased;
            Rectangle scaled = TransitionSettings.ScaleAroundCenter(_transitionBounds, scale);
            int yOffset = (int)Math.Round(-20d * eased);
            Bounds = new Rectangle(scaled.Left, scaled.Top + yOffset, scaled.Width, scaled.Height);
            Opacity = 1d - eased;
            if (t >= 1f)
            {
                _transitionTimer.Stop();
                Action done = _transitionCompleted;
                _transitionCompleted = null;
                if (done != null) done();
            }
        }

        private Icon LoadApplicationIcon()
        {
            try
            {
                string root = AppDomain.CurrentDomain.BaseDirectory;
                string path = Path.Combine(root, "assets", "app.ico");
                if (File.Exists(path)) return new Icon(path);
            }
            catch { }
            try
            {
                using (Stream stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("app.ico"))
                    return stream == null ? null : new Icon(stream);
            }
            catch { return null; }
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            base.OnPaint(e);
            using (LinearGradientBrush brush = new LinearGradientBrush(ClientRectangle,
                Color.FromArgb(8, 18, 24), Color.FromArgb(24, 65, 68), 35f))
                e.Graphics.FillRectangle(brush, ClientRectangle);
            using (SolidBrush glow = new SolidBrush(Color.FromArgb(20, 91, 209, 190)))
                e.Graphics.FillEllipse(glow, new Rectangle(-150, -120, 420, 320));
        }

        protected override void OnHandleCreated(EventArgs e)
        {
            base.OnHandleCreated(e);
            using (GraphicsPath path = new GraphicsPath())
            {
                int d = 24;
                path.AddArc(0, 0, d, d, 180, 90);
                path.AddArc(Width - d, 0, d, d, 270, 90);
                path.AddArc(Width - d, Height - d, d, d, 0, 90);
                path.AddArc(0, Height - d, d, d, 90, 90);
                path.CloseFigure();
                Region = new Region(path);
            }
        }
    }

    internal static class LauncherPreferences
    {
        private static string FilePath
        {
            get
            {
                string local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
                if (string.IsNullOrEmpty(local)) local = Path.GetTempPath();
                return Path.Combine(local, "king-launcher", "preferences.ini");
            }
        }

        public static bool SuppressLaunchMusic
        {
            get
            {
                try { return File.Exists(FilePath) && File.ReadAllText(FilePath).Trim() == "launch_music=0"; }
                catch { return false; }
            }
            set
            {
                try
                {
                    string path = FilePath;
                    Directory.CreateDirectory(Path.GetDirectoryName(path));
                    File.WriteAllText(path, value ? "launch_music=0" : "launch_music=1");
                }
                catch { }
            }
        }
    }

    internal sealed class KingForm : Form
    {
        private const int ArtworkOverflow = 220;
        private const int ArtBoxLeft = ArtworkOverflow;
        private const int ArtBoxTop = 0;
        private const int ArtBoxWidth = 580;
        private const int ArtBoxHeight = 680;
        private const int ArtPictureTop = 24;
        private const int ArtPictureHeight = 650;
        private const int ArtworkShiftX = -240;
        private const int ArtworkShiftY = 55;
        private const int ArtworkBottomMargin = 14;
        private const int SidePanelWidth = 500;

        private static readonly Color ColorOk = Color.FromArgb(86, 208, 196);
        private static readonly Color ColorWait = Color.FromArgb(233, 184, 104);
        private static readonly Color ColorError = Color.FromArgb(236, 120, 103);
        private static readonly Color ColorText = Color.FromArgb(228, 235, 239);
        private static readonly Color ColorMuted = Color.FromArgb(150, 170, 182);
        private static readonly Color ColorSurface = Color.FromArgb(18, 23, 29);
        private static readonly Color ColorSurface2 = Color.FromArgb(30, 38, 45);

        private readonly string _root = ResolveRoot();
        private readonly object _gate = new object();
        private readonly Label _statusTitle = new Label();
        private readonly Label _statusDetail = new Label();
        private readonly Label _statusTime = new Label();
        private readonly Panel _statusBar = new Panel();
        private readonly Button _audioToggleButton = new Button();
        private readonly Button _backButton = new Button();
        private readonly Button _exitButton = new Button();
        private readonly System.Windows.Forms.Timer _clock = new System.Windows.Forms.Timer();
        private readonly System.Windows.Forms.Timer _transitionTimer = new System.Windows.Forms.Timer();
        private bool _suppressLaunchMusic;

        internal event EventHandler ReturnToMainRequested;

        private ArtworkPanel _artwork;
        private OfflineSession _session;
        private SharedPayloadSession _payloadSession;
        private Thread _worker;
        private volatile bool _closing;
        private volatile bool _allowClose;
        private string _bsgPath;
        private DateTime _transitionStart;
        private Rectangle _transitionFinalBounds;
        private int _transitionDelayMs;
        private bool _transitionStarted;

        private static string ResolveRoot()
        {
            string bin = AppDomain.CurrentDomain.BaseDirectory
                .TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            string direct = Path.Combine(bin, "payload");
            if (Directory.Exists(direct)) return bin;
            DirectoryInfo parent = Directory.GetParent(bin);
            if (parent != null && Directory.Exists(Path.Combine(parent.FullName, "payload")))
                return parent.FullName;
            return bin;
        }

        public KingForm()
        {
            Text = "king";
            Icon = LoadApplicationIcon();
            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.Manual;
            ClientSize = new Size(ArtBoxLeft + ArtBoxWidth + SidePanelWidth,
                ArtBoxHeight + ArtworkBottomMargin);
            BackColor = Color.FromArgb(15, 19, 24);
            DoubleBuffered = true;

            _transitionTimer.Interval = 15;
            _transitionTimer.Tick += TransitionTick;

            _suppressLaunchMusic = LauncherPreferences.SuppressLaunchMusic;
            BuildUi();
            SetState("准备中", "正在检查 BsgLauncher 与内存载荷。", ColorWait);
        }

        internal void PrepareForTransitionIn()
        {
            _transitionFinalBounds = Bounds;
            if (!TransitionSettings.AnimationsEnabled)
            {
                Opacity = 1d;
                return;
            }

            // A small bounds interpolation is the WinForms equivalent of a
            // retained-mode scale transform. It is deliberately subtle so the
            // existing irregular region never feels like it is being reflowed.
            Bounds = TransitionSettings.ScaleAroundCenter(_transitionFinalBounds,
                TransitionSettings.MainEnterScale);
            Location = new Point(Location.X, Location.Y + 20);
            Opacity = 0d;
        }

        internal void BeginTransitionIn(int delayMs)
        {
            if (!TransitionSettings.AnimationsEnabled)
            {
                Bounds = _transitionFinalBounds;
                Opacity = 1d;
                return;
            }
            _transitionDelayMs = Math.Max(0, delayMs);
            _transitionStart = DateTime.UtcNow;
            _transitionStarted = false;
            _transitionTimer.Start();
        }

        private void TransitionTick(object sender, EventArgs e)
        {
            double elapsed = (DateTime.UtcNow - _transitionStart).TotalMilliseconds;
            if (!_transitionStarted)
            {
                if (elapsed < _transitionDelayMs) return;
                _transitionStarted = true;
                _transitionStart = DateTime.UtcNow;
                elapsed = 0d;
            }

            float t = (float)(elapsed / TransitionSettings.DurationMs);
            if (t > 1f) t = 1f;
            float eased = TransitionSettings.EaseOutCubic(t);
            float scale = TransitionSettings.MainEnterScale
                + (1f - TransitionSettings.MainEnterScale) * eased;
            Rectangle scaled = TransitionSettings.ScaleAroundCenter(_transitionFinalBounds, scale);
            int yOffset = (int)Math.Round(20d * (1d - eased));
            Bounds = new Rectangle(scaled.Left, scaled.Top + yOffset,
                scaled.Width, scaled.Height);
            Opacity = eased;
            if (t >= 1f)
            {
                _transitionTimer.Stop();
                Bounds = _transitionFinalBounds;
                Opacity = 1d;
                RebuildWindowRegion();
            }
        }

        private void BuildUi()
        {
            Rectangle artBox = new Rectangle(ArtBoxLeft, ArtBoxTop,
                ArtBoxWidth, ArtBoxHeight);
            Rectangle artPictureBox = new Rectangle(ArtBoxLeft, ArtBoxTop + ArtPictureTop,
                ArtBoxWidth, ArtPictureHeight);
            Image artwork = LoadArtwork(Path.Combine(_root, "assets", "zlyq_isnet.png"));
            Image rightArtwork = LoadArtwork(
                Path.Combine(_root, "assets", "right_meme.png"), "right_meme.png");
            ArtworkPanel art = new ArtworkPanel(artwork, artBox, artPictureBox,
                ArtworkShiftX, ArtworkShiftY)
            {
                Location = new Point(0, 0),
                Size = new Size(ArtBoxLeft + ArtBoxWidth, ClientSize.Height),
                TabStop = false
            };
            art.Anchor = AnchorStyles.Left | AnchorStyles.Top | AnchorStyles.Bottom;
            Controls.Add(art);
            _artwork = art;
            EnableDrag(art);

            Panel panel = new RightImagePanel(rightArtwork)
            {
                Location = new Point(ArtBoxLeft + ArtBoxWidth, ArtBoxTop),
                Size = new Size(SidePanelWidth, ArtBoxHeight),
                BackColor = ColorSurface
            };
            panel.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
            Controls.Add(panel);
            panel.BringToFront();
            EnableDrag(panel);

            Button close = new Button
            {
                Text = "×",
                FlatStyle = FlatStyle.Flat,
                ForeColor = Color.Silver,
                BackColor = Color.Transparent,
                Font = new Font("Segoe UI", 18),
                Size = new Size(42, 38),
                Location = new Point(panel.Width - 62, 16),
                TabStop = false
            };
            close.FlatAppearance.BorderSize = 0;
            close.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            close.Click += delegate { Close(); };
            panel.Controls.Add(close);

            Label title = new Label
            {
                Text = "king",
                AutoSize = true,
                ForeColor = ColorText,
                Font = new Font("Microsoft YaHei UI", 31, FontStyle.Bold),
                Location = new Point(38, 42),
                BackColor = Color.Transparent
            };
            panel.Controls.Add(title);
            EnableDrag(title);

            Label subtitle = new Label
            {
                Text = "OFFLINE",
                AutoSize = true,
                ForeColor = ColorOk,
                Font = new Font("Microsoft YaHei UI", 9.5f, FontStyle.Bold),
                Location = new Point(42, 112),
                BackColor = Color.Transparent
            };
            panel.Controls.Add(subtitle);
            EnableDrag(subtitle);

            Panel rule = new Panel
            {
                BackColor = Color.FromArgb(40, 58, 64),
                Location = new Point(40, 150),
                Size = new Size(420, 1),
                TabStop = false
            };
            panel.Controls.Add(rule);

            Label statusCaption = new Label
            {
                Text = "STATUS",
                AutoSize = true,
                ForeColor = Color.FromArgb(104, 132, 141),
                Font = new Font("Microsoft YaHei UI", 8, FontStyle.Bold),
                Location = new Point(40, 182),
                BackColor = Color.Transparent
            };
            panel.Controls.Add(statusCaption);
            EnableDrag(statusCaption);

            _statusBar.Location = new Point(40, 224);
            _statusBar.Size = new Size(3, 28);
            _statusBar.BackColor = ColorOk;
            _statusBar.TabStop = false;
            panel.Controls.Add(_statusBar);

            _statusTitle.AutoSize = false;
            _statusTitle.Location = new Point(55, 217);
            _statusTitle.Size = new Size(405, 40);
            _statusTitle.ForeColor = ColorText;
            _statusTitle.BackColor = Color.Transparent;
            _statusTitle.Font = new Font("Microsoft YaHei UI", 15.5f, FontStyle.Bold);
            _statusTitle.AutoEllipsis = true;
            panel.Controls.Add(_statusTitle);
            EnableDrag(_statusTitle);

            _statusDetail.AutoSize = false;
            _statusDetail.Location = new Point(55, 260);
            _statusDetail.Size = new Size(405, 76);
            _statusDetail.ForeColor = ColorMuted;
            _statusDetail.BackColor = Color.Transparent;
            _statusDetail.Font = new Font("Microsoft YaHei UI", 9.5f);
            panel.Controls.Add(_statusDetail);
            EnableDrag(_statusDetail);

            _statusTime.AutoSize = false;
            _statusTime.Location = new Point(55, 340);
            _statusTime.Size = new Size(200, 22);
            _statusTime.ForeColor = Color.FromArgb(106, 126, 136);
            _statusTime.BackColor = Color.Transparent;
            _statusTime.Font = new Font("Segoe UI", 9);
            panel.Controls.Add(_statusTime);
            EnableDrag(_statusTime);

            Label note = new Label
            {
            Text = "打开 BsgLauncher 后自动准备内存载荷。\n退出游戏并关闭 BsgLauncher 后自动释放内存。\n不向游戏目录写入 DLL 或配置文件。",
                AutoSize = true,
                ForeColor = Color.FromArgb(108, 124, 134),
                Font = new Font("Microsoft YaHei UI", 9),
                Location = new Point(40, 470),
                BackColor = Color.Transparent
            };
            panel.Controls.Add(note);
            EnableDrag(note);

            _backButton.Text = "返回主界面";
            _backButton.FlatStyle = FlatStyle.Flat;
            _backButton.FlatAppearance.BorderSize = 0;
            _backButton.BackColor = Color.Transparent;
            _backButton.ForeColor = Color.FromArgb(170, 194, 198);
            _backButton.Font = new Font("Segoe UI", 9);
            _backButton.Location = new Point(18, 16);
            _backButton.Size = new Size(112, 30);
            _backButton.Cursor = Cursors.Hand;
            _backButton.Click += ReturnToMainClick;
            panel.Controls.Add(_backButton);

            _audioToggleButton.Location = new Point(40, panel.Height - 112);
            _audioToggleButton.Size = new Size(420, 34);
            _audioToggleButton.FlatStyle = FlatStyle.Flat;
            _audioToggleButton.FlatAppearance.BorderColor = Color.FromArgb(66, 82, 91);
            _audioToggleButton.BackColor = ColorSurface2;
            _audioToggleButton.ForeColor = Color.Gainsboro;
            _audioToggleButton.Font = new Font("Segoe UI", 8.5f);
            _audioToggleButton.Click += ToggleLaunchMusicClick;
            panel.Controls.Add(_audioToggleButton);
            UpdateAudioToggleText();

            _exitButton.Text = "退出";
            _exitButton.Location = new Point(40, panel.Height - 60);
            _exitButton.Size = new Size(420, 42);
            _exitButton.FlatStyle = FlatStyle.Flat;
            _exitButton.BackColor = ColorSurface2;
            _exitButton.ForeColor = Color.Gainsboro;
            _exitButton.Font = new Font("Segoe UI", 9);
            _exitButton.FlatAppearance.BorderColor = Color.FromArgb(66, 82, 91);
            _exitButton.Click += delegate { Close(); };
            panel.Controls.Add(_exitButton);

            _clock.Interval = 1000;
            _clock.Tick += delegate
            {
                _statusTime.Text = DateTime.Now.ToString("HH:mm:ss");
            };
            _clock.Start();

            panel.ResumeLayout(true);
        }

        private void ToggleLaunchMusicClick(object sender, EventArgs e)
        {
            _suppressLaunchMusic = !_suppressLaunchMusic;
            LauncherPreferences.SuppressLaunchMusic = _suppressLaunchMusic;
            UpdateAudioToggleText();
        }

        private void UpdateAudioToggleText()
        {
            _audioToggleButton.Text = _suppressLaunchMusic
                ? "已设置：以后启动不播放音频（点击恢复）"
                : "以后启动不播放音频";
        }

        private void ReturnToMainClick(object sender, EventArgs e)
        {
            EventHandler handler = ReturnToMainRequested;
            if (handler != null) handler(this, EventArgs.Empty);
        }

        private static void EnableDrag(Control control)
        {
            control.MouseDown += delegate(object sender, MouseEventArgs e)
            {
                if (e.Button != MouseButtons.Left) return;
                Control c = (Control)sender;
                Point screen = c.PointToScreen(e.Location);
                Form form = c.FindForm();
                if (form == null) return;
                form.Tag = new Point(screen.X - form.Left, screen.Y - form.Top);
            };
            control.MouseMove += delegate(object sender, MouseEventArgs e)
            {
                if (e.Button != MouseButtons.Left) return;
                Control c = (Control)sender;
                Form form = c.FindForm();
                if (form == null || !(form.Tag is Point)) return;
                Point offset = (Point)form.Tag;
                Point screen = c.PointToScreen(e.Location);
                form.Location = new Point(screen.X - offset.X, screen.Y - offset.Y);
            };
        }

        private static Image LoadArtwork(string path)
        {
            return LoadArtwork(path, "zlyq_isnet.png");
        }

        private static Image LoadArtwork(string path, string resourceName)
        {
            try
            {
                if (File.Exists(path))
                {
                    using (FileStream stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
                    using (Image image = Image.FromStream(stream))
                        return new Bitmap(image);
                }
            }
            catch { }

            try
            {
                using (Stream stream = Assembly.GetExecutingAssembly()
                    .GetManifestResourceStream(resourceName))
                {
                    if (stream == null) return null;
                    using (Image image = Image.FromStream(stream))
                        return new Bitmap(image);
                }
            }
            catch
            {
                return null;
            }
        }

        private Icon LoadApplicationIcon()
        {
            try
            {
                string path = Path.Combine(_root, "assets", "app.ico");
                if (File.Exists(path))
                {
                    using (FileStream stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
                    using (Icon icon = new Icon(stream))
                        return (Icon)icon.Clone();
                }
            }
            catch { }

            try
            {
                using (Stream stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("app.ico"))
                {
                    if (stream == null) return null;
                    using (Icon icon = new Icon(stream))
                        return (Icon)icon.Clone();
                }
            }
            catch
            {
                return null;
            }
        }

        protected override void OnHandleCreated(EventArgs e)
        {
            base.OnHandleCreated(e);
            RebuildWindowRegion();
        }

        private void RebuildWindowRegion()
        {
            if (_artwork == null) return;
            Region region = _artwork.CreateWindowRegion(new Rectangle(ArtBoxLeft, ArtBoxTop,
                ArtBoxWidth + SidePanelWidth, ArtBoxHeight));
            Region = region;
        }

        protected override void OnLoad(EventArgs e)
        {
            base.OnLoad(e);
            Rectangle area = Screen.FromPoint(Cursor.Position).WorkingArea;
            int uiWidth = ArtBoxWidth + SidePanelWidth;
            int x = area.Left + (area.Width - uiWidth) / 2 - ArtBoxLeft;
            int y = area.Top + (area.Height - ArtBoxHeight) / 2 - ArtBoxTop;
            if (x + Width > area.Right) x = area.Right - Width;
            if (x < area.Left) x = area.Left;
            if (y + Height > area.Bottom) y = area.Bottom - Height;
            if (y < area.Top) y = area.Top;
            Location = new Point(x, y);
        }

        protected override void OnShown(EventArgs e)
        {
            base.OnShown(e);
            if (_worker != null && _worker.IsAlive) return;
            _worker = new Thread(MemoryWorkerLoop);
            _worker.IsBackground = true;
            _worker.Name = "king-memory-worker";
            _worker.Start();
        }

        private void MemoryWorkerLoop()
        {
            string legacyBypassPath = null;
            HashSet<int> attempted = new HashSet<int>();
            bool sawBsgLauncher = false;
            bool sawGameProcess = false;
            DateTime? gameGoneSince = null;
            string error = null;

            try
            {
                // Finish recovering a mount left by the older file-based
                // launcher. This is upgrade cleanup only; the new payload never
                // writes runtime files into the game directory.
                string oldGameRoot;
                string oldBackupRoot;
                if (ActiveSession.TryLoad(out oldGameRoot, out oldBackupRoot))
                {
                    while (!_closing && GameProcesses.Any())
                    {
                        SetState("游戏正在运行", "等待游戏退出后恢复上次文件挂载。", ColorWait);
                        Thread.Sleep(500);
                    }
                    if (_closing) return;
                    SetState("正在恢复上次文件", "检测到旧版未完成的挂载，正在恢复原始文件。", ColorWait);
                    if (!OfflineSession.RestoreFromBackup(oldGameRoot, oldBackupRoot, out error))
                    {
                        SetState("恢复失败", error ?? "请退出游戏和 BsgLauncher 后重试。", ColorError);
                        return;
                    }
                    ActiveSession.Clear();
                }

                if (_closing) return;
                _bsgPath = GamePaths.FindBsgLauncher();
                if (string.IsNullOrEmpty(_bsgPath))
                {
                    SetState("未找到 BsgLauncher",
                        "未找到默认路径下的 BsgLauncher.exe，请确认游戏安装位置。", ColorError);
                    return;
                }

                string deployRoot = Path.GetDirectoryName(_bsgPath);
                if (BsgProcesses.Any(_bsgPath) || GameProcesses.Any())
                {
                    SetState("请先退出游戏", "请退出游戏和 BsgLauncher；关闭后启动器会自动准备仅内存载荷。", ColorWait);
                    DateTime? quietSince = null;
                    while (!_closing)
                    {
                        if (BsgProcesses.Any(_bsgPath) || GameProcesses.Any())
                            quietSince = null;
                        else
                        {
                            if (!quietSince.HasValue) quietSince = DateTime.UtcNow;
                            else if ((DateTime.UtcNow - quietSince.Value).TotalSeconds >= 2.0)
                                break;
                        }
                        Thread.Sleep(300);
                    }
                    if (_closing) return;
                }

                SetState("正在准备内存载荷", "正在解压内嵌 payload 并建立共享内存。", ColorWait);
                // Use the proven legacy payload. Stage it next to BsgLauncher
                // (the old bypass resolves TarkovAddons.dll and ta/ from its
                // own directory) but leave the game's original
                // vk_swiftshader.dll untouched so CEF can load the login page.
                LegacyPayload.Deploy(deployRoot);
                legacyBypassPath = Path.Combine(deployRoot, "TarkovLauncherBypass.dll");
                if (!File.Exists(legacyBypassPath))
                    throw new FileNotFoundException("TarkovLauncherBypass.dll", legacyBypassPath);

                SetState("King已挂载", "仅内存模式已就绪；请启动 BsgLauncher.exe。", ColorOk);
                while (!_closing)
                {
                    List<Process> launchers = BsgProcesses.Find(_bsgPath);
                    if (launchers.Count > 0)
                    {
                        sawBsgLauncher = true;
                        // BsgLauncher spawns CEF renderer/utility children with
                        // the same executable name. Only the earliest process is
                        // the browser/host; injecting the children hangs CEF and
                        // makes the launcher window freeze.
                        int mainIndex = 0;
                        DateTime mainStart = DateTime.MaxValue;
                        for (int i = 0; i < launchers.Count; ++i)
                        {
                            try
                            {
                                DateTime started = launchers[i].StartTime;
                                if (started < mainStart)
                                {
                                    mainStart = started;
                                    mainIndex = i;
                                }
                            }
                            catch { }
                        }
                        Process mainLauncher = launchers[mainIndex];
                        int mainPid;
                        try { mainPid = mainLauncher.Id; }
                        catch { mainPid = 0; }
                        bool mainReady = false;
                        try
                        {
                            mainLauncher.Refresh();
                            // Process.StartTime is local time; mixing it with
                            // UtcNow made the age negative in UTC+8 and kept
                            // the process from ever becoming ready.
                            double age = (DateTime.Now - mainLauncher.StartTime).TotalSeconds;
                            // Do not inject into the loader's hottest startup
                            // window. Wait for the login window to exist (or a
                            // bounded fallback) so stage1 runs after CEF/loader
                            // initialization has settled.
                            mainReady = age >= 1.5
                                && (mainLauncher.MainWindowHandle != IntPtr.Zero || age >= 5.0);
                        }
                        catch { mainReady = true; }
                        if (mainReady && mainPid != 0 && !attempted.Contains(mainPid))
                        {
                            attempted.Add(mainPid);
                            string injectError;
                            if (DllInjector.Inject(mainLauncher, legacyBypassPath, out injectError))
                            {
                                SetState("BsgLauncher 已启动", "King已挂载（仅内存）；等待登录完成。", ColorOk);
                            }
                            else
                            {
                                SetState("注入失败", injectError ?? "请关闭 BsgLauncher 后重试。", ColorError);
                            }
                        }
                        foreach (Process process in launchers) process.Dispose();
                    }
                    else if (sawBsgLauncher && !sawGameProcess)
                    {
                        sawBsgLauncher = false;
                        attempted.Clear();
                        SetState("等待 BsgLauncher 启动", "King已挂载（仅内存）；请启动 BsgLauncher.exe。", ColorOk);
                    }

                    bool gameRunning = GameProcesses.Any();
                    if (gameRunning)
                    {
                        sawGameProcess = true;
                        gameGoneSince = null;
                        SetState("游戏正在运行", "King已挂载（仅内存）；退出游戏后自动释放。", ColorOk);
                    }
                    else if (sawGameProcess)
                    {
                        if (!gameGoneSince.HasValue)
                            gameGoneSince = DateTime.UtcNow;
                        else if ((DateTime.UtcNow - gameGoneSince.Value).TotalSeconds >= 2.0)
                            break;
                    }
                    Thread.Sleep(150);
                }

                if (_closing && !sawGameProcess) return;
                if (sawGameProcess)
                {
                    SetState("游戏已退出", "正在释放内存载荷并关闭会话。", ColorWait);
                    if (!string.IsNullOrEmpty(_bsgPath)) BsgProcesses.KillAll(_bsgPath);
                    Thread.Sleep(300);
                    SetState("已释放", "内存载荷已释放，可以关闭启动器。", ColorOk);
                }
            }
            catch (Exception ex)
            {
                SetState("内存加载失败", ex.Message, ColorError);
            }
            finally
            {
                if (_closing)
                {
                    bool hasSession;
                    lock (_gate) { hasSession = _session != null; }
                    if (hasSession)
                        _closing = false;
                    else
                        RequestCloseFromWorker();
                }
            }
        }

        private void WorkerLoop()
        {
            OfflineSession session = null;
            bool sawBsgLauncher = false;
            bool sawGameWindow = false;
            bool sawGameProcess = false;
            bool announcedLaunch = false;
            bool announcedRunning = false;
            bool announcedGameRunning = false;
            DateTime? noProcessSince = null;
            DateTime? noMainWindowSince = null;
            DateTime? noGameSince = null;
            string error = null;

            try
            {
                // Recover a session interrupted by a previous launcher shutdown first.
                string oldGameRoot;
                string oldBackupRoot;
                if (ActiveSession.TryLoad(out oldGameRoot, out oldBackupRoot))
                {
                    while (!_closing && GameProcesses.Any())
                    {
                        SetState("游戏正在运行", "等待游戏退出后恢复上次挂载。", ColorWait);
                        Thread.Sleep(500);
                    }
                    if (_closing) return;
                    SetState("正在恢复上次文件", "检测到未完成的挂载，正在恢复原始文件。", ColorWait);
                    if (!OfflineSession.RestoreFromBackup(oldGameRoot, oldBackupRoot, out error))
                    {
                        SetState("恢复失败", error ?? "请退出游戏和 BsgLauncher 后重试。", ColorError);
                        return;
                    }
                    ActiveSession.Clear();
                }

                if (_closing) return;

                _bsgPath = GamePaths.FindBsgLauncher();
                if (string.IsNullOrEmpty(_bsgPath))
                {
                    SetState("未找到 BsgLauncher",
                        "未找到默认路径下的 BsgLauncher.exe，请确认游戏安装位置。", ColorError);
                    return;
                }

                string gameRoot = Path.GetDirectoryName(_bsgPath);
                string payloadRoot = Path.Combine(_root, "payload");

                if (BsgProcesses.Any(_bsgPath) || GameProcesses.Any())
                {
                    bool gameRunningFirst = GameProcesses.Any();
                    SetState(gameRunningFirst ? "游戏正在运行" : "BsgLauncher 正在运行",
                        "请先退出游戏和 BsgLauncher；关闭后启动器会自动挂载。", ColorWait);
                    DateTime? quietSince = null;
                    while (!_closing)
                    {
                        if (BsgProcesses.Any(_bsgPath) || GameProcesses.Any())
                        {
                            quietSince = null;
                        }
                        else
                        {
                            if (!quietSince.HasValue) quietSince = DateTime.UtcNow;
                            else if ((DateTime.UtcNow - quietSince.Value).TotalSeconds >= 2.0)
                                break;
                        }
                        Thread.Sleep(300);
                    }
                    if (_closing) return;
                }

                SetState("正在挂载", "正在备份原始文件并写入外挂文件。", ColorWait);
                session = new OfflineSession(gameRoot, payloadRoot);
                session.StagePayload();
                lock (_gate) { _session = session; }

                SetState("King已挂载", "等待 BsgLauncher.exe 启动；启动后自动生效。", ColorOk);

                while (!_closing)
                {
                    bool any;
                    bool gameWindow;
                    BsgProcesses.Inspect(_bsgPath, out any, out gameWindow);
                    bool gameRunning = GameProcesses.Any();

                    if (any)
                    {
                        sawBsgLauncher = true;
                        noProcessSince = null;
                    }
                    else if (!noProcessSince.HasValue)
                    {
                        noProcessSince = DateTime.UtcNow;
                    }

                    if (gameWindow)
                    {
                        sawGameWindow = true;
                        noMainWindowSince = null;
                    }
                    else if (sawGameWindow && !noMainWindowSince.HasValue)
                    {
                        noMainWindowSince = DateTime.UtcNow;
                    }

                    if (gameRunning)
                    {
                        sawGameProcess = true;
                        noGameSince = null;
                    }
                    else if (sawGameProcess && !noGameSince.HasValue)
                    {
                        noGameSince = DateTime.UtcNow;
                    }

                    if (any && !announcedLaunch)
                    {
                        announcedLaunch = true;
                        SetState("BsgLauncher 已启动", "等待登录完成，随后自动生效。", ColorOk);
                    }
                    if (gameWindow && !announcedRunning)
                    {
                        announcedRunning = true;
                        SetState("BsgLauncher 正在运行",
                            "King已挂载；退出游戏并关闭 BsgLauncher 后自动恢复文件。", ColorOk);
                    }
                    if (gameRunning && !announcedGameRunning)
                    {
                        announcedGameRunning = true;
                        SetState("游戏正在运行",
                            "King已挂载；退出游戏并关闭 BsgLauncher 后自动恢复文件。", ColorOk);
                    }

                    if (sawGameProcess)
                    {
                        if (!any && !gameRunning && noProcessSince.HasValue && noGameSince.HasValue)
                        {
                            DateTime bothGoneSince = noProcessSince.Value > noGameSince.Value
                                ? noProcessSince.Value : noGameSince.Value;
                            if ((DateTime.UtcNow - bothGoneSince).TotalSeconds >= 2.0)
                                break;
                        }
                    }
                    else if (sawGameWindow)
                    {
                        if (!any && noProcessSince.HasValue &&
                            (DateTime.UtcNow - noProcessSince.Value).TotalSeconds >= 2.0)
                            break;
                        if (!gameWindow && noMainWindowSince.HasValue &&
                            (DateTime.UtcNow - noMainWindowSince.Value).TotalSeconds >= 10.0)
                            break;
                    }
                    else if (sawBsgLauncher && !any && !gameRunning && noProcessSince.HasValue &&
                        (DateTime.UtcNow - noProcessSince.Value).TotalSeconds >= 8.0)
                    {
                        break;
                    }

                    Thread.Sleep(300);
                }

                if (_closing)
                {
                    SetState("正在恢复并退出", "正在恢复原始文件。", ColorWait);
                    if (!RestoreWithRetry(session, out error))
                    {
                        SetState("恢复失败", error ?? "请退出游戏和 BsgLauncher 后重试。", ColorError);
                        return;
                    }
                    lock (_gate) { _session = null; }
                    session = null;
                    ActiveSession.Clear();
                    return;
                }

                if (sawBsgLauncher)
                {
                    SetState(sawGameProcess ? "游戏已退出" : "BsgLauncher 已关闭",
                        "正在恢复原始文件。", ColorWait);
                    if (BsgProcesses.Any(_bsgPath))
                    {
                        BsgProcesses.KillAll(_bsgPath);
                        Thread.Sleep(500);
                    }
                    if (!RestoreWithRetry(session, out error))
                    {
                        SetState("恢复失败", error ?? "请退出游戏和 BsgLauncher 后重试。", ColorError);
                        return;
                    }
                    lock (_gate) { _session = null; }
                    session = null;
                    ActiveSession.Clear();
                    SetState("文件已恢复", "可以关闭启动器；下次使用请重新打开。", ColorOk);
                }
            }
            catch (Exception ex)
            {
                if (session != null)
                {
                    if (RestoreWithRetry(session, out error))
                    {
                        lock (_gate) { _session = null; }
                        session = null;
                        ActiveSession.Clear();
                        SetState("挂载失败，文件已恢复", ex.Message, ColorError);
                    }
                    else
                    {
                        SetState("挂载失败，恢复未完成",
                            ex.Message + " " + (error ?? string.Empty), ColorError);
                    }
                }
                else
                {
                    SetState("启动器错误", ex.Message, ColorError);
                }
            }
            finally
            {
                if (_closing)
                {
                    bool hasSession;
                    lock (_gate) { hasSession = _session != null; }
                    if (hasSession)
                        _closing = false;
                    else
                        RequestCloseFromWorker();
                }
            }
        }

        private bool RestoreWithRetry(OfflineSession session, out string error)
        {
            error = null;
            if (session == null) return true;
            for (int attempt = 0; attempt < 240; ++attempt)
            {
                // Never restore while the game still holds TarkovAddons.dll.
                if (GameProcesses.Any())
                {
                    Thread.Sleep(500);
                    continue;
                }
                if (OfflineSession.RestoreFromBackup(session.GameRoot, session.BackupRoot, out error))
                    return true;

                // If leftovers from BsgLauncher still hold files, let its process
                // finish, then retry. A live game process is left alone.
                if (_bsgPath != null && BsgProcesses.Any(_bsgPath))
                {
                    BsgProcesses.KillAll(_bsgPath);
                    Thread.Sleep(500);
                }
                else
                {
                    Thread.Sleep(350);
                }
            }
            return false;
        }

        private void RequestCloseFromWorker()
        {
            try
            {
                if (!IsHandleCreated || IsDisposed) return;
                BeginInvoke((Action)delegate
                {
                    _allowClose = true;
                    Close();
                });
            }
            catch { }
        }

        private void SetState(string title, string detail, Color color)
        {
            if (!IsHandleCreated)
                return;
            try
            {
                BeginInvoke((Action)delegate
                {
                    if (IsDisposed) return;
                    _statusTitle.Text = title ?? string.Empty;
                    _statusDetail.Text = detail ?? string.Empty;
                    _statusTime.Text = DateTime.Now.ToString("HH:mm:ss");
                    _statusBar.BackColor = color;
                });
            }
            catch { }
        }

        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            if (_allowClose)
            {
                base.OnFormClosing(e);
                return;
            }

            if (_closing)
            {
                e.Cancel = true;
                return;
            }

            OfflineSession mounted;
            SharedPayloadSession payloadSession;
            lock (_gate) { mounted = _session; payloadSession = _payloadSession; }
            if ((mounted != null || payloadSession != null)
                && ((!string.IsNullOrEmpty(_bsgPath) && BsgProcesses.Any(_bsgPath))
                || GameProcesses.Any()))
            {
                e.Cancel = true;
                bool gameRunningNow = GameProcesses.Any();
                SetState(gameRunningNow ? "游戏正在运行" : "BsgLauncher 正在运行",
                    "退出游戏并关闭 BsgLauncher 后会自动完成清理，再关闭启动器。", ColorWait);
                return;
            }

            if (_worker != null && _worker.IsAlive)
            {
                e.Cancel = true;
                _closing = true;
                SetState("正在退出", "正在清理并关闭启动器。", ColorWait);
                return;
            }

            OfflineSession session;
            lock (_gate) { session = _session; }
            if (session != null)
            {
                string error;
                if (!RestoreWithRetry(session, out error))
                {
                    e.Cancel = true;
                    SetState("恢复失败", error ?? "请退出游戏和 BsgLauncher 后重试。", ColorError);
                    return;
                }
                lock (_gate) { _session = null; }
                ActiveSession.Clear();
            }

            base.OnFormClosing(e);
        }

        protected override void OnFormClosed(FormClosedEventArgs e)
        {
            base.OnFormClosed(e);
        }
    }

    internal static class LauncherSelfTest
    {
        public static int Run()
        {
            string root = Path.Combine(Path.GetTempPath(), "ta-launcher-test-" + Guid.NewGuid().ToString("N"));
            string payload = Path.Combine(root, "payload");
            string game = Path.Combine(root, "game");
            string markerRoot = Path.Combine(root, "marker");
            Directory.CreateDirectory(payload);
            Directory.CreateDirectory(game);
            Directory.CreateDirectory(Path.Combine(payload, "ta"));
            Directory.CreateDirectory(Path.Combine(game, "ta"));

            string target = Path.Combine(game, "TarkovAddons.dll");
            string source = Path.Combine(payload, "TarkovAddons.dll");
            string bypassTarget = Path.Combine(game, "TarkovLauncherBypass.dll");
            string bypassSource = Path.Combine(payload, "TarkovLauncherBypass.dll");
            string taTarget = Path.Combine(game, "ta", "launcher.cfg");
            string taSource = Path.Combine(payload, "ta", "launcher.cfg");
            string pdb = Path.Combine(payload, "TarkovAddons.pdb");

            File.WriteAllText(target, "original");
            File.WriteAllText(source, "patched");
            File.WriteAllText(bypassSource, "bypass");
            File.WriteAllText(taSource, "stage1=TarkovLauncherBypass.dll");
            File.WriteAllText(pdb, "debug symbol");

            string oldOverride = ActiveSession.OverrideRoot;
            ActiveSession.OverrideRoot = markerRoot;
            try
            {
                using (OfflineSession session = new OfflineSession(game, payload))
                {
                    session.StagePayload();
                    if (File.ReadAllText(target) != "patched") return 2;
                    if (File.ReadAllText(bypassTarget) != "bypass") return 3;
                    if (!File.Exists(taTarget)) return 4;
                    if (File.Exists(Path.Combine(game, "TarkovAddons.pdb"))) return 5;

                    string error;
                    if (!OfflineSession.RestoreFromBackup(session.GameRoot, session.BackupRoot, out error))
                        return 6;
                    if (File.ReadAllText(target) != "original") return 7;
                    if (File.Exists(bypassTarget)) return 8;
                    if (File.Exists(taTarget)) return 9;
                }
                ActiveSession.Clear();
                using (EmbeddedPayload embedded = EmbeddedPayload.Load())
                using (SharedPayloadSession shared =
                           SharedPayloadSession.Create(Path.Combine(root, "game"), embedded))
                {
                    if (!embedded.Contains("tarkovlauncherbypass.srdi.bin")) return 10;
                    if (!embedded.Contains("tarkovaddons.srdi.bin")) return 11;
                    if (!shared.SelfCheck(embedded)) return 12;
                    if (shared.Count != embedded.Count) return 13;
                }
                Console.WriteLine("backup/restore self-test passed");
                Console.WriteLine("memory payload self-test passed");
                return 0;
            }
            finally
            {
                ActiveSession.OverrideRoot = oldOverride;
                try { Directory.Delete(root, true); } catch { }
            }
        }
    }

    internal static class NvidiaSmoothMotion
    {
        private const uint SettingId = 0xB0D384C0; // "Smooth Motion - Enable"
        private const string ProfileName = "Escape From Tarkov";

        [DllImport("nvapi64.dll", CallingConvention = CallingConvention.Cdecl)]
        private static extern IntPtr nvapi_QueryInterface(uint id);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate int InitDelegate();
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate int CreateSessionDelegate(ref IntPtr session);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate int DestroySessionDelegate(IntPtr session);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate int LoadSettingsDelegate(IntPtr session);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate int SaveSettingsDelegate(IntPtr session);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl, CharSet = CharSet.Unicode)]
        private delegate int FindProfileByNameDelegate(IntPtr session, StringBuilder name,
            ref IntPtr profile);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate int GetSettingDelegate(IntPtr session, IntPtr profile, uint id,
            ref NVDRS_SETTING setting, ref uint revision);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate int SetSettingDelegate(IntPtr session, IntPtr profile,
            ref NVDRS_SETTING setting, uint reserved0, uint reserved1);

        [StructLayout(LayoutKind.Sequential, Pack = 8, CharSet = CharSet.Unicode, Size = 4100)]
        private struct NVDRS_SETTING_UNION
        {
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = 4100)]
            public byte[] RawData;

            public uint Dword
            {
                get
                {
                    if (RawData == null || RawData.Length < 4) return 0u;
                    return BitConverter.ToUInt32(RawData, 0);
                }
                set
                {
                    RawData = new byte[4100];
                    Buffer.BlockCopy(BitConverter.GetBytes(value), 0, RawData, 0, 4);
                }
            }
        }

        [StructLayout(LayoutKind.Sequential, Pack = 8, CharSet = CharSet.Unicode)]
        private struct NVDRS_SETTING
        {
            public uint Version;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 2048)]
            public string SettingName;
            public uint SettingId;
            public int SettingType;
            public int SettingLocation;
            public uint IsCurrentPredefined;
            public uint IsPredefinedValid;
            public NVDRS_SETTING_UNION PredefinedValue;
            public NVDRS_SETTING_UNION CurrentValue;
        }

        private static T Query<T>(uint id, uint fallback = 0) where T : class
        {
            IntPtr pointer = nvapi_QueryInterface(id);
            if (pointer == IntPtr.Zero && fallback != 0)
                pointer = nvapi_QueryInterface(fallback);
            if (pointer == IntPtr.Zero)
                throw new EntryPointNotFoundException("NVAPI function 0x" + id.ToString("X8"));
            return Marshal.GetDelegateForFunctionPointer(pointer, typeof(T)) as T;
        }

        private static uint StructVersion<T>(int version)
        {
            return (uint)Marshal.SizeOf(typeof(T)) | ((uint)version << 16);
        }

        // Only the EFT profile is touched; every other game and the global
        // profile keep their existing NVIDIA Smooth Motion choice.
        public static string DisableForEft()
        {
            try
            {
                int status = Query<InitDelegate>(0x0150E828)();
                if (status != 0) return "NvAPI init: " + status;
                CreateSessionDelegate create = Query<CreateSessionDelegate>(0x0694D52E);
                DestroySessionDelegate destroy = Query<DestroySessionDelegate>(0xDAD9CFF8);
                LoadSettingsDelegate load = Query<LoadSettingsDelegate>(0x375DBD6B);
                SaveSettingsDelegate save = Query<SaveSettingsDelegate>(0xFCBC7E14);
                FindProfileByNameDelegate find = Query<FindProfileByNameDelegate>(0x7E4A9A0B);
                GetSettingDelegate getSetting = Query<GetSettingDelegate>(0xEA99498D, 0x73BF8338);
                SetSettingDelegate setSetting = Query<SetSettingDelegate>(0x8A2CF5F5, 0x577DD202);

                IntPtr session = IntPtr.Zero;
                status = create(ref session);
                if (status != 0) return "DRS create session: " + status;
                try
                {
                    status = load(session);
                    if (status != 0) return "DRS load: " + status;
                    IntPtr profile = IntPtr.Zero;
                    status = find(session, new StringBuilder(ProfileName), ref profile);
                    if (status != 0 || profile == IntPtr.Zero) return "EFT profile missing: " + status;

                    NVDRS_SETTING current = new NVDRS_SETTING();
                    current.Version = StructVersion<NVDRS_SETTING>(1);
                    current.PredefinedValue.RawData = new byte[4100];
                    current.CurrentValue.RawData = new byte[4100];
                    uint revision = 0;
                    status = getSetting(session, profile, SettingId, ref current, ref revision);
                    if (status == 0 && current.CurrentValue.Dword == 0)
                        return "Smooth Motion already off";

                    NVDRS_SETTING setting = new NVDRS_SETTING();
                    setting.Version = StructVersion<NVDRS_SETTING>(1);
                    setting.SettingName = string.Empty;
                    setting.SettingId = SettingId;
                    setting.SettingType = 0;      // NVDRS_DWORD_TYPE
                    setting.SettingLocation = 0;  // NVDRS_CURRENT_PROFILE_LOCATION
                    setting.PredefinedValue.RawData = new byte[4100];
                    setting.CurrentValue.RawData = new byte[4100];
                    setting.CurrentValue.Dword = 0;
                    status = setSetting(session, profile, ref setting, 0, 0);
                    if (status != 0) return "DRS set: " + status;
                    status = save(session);
                    if (status != 0) return "DRS save: " + status;
                    return "Smooth Motion disabled for EFT";
                }
                finally
                {
                    destroy(session);
                }
            }
            catch (DllNotFoundException) { return "NVIDIA driver not found"; }
            catch (EntryPointNotFoundException ex) { return ex.Message; }
            catch (Exception ex) { return "NVIDIA fix failed: " + ex.Message; }
        }
    }
}
