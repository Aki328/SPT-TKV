using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using BepInEx;
using BepInEx.Unity.IL2CPP;

namespace TarkovAddons.SptLoader;

/// <summary>
///     Loads the native <c>TarkovAddons.dll</c> into the SPT client.
///
///     SPT already ships BepInEx (the BepInXDX fork this loader is compiled
///     against) and loads it into <c>EscapeFromTarkov.exe</c> through the
///     doorstop proxy. This plugin is the only piece this project adds on top:
///     a pure-managed bridge whose whole job is to call
///     <see cref="NativeLibrary.Load(string)"/> on the native mod, so the mod
///     reaches the process through the game's own loader instead of the
///     launcher-side injection chain (which does not exist on SPT).
///
///     It deliberately does not link the native code or modify any SPT/BepInEx
///     file -- it only loads a DLL that is already deployed beside it.
/// </summary>
[BepInPlugin(Guid, Name, Version)]
[BepInProcess("EscapeFromTarkov")]
public sealed class SptLoaderPlugin : BasePlugin
{
    public const string Guid = "com.tarkovaddons.sptloader";
    public const string Name = "TarkovAddons SPT Loader";
    public const string Version = "1.0.0";

    private const string NativeDllName = "TarkovAddons.dll";

    // Held so the handle is never collected while the process lives. The native
    // module is never unloaded (the mod's DllMain relies on process exit, not
    // FreeLibrary), so this field is documentation as much as it is a reference.
    private static nint _nativeHandle;

    public override void Load()
    {
        // Signal the native mod (read during its DLL_PROCESS_ATTACH spt_loader
        // probe) that it is being loaded by this SPT loader rather than the
        // launcher-side manual map. Set BEFORE NativeLibrary.Load below so the
        // flag is visible while the mod's DllMain runs.
        try
        {
            Environment.SetEnvironmentVariable("TA_SPT_LOADED", "1");
        }
        catch (Exception ex)
        {
            Log.LogWarning($"Failed to set TA_SPT_LOADED: {ex}");
        }

        var candidates = Candidates();

        foreach (var path in candidates)
        {
            if (!File.Exists(path))
                continue;

            try
            {
                _nativeHandle = NativeLibrary.Load(Path.GetFullPath(path));
                Log.LogInfo($"Loaded native module: {path}");
                return;
            }
            catch (Exception ex)
            {
                Log.LogError($"Failed to load native module {path}: {ex}");
                return;
            }
        }

        Log.LogError(
            $"Could not find {NativeDllName}. Searched:" +
            string.Join("", candidates.ConvertAll(c => $"\n    {c}")));
    }

    /// <summary>
    ///     Candidate locations for the native DLL, most local first. The deploy
    ///     layout can put the native DLL next to this plugin or at the game root;
    ///     the loader accepts either rather than declaring one layout correct.
    /// </summary>
    private static List<string> Candidates()
    {
        var candidates = new List<string>();

        var pluginDir = Path.GetDirectoryName(typeof(SptLoaderPlugin).Assembly.Location);
        if (!string.IsNullOrEmpty(pluginDir))
            candidates.Add(Path.Combine(pluginDir, NativeDllName));

        var gameRoot = Paths.GameRootPath;
        if (!string.IsNullOrEmpty(gameRoot))
            candidates.Add(Path.Combine(gameRoot, NativeDllName));

        return candidates;
    }
}
