// SPDX-License-Identifier: GPL-3.0-or-later
// Windows launcher, built twice by tools/package_test.py with the .NET SDK
// (Roslyn targeting net48):
//   Launcher.exe builds the game from your Disc 2 ISO, picks resolution,
//     display mode, anti-aliasing, SMAA, sharpening, ambient occlusion,
//     lighting, widescreen, the renderer (Direct3D 11, Vulkan or Direct3D 12),
//     VRR, the intro skip, 5.1 surround, the free camera and texture dumping,
//     remembers them in private\launcher.json, then plays.
//   DOA2U.exe (PLAY_ONLY) plays with the saved settings.
// Adapted from committed DOA3 tools/launcher.cs at 6c782d5: its Horizon Bar menu
// over the generated castle-bridge backdrop (tools/launcher-background.jpg); no retail art is used.
// The build and the game run through tools\build_game.py and tools\run_game.py,
// so the saved settings and the build receipt are checked in one place.
// Keep to C# compatible with .NET Framework 4.8 (net48).
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Text;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;
using System.Windows.Forms;

static class Game
{
    public const string Title = "Dead or Alive 2 Ultimate";
    public const string Doa1uTitle = "Dead or Alive 1 Ultimate";
    public const string PythonMessage = "Install Python 3.12 or newer from https://www.python.org/downloads/windows/ and tick Add python.exe to PATH.";
    public static readonly string Root = AppDomain.CurrentDomain.BaseDirectory.TrimEnd('\\');
    public static readonly string Runner = Path.Combine(Root, @"build\recomp-program-mingw\recomp_program_runner.exe");
    public static string TitleFor(string game) { return game == "doa1u" ? Doa1uTitle : Title; }
    public static string RunnerFor(string game, bool sdlGpu = false)
    {
        string name = game == "doa1u" ? "recomp_doa1u_runner" : "recomp_program_runner";
        return Path.Combine(Root, @"build\recomp-program-mingw", name + (sdlGpu ? "_vulkan.exe" : ".exe"));
    }
    public static string Private(string name) { return Path.Combine(Root, "private", name); }
    // The Jukebox's albums and names.txt files, beside mods\; older builds kept them in private\jukebox.
    public static string Jukebox()
    {
        string folder = Path.Combine(Root, "jukebox"), old = Private("jukebox");
        try { if (!Directory.Exists(folder) && Directory.Exists(old)) Directory.Move(old, folder); } catch (Exception) { }
        return folder;
    }
    // The player's own MP3, WAV and FLAC files for the Jukebox's USER album.
    public static string UserMusic() { return Path.Combine(Root, "user_music"); }
    // Players paste logs into public issues, so their home folder and user name become ~.
    static readonly Regex PrivatePath = PrivatePattern(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), Environment.UserName);
    static readonly string BundledPython = Path.Combine(Root, @"tools\python\python.exe");
    static string[] python;
    static bool pythonFound;

    // Mirrors private_pattern in tools/extract_iso.py.
    static Regex PrivatePattern(string home, string user)
    {
        home = (home ?? "").TrimEnd('\\', '/');
        var names = new List<string>();
        if (home.Length > 0 && !home.EndsWith(":")) names.Add(string.Join(@"[\\/]", home.Split('\\', '/').Select(Regex.Escape)));
        foreach (string name in new[] { home.Split('\\', '/').Last(), user })
            if (!string.IsNullOrEmpty(name)) names.Add(@"(?<=[\\/])" + Regex.Escape(name));
        return names.Count == 0 ? null : new Regex("(?:" + string.Join("|", names) + @")(?![\w.-])", RegexOptions.IgnoreCase);
    }

    public static string RedactPrivate(string text) { return PrivatePath == null ? text : PrivatePath.Replace(text, "~"); }

    // Loads private\launcher.json. Sets readable=false if the file exists but cannot be read or parsed,
    // so a later save never overwrites a shared file it could not understand.
    public static Dictionary<string, object> LoadSettings(out bool readable)
    {
        string path = Private("launcher.json");
        if (!File.Exists(path)) { readable = true; return new Dictionary<string, object>(); }
        try
        {
            string raw = File.ReadAllText(path, Encoding.UTF8);
            if (string.IsNullOrWhiteSpace(raw)) { readable = true; return new Dictionary<string, object>(); }
            var parsed = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(raw);
            if (parsed == null) { readable = false; return new Dictionary<string, object>(); }
            readable = true;
            return parsed;
        }
        catch (Exception)
        {
            readable = false;
            return new Dictionary<string, object>();
        }
    }

    public static Dictionary<string, object> LoadSettings()
    {
        bool ignored;
        return LoadSettings(out ignored);
    }

    public static string InstalledVersion()
    {
        string path = Path.Combine(Root, "VERSION");
        try { return File.Exists(path) ? File.ReadAllText(path, Encoding.UTF8).Trim() : null; }
        catch (Exception) { return null; }
    }

    // Matches rebuild_after_update() in tools/run_game.py: true when a release ZIP's VERSION
    // differs from the selected game's receipt.json version.
    public static bool NeedsUpdateRebuild(string game = "doa2u")
    {
        string version = InstalledVersion();
        if (string.IsNullOrEmpty(version)) return false;
        string receiptPath = Private(game == "doa1u" ? @"program-doa1u\receipt.json" : @"program\receipt.json");
        if (!File.Exists(receiptPath)) return false;
        try
        {
            var receipt = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(receiptPath, Encoding.UTF8));
            if (receipt == null) return true;
            return Str(receipt, "version", null) != version;
        }
        catch (Exception) { return true; }
    }

    // True when a disc is already imported but has no Doa1.xbe.
    public static bool DiscMissingDoa1u()
    {
        string targetPath = Private("target.json");
        var dirs = new List<string>();
        bool hasDisc = false;
        if (File.Exists(targetPath))
        {
            hasDisc = true;
            try
            {
                var target = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(targetPath, Encoding.UTF8));
                if (target != null)
                {
                    string doa1uPath = Str(target, "doa1u_xbe_path", null);
                    if (!string.IsNullOrEmpty(doa1uPath) && File.Exists(Path.Combine(Root, doa1uPath.Replace('/', Path.DirectorySeparatorChar))))
                        return false;
                    string xbePath = Str(target, "xbe_path", null);
                    if (!string.IsNullOrEmpty(xbePath))
                    {
                        string dir = Path.GetDirectoryName(Path.Combine(Root, xbePath.Replace('/', Path.DirectorySeparatorChar)));
                        if (!string.IsNullOrEmpty(dir)) dirs.Add(dir);
                    }
                }
            }
            catch (Exception) { }
        }
        dirs.Add(Private("play-disc"));
        dirs.Add(Private(@"imported-disc\disc"));
        foreach (string dir in dirs)
        {
            if (!Directory.Exists(dir)) continue;
            try
            {
                foreach (string file in Directory.EnumerateFiles(dir, "*.xbe"))
                {
                    hasDisc = true;
                    if (string.Equals(Path.GetFileName(file), "doa1.xbe", StringComparison.OrdinalIgnoreCase))
                        return false;
                }
            }
            catch (Exception) { }
        }
        return hasDisc;
    }

    // Writes private\launcher.json atomically (temp file + replace/move) without a UTF-8 BOM.
    public static void SaveSettings(Dictionary<string, object> settings)
    {
        string dir = Path.Combine(Root, "private");
        Directory.CreateDirectory(dir);
        string path = Private("launcher.json");
        string temp = path + ".tmp." + Guid.NewGuid().ToString("N");
        string json = new JavaScriptSerializer().Serialize(settings);
        try
        {
            using (var file = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                byte[] bytes = new UTF8Encoding(false).GetBytes(json);
                file.Write(bytes, 0, bytes.Length);
                file.Flush(true);
            }
            if (File.Exists(path)) File.Replace(temp, path, null);
            else File.Move(temp, path);
        }
        finally
        {
            try { if (File.Exists(temp)) File.Delete(temp); } catch (Exception) { }
        }
    }

    // tools/launcher_settings_schema.json, shared by the three launchers; empty when missing or unreadable.
    public static Dictionary<string, object> LoadSchema()
    {
        try
        {
            return new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(
                File.ReadAllText(Path.Combine(Root, "tools", "launcher_settings_schema.json"), Encoding.UTF8))
                ?? new Dictionary<string, object>();
        }
        catch (Exception) { return new Dictionary<string, object>(); }
    }

    public static int Int(Dictionary<string, object> s, string key, int fallback)
    {
        object v;
        try { return s.TryGetValue(key, out v) && v != null ? Convert.ToInt32(v, CultureInfo.InvariantCulture) : fallback; }
        catch (Exception) { return fallback; }
    }

    public static bool Bool(Dictionary<string, object> s, string key, bool fallback)
    {
        object v;
        return s.TryGetValue(key, out v) && v is bool ? (bool)v : fallback;
    }

    public static string Str(Dictionary<string, object> s, string key, string fallback)
    {
        object v;
        return s.TryGetValue(key, out v) && v is string ? (string)v : fallback;
    }

    // "4:3", "16:9", "16:10", "32:9" or a 21:9 "W:H"; settings saved before
    // 16:10 hold only a widescreen flag.
    public static string ScreenShape(Dictionary<string, object> s)
    {
        return Str(s, "screen", Bool(s, "widescreen", true) ? "16:9" : "4:3");
    }

    // The primary screen's own shape when it is a 21:9 display (wider than 16:9,
    // narrower than 3:1, so not 32:9), else 21:9 as 2560x1080 (64:27).
    public static string UltrawideShape()
    {
        var bounds = Screen.PrimaryScreen.Bounds;
        return bounds.Width * 9 > bounds.Height * 16 && bounds.Width < bounds.Height * 3 ? bounds.Width + ":" + bounds.Height : "64:27";
    }

    public static bool IsIso(string path)
    {
        return !string.IsNullOrEmpty(path) && File.Exists(path)
            && (path.EndsWith(".iso", StringComparison.OrdinalIgnoreCase) || path.EndsWith(".xiso", StringComparison.OrdinalIgnoreCase));
    }

    public static bool IsCardImage(string path)
    {
        return !string.IsNullOrEmpty(path) && File.Exists(path)
            && (path.EndsWith(".cci", StringComparison.OrdinalIgnoreCase) || path.EndsWith(".3ds", StringComparison.OrdinalIgnoreCase));
    }

    // Quotes a single command-line argument safely for Windows CreateProcess / Python argv parsing.
    public static string QuoteArg(string arg)
    {
        if (string.IsNullOrEmpty(arg)) return "\"\"";
        var sb = new StringBuilder();
        sb.Append('"');
        int backslashes = 0;
        for (int i = 0; i < arg.Length; i++)
        {
            char c = arg[i];
            if (c == '\\') { backslashes++; }
            else if (c == '"') { sb.Append('\\', backslashes * 2 + 1); sb.Append('"'); backslashes = 0; }
            else { if (backslashes > 0) { sb.Append('\\', backslashes); backslashes = 0; } sb.Append(c); }
        }
        if (backslashes > 0) sb.Append('\\', backslashes * 2);
        sb.Append('"');
        return sb.ToString();
    }

    // The release ZIP's bundled Python, else Python 3.12 or newer through the py launcher or PATH; null if there is none.
    public static string[] Python
    {
        get
        {
            if (pythonFound) return python;
            pythonFound = true;
            if (File.Exists(BundledPython)) return python = new[] { BundledPython };
            foreach (var candidate in new[] { new[] { "py", "-3" }, new[] { "python" } })
            {
                string prefix = candidate.Length > 1 ? string.Join(" ", candidate.Skip(1)) + " " : "";
                string args = prefix + "-c \"import sys; sys.exit(sys.version_info < (3, 12))\"";
                try
                {
                    using (var check = Process.Start(new ProcessStartInfo(candidate[0], args) { UseShellExecute = false, CreateNoWindow = true }))
                        if (check.WaitForExit(30000) && check.ExitCode == 0) return python = candidate;
                }
                catch (Win32Exception) { }
            }
            return null;
        }
    }

    // Starts a tool with Python in a hidden console and passes each output line to onLine on a worker thread.
    // Redacts private paths by default for logs; machine-readable JSON callers pass redact: false.
    public static Process StartPython(string script, string arguments, Action<string> onLine, bool redact = true)
    {
        string prefix = Python.Length > 1 ? string.Join(" ", Python.Skip(1)) + " " : "";
        string fullArgs = prefix + "-u " + QuoteArg(Path.Combine(Root, script)) + (string.IsNullOrEmpty(arguments) ? "" : " " + arguments);
        var start = new ProcessStartInfo(Python[0], fullArgs)
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            WorkingDirectory = Root,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8
        };
        start.EnvironmentVariables["PYTHONUTF8"] = "1";
        if (Python[0] == BundledPython)
        {
            // An installed Python's settings or user packages must not redirect the bundled one.
            start.EnvironmentVariables.Remove("PYTHONHOME");
            start.EnvironmentVariables.Remove("PYTHONPATH");
            start.EnvironmentVariables["PYTHONNOUSERSITE"] = "1";
        }
        var process = new Process { StartInfo = start };
        process.OutputDataReceived += delegate (object sender, DataReceivedEventArgs e) { if (e.Data != null) onLine(redact ? RedactPrivate(e.Data) : e.Data); };
        process.ErrorDataReceived += delegate (object sender, DataReceivedEventArgs e) { if (e.Data != null) onLine(redact ? RedactPrivate(e.Data) : e.Data); };
        process.Start();
        process.BeginOutputReadLine();
        process.BeginErrorReadLine();
        return process;
    }

    [DllImport("user32.dll")] static extern bool AllowSetForegroundWindow(int processId);

    // Plays with the saved settings and waits for the game to exit; returns why it failed, or null.
    public static string Play()
    {
        var saved = LoadSettings();
        string title = Str(saved, "game", "doa2u") == "doa1u" ? "doa1u" : "doa2u";
        bool sdlGpu = Bool(saved, "vulkan", false);
        if (title == "doa1u" && DiscMissingDoa1u())
            return "Dead or Alive 1 Ultimate is unavailable: no Doa1.xbe was found on the imported disc.";
        if (!File.Exists(RunnerFor(title, sdlGpu)))
            return TitleFor(title) + " is not built yet. Build it in Launcher.exe first.";
        if (Python == null) return PythonMessage;
        string logs = Private("play-logs");
        Directory.CreateDirectory(logs);
        string log = Path.Combine(logs, "launcher-" + DateTime.Now.ToString("yyyyMMdd-HHmmss", CultureInfo.InvariantCulture) + ".log");
        int code;
        // The launcher holds the foreground, so let the game's window take it: an
        // unfocused game window gets no pad input from Windows (seen on a GPD Win 5).
        try { AllowSetForegroundWindow(-1); } catch (EntryPointNotFoundException) { }
        using (var writer = new StreamWriter(log, false, new UTF8Encoding(false)))
        {
            var sync = new object();
            using (Process game = StartPython(@"tools\run_game.py", "--play --saved", line => { lock (sync) writer.WriteLine(line); }))
            {
                game.WaitForExit();
                code = game.ExitCode;
            }
        }
        if (code == 0) return null;
        string[] lines = File.ReadAllLines(log);
        return "The game stopped with exit code " + code + ".\n\n" + string.Join("\n", lines.Skip(Math.Max(0, lines.Length - 20)))
            + "\n\nFull log: " + RedactPrivate(log);
    }
}

// Xbox controllers through XInput (fallback when SDL3.dll is absent).
static class Pad
{
    [StructLayout(LayoutKind.Sequential)]
    struct State { public uint Packet; public ushort Buttons; public byte LT, RT; public short LX, LY, RX, RY; }
    [DllImport("xinput1_4.dll")] static extern int XInputGetState(int user, out State state);
    // Buttons of every connected controller, with the left stick folded into the D-pad bits.
    public static int Buttons()
    {
        int all = 0;
        for (int i = 0; i < 4; i++)
        {
            State s;
            if (XInputGetState(i, out s) != 0) continue;
            int b = s.Buttons;
            if (s.LY > 16000) b |= 0x1;
            if (s.LY < -16000) b |= 0x2;
            if (s.LX < -16000) b |= 0x4;
            if (s.LX > 16000) b |= 0x8;
            all |= b;
        }
        return all;
    }
}

// Gamepads (Xbox, PlayStation, Switch, etc.) through SDL3.dll beside the launcher.
// Reads buttons/axes directly so PlayStation controllers work natively without an XInput wrapper.
static class SdlPad
{
    // SDL_INIT_GAMEPAD, and SDL_GamepadType's PS3, PS4 and PS5 values (SDL_gamepad.h).
    const uint InitGamepad = 0x2000;
    const int TypePs3 = 4, TypePs4 = 5, TypePs5 = 6;
    // SDL_GamepadButton enum values (SDL_gamepad.h).
    const int BtnSouth = 0, BtnEast = 1, BtnWest = 2, BtnBack = 4, BtnStart = 6;
    const int BtnLeftShoulder = 9, BtnRightShoulder = 10;
    const int BtnDpadUp = 11, BtnDpadDown = 12, BtnDpadLeft = 13, BtnDpadRight = 14;
    // SDL_GamepadAxis enum values.
    const int AxisLeftX = 0, AxisLeftY = 1;

    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    [return: MarshalAs(UnmanagedType.I1)]
    static extern bool SDL_Init(uint flags);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern IntPtr SDL_GetGamepads(out int count);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern int SDL_GetGamepadTypeForID(int instanceId);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern IntPtr SDL_OpenGamepad(int instanceId);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern void SDL_CloseGamepad(IntPtr gamepad);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    [return: MarshalAs(UnmanagedType.I1)]
    static extern bool SDL_GetGamepadButton(IntPtr gamepad, int button);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern short SDL_GetGamepadAxis(IntPtr gamepad, int axis);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern void SDL_free(IntPtr memory);
    [DllImport("SDL3.dll", CallingConvention = CallingConvention.Cdecl)]
    static extern void SDL_UpdateGamepads();
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern IntPtr LoadLibraryEx(string path, IntPtr file, uint flags);

    // LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32: SDL3.dll and what it imports come
    // from this launcher's folder and System32, never the current directory or PATH.
    static readonly bool Loaded = LoadLibraryEx(Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "SDL3.dll"),
        IntPtr.Zero, 0x00000100 | 0x00000800) != IntPtr.Zero;
    static bool started, broken;
    static readonly Dictionary<int, IntPtr> OpenPads = new Dictionary<int, IntPtr>();

    static bool EnsureStarted()
    {
        if (!Loaded || broken) return false;
        if (!started)
        {
            try { started = SDL_Init(InitGamepad); }
            catch (DllNotFoundException) { broken = true; return false; }
            catch (EntryPointNotFoundException) { broken = true; return false; }
        }
        return started;
    }

    // Polls SDL3 gamepads, keeping open handles synced with hotplugged/removed devices.
    // Returns button bitmask using XInput bit positions, plus whether any PlayStation pad is present.
    public static bool Poll(out int buttons, out bool playstation)
    {
        buttons = 0;
        playstation = false;
        if (!EnsureStarted()) return false;
        try
        {
            SDL_UpdateGamepads();
            int count;
            IntPtr ids = SDL_GetGamepads(out count);
            var current = new HashSet<int>();
            if (ids != IntPtr.Zero)
            {
                try
                {
                    for (int i = 0; i < count; i++)
                    {
                        int id = Marshal.ReadInt32(ids, i * sizeof(int));
                        current.Add(id);
                        int type = SDL_GetGamepadTypeForID(id);
                        if (type == TypePs3 || type == TypePs4 || type == TypePs5) playstation = true;
                        if (!OpenPads.ContainsKey(id))
                        {
                            IntPtr handle = SDL_OpenGamepad(id);
                            if (handle != IntPtr.Zero) OpenPads[id] = handle;
                        }
                    }
                }
                finally { SDL_free(ids); }
            }
            var removed = OpenPads.Keys.Where(k => !current.Contains(k)).ToList();
            foreach (int id in removed) { SDL_CloseGamepad(OpenPads[id]); OpenPads.Remove(id); }
            foreach (IntPtr pad in OpenPads.Values)
            {
                int b = 0;
                short lx = SDL_GetGamepadAxis(pad, AxisLeftX);
                short ly = SDL_GetGamepadAxis(pad, AxisLeftY);
                if (SDL_GetGamepadButton(pad, BtnDpadUp) || ly < -16000) b |= 0x1;
                if (SDL_GetGamepadButton(pad, BtnDpadDown) || ly > 16000) b |= 0x2;
                if (SDL_GetGamepadButton(pad, BtnDpadLeft) || lx < -16000) b |= 0x4;
                if (SDL_GetGamepadButton(pad, BtnDpadRight) || lx > 16000) b |= 0x8;
                if (SDL_GetGamepadButton(pad, BtnStart)) b |= 0x10;
                if (SDL_GetGamepadButton(pad, BtnBack)) b |= 0x20;
                if (SDL_GetGamepadButton(pad, BtnLeftShoulder)) b |= 0x100;
                if (SDL_GetGamepadButton(pad, BtnRightShoulder)) b |= 0x200;
                if (SDL_GetGamepadButton(pad, BtnSouth)) b |= 0x1000;
                if (SDL_GetGamepadButton(pad, BtnEast)) b |= 0x2000;
                if (SDL_GetGamepadButton(pad, BtnWest)) b |= 0x4000;
                buttons |= b;
            }
            return true;
        }
        catch (DllNotFoundException) { broken = true; return false; }
        catch (EntryPointNotFoundException) { broken = true; return false; }
    }

    public static void Shutdown()
    {
        if (!started || broken) return;
        try
        {
            foreach (IntPtr pad in OpenPads.Values) SDL_CloseGamepad(pad);
            OpenPads.Clear();
        }
        catch (Exception) { }
    }
}

// Updates the install from the newest GitHub release ZIP through tools\update.py, which the other launchers share.
// The ZIP's VERSION file says what is installed; a source checkout has none and is never updated.
static class Updater
{
    public static readonly bool Available = File.Exists(Path.Combine(Game.Root, "VERSION"));

    // Runs update.py check or install; returns the version it printed (null when current) or throws with its message.
    public static string Run(string command)
    {
        if (Game.Python == null) throw new IOException(Game.PythonMessage);
        var lines = new List<string>();
        using (Process update = Game.StartPython(@"tools\update.py", command, line => { lock (lines) lines.Add(line); }))
        {
            update.WaitForExit();
            lock (lines)
            {
                if (update.ExitCode != 0) throw new IOException(lines.LastOrDefault() ?? "update.py failed");
                return lines.FirstOrDefault();
            }
        }
    }
}

class Row
{
    public string Label, Info, Action, Section;
    public string[] Names;
    public int Index, Default;
    public bool IsToggle, Advanced;
}

class Page
{
    public string Name, Info;
    public Row[] Rows;
    public bool HasDefaults;
}

class LauncherForm : Form
{
    static readonly int[] Heights = { 480, 720, 1080, 1440, 2160 };
    static readonly int[] Samples = { 1, 2, 4, 8 };
    static readonly string[] Screens = { "4:3", "16:9", "16:10", "21:9", "32:9" };
    static readonly string[] Sharpens = { "off", "low", "medium", "high" };
    static readonly string[] Dumps = { "off", "png", "dds" };
    static readonly string[] DisplayModes = { "windowed", "borderless", "fullscreen" };
    static readonly int[] FpsValues = { 60, 120, 180, 240 };
    static readonly string[] Games = { "doa2u", "doa1u" };
    // launcher.json's voiceChat and textChat, as recomp-runtime/pc_settings_store.cpp reads them.
    static readonly string[] VoiceChats = { "muted", "on", "off" };
    static readonly string[] TextChats = { "left", "stretch", "float", "off" };
    // DOA1U has no PC SETTINGS page, so only DOA2U shows these.
    const string PlayHint = "Frame Data, Hold Feedback, Life Bar, Input Delay, Netplay Stats, KO Replay and more: in-game SETTINGS > PC SETTINGS";
    const string GameplayHint = "Training, HUD and online options are in-game: SETTINGS > PC SETTINGS";
    const int GamePage = 0, VideoPage = 1, AudioPage = 2, GameplayPage = 3, JukeboxPage = 4, UpdatePage = 5;
    const string DiscordUrl = "https://discord.gg/56TGGxZnE3";
    // The Discord mark in a 24-unit box: one outline of cubic Bezier segments, the eyes cut out below.
    static readonly float[] DiscordOutline = {
        20.32f, 4.37f, 18.8f, 3.66f, 17.15f, 3.14f, 15.43f, 2.85f, 15.2f, 3.2f, 14.97f, 3.7f, 14.74f, 4.14f,
        12.9f, 3.86f, 11.06f, 3.86f, 9.25f, 4.14f, 9.08f, 3.75f, 8.84f, 3.27f, 8.63f, 2.89f,
        6.9f, 3.18f, 5.26f, 3.7f, 3.67f, 4.4f, 0.53f, 9.05f, -0.32f, 13.58f, 0.1f, 18.06f,
        2.18f, 19.62f, 4.17f, 20.53f, 6.12f, 21.14f, 6.6f, 20.5f, 7.05f, 19.83f, 7.43f, 19.12f,
        6.78f, 18.87f, 6.15f, 18.57f, 5.55f, 18.23f, 5.68f, 18.1f, 5.82f, 17.9f, 5.95f, 17.7f,
        9.88f, 19.5f, 14.13f, 19.5f, 18.01f, 17.7f, 18.13f, 17.9f, 18.26f, 18.1f, 18.45f, 18.23f,
        17.85f, 18.57f, 17.22f, 18.87f, 16.58f, 19.12f, 16.94f, 19.82f, 17.35f, 20.48f, 17.8f, 21.12f,
        19.76f, 20.51f, 21.75f, 19.6f, 23.8f, 18.09f, 24.3f, 12.9f, 22.96f, 8.4f, 20.32f, 4.37f };
    // Sidebar + grouped workspace layout on a 960x540 logical scene (scaled smoothly to DPI / fullscreen).
    const int W = 960, H = 540, TopH = 38, RailW = 208;
    const int ContentX = RailW + 28, ContentRight = W - 28, ContentW = ContentRight - ContentX;
    const int HeaderY = TopH + 14, ListTopY = TopH + 62, GameHeroH = 196, GameListTopY = TopH + 14 + GameHeroH + 16;
    const int FooterY = H - 52, FooterH = 52, TaskBarH = 30, TaskBarY = FooterY - TaskBarH - 8;
    const int RowH = 32, RowGap = 2, GameRowH = 42, SectionH = 22, SectionGap = 8;

    readonly Row gameRow, resolution, displayModeRow, msaa, smaa, sharpen, ao, lighting, screen, renderer, vrr, fps, surround, voiceSetting, voiceChat, textChat, intro, unlock, earnAdded, cpuCostumes, addedCostumes, christie, freeCamera, uiUpscale, mainMenu, swimsuits, startFavorite, dedication, stageSelect, textureDump, keyboardPort, chooseGame, updateRow, checkAtStart, advancedRow;
    readonly Page[] pages;
    // The menu cursor picks a page, the row cursor a visible row on it; focus is on that row, or on the nav rail when not inPage.
    int menu, row, scroll;
    float scrollPx, maxScrollPx;
    bool inPage = true;
    bool videoAdvancedOpen;
    int hoverTab = -1, hoverRow = -1, hoverSeg = -1;
    bool hoverCancel, hoverPlay, hoverReset, hoverDiscord;
    // Two-press confirmation for Reset Defaults so a single misclick never wipes settings.
    int resetArmedPage = -1;
    DateTime resetArmedUntil = DateTime.MinValue;
    // Transient notice (errors, completion) shown in the footer until the next input;
    // taskProgress is shown in its own strip so setting descriptions stay readable during builds.
    string notice, taskProgress;
    string gameSource;
    string importedDiscsSummary;
    int savedScreenIndex;
    string savedShape;
    int savedVoiceChatIndex, savedTextChatIndex, savedCpuCostumesIndex;
    bool voiceChatEdited, textChatEdited, cpuCostumesEdited;
    bool built, needsRebuild, discMissingDoa1u;
    bool updateBuild;
    Process build, detectProcess;
    string task = "build"; // "build" or "import"
    bool detecting, planningOptional;
    readonly object planLock = new object();
    int planToken;
    string startupDisc;
    string voiceReceiptBeforeBuild;
    bool hitVoicesEditedDuringTask;
    static readonly string VoiceReceiptPath = Path.Combine(Game.Private("doa4-voice-all"), ".import-complete");
    static string ReadVoiceReceiptStamp()
    {
        try
        {
            if (!File.Exists(VoiceReceiptPath)) return null;
            return File.GetLastWriteTimeUtc(VoiceReceiptPath).Ticks + ":" + File.ReadAllText(VoiceReceiptPath, Encoding.UTF8);
        }
        catch (Exception) { return null; }
    }
    Row importRow;
    // The newer version a check found, and whether a check or install is running on its thread.
    // Build, play and exit wait for an install, which replaces the tools and launchers.
    string pending;
    bool updating, installing;
    DateTime buildStart;
    readonly List<string> buildLines = new List<string>();
    readonly string buildLog = Game.Private("build.log");
    readonly Timer timer = new Timer { Interval = 500 };
    readonly Timer padTimer = new Timer { Interval = 16 };
    int padHeld, padDirX, padDirY;
    DateTime padRepeat = DateTime.MaxValue;
    // Prompts adapt dynamically to the most recent input device (keyboard/mouse vs Xbox/PlayStation pad).
    bool gamepadMode, playstationPad;
    // The prompts' art from assets\glyphs\playstation beside the launcher, as the game and the
    // SDL launcher use it; a missing file keeps that prompt spelled out.
    readonly Image crossGlyph = Glyph("playstation_button_color_cross");
    readonly Image circleGlyph = Glyph("playstation_button_color_circle");
    readonly Image l1Glyph = Glyph("playstation_trigger_l1");
    readonly Image r1Glyph = Glyph("playstation_trigger_r1");
    Point? drag;
    RectangleF[] tabs;
    RectangleF[] rowRects = new RectangleF[0];
    RectangleF[][] segRects = new RectangleF[0][];
    RectangleF discord, cancelBtn, playBtn, resetBtn;
    // Caption buttons at the right of the top bar: minimize, fullscreen, close.
    RectangleF[] caps;
    int hoverCap = -1;
    // Fullscreen fills the screen with the fixed scene scaled up, centred on black.
    bool fullscreen;
    Rectangle restoreBounds;
    readonly Timer animTimer = new Timer { Interval = 16 };
    DateTime animStart;
    float sceneScale = 1, animFrom, animTo;
    bool animMax;
    const int AnimMs = 200;

    [DllImport("user32.dll")]
    static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);
    // SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS | SWP_NOOWNERZORDER.
    void MoveWindowNoCopy(Rectangle r)
    {
        SetWindowPos(Handle, IntPtr.Zero, r.X, r.Y, r.Width, r.Height, 0x0004 | 0x0010 | 0x0100 | 0x0200);
    }

    readonly Bitmap background = new Bitmap(W, H);
    readonly Bitmap animFrame = new Bitmap(W, H);
    readonly Font titleFont = new Font("Segoe UI", 20, FontStyle.Bold, GraphicsUnit.Pixel);
    readonly Font sectionFont = new Font("Segoe UI", 11.5f, FontStyle.Bold, GraphicsUnit.Pixel);
    readonly Font navFont = new Font("Segoe UI", 13.5f, FontStyle.Bold, GraphicsUnit.Pixel);
    readonly Font rowFont = new Font("Segoe UI", 13.5f, FontStyle.Regular, GraphicsUnit.Pixel);
    readonly Font rowBoldFont = new Font("Segoe UI", 13.5f, FontStyle.Bold, GraphicsUnit.Pixel);
    readonly Font ctrlFont = new Font("Segoe UI", 12, FontStyle.Bold, GraphicsUnit.Pixel);
    readonly Font metaFont = new Font("Segoe UI", 12, FontStyle.Regular, GraphicsUnit.Pixel);
    readonly Font ctaFont = new Font("Segoe UI", 14, FontStyle.Bold, GraphicsUnit.Pixel);
    readonly Font smallFont = new Font("Segoe UI", 11, FontStyle.Bold, GraphicsUnit.Pixel);
    readonly Font logoFont = new Font("Arial Black", 24, FontStyle.Italic, GraphicsUnit.Pixel);
    readonly Font bigFont = new Font("Arial Black", 44, FontStyle.Italic, GraphicsUnit.Pixel);
    readonly Font ultimateFont = new Font("Arial", 17, FontStyle.Bold | FontStyle.Italic, GraphicsUnit.Pixel);
    readonly StringFormat far = new StringFormat { Alignment = StringAlignment.Far, LineAlignment = StringAlignment.Center, FormatFlags = StringFormatFlags.NoWrap };
    readonly StringFormat near = new StringFormat { Alignment = StringAlignment.Near, LineAlignment = StringAlignment.Center, FormatFlags = StringFormatFlags.NoWrap, Trimming = StringTrimming.EllipsisCharacter };
    readonly StringFormat center = new StringFormat { Alignment = StringAlignment.Center, LineAlignment = StringAlignment.Center, FormatFlags = StringFormatFlags.NoWrap };
    readonly StringFormat wrap = new StringFormat { LineAlignment = StringAlignment.Center, Trimming = StringTrimming.EllipsisWord, FormatFlags = StringFormatFlags.LineLimit };

    static int Nearest(int h) { return Math.Max(0, Heights.Count(x => x <= h) - 1); }
    // One prompt glyph, read at run time so the art never enters the exe; null when it is missing.
    static Image Glyph(string name)
    {
        try
        {
            // GDI+ reads a stream-backed image lazily, so copy it before the file closes.
            using (FileStream file = File.OpenRead(Path.Combine(Game.Root, "assets", "glyphs", "playstation", name + ".png")))
            using (Image image = Image.FromStream(file))
                return new Bitmap(image);
        }
        catch (Exception) { return null; }
    }
    static bool IsDiscArchiveFile(string path)
    {
        if (string.IsNullOrEmpty(path) || !File.Exists(path)) return false;
        string name = Path.GetFileName(path);
        return string.Equals(name, "bgm.afs", StringComparison.OrdinalIgnoreCase)
            || string.Equals(name, "snd.afs", StringComparison.OrdinalIgnoreCase)
            || string.Equals(name, "datahdd.afs", StringComparison.OrdinalIgnoreCase)
            || string.Equals(name, "datadvd.afs", StringComparison.OrdinalIgnoreCase)
            || string.Equals(name, "bgm.ssw", StringComparison.OrdinalIgnoreCase);
    }

    static string NormalizeDiscPick(string path)
    {
        if (!IsDiscArchiveFile(path)) return path;
        string dir = Path.GetDirectoryName(path);
        if (string.IsNullOrEmpty(dir)) return path;
        if (string.Equals(Path.GetFileName(path), "bgm.ssw", StringComparison.OrdinalIgnoreCase)
            && string.Equals(Path.GetFileName(dir), "sound", StringComparison.OrdinalIgnoreCase))
        {
            string romfs = Path.GetDirectoryName(dir);
            return string.IsNullOrEmpty(romfs) ? dir : romfs;
        }
        return dir;
    }

    // Compact summary of optional discs with imported content, shown beside Game > Import Disc.
    static string ImportedDiscsSummary()
    {
        var imported = new List<string>();
        string jukebox = Game.Jukebox();
        if (File.Exists(Path.Combine(Game.Root, "mods", "doa1ps1-costumes", "costumes", "._doa1ps1_manifest.json")))
            imported.Add("DOA1");
        if (File.Exists(Path.Combine(Game.Root, "mods", "doa2hc-costumes", "costumes", "._doa2hc_manifest.json")))
            imported.Add("DOA2HC");
        if (File.Exists(Path.Combine(jukebox, "doa3", "tracks.txt"))
            || File.Exists(Path.Combine(Game.Root, "mods", ".doa3-costumes.json"))
            || File.Exists(Path.Combine(Game.Private("christie"), "christie.bin")))
            imported.Add("DOA3");
        if (File.Exists(Path.Combine(jukebox, "doa4", "tracks.txt"))
            || File.Exists(VoiceReceiptPath)
            || File.Exists(Path.Combine(Game.Root, "mods", ".doa4-costumes.json")))
            imported.Add("DOA4");
        bool hasDoaxbvPath = false;
        try
        {
            string file = Game.Private("doaxbv-path.txt");
            hasDoaxbvPath = File.Exists(file) && !string.IsNullOrWhiteSpace(File.ReadLines(file).FirstOrDefault());
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        bool hasDoa5 = false;
        try
        {
            string modsDir = Path.Combine(Game.Root, "mods");
            hasDoa5 = Directory.Exists(modsDir) && Directory.GetDirectories(modsDir, "doa5-*")
                .Any(d => File.Exists(Path.Combine(d, "costumes", "._doa5_manifest.json")));
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        if (hasDoa5)
            imported.Add("DOA5");
        if (File.Exists(Path.Combine(jukebox, "doaxbv", "tracks.txt")) || hasDoaxbvPath)
            imported.Add("DOAX");
        if (File.Exists(Game.Private("doax2-suits.pack")))
            imported.Add("DOAX2");
        if (File.Exists(Path.Combine(jukebox, "doad", "tracks.txt")))
            imported.Add("DOAD");
        return imported.Count > 0 ? string.Join(", ", imported.ToArray()) : "Optional discs";
    }
    static Row Choice(string label, string info, string[] names, bool second, int fallback, bool isToggle = false, string section = null, bool advanced = false)
    {
        return new Row { Label = label, Info = info, Names = names, Index = second ? 1 : 0, Default = fallback, IsToggle = isToggle, Section = section, Advanced = advanced };
    }

    static bool ChoiceMatches(Dictionary<string, object> choice, object expectedValue, Dictionary<string, object> expectedAlso)
    {
        object value;
        if (!choice.TryGetValue("value", out value) || !Equals(value, expectedValue)) return false;
        object rawAlso;
        bool hasAlso = choice.TryGetValue("also", out rawAlso) && rawAlso != null;
        if (expectedAlso == null)
        {
            if (!hasAlso) return true;
            var empty = rawAlso as Dictionary<string, object>;
            return empty != null && empty.Count == 0;
        }
        var also = rawAlso as Dictionary<string, object>;
        if (also == null || also.Count != expectedAlso.Count) return false;
        foreach (var kv in expectedAlso)
        {
            object actual;
            if (!also.TryGetValue(kv.Key, out actual) || !Equals(actual, kv.Value)) return false;
        }
        return true;
    }

    static bool SchemaChoicesMatch(string key, Dictionary<string, object>[] choices)
    {
        object[] expectedValues;
        switch (key)
        {
            case "game": expectedValues = Games.Cast<object>().ToArray(); break;
            case "height": expectedValues = Heights.Cast<object>().ToArray(); break;
            case "displayMode": expectedValues = DisplayModes.Cast<object>().ToArray(); break;
            case "screen": expectedValues = Screens.Cast<object>().ToArray(); break;
            case "fps": expectedValues = FpsValues.Cast<object>().ToArray(); break;
            case "msaa": expectedValues = Samples.Cast<object>().ToArray(); break;
            case "sharpen": expectedValues = Sharpens.Cast<object>().ToArray(); break;
            case "lighting": expectedValues = new object[] { "original", "per-pixel" }; break;
            case "vulkan":
            case "randomCpuCostumes": expectedValues = new object[] { false, true, true }; break;
            case "hitVoiceVolume": expectedValues = new object[] { null, "quiet", "normal", "loud" }; break;
            case "voiceChat": expectedValues = VoiceChats.Cast<object>().ToArray(); break;
            case "textChat": expectedValues = TextChats.Cast<object>().ToArray(); break;
            case "textureDump": expectedValues = Dumps.Cast<object>().ToArray(); break;
            case "keyboardPort": expectedValues = new object[] { 0, 1, 2, 3 }; break;
            case "menuCategories":
            case "unlockAll":
            case "dedicationCard":
                expectedValues = new object[] { true, false }; break;
            case "smaa":
            case "ambientOcclusion":
            case "uiUpscale":
            case "vrr":
            case "surround":
            case "skipIntro":
            case "classicStageSelect":
            case "freeCamera":
            case "addedCostumes":
            case "earnAddedCostumes":
            case "christie":
            case "swimsuits":
            case "swimsuit_start_favorite":
            case "checkUpdates":
                expectedValues = new object[] { false, true }; break;
            default: return false;
        }
        if (choices.Length != expectedValues.Length) return false;
        for (int i = 0; i < choices.Length; i++)
        {
            Dictionary<string, object> also = null;
            if (key == "screen") also = new Dictionary<string, object> { { "widescreen", i != 0 } };
            else if (key == "vulkan") also = new Dictionary<string, object> { { "d3d12", i == 2 } };
            else if (key == "randomCpuCostumes") also = new Dictionary<string, object> { { "cpuDoa1Costumes", i != 2 } };
            else if (key == "hitVoiceVolume") also = new Dictionary<string, object> { { "hitVoices", i != 0 } };
            if (!ChoiceMatches(choices[i], expectedValues[i], also)) return false;
        }
        return true;
    }

    // Text and defaults from the shared schema; a missing or mismatched entry keeps the built-in ones.
    static void ApplySchema(Dictionary<string, object> schema, string key, Row row, Dictionary<string, object> saved)
    {
        object value;
        var entry = schema.TryGetValue(key, out value) ? value as Dictionary<string, object> : null;
        if (entry == null) return;
        if (row.Action != null)
        {
            if (entry.ContainsKey("choices")) return;
            row.Label = Game.Str(entry, "label", row.Label);
            row.Section = Game.Str(entry, "section", row.Section);
            return;
        }
        if (row.Names == null) return;
        Dictionary<string, object>[] choices = null;
        if (entry.TryGetValue("choices", out value))
        {
            var list = value as System.Collections.IList;
            if (list == null || list.Count != row.Names.Length) return;
            choices = list.OfType<Dictionary<string, object>>().ToArray();
            if (choices.Length != row.Names.Length || !SchemaChoicesMatch(key, choices)) return;
        }
        row.Label = Game.Str(entry, "label", row.Label);
        row.Info = Game.Str(entry, "description", row.Info);
        row.Section = Game.Str(entry, "section", row.Section);
        if (choices == null) return;
        row.Names = choices.Select((c, i) => {
            string label = Game.Str(c, "label", "");
            return string.IsNullOrWhiteSpace(label) ? row.Names[i] : label;
        }).ToArray();
        object fallback;
        if (!entry.TryGetValue("default", out fallback) || fallback == null) return;
        int index = Array.FindIndex(choices, c => c.ContainsKey("value") && Equals(c["value"], fallback));
        if (index < 0) return;
        row.Default = index;
        var others = choices.Where(c => c.ContainsKey("also") && c["also"] is Dictionary<string, object>)
            .SelectMany(c => ((Dictionary<string, object>)c["also"]).Keys);
        if (!saved.ContainsKey(key) && !others.Any(saved.ContainsKey)) row.Index = index;
    }

    public LauncherForm(string disc)
    {
        var settings = Game.LoadSettings();
        int screenHeight = Screen.PrimaryScreen.Bounds.Height;
        resolution = new Row { Label = "Resolution", Section = "Display", Info = "Sets the render height; width follows the chosen aspect ratio",
            Names = Heights.Select(h => h + "p").ToArray(), Index = Nearest(Game.Int(settings, "height", screenHeight)), Default = Nearest(screenHeight) };
        string savedDisplay = Game.Str(settings, "displayMode", "borderless");
        displayModeRow = new Row { Label = "Display Mode", Info = "Windowed, borderless fullscreen over the monitor, or exclusive fullscreen",
            Names = new[] { "Windowed", "Borderless", "Fullscreen" }, Default = 1,
            Index = savedDisplay == "windowed" ? 0 : savedDisplay == "fullscreen" ? 2 : 1 };
        int savedScreen = Array.IndexOf(Screens, Game.ScreenShape(settings)); // -1: a 21:9 "W:H"
        screen = new Row { Label = "Aspect Ratio", Info = "Widescreen widens the game's camera; 16:9 menus keep their original proportions",
            Names = Screens, Index = savedScreen >= 0 ? savedScreen : 3, Default = 1 };
        savedScreenIndex = screen.Index;
        savedShape = Game.ScreenShape(settings);
        // Most GPUs stop at 8x, so an older 16x or 32x shows as 8x.
        int savedSamples = Game.Int(settings, "msaa", 8);
        msaa = new Row { Label = "MSAA", Section = "Image Quality", Info = "Smooths polygon edges; falls back to the GPU's highest supported sample count",
            Names = new[] { "Off", "2x", "4x", "8x" }, Index = Math.Max(0, Array.FindLastIndex(Samples, s => s <= savedSamples)), Default = Samples.Length - 1 };
        smaa = Choice("SMAA", "Applies SMAA Ultra post-process anti-aliasing after MSAA", new[] { "Off", "On" }, Game.Bool(settings, "smaa", true), 1, true);
        sharpen = new Row { Label = "Sharpening", Info = "Sharpens the picture with AMD FidelityFX CAS after anti-aliasing",
            Names = new[] { "Off", "Low", "Medium", "High" }, Default = 0,
            Index = Math.Max(0, Array.IndexOf(Sharpens, Game.Str(settings, "sharpen", "off"))) };
        ao = Choice("Ambient Occlusion", "Darkens creases and contact areas; Off leaves the picture as originally rendered", new[] { "Off", "On" }, Game.Bool(settings, "ambientOcclusion", false), 0, true);
        lighting = Choice("Lighting", "Per-pixel smooths fighter and stage lighting; Original is Xbox vertex lighting", new[] { "Original", "Per-pixel" },
            Game.Str(settings, "lighting", "original") == "per-pixel", 0);
        uiUpscale = Choice("UI Upscaling", "Redraws menus, fonts and the HUD smoother with xBRZ; Off keeps the original art", new[] { "Off", "On" }, Game.Bool(settings, "uiUpscale", true), 1, true);
        advancedRow = new Row { Label = "Advanced", Action = "toggle-advanced", Info = "Show or hide graphics backend (Renderer) and Variable Refresh Rate (VRR)" };
        renderer = new Row { Label = "Renderer", Advanced = true, Info = "Vulkan and D3D 12 render through SDL_GPU; Vulkan can run smoother on AMD handhelds",
            Names = new[] { "D3D 11", "Vulkan", "D3D 12" }, Default = 0,
            Index = !Game.Bool(settings, "vulkan", false) ? 0 : Game.Bool(settings, "d3d12", false) ? 2 : 1 };
        vrr = Choice("VRR", "For G-SYNC and FreeSync displays; fixed-refresh displays will tear when enabled", new[] { "Off", "On" }, Game.Bool(settings, "vrr", false), 0, true, null, true);
        fps = new Row { Label = "Frame Rate", Info = "120-240 fps interpolates smoothly; 60 keeps original pacing, netplay-safe",
            Names = FpsValues.Select(value => value + " fps").ToArray(), Default = 0,
            Index = Math.Max(0, Array.IndexOf(FpsValues, Game.Int(settings, "fps", 60))) };

        surround = Choice("Output", "5.1 plays the game's native surround mix", new[] { "Stereo", "5.1" }, Game.Bool(settings, "surround", false), 0, false, "Sound");
        voiceSetting = new Row { Label = "Hit Voices", Section = "DOA4 Hit Voices", Info = "Imported DOA4 hit grunts and KO voices in offline fights (import your DOA4 disc on the Game page)",
            Names = new[] { "Off", "Quiet", "Normal", "Loud" }, Default = 2,
            Index = HitVoicesIndex(settings) };
        voiceChat = new Row { Label = "Voice Chat", Section = "Online Chat", Info = "Muted starts your mic muted (F7 unmutes); Off disables voice chat and the microphone",
            Names = new[] { "Muted", "On", "Off" }, Default = 0,
            Index = Math.Max(0, Array.IndexOf(VoiceChats, Game.Str(settings, "voiceChat", "muted"))) };
        textChat = new Row { Label = "Text Chat", Info = "Where Live text chat shows: left corner, stretched or floating along the bottom, or off",
            Names = new[] { "Left", "Stretch", "Float", "Off" }, Default = 0,
            Index = Math.Max(0, Array.IndexOf(TextChats, Game.Str(settings, "textChat", "left"))) };

        intro = Choice("Intro Movies", "Skip jumps straight to the title screen at boot", new[] { "Play", "Skip" }, Game.Bool(settings, "skipIntro", false), 0, false, "Experience");
        mainMenu = Choice("Main Menu", "Grouped puts modes such as Sparring and Time Attack in categories; Original lists every mode in one row", new[] { "Grouped", "Original" }, !Game.Bool(settings, "menuCategories", true), 0);
        unlock = Choice("Unlocks", "Earn offers only profile-earned items; Everything never overwrites your save", new[] { "Everything", "Earn" }, !Game.Bool(settings, "unlockAll", true), 0);
        earnAdded = Choice("Earn Added Costumes", "On, with Unlocks on Earn: each Story or single Time Attack clear opens one costume, added ones too; offline only", new[] { "Off", "On" }, Game.Bool(settings, "earnAddedCostumes", false), 0, true);
        cpuCostumes = new Row { Label = "CPU Costumes", Info = "Random dresses CPU opponents in any unlocked costume, and No DOA1 leaves out the DOA1 ones; offline only",
            Names = new[] { "Default", "Random", "No DOA1" }, Default = 0,
            Index = !Game.Bool(settings, "randomCpuCostumes", false) ? 0 : Game.Bool(settings, "cpuDoa1Costumes", true) ? 1 : 2 };
        addedCostumes = Choice("Added Costumes", "Off hides costumes imported from other DOA games and stops importing more; your own mods stay", new[] { "Off", "On" }, Game.Bool(settings, "addedCostumes", true), 1, true);
        christie = Choice("Christie", "Off takes Christie off the roster, gives Random its slot back and stops importing her", new[] { "Off", "On" }, Game.Bool(settings, "christie", true), 1, true);
        dedication = Choice("Dedication Card", "Tomonobu Itagaki memorial card before the Story Mode credits", new[] { "Show", "Hide" }, !Game.Bool(settings, "dedicationCard", true), 0);
        stageSelect = Choice("Stage Select", "Wide Hero shows a large live preview and every stage; Original keeps the game's strip", new[] { "Wide Hero", "Original" }, Game.Bool(settings, "classicStageSelect", false), 0);
        freeCamera = Choice("Free Camera", "Press F1 or click the right stick to fly the camera and take screenshots", new[] { "Off", "On" }, Game.Bool(settings, "freeCamera", false), 0, true, "Tools");
        swimsuits = Choice("Swimsuits", "In a fight, click L3: LB / LT P1, RB / RT P2, X / B favorite; built from your DOAXBV or DOAX2 disc", new[] { "Off", "On" }, Game.Bool(settings, "swimsuits", true), 1, true);
        startFavorite = Choice("Start In Favorite", "Each fighter starts in her first favorite swimsuit (L3 + X / B)", new[] { "Off", "On" }, Game.Bool(settings, "swimsuit_start_favorite", false), 0, true);
        textureDump = new Row { Label = "Texture Dump", Info = "Writes each texture once to textures/dumps for editing; may stutter while writing",
            Names = new[] { "Off", "PNG", "DDS" }, Default = 0,
            Index = Math.Max(0, Array.IndexOf(Dumps, Game.Str(settings, "textureDump", "off"))) };
        int savedKeyboardPort = Game.Int(settings, "keyboardPort", 0);
        keyboardPort = new Row { Label = "Keyboard Player", Section = "Controls", Info = "Which player port the keyboard controls when a controller is also plugged in",
            Names = new[] { "P1", "P2", "P3", "P4" }, Default = 0,
            Index = savedKeyboardPort >= 0 && savedKeyboardPort < 4 ? savedKeyboardPort : 0 };

        gameRow = new Row { Label = "Title", Info = "Choose which Dead or Alive Ultimate game to launch",
            Names = new[] { "DOA2 Ultimate", "DOA1 Ultimate" }, Default = 0,
            Index = Game.Str(settings, "game", "doa2u") == "doa1u" ? 1 : 0 };
        gameSource = Game.Str(settings, "game_source", null);
        importedDiscsSummary = ImportedDiscsSummary();
        chooseGame = new Row { Label = "Disc 2 ISO", Info = SourceName(), Action = "game" };
        updateRow = new Row { Label = "Release Check", Section = "Release Updates", Info = UpdateStatus(), Action = "update" };
        checkAtStart = Choice("Check at Startup", "Looks for a newer release automatically when the launcher opens", new[] { "Off", "On" }, Game.Bool(settings, "checkUpdates", true), 1, true);
        importRow = new Row { Label = "Import Disc", Info = "Choose or drop a DOA (PS1), DOA2 Hardcore (PS2), DOA3, DOA4, DOAXBV, DOAX2, or Dimensions disc to import its music and extras", Action = "import" };

        pages = new[] {
            new Page { Name = "Game", Info = "", Rows = new[] {
                new Row { Label = "Start Game", Info = "Saves your settings and launches the game (F5 or Start from any page)", Action = "play" },
                gameRow, chooseGame, importRow } },
            new Page { Name = "Video", HasDefaults = true, Info = "Display, frame rate, anti-aliasing, post-processing, and graphics backend settings",
                Rows = new[] { resolution, displayModeRow, screen, fps, msaa, smaa, sharpen, ao, lighting, uiUpscale, advancedRow, renderer, vrr } },
            new Page { Name = "Audio", HasDefaults = true, Info = "Surround output, DOA4 hit voices, voice clips and online chat",
                Rows = new[] { surround, voiceSetting,
                    new Row { Label = "Voice Editor", Info = "Pick each fighter's hit and KO clips and tune how often they play", Action = "voice-editor" },
                    voiceChat, textChat } },
            new Page { Name = "Gameplay", HasDefaults = true, Info = GameplayHint,
                Rows = new[] { intro, mainMenu, unlock, earnAdded, cpuCostumes, addedCostumes, christie, dedication, stageSelect, freeCamera, swimsuits, startFavorite, textureDump, keyboardPort,
                    new Row { Label = "Key Bindings", Info = "View and change the keyboard keys bound to each controller button", Action = "key-bindings" } } },
            new Page { Name = "Jukebox", Info = JukeboxStatus(), Rows = new[] {
                new Row { Label = "Music Folder", Section = "Custom Music", Info = "Open the user_music folder for your own MP3, WAV and FLAC songs; they appear in the Jukebox as USER", Action = "music" },
                new Row { Label = "Track Editor", Info = "Open the Jukebox Editor to preview, rename, and assign tracks", Action = "names" } } },
            new Page { Name = "Updates", HasDefaults = true, Info = UpdateStatus(), Rows = new[] { updateRow, checkAtStart,
                new Row { Label = "Backup Account", Section = "Support", Info = "Saves your online account to a file you keep. Never share it: whoever has it can play as you", Action = "backup-account" },
                new Row { Label = "Restore Account", Info = "Makes a backup file your online account again; the current one is kept as live-identity.bin.bak", Action = "restore-account" },
                new Row { Label = "Create Bug Report", Info = "Makes a ZIP of settings and recent logs to attach to an issue; it holds no account, saves or game files", Action = "bug-report" } } },
        };
        var schema = Game.LoadSchema();
        foreach (var pair in new Dictionary<string, Row> {
            { "game", gameRow }, { "game_source", chooseGame }, { "height", resolution }, { "displayMode", displayModeRow }, { "screen", screen }, { "fps", fps },
            { "msaa", msaa }, { "smaa", smaa }, { "sharpen", sharpen }, { "ambientOcclusion", ao }, { "lighting", lighting },
            { "uiUpscale", uiUpscale }, { "vulkan", renderer }, { "vrr", vrr }, { "surround", surround },
            { "hitVoiceVolume", voiceSetting }, { "voiceChat", voiceChat }, { "textChat", textChat },
            { "skipIntro", intro }, { "menuCategories", mainMenu }, { "unlockAll", unlock },
            { "earnAddedCostumes", earnAdded }, { "randomCpuCostumes", cpuCostumes }, { "addedCostumes", addedCostumes }, { "christie", christie }, { "dedicationCard", dedication }, { "classicStageSelect", stageSelect },
            { "freeCamera", freeCamera }, { "swimsuits", swimsuits }, { "swimsuit_start_favorite", startFavorite },
            { "textureDump", textureDump }, { "keyboardPort", keyboardPort }, { "checkUpdates", checkAtStart } })
            ApplySchema(schema, pair.Key, pair.Value, settings);
        savedVoiceChatIndex = voiceChat.Index;
        savedTextChatIndex = textChat.Index;
        savedCpuCostumesIndex = cpuCostumes.Index;
        RefreshGameState();
        row = built ? 0 : 2;
        // The exe's own icon, when the build embedded private\launcher-icon.ico, also marks the window and taskbar.
        // .NET Framework refuses a network-share path; the window then keeps the default icon.
        try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); }
        catch (ArgumentException) { }
        FormBorderStyle = FormBorderStyle.None;
        StartPosition = FormStartPosition.CenterScreen;
        KeyPreview = true;
        BackColor = Color.Black;
        Size initial = InitialWindowSize();
        ClientSize = initial;
        UpdateSceneScale();
        DoubleBuffered = true;
        AllowDrop = true;
        DrawBackground();
        timer.Tick += delegate { BuildTick(); };
        padTimer.Tick += delegate { PadTick(); };
        animTimer.Tick += delegate { AnimTick(); };
        // Buttons already down at start (the press that opened the launcher) wait for a release.
        padHeld = ReadPadButtons();
        padTimer.Start();
        startupDisc = disc;
    }

    static Size InitialWindowSize()
    {
        float dpiScale = 1f;
        try
        {
            using (Graphics g = Graphics.FromHwnd(IntPtr.Zero))
                dpiScale = Math.Max(1f, Math.Min(3f, g.DpiX / 96f));
        }
        catch (Exception) { }
        Rectangle work = Screen.PrimaryScreen.WorkingArea;
        float maxScale = Math.Min((work.Width * 0.92f) / W, (work.Height * 0.92f) / H);
        float s = Math.Max(1f, Math.Min(dpiScale, maxScale));
        return new Size((int)Math.Round(W * s), (int)Math.Round(H * s));
    }

    void UpdateSceneScale()
    {
        sceneScale = Math.Max(0.25f, Math.Min(ClientSize.Width / (float)W, ClientSize.Height / (float)H));
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing)
        {
            SdlPad.Shutdown();
            timer.Dispose(); padTimer.Dispose(); animTimer.Dispose();
            background.Dispose(); animFrame.Dispose();
            if (crossGlyph != null) crossGlyph.Dispose();
            if (circleGlyph != null) circleGlyph.Dispose();
            if (l1Glyph != null) l1Glyph.Dispose();
            if (r1Glyph != null) r1Glyph.Dispose();
            titleFont.Dispose(); sectionFont.Dispose(); navFont.Dispose(); rowFont.Dispose(); rowBoldFont.Dispose();
            ctrlFont.Dispose(); metaFont.Dispose(); ctaFont.Dispose(); smallFont.Dispose();
            logoFont.Dispose(); bigFont.Dispose(); ultimateFont.Dispose();
            far.Dispose(); near.Dispose(); center.Dispose(); wrap.Dispose();
        }
        base.Dispose(disposing);
    }

    bool Doa1uSelected { get { return gameRow != null && gameRow.Index == 1; } }
    string SelectedGame { get { return Games[gameRow != null ? gameRow.Index : 0]; } }
    bool SelectedSdlGpu { get { return renderer != null && renderer.Index != 0; } }

    bool IsPageVisible(int pageIndex)
    {
        return !(Doa1uSelected && pageIndex == JukeboxPage);
    }

    // Settings honoured only by DOA2U (runner.cpp / pc_settings_store.cpp) stay hidden while DOA1U is selected.
    bool IsRowVisibleForTitle(Row r)
    {
        if (!Doa1uSelected || r == null) return true;
        if (r == voiceSetting || r == intro || r == mainMenu || r == unlock || r == earnAdded || r == cpuCostumes || r == addedCostumes || r == christie
            || r == dedication || r == stageSelect || r == freeCamera || r == swimsuits || r == startFavorite
            || r == textureDump || r == importRow)
            return false;
        return r.Action != "voice-editor" && r.Action != "music" && r.Action != "names";
    }

    bool PageHasVisibleDefaults(int pageIndex)
    {
        return pages[pageIndex].HasDefaults && pages[pageIndex].Rows.Any(r => IsRowVisibleForTitle(r) && r.Names != null);
    }

    string RowInfo(Row r) { return r.Action == "play" && !Doa1uSelected ? PlayHint : r.Info; }

    string PageSubtitle(int pageIndex)
    {
        if (Doa1uSelected)
        {
            if (pageIndex == AudioPage) return "Surround output and online chat";
            if (pageIndex == GameplayPage) return "Keyboard controls";
        }
        return pages[pageIndex].Info;
    }

    void RefreshGameState()
    {
        string game = SelectedGame;
        discMissingDoa1u = game == "doa1u" && Game.DiscMissingDoa1u();
        built = !discMissingDoa1u && File.Exists(Game.RunnerFor(game, SelectedSdlGpu));
        needsRebuild = built && Game.NeedsUpdateRebuild(game);
        Text = Game.TitleFor(game);
        if (pages != null)
        {
            pages[GamePage].Info = BuildStatus();
            if (!IsPageVisible(menu)) { menu = GamePage; row = 0; scroll = 0; scrollPx = 0; }
            ClampScroll();
        }
    }

    bool HasTaskBar { get { return build != null || detecting || installing; } }
    bool CanCancelTask { get { return build != null || planningOptional; } }
    int ListStartY { get { return menu == GamePage ? GameListTopY : ListTopY; } }
    int ListBottom { get { return HasTaskBar ? TaskBarY - 6 : FooterY - 8; } }
    int CurrentRowH { get { return menu == GamePage ? GameRowH : RowH; } }

    void ComputeRowLayout(Row[] rows, out float[] yTops, out float totalHeight)
    {
        yTops = new float[rows.Length];
        float y = 0;
        int rh = CurrentRowH;
        for (int i = 0; i < rows.Length; i++)
        {
            if (rows[i].Section != null)
            {
                if (i > 0) y += SectionGap;
                y += SectionH;
            }
            else if (rows[i].Action == "toggle-advanced" && i > 0)
            {
                y += SectionGap;
            }
            yTops[i] = y;
            y += rh + RowGap;
        }
        totalHeight = y;
    }

    void ClampScroll()
    {
        Row[] rows = Rows;
        if (rows.Length == 0) { row = 0; scroll = 0; scrollPx = 0; maxScrollPx = 0; return; }
        row = Clamp(row, rows.Length - 1);
        float[] yTops;
        float totalH;
        ComputeRowLayout(rows, out yTops, out totalH);
        float viewH = Math.Max(40f, ListBottom - ListStartY);
        maxScrollPx = Math.Max(0f, totalH - viewH);
        float rowTop = yTops[row];
        if (rows[row].Section != null) rowTop = Math.Max(0f, rowTop - SectionH);
        float rowBot = yTops[row] + CurrentRowH;
        if (rowTop < scrollPx) scrollPx = rowTop;
        else if (rowBot > scrollPx + viewH) scrollPx = rowBot - viewH;
        scrollPx = Math.Max(0f, Math.Min(scrollPx, maxScrollPx));
        scroll = (int)Math.Round(scrollPx);
    }

    string SourceName()
    {
        return Game.IsIso(gameSource) ? "Disc: " + Path.GetFileName(gameSource) : "Choose or drop your Dead or Alive Ultimate Disc 2 ISO";
    }
    string BuildStatus()
    {
        if (updateBuild) return "Rebuilding after update to " + (Game.InstalledVersion() ?? "the new version") + "...";
        if (needsRebuild) return "Updated to " + (Game.InstalledVersion() ?? "a new version") + ". Choose Start Game to rebuild";
        if (discMissingDoa1u) return "No Doa1.xbe found on the imported disc";
        if (built) return Updater.Available ? "Built. Updates build again when the game starts" : "Built. Source checkouts rebuild manually";
        return Doa1uSelected ? "DOA1 Ultimate is not built yet: choose or drop your Disc 2 ISO" : "Not built yet: choose or drop your Disc 2 ISO";
    }

    // The albums tools\import_soundtrack.py has put in jukebox\ for the game's Jukebox.
    static string JukeboxStatus()
    {
        var albums = new[] { "doa3", "doa4", "doaxbv", "doad" }.Where(a => File.Exists(Path.Combine(Game.Jukebox(), a, "tracks.txt")))
            .Select(a => a == "doaxbv" ? "DOAX" : a.ToUpperInvariant()).ToArray();
        return albums.Length > 0 ? "In the Jukebox: DOA2U, " + string.Join(", ", albums) + ". Import more discs on the Game page"
            : "Import a DOA3, DOA4, DOAXBV, or Dimensions disc on the Game page to add its soundtrack";
    }

    string UpdateStatus()
    {
        return !Updater.Available ? "Updates are for the release ZIP; this is a source checkout"
            : pending != null ? "Version " + pending + " is available. Choose Install"
            : "Choose Check to look for a newer release";
    }

    protected override void OnShown(EventArgs e)
    {
        base.OnShown(e);
        if (Updater.Available && checkAtStart.Index == 1) Update(true);
        if (startupDisc != null) { string disc = startupDisc; startupDisc = null; UseDisc(disc); }
        else if (needsRebuild) StartUpdateBuild();
    }

    // Checks for a newer release, or installs the one found, on a worker thread. A quiet check shows nothing unless it finds one.
    void Update(bool quiet)
    {
        if (updating) return;
        // A quiet start-up check only reads, so it may run beside a build started from a dropped ISO.
        if ((build != null || detecting) && !quiet) { notice = "Wait for the current task to finish"; return; }
        if (!Updater.Available) { notice = UpdateStatus(); return; }
        bool install = pending != null;
        if (!quiet) notice = install ? "Downloading " + pending : "Checking for updates";
        if (install) taskProgress = "Downloading update " + pending + "...";
        updating = true;
        installing = install;
        new System.Threading.Thread(delegate ()
        {
            string version = null, error = null;
            try { version = Updater.Run(install ? "install" : "check"); }
            catch (Exception e) { error = e.Message; }
            if (!IsDisposed && IsHandleCreated)
                try { BeginInvoke(new Action(() => FinishUpdate(install, version, quiet ? null : error, quiet))); } catch (InvalidOperationException) { }
        }) { IsBackground = true }.Start();
    }

    void FinishUpdate(bool installed, string version, string error, bool quiet)
    {
        updating = installing = false;
        if (build == null && !detecting) taskProgress = null;
        // An install prints nothing when the release it found is no longer newer.
        if (error == null) pending = installed ? null : version;
        updateRow.Info = pages[UpdatePage].Info = UpdateStatus();
        if (error == null && installed && version != null)
        {
            MessageBox.Show(this, "Updated to " + version + ". The launcher restarts and rebuilds the game, which takes a few minutes.", Game.Title);
            Process.Start(Application.ExecutablePath);
            Close();
            return;
        }
        if (error != null) notice = error;
        else if (!quiet) notice = pending != null ? UpdateStatus() : "You have the latest version";
        Invalidate();
    }

    static int DecodeHitVoiceVolume(string volume, int fallback)
    {
        return volume == "quiet" ? 1 : volume == "normal" ? 2 : volume == "loud" ? 3 : fallback;
    }

    static int HitVoicesIndex(Dictionary<string, object> settings)
    {
        string volume = Game.Str(settings, "hitVoiceVolume", "normal");
        return !Game.Bool(settings, "hitVoices", true) ? 0 : DecodeHitVoiceVolume(volume, 2);
    }

    // The game can update shared settings while this window is open.
    public Dictionary<string, object> Settings()
    {
        return BuildSettings(true);
    }

    Dictionary<string, object> BuildSettings(bool forPlay)
    {
        bool readable;
        var merged = Game.LoadSettings(out readable);
        if (!readable) throw new IOException("Cannot read launcher.json.");
        merged["game"] = SelectedGame;
        merged["height"] = Heights[resolution.Index];
        merged["displayMode"] = DisplayModes[displayModeRow.Index];
        merged["msaa"] = Samples[msaa.Index];
        merged["smaa"] = smaa.Index == 1;
        merged["sharpen"] = Sharpens[sharpen.Index];
        merged["ambientOcclusion"] = ao.Index == 1;
        merged["lighting"] = lighting.Index == 1 ? "per-pixel" : "original";
        // Recalculate an unchanged ultrawide size on Play only if the game hasn't changed it.
        if (screen.Index != savedScreenIndex || (!merged.ContainsKey("screen") && !merged.ContainsKey("widescreen")) ||
            (forPlay && screen.Index == 3 && Game.ScreenShape(merged) == savedShape))
        {
            merged["widescreen"] = screen.Index != 0;
            merged["screen"] = screen.Index == 3 ? Game.UltrawideShape() : Screens[screen.Index];
        }
        merged["vulkan"] = renderer.Index != 0;
        merged["d3d12"] = renderer.Index == 2;
        merged["vrr"] = vrr.Index == 1;
        merged["uiUpscale"] = uiUpscale.Index == 1;
        merged["menuCategories"] = mainMenu.Index == 0;
        merged["fps"] = FpsValues[fps.Index];
        merged["skipIntro"] = intro.Index == 1;
        merged["surround"] = surround.Index == 1;
        merged["unlockAll"] = unlock.Index == 0;
        merged["freeCamera"] = freeCamera.Index == 1;
        merged["earnAddedCostumes"] = earnAdded.Index == 1;
        // Keep newer in-game CPU costume settings unless this launcher row was edited or missing on disk.
        if (cpuCostumesEdited || cpuCostumes.Index != savedCpuCostumesIndex ||
            !merged.ContainsKey("randomCpuCostumes") || !merged.ContainsKey("cpuDoa1Costumes"))
        {
            merged["randomCpuCostumes"] = cpuCostumes.Index != 0;
            merged["cpuDoa1Costumes"] = cpuCostumes.Index != 2;
        }
        merged["addedCostumes"] = addedCostumes.Index == 1;
        merged["christie"] = christie.Index == 1;
        merged["swimsuits"] = swimsuits.Index == 1;
        merged["swimsuit_start_favorite"] = startFavorite.Index == 1;
        merged["dedicationCard"] = dedication.Index == 0;
        merged["classicStageSelect"] = stageSelect.Index == 1;
        merged["textureDump"] = Dumps[textureDump.Index];
        merged["keyboardPort"] = keyboardPort.Index;
        // Keep newer in-game chat settings unless this launcher row was edited or missing on disk.
        if (voiceChatEdited || voiceChat.Index != savedVoiceChatIndex || !merged.ContainsKey("voiceChat"))
        {
            merged["voiceChat"] = VoiceChats[voiceChat.Index];
        }
        if (textChatEdited || textChat.Index != savedTextChatIndex || !merged.ContainsKey("textChat"))
        {
            merged["textChat"] = TextChats[textChat.Index];
        }
        merged["checkUpdates"] = checkAtStart.Index == 1;
        if (!string.IsNullOrEmpty(gameSource)) merged["game_source"] = gameSource;
        merged["hitVoices"] = voiceSetting.Index != 0;
        // Turning Hit Voices off preserves the previously chosen volume (matching pc_settings_store.cpp).
        if (voiceSetting.Index != 0)
            merged["hitVoiceVolume"] = voiceSetting.Index == 1 ? "quiet" : voiceSetting.Index == 3 ? "loud" : "normal";
        return merged;
    }

    bool TrySaveSettings(bool forPlay, Dictionary<string, object> extra = null)
    {
        try
        {
            var merged = BuildSettings(forPlay);
            if (extra != null)
                foreach (var kv in extra) merged[kv.Key] = kv.Value;
            Game.SaveSettings(merged);
            if (screen.Index != savedScreenIndex) savedShape = Game.ScreenShape(merged);
            savedScreenIndex = screen.Index;
            if (voiceChatEdited || voiceChat.Index != savedVoiceChatIndex) { savedVoiceChatIndex = voiceChat.Index; voiceChatEdited = false; }
            if (textChatEdited || textChat.Index != savedTextChatIndex) { savedTextChatIndex = textChat.Index; textChatEdited = false; }
            if (cpuCostumesEdited || cpuCostumes.Index != savedCpuCostumesIndex) { savedCpuCostumesIndex = cpuCostumes.Index; cpuCostumesEdited = false; }
            return true;
        }
        catch (Exception error) when (error is IOException || error is UnauthorizedAccessException)
        {
            MessageBox.Show(this, "Cannot save settings. " + error.Message, Game.Title,
                MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return false;
        }
    }

    static Color Rgb(int r, int g, int b, int a = 255) { return Color.FromArgb(a, r, g, b); }
    string Verb(string action)
    {
        if (action == "play") return "Launch";
        if (action == "update") return updating ? "Working..." : pending != null ? "Install" : "Check";
        if (action == "names" || action == "voice-editor" || action == "key-bindings") return "Open Editor";
        if (action == "game") return "Choose ISO";
        if (action == "import") return "Choose Disc";
        if (action == "backup-account") return "Backup";
        if (action == "restore-account") return "Restore";
        if (action == "bug-report") return "Create";
        return "Open";
    }

    string RowDetail(Row r)
    {
        if (r.Action == "game") return Game.IsIso(gameSource) ? Path.GetFileName(gameSource) : "No ISO selected";
        if (r.Action == "import") return importedDiscsSummary;
        if (r.Action == "update") return pending != null ? "v" + pending + " available" : (Updater.Available ? "Up to date" : "Source checkout");
        return null;
    }

    // Loads the backdrop cleanly onto a dark obsidian base (avoiding white edge fringe on transparent PNGs).
    void DrawBackground()
    {
        string own = new[] {
            Game.Private("launcher-background.png"),
            Game.Private("launcher-background.jpg"),
            Path.Combine(Game.Root, @"tools\launcher-background.jpg")
        }.FirstOrDefault(File.Exists);
        using (var bg = Graphics.FromImage(background))
        using (var stream = own != null ? File.OpenRead(own) : null)
        {
            bg.Clear(Rgb(16, 13, 12));
            bg.InterpolationMode = InterpolationMode.HighQualityBicubic;
            if (stream != null) using (var image = Image.FromStream(stream)) bg.DrawImage(image, 0, 0, W, H);
        }
    }

    // Brushed silver, as on the title logo. Caller disposes the returned brush.
    static LinearGradientBrush Chrome(float y, float h)
    {
        var brush = new LinearGradientBrush(new RectangleF(0, y, 10, h), Color.White, Color.Gray, 90f);
        brush.InterpolationColors = new ColorBlend {
            Colors = new[] { Rgb(251, 251, 249), Rgb(212, 215, 216), Rgb(138, 143, 146), Rgb(201, 204, 204), Rgb(240, 240, 238) },
            Positions = new[] { 0f, .38f, .52f, .7f, 1f } };
        return brush;
    }

    static void Shadowed(Graphics g, string text, Font font, Brush brush, RectangleF rect, StringFormat format, int d)
    {
        using (var shadow = new SolidBrush(Rgb(20, 14, 10, 230)))
            g.DrawString(text, font, shadow, new RectangleF(rect.X + d, rect.Y + d, rect.Width, rect.Height), format);
        g.DrawString(text, font, brush, rect, format);
    }

    static GraphicsPath RoundedRect(float x, float y, float w, float h, float r)
    {
        float d = Math.Min(r * 2f, Math.Min(w, h));
        var path = new GraphicsPath();
        if (d <= 0.5f) { path.AddRectangle(new RectangleF(x, y, w, h)); return path; }
        path.AddArc(x, y, d, d, 180, 90);
        path.AddArc(x + w - d, y, d, d, 270, 90);
        path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
        path.AddArc(x, y + h - d, d, d, 90, 90);
        path.CloseFigure();
        return path;
    }

    static GraphicsPath Pill(float x, float y, float w, float h)
    {
        return RoundedRect(x, y, w, h, h / 2f);
    }

    static GraphicsPath DiscordLogo(float x, float y, float size)
    {
        var points = new PointF[DiscordOutline.Length / 2];
        for (int i = 0; i < points.Length; i++) points[i] = new PointF(DiscordOutline[2 * i], DiscordOutline[2 * i + 1]);
        var path = new GraphicsPath(FillMode.Alternate);
        path.AddBeziers(points);
        path.CloseFigure();
        path.AddEllipse(5.86f, 10.49f, 4.32f, 4.84f);
        path.AddEllipse(13.83f, 10.49f, 4.32f, 4.84f);
        using (var m = new Matrix(size / 24, 0, 0, size / 24, x, y))
            path.Transform(m);
        return path;
    }

    void OpenDiscord()
    {
        try { Process.Start(DiscordUrl); }
        catch (Win32Exception) { notice = "No browser opened; visit " + DiscordUrl; }
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        Graphics g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
        // Plain Bilinear upscaling is a slow GDI+ path (~250ms a frame at 2.7x); this one is not.
        g.InterpolationMode = InterpolationMode.HighQualityBilinear;
        if (animTimer.Enabled)
        {
            g.DrawImage(animFrame, (ClientSize.Width - W * sceneScale) / 2f, (ClientSize.Height - H * sceneScale) / 2f, W * sceneScale, H * sceneScale);
            return;
        }
        if (ClientSize.Width != W || ClientSize.Height != H)
        {
            g.TranslateTransform((ClientSize.Width - W * sceneScale) / 2f, (ClientSize.Height - H * sceneScale) / 2f);
            g.ScaleTransform(sceneScale, sceneScale);
        }
        PaintScene(g, true);
    }

    void PaintScene(Graphics g, bool updateHitBoxes)
    {
        Color gold = Rgb(229, 181, 123), goldHover = Rgb(240, 198, 145);
        Color ink = Rgb(243, 236, 228), inkSoft = Rgb(206, 196, 187), muted = Rgb(158, 147, 137), darkInk = Rgb(26, 19, 13);
        Color readyDot = Rgb(107, 203, 139), danger = Rgb(201, 77, 69), dangerHover = Rgb(222, 95, 86);

        // Softened atmospheric backdrop across the right workspace.
        g.DrawImage(background, 0, 0);
        using (var scrim = new LinearGradientBrush(new Rectangle(RailW, 0, W - RailW, H), Rgb(16, 13, 12, 236), Rgb(16, 13, 12, 212), 0f))
            g.FillRectangle(scrim, RailW, TopH, W - RailW, H - TopH);

        using (var inkBrush = new SolidBrush(ink))
        using (var softBrush = new SolidBrush(inkSoft))
        using (var mutedBrush = new SolidBrush(muted))
        using (var darkBrush = new SolidBrush(darkInk))
        using (var goldBrush = new SolidBrush(gold))
        using (var hairline = new Pen(Rgb(255, 255, 255, 18)))
        {
            // Left navigation rail.
            using (var railBg = new SolidBrush(Rgb(18, 15, 14, 248)))
                g.FillRectangle(railBg, 0, TopH, RailW, H - TopH);
            g.DrawLine(hairline, RailW, TopH, RailW, H);

            // Top window header bar.
            using (var topBg = new SolidBrush(Rgb(14, 12, 11, 248)))
                g.FillRectangle(topBg, 0, 0, W, TopH);
            g.DrawLine(hairline, 0, TopH, W, TopH);

            // Quiet brand wordmark + status indicator on the left of the header bar.
            string brand = Doa1uSelected ? "DEAD OR ALIVE 1 ULTIMATE" : "DEAD OR ALIVE 2 ULTIMATE";
            float brandW = g.MeasureString(brand, smallFont).Width;
            g.DrawString(brand, smallFont, softBrush, new RectangleF(18, 0, brandW + 4, TopH), near);
            float dotX = 18 + brandW + 14;
            using (var dotBrush = new SolidBrush(pending != null || needsRebuild || updateBuild || !built || discMissingDoa1u ? gold : readyDot))
                g.FillEllipse(dotBrush, dotX, TopH / 2f - 3.5f, 7, 7);
            string statusLabel = updateBuild ? "Rebuilding..." : needsRebuild ? "Rebuild needed" : discMissingDoa1u ? "Doa1.xbe missing on disc" : pending != null ? "Update available" : (built ? "Ready to play" : "Not built yet");
            g.DrawString(statusLabel, metaFont, mutedBrush, new RectangleF(dotX + 12, 0, 220, TopH), near);

            // Minimal ghost window controls (minimize, fullscreen/restore, close).
            var newCaps = new RectangleF[3];
            float cx = W - 12;
            for (int c = 2; c >= 0; c--)
            {
                cx -= 34;
                if (c < 2) cx -= 4;
                newCaps[c] = new RectangleF(cx, 7, 34, 24);
                if (hoverCap == c)
                {
                    using (var p = RoundedRect(newCaps[c].X, newCaps[c].Y, newCaps[c].Width, newCaps[c].Height, 5))
                    using (var hb = new SolidBrush(c == 2 ? danger : Rgb(255, 255, 255, 24)))
                        g.FillPath(hb, p);
                }
                Color iconCol = hoverCap == c ? Color.White : inkSoft;
                using (var pen = new Pen(iconCol, 1.5f) { StartCap = LineCap.Round, EndCap = LineCap.Round })
                {
                    float px = newCaps[c].X + newCaps[c].Width / 2f, py = newCaps[c].Y + newCaps[c].Height / 2f;
                    if (c == 0) g.DrawLine(pen, px - 5, py + 3, px + 5, py + 3);
                    else if (c == 2) { g.DrawLine(pen, px - 4, py - 4, px + 4, py + 4); g.DrawLine(pen, px - 4, py + 4, px + 4, py - 4); }
                    else if (!fullscreen) g.DrawRectangle(pen, px - 4.5f, py - 4.5f, 9, 9);
                    else
                    {
                        g.DrawRectangle(pen, px - 5, py - 2.5f, 7.5f, 7.5f);
                        g.DrawLines(pen, new[] { new PointF(px - 2.5f, py - 2.5f), new PointF(px - 2.5f, py - 5), new PointF(px + 5, py - 5), new PointF(px + 5, py + 2.5f), new PointF(px + 2.5f, py + 2.5f) });
                    }
                }
            }
            if (updateHitBoxes) caps = newCaps;

            // Left navigation items.
            var newTabs = new RectangleF[pages.Length];
            float ny = TopH + 16;
            for (int m = 0; m < pages.Length; m++)
            {
                if (!IsPageVisible(m)) { newTabs[m] = RectangleF.Empty; continue; }
                var nr = new RectangleF(12, ny, RailW - 24, 38);
                newTabs[m] = nr;
                bool active = m == menu;
                bool hovered = m == hoverTab;
                if (active)
                {
                    using (var p = RoundedRect(nr.X, nr.Y, nr.Width, nr.Height, 7))
                    using (var bg = new SolidBrush(inPage ? Rgb(229, 181, 123, 28) : Rgb(229, 181, 123, 52)))
                    using (var border = new Pen(inPage ? Rgb(229, 181, 123, 75) : gold, 1.25f))
                    {
                        g.FillPath(bg, p);
                        g.DrawPath(border, p);
                    }
                }
                else if (hovered)
                {
                    using (var p = RoundedRect(nr.X, nr.Y, nr.Width, nr.Height, 7))
                    using (var bg = new SolidBrush(Rgb(255, 255, 255, 14)))
                        g.FillPath(bg, p);
                }
                using (var tb = new SolidBrush(active ? ink : (hovered ? ink : inkSoft)))
                    g.DrawString(pages[m].Name, active ? navFont : rowFont, tb, new RectangleF(nr.X + 14, nr.Y, nr.Width - 36, nr.Height), near);
                if (active) g.FillEllipse(goldBrush, nr.Right - 18, nr.Y + nr.Height / 2f - 3, 6, 6);
                else if (m == UpdatePage && pending != null) g.FillEllipse(goldBrush, nr.Right - 18, nr.Y + nr.Height / 2f - 3, 6, 6);
                ny += 42;
            }
            if (updateHitBoxes) tabs = newTabs;

            // Bottom pinned section of left rail: primary Play/Build CTA + quiet Discord link.
            g.DrawLine(hairline, 16, H - 118, RailW - 16, H - 118);
            var newPlayBtn = new RectangleF(14, H - 104, RailW - 28, 42);
            bool canPlay = built && !needsRebuild && build == null && !detecting && !installing;
            bool primaryGold = canPlay || ((!built || needsRebuild) && build == null && !detecting && !installing);
            using (var pp = RoundedRect(newPlayBtn.X, newPlayBtn.Y, newPlayBtn.Width, newPlayBtn.Height, 8))
            using (var pb = new SolidBrush(primaryGold ? (hoverPlay ? goldHover : gold) : (hoverPlay ? Rgb(255, 255, 255, 28) : Rgb(255, 255, 255, 16))))
            {
                g.FillPath(pb, pp);
                if (!primaryGold) using (var border = new Pen(Rgb(255, 255, 255, 36))) g.DrawPath(border, pp);
            }
            string ctaLabel = (build != null && task == "build") || planningOptional ? (updateBuild ? "Rebuilding..." : "Building...")
                : (build != null || detecting || installing) ? "Working..."
                : needsRebuild ? "Rebuild"
                : built ? "Play" : "Choose ISO";
            g.DrawString(ctaLabel, ctaFont, primaryGold ? darkBrush : inkBrush, newPlayBtn, center);
            if (canPlay)
            {
                string keyTag = gamepadMode ? "START" : "F5";
                using (var hintBrush = new SolidBrush(Rgb(26, 19, 13, 150)))
                    g.DrawString(keyTag, smallFont, hintBrush, new RectangleF(newPlayBtn.X, newPlayBtn.Y, newPlayBtn.Width - 12, newPlayBtn.Height), far);
            }
            if (updateHitBoxes) playBtn = newPlayBtn;

            var newDiscord = new RectangleF(14, H - 50, RailW - 28, 32);
            if (hoverDiscord)
            {
                using (var dp = RoundedRect(newDiscord.X, newDiscord.Y, newDiscord.Width, newDiscord.Height, 6))
                using (var db = new SolidBrush(Rgb(88, 101, 242, 48)))
                    g.FillPath(db, dp);
            }
            using (var logoPath = DiscordLogo(newDiscord.X + 12, newDiscord.Y + 8, 16))
            using (var lb = new SolidBrush(hoverDiscord ? Rgb(148, 160, 255) : muted))
                g.FillPath(lb, logoPath);
            g.DrawString("Join Discord", metaFont, hoverDiscord ? inkBrush : mutedBrush, new RectangleF(newDiscord.X + 36, newDiscord.Y, newDiscord.Width - 42, newDiscord.Height), near);
            if (updateHitBoxes) discord = newDiscord;

            // Right workspace content.
            Page page = pages[menu];
            RectangleF newResetBtn = RectangleF.Empty;
            if (menu == GamePage)
            {
                // Hero banner showcasing the castle-bridge artwork and silver DOA2U title logo.
                var hero = new RectangleF(ContentX, HeaderY, ContentW, GameHeroH);
                using (var heroPath = RoundedRect(hero.X, hero.Y, hero.Width, hero.Height, 10))
                {
                    GraphicsState saved = g.Save();
                    g.SetClip(heroPath);
                    g.DrawImage(background, hero, new RectangleF(240, 28, 720, 270), GraphicsUnit.Pixel);
                    using (var shade = new LinearGradientBrush(hero, Rgb(14, 11, 10, 18), Rgb(14, 11, 10, 232), 90f))
                    {
                        shade.InterpolationColors = new ColorBlend {
                            Colors = new[] { Rgb(14, 11, 10, 20), Rgb(14, 11, 10, 90), Rgb(14, 11, 10, 238) },
                            Positions = new[] { 0f, 0.55f, 1f } };
                        g.FillRectangle(shade, hero);
                    }
                    // Iconic brushed-silver title emblem in the upper-right of the hero card.
                    string numeral = Doa1uSelected ? "1" : "2";
                    float logoRight = hero.Right - 22, two = g.MeasureString(numeral, bigFont).Width;
                    using (var c2 = Chrome(hero.Y + 14, 58)) Shadowed(g, numeral, bigFont, c2, new RectangleF(hero.X, hero.Y + 14, logoRight - hero.X, 58), far, 2);
                    using (var c1 = Chrome(hero.Y + 28, 36)) Shadowed(g, "DEAD OR ALIVE", logoFont, c1, new RectangleF(hero.X, hero.Y + 28, logoRight - hero.X - two + 4, 36), far, 2);
                    using (var c3 = Chrome(hero.Y + 66, 24)) Shadowed(g, "ULTIMATE", ultimateFont, c3, new RectangleF(hero.X, hero.Y + 66, logoRight - hero.X - 4, 24), far, 2);

                    // Bottom-left hero status + compact current config summary.
                    string heroTitle = discMissingDoa1u ? "DOA1U Unavailable" : (built ? "Ready to Fight" : "Build Required");
                    string configSummary = string.Format("{0}  \u00B7  {1}  \u00B7  {2}  \u00B7  {3}",
                            resolution.Names[resolution.Index], displayModeRow.Names[displayModeRow.Index],
                            renderer.Names[renderer.Index], surround.Names[surround.Index]);
                    string heroSub = built ? configSummary
                        : discMissingDoa1u ? "No Doa1.xbe found on the imported disc"
                        : Doa1uSelected ? "DOA1 Ultimate is not built yet. Choose or drop your Disc 2 ISO"
                        : SourceName();
                    g.DrawString(heroTitle, titleFont, inkBrush, new RectangleF(hero.X + 20, hero.Bottom - 56, hero.Width - 40, 26), near);
                    g.DrawString(heroSub, metaFont, softBrush, new RectangleF(hero.X + 20, hero.Bottom - 28, hero.Width - 40, 20), near);
                    g.Restore(saved);
                    using (var border = new Pen(Rgb(255, 255, 255, 28))) g.DrawPath(border, heroPath);
                }
            }
            else
            {
                // Clean page title, subtitle, and optional header Reset Defaults button.
                bool showDefaults = PageHasVisibleDefaults(menu);
                float headTextW = showDefaults ? ContentW - 140 : ContentW;
                g.DrawString(page.Name, titleFont, inkBrush, new RectangleF(ContentX, HeaderY - 2, headTextW, 26), near);
                g.DrawString(PageSubtitle(menu), metaFont, mutedBrush, new RectangleF(ContentX, HeaderY + 25, headTextW, 18), near);
                if (showDefaults)
                {
                    bool armed = resetArmedPage == menu && DateTime.UtcNow < resetArmedUntil;
                    string resetLabel = armed ? "Confirm Reset?" : "Reset Defaults";
                    float rw = g.MeasureString(resetLabel, ctrlFont).Width + 24;
                    newResetBtn = new RectangleF(ContentRight - rw, HeaderY + 4, rw, 28);
                    using (var rp = RoundedRect(newResetBtn.X, newResetBtn.Y, newResetBtn.Width, newResetBtn.Height, 6))
                    using (var rb = new SolidBrush(armed ? Rgb(229, 181, 123, 56) : (hoverReset ? Rgb(255, 255, 255, 24) : Rgb(255, 255, 255, 12))))
                    using (var rpen = new Pen(armed ? gold : (hoverReset ? Rgb(255, 255, 255, 50) : Rgb(255, 255, 255, 24))))
                    {
                        g.FillPath(rb, rp);
                        g.DrawPath(rpen, rp);
                    }
                    g.DrawString(resetLabel, ctrlFont, armed ? goldBrush : (hoverReset ? inkBrush : softBrush), newResetBtn, center);
                }
                g.DrawLine(hairline, ContentX, ListTopY - 8, ContentRight, ListTopY - 8);
            }
            if (updateHitBoxes) resetBtn = newResetBtn;

            // Scrollable grouped rows list.
            Row[] rows = Rows;
            ClampScroll();
            float[] yTops;
            float totalH;
            ComputeRowLayout(rows, out yTops, out totalH);
            int listTop = ListStartY, listBot = ListBottom, rh = CurrentRowH;
            bool hasScroll = maxScrollPx > 1f;
            float listRight = hasScroll ? ContentRight - 14 : ContentRight;

            var newRowRects = new RectangleF[rows.Length];
            var newSegRects = new RectangleF[rows.Length][];

            GraphicsState listClip = g.Save();
            g.SetClip(new RectangleF(ContentX - 2, listTop, ContentW + 4, Math.Max(1, listBot - listTop)));
            for (int i = 0; i < rows.Length; i++)
            {
                Row r = rows[i];
                float ry = listTop + yTops[i] - scrollPx;

                // Optional calm section header above the row.
                if (r.Section != null)
                {
                    float sy = ry - SectionH;
                    if (sy + SectionH >= listTop && sy <= listBot)
                    {
                        float sw = g.MeasureString(r.Section, sectionFont).Width;
                        g.DrawString(r.Section, sectionFont, mutedBrush, new RectangleF(ContentX + 2, sy, sw + 6, SectionH), near);
                        g.DrawLine(hairline, ContentX + sw + 14, sy + SectionH / 2f + 1, listRight, sy + SectionH / 2f + 1);
                    }
                }

                if (ry + rh < listTop || ry > listBot) continue;

                var rr = new RectangleF(ContentX, ry, listRight - ContentX, rh);
                newRowRects[i] = rr;
                bool selected = inPage && i == row;
                bool hovered = i == hoverRow;

                if (selected || hovered)
                {
                    using (var rp = RoundedRect(rr.X, rr.Y, rr.Width, rr.Height, 6))
                    using (var rb = new SolidBrush(selected ? Rgb(229, 181, 123, 24) : Rgb(255, 255, 255, 11)))
                    {
                        g.FillPath(rb, rp);
                        if (selected) using (var border = new Pen(Rgb(229, 181, 123, 72))) g.DrawPath(border, rp);
                    }
                }

                if (r.Action == "toggle-advanced")
                {
                    string prefix = videoAdvancedOpen ? "\u25BE  " : "\u25B8  ";
                    g.DrawString(prefix + r.Label, selected ? rowBoldFont : rowFont, selected ? goldBrush : softBrush,
                        new RectangleF(rr.X + 12, rr.Y, 180, rr.Height), near);
                    string summary = videoAdvancedOpen ? "Hide advanced options"
                        : (renderer.Names[renderer.Index] + "  \u00B7  VRR " + vrr.Names[vrr.Index]);
                    g.DrawString(summary, metaFont, mutedBrush, new RectangleF(rr.X + 190, rr.Y, rr.Width - 204, rr.Height), far);
                    continue;
                }

                // Row label on the left.
                g.DrawString(r.Label, selected ? rowBoldFont : rowFont, selected ? inkBrush : softBrush,
                    new RectangleF(rr.X + 12, rr.Y, 210, rr.Height), near);

                if (r.Action != null)
                {
                    string verb = Verb(r.Action);
                    float bw = Math.Max(88f, g.MeasureString(verb, ctrlFont).Width + 26f);
                    var btn = new RectangleF(rr.Right - bw - 8, rr.Y + (rr.Height - 26) / 2f, bw, 26);
                    newSegRects[i] = new[] { btn };
                    bool hot = hovered;
                    Color fill = hot ? Rgb(229, 181, 123, 44) : (selected ? Rgb(255, 255, 255, 26) : Rgb(255, 255, 255, 16));
                    Color borderCol = hot ? Rgb(229, 181, 123, 150) : Rgb(255, 255, 255, 34);
                    using (var bp = RoundedRect(btn.X, btn.Y, btn.Width, btn.Height, 6))
                    using (var bb = new SolidBrush(fill))
                    using (var bpen = new Pen(borderCol))
                    {
                        g.FillPath(bb, bp);
                        g.DrawPath(bpen, bp);
                    }
                    g.DrawString(verb, ctrlFont, inkBrush, btn, center);
                    string detail = RowDetail(r);
                    if (detail != null)
                        g.DrawString(detail, metaFont, mutedBrush, new RectangleF(rr.X + 190, rr.Y, Math.Max(20, btn.X - (rr.X + 204)), rr.Height), far);
                }
                else if (r.IsToggle)
                {
                    bool on = r.Index == 1;
                    float tw = 42, th = 22;
                    var track = new RectangleF(rr.Right - tw - 10, rr.Y + (rr.Height - th) / 2f, tw, th);
                    newSegRects[i] = new[] { track };
                    string state = r.Names != null && r.Index >= 0 && r.Index < r.Names.Length ? r.Names[r.Index] : (on ? "On" : "Off");
                    float maxStateW = Math.Max(38f, track.X - 8f - (rr.X + 226f));
                    float stateW = Math.Min(maxStateW, Math.Max(38f, g.MeasureString(state, metaFont).Width + 4f));
                    g.DrawString(state, metaFont, on ? goldBrush : mutedBrush, new RectangleF(track.X - stateW - 8f, rr.Y, stateW, rr.Height), far);
                    using (var tp = Pill(track.X, track.Y, track.Width, track.Height))
                    using (var tb = new SolidBrush(on ? gold : Rgb(255, 255, 255, 20)))
                    using (var tpen = new Pen(on ? gold : Rgb(255, 255, 255, 42)))
                    {
                        g.FillPath(tb, tp);
                        g.DrawPath(tpen, tp);
                    }
                    float knob = 16, kx = on ? track.Right - knob - 3 : track.X + 3;
                    using (var kb = new SolidBrush(on ? darkInk : ink))
                        g.FillEllipse(kb, kx, track.Y + 3, knob, knob);
                }
                else
                {
                    // Segmented control: every option directly clickable in one click.
                    int n = r.Names.Length;
                    float[] sws = new float[n];
                    float totalSegW = 0;
                    for (int s = 0; s < n; s++)
                    {
                        sws[s] = Math.Max(46f, g.MeasureString(r.Names[s], ctrlFont).Width + 20f);
                        totalSegW += sws[s];
                    }
                    float trayH = 26, trayX = rr.Right - totalSegW - 8, trayY = rr.Y + (rr.Height - trayH) / 2f;
                    var segs = new RectangleF[n];
                    using (var trayPath = RoundedRect(trayX, trayY, totalSegW, trayH, 6))
                    using (var trayBg = new SolidBrush(Rgb(255, 255, 255, 11)))
                    using (var trayBorder = new Pen(Rgb(255, 255, 255, 24)))
                    {
                        g.FillPath(trayBg, trayPath);
                        float sx = trayX;
                        for (int s = 0; s < n; s++)
                        {
                            var sr = new RectangleF(sx, trayY, sws[s], trayH);
                            segs[s] = sr;
                            bool active = s == r.Index;
                            bool segHot = hovered && hoverSeg == s;
                            if (active)
                            {
                                using (var sp = RoundedRect(sr.X + 1.5f, sr.Y + 1.5f, sr.Width - 3f, sr.Height - 3f, 4.5f))
                                using (var sb = new SolidBrush(selected || segHot ? goldHover : gold))
                                    g.FillPath(sb, sp);
                            }
                            else if (segHot)
                            {
                                using (var sp = RoundedRect(sr.X + 1.5f, sr.Y + 1.5f, sr.Width - 3f, sr.Height - 3f, 4.5f))
                                using (var sb = new SolidBrush(Rgb(255, 255, 255, 22)))
                                    g.FillPath(sb, sp);
                            }
                            g.DrawString(r.Names[s], ctrlFont, active ? darkBrush : (segHot ? inkBrush : softBrush), sr, center);
                            sx += sws[s];
                        }
                        g.DrawPath(trayBorder, trayPath);
                    }
                    newSegRects[i] = segs;
                }
            }
            g.Restore(listClip);
            if (updateHitBoxes) { rowRects = newRowRects; segRects = newSegRects; }

            // Slim scrollbar when content exceeds viewport (e.g. when Advanced is expanded).
            if (hasScroll)
            {
                float trackX = ContentRight - 5;
                float viewH = Math.Max(40f, listBot - listTop);
                float thumbH = Math.Max(28f, viewH * viewH / Math.Max(viewH, totalH));
                float thumbY = listTop + (viewH - thumbH) * (scrollPx / maxScrollPx);
                using (var tb = new SolidBrush(Rgb(255, 255, 255, 20)))
                using (var thb = new SolidBrush(Rgb(229, 181, 123, 150)))
                using (var trackP = Pill(trackX, listTop, 4, viewH))
                using (var thumbP = Pill(trackX, thumbY, 4, thumbH))
                {
                    g.FillPath(tb, trackP);
                    g.FillPath(thb, thumbP);
                }
            }

            // Dedicated task progress strip above the footer during builds/imports/updates.
            RectangleF newCancelBtn = RectangleF.Empty;
            if (HasTaskBar)
            {
                var strip = new RectangleF(ContentX, TaskBarY, ContentW, TaskBarH);
                using (var sp = RoundedRect(strip.X, strip.Y, strip.Width, strip.Height, 6))
                using (var sb = new SolidBrush(Rgb(229, 181, 123, 28)))
                using (var spen = new Pen(Rgb(229, 181, 123, 85)))
                {
                    g.FillPath(sb, sp);
                    g.DrawPath(spen, sp);
                }
                float textRight = strip.Right - 10;
                if (CanCancelTask)
                {
                    float cw = Math.Max(68f, g.MeasureString("Cancel", ctrlFont).Width + 22f);
                    newCancelBtn = new RectangleF(strip.Right - cw - 4, strip.Y + 3, cw, strip.Height - 6);
                    using (var cp = RoundedRect(newCancelBtn.X, newCancelBtn.Y, newCancelBtn.Width, newCancelBtn.Height, 5))
                    using (var cb = new SolidBrush(hoverCancel ? dangerHover : danger))
                        g.FillPath(cb, cp);
                    g.DrawString("Cancel", ctrlFont, Brushes.White, newCancelBtn, center);
                    textRight = newCancelBtn.X - 8;
                }
                string barText = taskProgress ?? (detecting ? "Checking the disc..." : "Working...");
                g.DrawString(barText, ctrlFont, goldBrush, new RectangleF(strip.X + 12, strip.Y, Math.Max(40, textRight - (strip.X + 12)), strip.Height), near);
            }
            if (updateHitBoxes) cancelBtn = newCancelBtn;

            // Calm footer: description of hovered/selected row on the left, subtle adaptive hints on the right.
            using (var footBg = new SolidBrush(Rgb(14, 12, 11, 238)))
                g.FillRectangle(footBg, RailW + 1, FooterY, W - RailW - 1, FooterH);
            g.DrawLine(hairline, RailW + 1, FooterY, W, FooterY);

            int infoRow = hoverRow >= 0 && hoverRow < rows.Length ? hoverRow : row;
            string info = notice ?? (inPage && infoRow >= 0 && infoRow < rows.Length ? RowInfo(rows[infoRow]) : PageSubtitle(menu));
            string hint = CanCancelTask
                ? (gamepadMode
                    ? (playstationPad ? "L1/R1 Tab  \u00B7  D-Pad Adjust  \u00B7  Square Cancel" : "LB/RB Tab  \u00B7  D-Pad Adjust  \u00B7  X Cancel")
                    : "Q/E Tab  \u00B7  Arrows Adjust  \u00B7  Ctrl+C Cancel")
                : (gamepadMode
                    ? (playstationPad ? "L1/R1 Tab  \u00B7  D-Pad Adjust  \u00B7  Start Play" : "LB/RB Tab  \u00B7  D-Pad Adjust  \u00B7  Start Play")
                    : "Q/E Tab  \u00B7  Arrows Adjust  \u00B7  F5 Play");
            float hintW = g.MeasureString(hint, smallFont).Width + 8;
            g.DrawString(hint, smallFont, mutedBrush, new RectangleF(ContentRight - hintW, FooterY, hintW, FooterH), far);
            g.DrawString(info, metaFont, notice != null ? goldBrush : softBrush,
                new RectangleF(ContentX, FooterY + 4, Math.Max(120, ContentRight - hintW - ContentX - 18), FooterH - 8), wrap);
        }
    }

    void StartBuild()
    {
        if (build != null || planningOptional) return;
        if (installing || detecting) { notice = "Wait for the current task to finish"; return; }
        if (!Game.IsIso(gameSource)) { notice = "Choose your Disc 2 ISO first"; return; }
        if (Game.Python == null) { MessageBox.Show(this, Game.PythonMessage, Game.Title); return; }
        if (!TrySaveSettings(false)) return;
        string disc = gameSource;
        int token;
        lock (planLock) token = ++planToken;
        detecting = true;
        planningOptional = true;
        taskProgress = "Checking for optional game images...";
        notice = null;
        Invalidate();
        System.Threading.ThreadPool.QueueUserWorkItem(delegate
        {
            List<OptionalDiscEntry> plan = null;
            try { plan = PlanOptionalDiscs(disc, token); }
            catch (Exception) { }
            if (IsDisposed || Disposing) return;
            try { BeginInvoke((Action)delegate
            {
                lock (planLock)
                {
                    if (token != planToken) return;
                }
                try
                {
                    if (build != null || installing) return;
                    taskProgress = null;
                    if (plan != null && plan.Any(entry => !entry.Imported))
                    {
                        using (var dialog = new OptionalDiscsDialog(plan, CheckOptionalDisc))
                        {
                            if (dialog.ShowDialog(this) != DialogResult.OK)
                            {
                                notice = "Build cancelled";
                                return;
                            }
                        }
                    }
                    lock (planLock)
                    {
                        if (token != planToken) return;
                    }
                    if (build != null || installing) return;
                    LaunchBuild(disc, plan);
                }
                finally
                {
                    bool current;
                    lock (planLock) current = token == planToken;
                    if (current) { detecting = false; planningOptional = false; }
                    if (build == null && !detecting && !installing) taskProgress = null;
                    Invalidate();
                }
            }); } catch (InvalidOperationException) { }
        });
    }

    void LaunchBuild(string disc, List<OptionalDiscEntry> plan)
    {
        var args = new StringBuilder();
        args.Append(Game.QuoteArg(disc));
        args.Append(" --no-optional-discs");
        if (plan == null) args.Append(" --discs-not-asked");
        Dictionary<string, object> extra = null;
        if (plan != null)
        {
            foreach (OptionalDiscEntry entry in plan)
            {
                if (!entry.Imported && !string.IsNullOrEmpty(entry.Path))
                {
                    args.Append(" --").Append(entry.Id).Append(' ').Append(Game.QuoteArg(entry.Path));
                    if (extra == null) extra = new Dictionary<string, object>();
                    // build_game.py saves doa3_source itself: it must see the old one to keep a Japan/Europe disc.
                    if (entry.Id != "doa3") extra[entry.Id + "_source"] = entry.Path;
                }
            }
        }
        if (!TrySaveSettings(false, extra)) return;
        voiceReceiptBeforeBuild = ReadVoiceReceiptStamp();
        lock (buildLines) buildLines.Clear();
        hitVoicesEditedDuringTask = false;
        buildStart = DateTime.Now;
        build = Game.StartPython(@"tools\build_game.py", args.ToString(), line => { lock (buildLines) buildLines.Add(line); });
        task = "build";
        updateBuild = false;
        pages[GamePage].Info = BuildStatus();
        taskProgress = "Building 00:00  \u00B7  Starting...";
        notice = null;
        timer.Start();
    }

    void StartUpdateBuild()
    {
        if (build != null || planningOptional || installing || detecting) return;
        if (Game.Python == null) { MessageBox.Show(this, Game.PythonMessage, Game.Title); return; }
        if (!TrySaveSettings(false)) return;
        voiceReceiptBeforeBuild = ReadVoiceReceiptStamp();
        lock (buildLines) buildLines.Clear();
        hitVoicesEditedDuringTask = false;
        buildStart = DateTime.Now;
        build = Game.StartPython(@"tools\build_game.py", "--update", line => { lock (buildLines) buildLines.Add(line); });
        task = "build";
        updateBuild = true;
        pages[GamePage].Info = BuildStatus();
        taskProgress = "Rebuilding 00:00  \u00B7  Starting...";
        notice = "Updated to " + (Game.InstalledVersion() ?? "a new version") + ": rebuilding the game...";
        timer.Start();
        Invalidate();
    }

    List<OptionalDiscEntry> PlanOptionalDiscs(string iso, int token)
    {
        if (Game.Python == null) return null;
        lock (planLock)
        {
            if (token != planToken) return null;
        }
        var lines = new List<string>();
        using (Process proc = Game.StartPython(@"tools\optional_discs.py", "--plan --json --iso " + Game.QuoteArg(iso), line => { lock (lines) lines.Add(line); }, redact: false))
        {
            bool cancelled;
            lock (planLock)
            {
                cancelled = token != planToken;
                if (!cancelled) detectProcess = proc;
            }
            if (cancelled)
            {
                try { if (!proc.HasExited) proc.Kill(); proc.WaitForExit(5000); } catch (Exception) { }
                return null;
            }
            try
            {
                if (!proc.WaitForExit(60000))
                {
                    try { proc.Kill(); proc.WaitForExit(5000); } catch (Exception) { }
                    return null;
                }
                proc.WaitForExit();
                if (proc.ExitCode != 0) return null;
            }
            finally
            {
                lock (planLock)
                {
                    if (detectProcess == proc) detectProcess = null;
                }
            }
        }
        lock (planLock)
        {
            if (token != planToken) return null;
        }
        string raw;
        lock (lines) raw = string.Join("\n", lines);
        var parsed = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(raw);
        object discsObj;
        if (parsed == null || !parsed.TryGetValue("discs", out discsObj)) return null;
        var items = discsObj as System.Collections.IEnumerable;
        if (items == null) return null;
        var result = new List<OptionalDiscEntry>();
        foreach (object item in items)
        {
            var dict = item as Dictionary<string, object>;
            if (dict == null) continue;
            string id = Game.Str(dict, "id", null);
            if (string.IsNullOrEmpty(id)) continue;
            result.Add(new OptionalDiscEntry {
                Id = id,
                Title = Game.Str(dict, "title", id.ToUpperInvariant()),
                Summary = Game.Str(dict, "summary", ""),
                Imported = Game.Bool(dict, "imported", false),
                Path = Game.Str(dict, "found", null),
            });
        }
        return result;
    }

    bool CheckOptionalDisc(string discId, string path, out string error)
    {
        error = null;
        if (Game.Python == null) { error = Game.PythonMessage; return false; }
        var lines = new List<string>();
        using (Process proc = Game.StartPython(@"tools\optional_discs.py", "--check " + Game.QuoteArg(discId) + " " + Game.QuoteArg(path), line => { lock (lines) lines.Add(line); }))
        {
            if (!proc.WaitForExit(60000))
            {
                try { proc.Kill(); proc.WaitForExit(5000); } catch (Exception) { }
                error = "Timed out while checking the disc.";
                return false;
            }
            proc.WaitForExit();
            if (proc.ExitCode == 0) return true;
        }
        lock (lines) error = lines.LastOrDefault(l => !string.IsNullOrWhiteSpace(l)) ?? "That disc does not match the selected game.";
        return false;
    }

    void CancelBuild(bool ask)
    {
        if (build == null)
        {
            if (!planningOptional) return;
            Process detect;
            lock (planLock)
            {
                ++planToken;
                detect = detectProcess;
                detectProcess = null;
            }
            detecting = false;
            planningOptional = false;
            taskProgress = null;
            notice = "Build cancelled";
            if (detect != null)
            {
                try { if (!detect.HasExited) detect.Kill(); } catch (Exception) { }
            }
            Invalidate();
            return;
        }
        if (build.HasExited) return;
        if (ask && MessageBox.Show(this, task == "build" ? "Stop the build?" : "Stop the import?", Game.Title, MessageBoxButtons.YesNo) != DialogResult.Yes)
            return;
        if (build == null || build.HasExited) return;
        timer.Stop();
        try
        {
            using (var kill = Process.Start(new ProcessStartInfo("taskkill", "/T /F /PID " + build.Id) { UseShellExecute = false, CreateNoWindow = true }))
                kill.WaitForExit(10000);
        }
        catch (Exception) { }
        try { build.WaitForExit(5000); } catch (Exception) { }
        build.Dispose();
        build = null;
        taskProgress = null;
        updateBuild = false;
        // The stopped task may already have saved Hit Voices On over the player's Off.
        if (hitVoicesEditedDuringTask && voiceSetting.Index == 0) TrySaveSettings(false);
        pages[GamePage].Info = BuildStatus();
        pages[JukeboxPage].Info = JukeboxStatus();
        importedDiscsSummary = ImportedDiscsSummary();
        notice = task == "build" ? "Build cancelled" : "Import cancelled";
        task = "build";
        Invalidate();
    }

    // A DOA3, DOAXBV, DOA4 or Dimensions disc imports its music and all supported extras.
    void ImportDisc(string path, string game = null)
    {
        if (game == null) { DetectDiscAsync(path, result => ImportDisc(path, result)); return; }
        if (game == "doa2u")
        {
            notice = Directory.Exists(path)
                ? "That is a Disc 2 folder; choose your Disc 2 .iso or .xiso on the Game page to build."
                : "That is your Disc 2 ISO; choose Disc 2 ISO above to build the game.";
            return;
        }
        if (game != "doa3" && game != "doa4" && game != "doa5" && game != "doaxbv" && game != "doax2" && game != "doad" && game != "playstation") { notice = "Choose a Dead or Alive (PS1), 2: Hardcore (PS2), 3, 4, 5 Last Round (game.exe), Xtreme Beach Volleyball, Xtreme 2, or Dimensions disc to import."; return; }
        StartImport(path);
    }

    // Runs tools\import_soundtrack.py for any DOA3, DOA4, DOAXBV, DOAX2 or Dimensions disc or folder,
    // importing soundtracks along with DOA3/DOA4 costumes, DOA3 Christie, DOA4 hit voices/slope throws,
    // and DOAXBV or DOAX2 swimsuits.
    void StartImport(string path)
    {
        if (build != null) { notice = "Wait for the " + (task != "build" ? "import" : "build") + " to finish"; return; }
        if (installing || detecting) { notice = "Wait for the current task to finish"; return; }
        if (Game.Python == null) { MessageBox.Show(this, Game.PythonMessage, Game.Title); return; }
        if (!TrySaveSettings(false)) return; // the import reads Added Costumes and Christie
        lock (buildLines) buildLines.Clear();
        hitVoicesEditedDuringTask = false;
        buildStart = DateTime.Now;
        build = Game.StartPython(@"tools\import_soundtrack.py", "--refresh " + Game.QuoteArg(path), line => { lock (buildLines) buildLines.Add(line); });
        task = "import";
        menu = GamePage; inPage = true;
        row = Array.FindIndex(pages[GamePage].Rows, r => r.Action == "import");
        ClampScroll();
        taskProgress = path.EndsWith("game.exe", StringComparison.OrdinalIgnoreCase)
            || (Directory.Exists(path) && File.Exists(Path.Combine(path, "game.exe")))
            ? "Importing DOA5 costumes (this can take 15 minutes)..."
            : "Importing disc...";
        notice = null;
        timer.Start();
    }

    // doa2u, doa3, doa4, doaxbv, doad, playstation or unknown, from the disc's files.
    string DetectDisc(string iso)
    {
        if (Game.Python == null) return "unknown";
        var lines = new List<string>();
        using (Process detect = Game.StartPython(@"tools\import_soundtrack.py", "--detect " + Game.QuoteArg(iso), line => { lock (lines) lines.Add(line); }))
        {
            lock (planLock) detectProcess = detect;
            try
            {
                if (!detect.WaitForExit(60000))
                {
                    try { detect.Kill(); detect.WaitForExit(5000); } catch (Exception) { }
                    return "unknown";
                }
                detect.WaitForExit(); // Wait for both asynchronous output readers to finish.
                if (detect.ExitCode != 0) return "unknown";
            }
            finally
            {
                lock (planLock)
                {
                    if (detectProcess == detect) detectProcess = null;
                }
            }
        }
        lock (lines) return lines.LastOrDefault() ?? "unknown";
    }

    void DetectDiscAsync(string path, Action<string> complete)
    {
        if (detecting || build != null || installing) { notice = "Wait for the current task to finish"; Invalidate(); return; }
        detecting = true;
        taskProgress = "Checking disc: " + Path.GetFileName(path) + "...";
        Invalidate();
        System.Threading.ThreadPool.QueueUserWorkItem(delegate
        {
            string game = "unknown";
            try { game = DetectDisc(path); }
            catch (Exception) { }
            if (IsDisposed || Disposing) return;
            try { BeginInvoke((Action)delegate
            {
                detecting = false;
                if (build == null && !installing) taskProgress = null;
                if (build == null && !installing) complete(game);
                Invalidate();
            }); } catch (InvalidOperationException) { }
        });
    }

    void BuildTick()
    {
        string last;
        lock (buildLines) last = buildLines.LastOrDefault();
        taskProgress = (task != "build" ? "Importing " : updateBuild ? "Rebuilding " : "Building ") + (DateTime.Now - buildStart).ToString(@"mm\:ss") + (last != null ? "  \u00B7  " + last.Trim() : "");
        if (build.HasExited) { timer.Stop(); FinishBuild(); }
        Invalidate();
    }

    void FinishBuild()
    {
        // Waits for the redirected output to drain.
        build.WaitForExit();
        int code = build.ExitCode;
        build.Dispose();
        build = null;
        taskProgress = null;
        string[] lines;
        lock (buildLines) lines = buildLines.ToArray();
        if (task != "build")
        {
            task = "build";
            string importLog = Game.Private("import.log");
            try { File.WriteAllLines(importLog, lines); } catch (IOException) { }
            pages[JukeboxPage].Info = JukeboxStatus();
            importedDiscsSummary = ImportedDiscsSummary();
            bool doa4Voices = lines.Any(l => l.Trim() == "DOA4 hit voices imported.");
            if (code == 0 && !hitVoicesEditedDuringTask &&
                lines.Any(l => l.Trim() == "Kept the Hit Voices setting saved during the import."))
            {
                // The game or another launcher saved it, so it is newer than this row.
                bool readable;
                var latest = Game.LoadSettings(out readable);
                if (readable) voiceSetting.Index = HitVoicesIndex(latest);
            }
            else if (code == 0 && doa4Voices && voiceSetting.Index == 0)
            {
                // Turn Hit Voices on after import unless the player switched it off mid-task; save either way.
                if (!hitVoicesEditedDuringTask) voiceSetting.Index = voiceSetting.Default;
                TrySaveSettings(false);
            }
            if (code == 0)
            {
                string doaxSuitsOnly = lines.Select(l => l.Trim()).LastOrDefault(l => l.StartsWith("DOAXBV swimsuits disc set to "));
                string doa3Status = lines.Select(l => l.Trim()).LastOrDefault(l =>
                    l.StartsWith("DOA3 soundtrack imported; restart the game") ||
                    l.StartsWith("DOA3 soundtrack imported; build the game"));
                string doa4Status = lines.Select(l => l.Trim()).LastOrDefault(l =>
                    l.StartsWith("DOA4 soundtrack imported; restart the game") ||
                    l.StartsWith("DOA4 soundtrack imported; build the game"));
                bool christieRegionNote = lines.Any(l => l.Trim() == "Note: playable Christie requires a DOA3 Japan (3.1) or Europe (3.2) disc.");
                string playstation = lines.Select(l => l.Trim()).LastOrDefault(l => l.EndsWith("costumes imported. Open Character Select to wear them."));
                if (doaxSuitsOnly != null) notice = doaxSuitsOnly;
                else if (playstation != null) notice = playstation;
                else if (lines.Any(l => l.Contains("Warning: DOA4 soundtrack and hit voices need FFmpeg")))
                {
                    var failed = new List<string>();
                    if (lines.Any(l => l.Contains("Warning: DOA4 costumes"))) failed.Add("costumes");
                    if (lines.Any(l => l.Contains("Warning: DOA4 slope throws"))) failed.Add("slope throws");
                    notice = failed.Count > 0
                        ? "DOA4 " + string.Join(" and ", failed.ToArray()) + @" failed, and soundtrack/voices need FFmpeg; see private\import.log"
                        : @"DOA4 extras imported, but soundtrack and hit voices need FFmpeg; see private\import.log";
                }
                else if (lines.Any(l => l.Contains("Warning: DOA3")))
                {
                    var failed = new List<string>();
                    if (lines.Any(l => l.Contains("Warning: DOA3 Christie") || l.Contains("Warning: DOA3 costumes and Christie"))) failed.Add("Christie");
                    if (lines.Any(l => l.Contains("Warning: DOA3 costumes"))) failed.Add("costumes");
                    notice = failed.Count > 0
                        ? "Soundtrack imported, but DOA3 " + string.Join(" and ", failed.ToArray()) + @" failed; see private\import.log"
                        : @"Soundtrack imported, but a DOA3 extra failed; see private\import.log";
                    if (doa3Status != null) notice += ". " + doa3Status;
                }
                else if (lines.Any(l => l.Contains("Warning: DOAXBV disc path could not be saved"))) notice = @"Soundtrack imported, but the DOAXBV swimsuit disc path could not be saved; see private\import.log";
                else if (lines.Any(l => l.Contains("DOAXBV soundtrack imported (music only)"))) notice = "DOAXBV soundtrack imported (music only); disc is missing readable swimsuit archives";
                else if (lines.Any(l => l.Contains("Warning: DOA4")))
                {
                    var failed = new List<string>();
                    if (lines.Any(l => l.Contains("Warning: DOA4 hit voices"))) failed.Add("hit voices");
                    if (lines.Any(l => l.Contains("Warning: DOA4 costumes"))) failed.Add("costumes");
                    if (lines.Any(l => l.Contains("Warning: DOA4 slope throws") || l.Contains("Warning: DOA4 costumes and slope throws"))) failed.Add("slope throws");
                    notice = failed.Count > 0
                        ? "Soundtrack imported, but DOA4 " + string.Join(" and ", failed.ToArray()) + @" failed; see private\import.log"
                        : @"Soundtrack imported, but a DOA4 extra failed; see private\import.log";
                    if (doa4Status != null) notice += ". " + doa4Status;
                }
                else if (lines.Any(l => l.Trim() == "DOA3 soundtrack, costumes, and playable Christie imported.")) notice = "DOA3 imported with soundtrack, costumes, and playable Christie";
                else if (doa3Status != null)
                    notice = christieRegionNote ? doa3Status + " (Christie needs DOA3 Japan 3.1/Europe 3.2)" : doa3Status;
                else if (lines.Any(l => l.Trim() == "Playable Christie imported.")) notice = "DOA3 soundtrack and playable Christie imported";
                else if (lines.Any(l => l.Trim() == "DOA3 soundtrack and costumes imported."))
                    notice = christieRegionNote
                        ? "DOA3 soundtrack and costumes imported (Christie needs DOA3 Japan 3.1/Europe 3.2)"
                        : "DOA3 soundtrack and costumes imported. Open JUKEBOX or Character Select";
                else if (christieRegionNote) notice = "DOA3 imported (Christie needs DOA3 Japan 3.1/Europe 3.2)";
                else if (doa4Status != null) notice = doa4Status;
                else
                {
                    var extras = new List<string>();
                    if (doa4Voices || lines.Any(l => l.Trim() == "DOA4 hit voices refreshed.")) extras.Add("hit voices");
                    if (lines.Any(l => l.Trim() == "DOA4 costumes imported.")) extras.Add("costumes");
                    if (lines.Any(l => l.Trim() == "Christie DOA4 slope throws imported.")) extras.Add("slope throws");
                    notice = extras.Count > 0
                        ? "DOA4 soundtrack imported with " + string.Join(", ", extras.ToArray())
                        : "Disc imported. Open JUKEBOX in the game's main menu";
                }
                return;
            }
            notice = @"Import failed; see private\import.log";
            MessageBox.Show(this, "The import failed:\n\n" + string.Join("\n", lines.Skip(Math.Max(0, lines.Length - 8))) + "\n\nFull output: " + Game.RedactPrivate(importLog), Game.Title);
            return;
        }
        try { File.WriteAllLines(buildLog, lines); } catch (IOException) { }
        updateBuild = false;
        bool hadNeedsRebuild = needsRebuild;
        RefreshGameState();
        if (code != 0) needsRebuild = built && (hadNeedsRebuild || Game.NeedsUpdateRebuild(SelectedGame));
        pages[JukeboxPage].Info = JukeboxStatus();
        importedDiscsSummary = ImportedDiscsSummary();
        if (code == 0)
        {
            bool readable;
            var latest = Game.LoadSettings(out readable);
            if (readable)
            {
                string voiceReceiptAfter = ReadVoiceReceiptStamp();
                if (voiceReceiptAfter != null && voiceReceiptAfter != voiceReceiptBeforeBuild && voiceSetting.Index == 0 && Game.Bool(latest, "hitVoices", false))
                {
                    if (!hitVoicesEditedDuringTask)
                    {
                        object rawVol;
                        string vol = latest.TryGetValue("hitVoiceVolume", out rawVol) ? rawVol as string : null;
                        voiceSetting.Index = DecodeHitVoiceVolume(vol, voiceSetting.Default);
                    }
                    else
                    {
                        TrySaveSettings(false);
                    }
                }
            }
            // A missing or failed DOA1U does not fail the build; build_game.py says so near the end of its output.
            bool withoutDoa1u = lines.Any(l => l.StartsWith("Built without DOA1 Ultimate"));
            bool christieSkipped = lines.Any(l => l.Contains("Skipping playable Christie"));
            notice = (withoutDoa1u ? "Built without DOA1 Ultimate" : "Build complete")
                + (christieSkipped ? ". Christie skipped (needs DOA3 Japan 3.1/Europe 3.2)"
                    : withoutDoa1u ? @"; see private\build.log"
                    : ". Choose Start Game (or press F5) to play");
            // Only move the cursor if the player is still on the GAME page; never yank them out of settings.
            if (menu == GamePage) { inPage = true; row = 0; ClampScroll(); }
            return;
        }
        notice = @"Build failed; see private\build.log";
        MessageBox.Show(this, "The build failed:\n\n" + string.Join("\n", lines.Skip(Math.Max(0, lines.Length - 8))) + "\n\nFull output: " + Game.RedactPrivate(buildLog), Game.Title);
    }

    protected override void OnFormClosing(FormClosingEventArgs e)
    {
        base.OnFormClosing(e);
        if (installing) { notice = "Wait for the update to finish"; e.Cancel = true; Invalidate(); return; }
        if (build != null && !build.HasExited)
        {
            if (MessageBox.Show(this, task == "build" ? "Stop the build?" : "Stop the import?", Game.Title, MessageBoxButtons.YesNo) != DialogResult.Yes) { e.Cancel = true; return; }
            CancelBuild(false);
        }
        Process detect;
        lock (planLock)
        {
            ++planToken;
            detect = detectProcess;
            detectProcess = null;
        }
        planningOptional = false;
        if (detect != null)
        {
            try { if (!detect.HasExited) detect.Kill(); } catch (Exception) { }
        }
        // Save once on exit (plain close preserves a saved 21:9 shape; play sizes it to the current monitor).
        bool play = Tag as string == "play";
        if (!TrySaveSettings(play))
        {
            Tag = null;
            e.Cancel = play || MessageBox.Show(this, "Quit without saving your changes?", Game.Title,
                MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) != DialogResult.Yes;
        }
    }

    static int Clamp(int value, int max) { return Math.Min(Math.Max(value, 0), max); }
    static int Wrap(int value, int count) { return count <= 0 ? 0 : (value % count + count) % count; }
    Row[] Rows
    {
        get
        {
            IEnumerable<Row> visible = pages[menu].Rows.Where(IsRowVisibleForTitle);
            if (menu == VideoPage && !videoAdvancedOpen) visible = visible.Where(r => !r.Advanced);
            return visible.ToArray();
        }
    }

    void ClearTransientState()
    {
        notice = null;
        if (DateTime.UtcNow >= resetArmedUntil) resetArmedPage = -1;
    }

    // Switches page with wrap-around; keeps focus state and resets row/scroll to top.
    void SwitchPage(int delta)
    {
        int m = menu;
        for (int step = 0; step < pages.Length; step++)
        {
            m = Wrap(m + delta, pages.Length);
            if (IsPageVisible(m)) break;
        }
        if (m != menu) { menu = m; row = 0; scroll = 0; scrollPx = 0; hoverRow = -1; hoverSeg = -1; resetArmedPage = -1; }
    }

    void ResetCurrentPageDefaults()
    {
        Page page = pages[menu];
        if (!PageHasVisibleDefaults(menu)) return;
        if (resetArmedPage == menu && DateTime.UtcNow < resetArmedUntil)
        {
            foreach (Row each in page.Rows) if (IsRowVisibleForTitle(each) && each.Names != null)
            {
                each.Index = each.Default;
                if (each == voiceSetting && build != null) hitVoicesEditedDuringTask = true;
                if (each == voiceChat) voiceChatEdited = true;
                if (each == textChat) textChatEdited = true;
                if (each == cpuCostumes) cpuCostumesEdited = true;
            }
            RefreshGameState();
            resetArmedPage = -1;
            notice = "Defaults restored on " + page.Name;
        }
        else
        {
            resetArmedPage = menu;
            resetArmedUntil = DateTime.UtcNow.AddSeconds(4);
            notice = "Click Confirm Reset? again to restore defaults on " + page.Name;
        }
    }

    bool ChangeValue(int delta)
    {
        if (!inPage) return false;
        Row[] rows = Rows;
        if (row < 0 || row >= rows.Length) return false;
        Row r = rows[row];
        if (r.Action == "toggle-advanced")
        {
            if (delta > 0 && !videoAdvancedOpen) { ToggleVideoAdvanced(); return true; }
            if (delta < 0 && videoAdvancedOpen) { ToggleVideoAdvanced(); return true; }
            return delta > 0;
        }
        if (r.Names != null && r.Names.Length > 0)
        {
            r.Index = Wrap(r.Index + delta, r.Names.Length);
            if (r == voiceSetting && build != null) hitVoicesEditedDuringTask = true;
            if (r == voiceChat) voiceChatEdited = true;
            if (r == textChat) textChatEdited = true;
            if (r == cpuCostumes) cpuCostumesEdited = true;
            if (r == gameRow || r == renderer) RefreshGameState();
            return true;
        }
        return false;
    }

    void ToggleVideoAdvanced()
    {
        videoAdvancedOpen = !videoAdvancedOpen;
        if (videoAdvancedOpen)
        {
            // Scroll down just enough to reveal the newly expanded Renderer & VRR rows.
            ClampScroll();
            scrollPx = maxScrollPx;
            scroll = (int)Math.Round(scrollPx);
        }
        else
        {
            ClampScroll();
        }
    }

    // Start Game, F5, and the pad's START from any page.
    void PlayGame()
    {
        if (installing) notice = "Wait for the update to finish";
        else if (build != null || detecting) notice = "Wait for the current task to finish";
        else if (discMissingDoa1u) { menu = GamePage; inPage = true; row = 1; scroll = 0; scrollPx = 0; notice = "Dead or Alive 1 Ultimate is unavailable: no Doa1.xbe found on the imported disc"; }
        else if (!built) { menu = GamePage; inPage = true; row = 2; scroll = 0; scrollPx = 0; notice = Doa1uSelected ? "Dead or Alive 1 Ultimate is not built yet. Choose or drop your Disc 2 ISO to build it" : "Choose or drop your Disc 2 ISO to build the game"; }
        else if (needsRebuild || Game.NeedsUpdateRebuild(SelectedGame)) { needsRebuild = true; StartUpdateBuild(); }
        else { Tag = "play"; Close(); }
    }

    // Runs a short tools\support_tools.py command, shows its last line and returns that line, or null when it failed.
    string RunSupport(string arguments)
    {
        if (build != null || installing || detecting) { notice = "Wait for the current task to finish"; return null; }
        if (Game.Python == null) { MessageBox.Show(this, Game.PythonMessage, Game.Title); return null; }
        string last = null;
        Cursor = Cursors.WaitCursor;
        try
        {
            // The report's own path must come back whole, and the tool redacts its errors itself.
            using (Process support = Game.StartPython(@"tools\support_tools.py", arguments, line => last = line, false))
            {
                support.WaitForExit();
                notice = last ?? "support_tools.py failed";
                return support.ExitCode == 0 ? last : null;
            }
        }
        catch (Exception error) { notice = "Cannot run support_tools.py: " + error.Message; return null; }
        finally { Cursor = Cursors.Default; }
    }

    void PressPrimaryCta()
    {
        if (installing || build != null || detecting) { notice = "Wait for the current task to finish"; return; }
        if (built) { PlayGame(); return; }
        menu = GamePage; inPage = true; row = 2; scroll = 0; scrollPx = 0;
        Accept();
    }

    void Accept()
    {
        Page page = pages[menu];
        if (!inPage) { inPage = true; row = 0; ClampScroll(); return; }
        Row[] rows = Rows;
        if (row < 0 || row >= rows.Length) return;
        Row r = rows[row];
        // On a setting row, Enter/Space/A cycles the value (toggles Off/On immediately).
        if (r.Names != null) { ChangeValue(1); return; }
        if (r.Action == "toggle-advanced") { ToggleVideoAdvanced(); return; }
        if (r.Action == "default") ResetCurrentPageDefaults();
        else if (r.Action == "play") PlayGame();
        else if (r.Action == "game")
        {
            if (build != null || installing || detecting) { notice = "Wait for the current task to finish"; return; }
            using (var dialog = new OpenFileDialog { Title = "Dead or Alive Ultimate Disc 2 ISO", Filter = "Xbox ISO|*.iso;*.xiso|All files|*.*" })
                if (dialog.ShowDialog(this) == DialogResult.OK) UseDisc(dialog.FileName);
        }
        else if (r.Action == "import")
        {
            if (build != null || installing || detecting) { notice = "Wait for the current task to finish"; return; }
            using (var dialog = new OpenFileDialog { Title = "Dead or Alive (PS1), 2: Hardcore (PS2), 3, 4, 5 Last Round (game.exe), Xtreme Beach Volleyball, Xtreme 2, or Dimensions", Filter = "DOA discs and DOA5LR game.exe|*.iso;*.xiso;*.cue;*.cci;*.3ds;datahdd.afs;datadvd.afs;bgm.afs;snd.afs;bgm.ssw;game.exe|All files|*.*" })
                if (dialog.ShowDialog(this) == DialogResult.OK) ImportDisc(NormalizeDiscPick(dialog.FileName));
        }
        else if (r.Action == "voice-editor")
        {
            if (build != null || installing || detecting) { notice = "Wait for the current task to finish"; return; }
            string editor = Path.Combine(Game.Root, "VoiceEditor.exe");
            if (!File.Exists(editor)) { notice = "Build the game to get the Voice Editor"; return; }
            try { Process.Start(new ProcessStartInfo(editor) { WorkingDirectory = Game.Root }); }
            catch (Exception error) { notice = "Could not open Voice Editor: " + error.Message; }
        }
        else if (r.Action == "update") Update(false);
        else if (r.Action == "backup-account")
        {
            using (var dialog = new SaveFileDialog { Title = "Backup your online account", FileName = "live-identity.bin", Filter = "Account file|*.bin|All files|*.*" })
                if (dialog.ShowDialog(this) == DialogResult.OK) RunSupport("backup-identity --overwrite " + Game.QuoteArg(dialog.FileName));
        }
        else if (r.Action == "restore-account")
        {
            using (var dialog = new OpenFileDialog { Title = "Restore your online account from a backup", Filter = "Account file|*.bin;*.bak|All files|*.*" })
                if (dialog.ShowDialog(this) == DialogResult.OK &&
                    MessageBox.Show(this, "Replace the online account on this PC with this backup?", Game.Title,
                        MessageBoxButtons.OKCancel, MessageBoxIcon.Question) == DialogResult.OK)
                    RunSupport("restore-identity " + Game.QuoteArg(dialog.FileName));
        }
        else if (r.Action == "bug-report")
        {
            string report = RunSupport("bug-report");
            if (report == null) return;
            notice = "Created " + Path.GetFileName(report) + ". Attach it to your issue";
            try { Process.Start("explorer.exe", "/select," + Game.QuoteArg(report)); }
            catch (Exception) { notice = "Created " + report; }
        }
        else if (r.Action == "music")
        {
            string folder = Game.UserMusic();
            Directory.CreateDirectory(folder);
            try { Process.Start("explorer.exe", Game.QuoteArg(folder)); notice = "Put MP3, WAV or FLAC songs in user_music; they appear in the Jukebox as USER"; }
            catch (Exception) { notice = "Open " + folder + " for your own songs"; }
        }
        else if (r.Action == "names")
        {
            string folder = Game.Jukebox(), editor = Path.Combine(Game.Root, "JukeboxEditor.exe");
            Directory.CreateDirectory(folder);
            try
            {
                if (File.Exists(editor)) Process.Start(new ProcessStartInfo(editor) { WorkingDirectory = Game.Root });
                else { Process.Start("explorer.exe", Game.QuoteArg(folder)); notice = "Build the game to get the Jukebox Editor; names.txt in each folder names its tracks"; }
            }
            catch (Exception) { notice = "Open " + folder + " to rename tracks"; }
        }
        else if (r.Action == "key-bindings")
        {
            using (var dialog = new KeyBindingsDialog())
                dialog.ShowDialog(this);
        }
    }

    void Back(bool canClose)
    {
        if (inPage) inPage = false;
        else if (canClose) Close();
    }

    // Up and Down move between rows (or pages on the left rail); Left and Right adjust a row or move between rail and page.
    void Press(Keys key, Keys modifiers, bool fromGamepad)
    {
        if (gamepadMode != fromGamepad) gamepadMode = fromGamepad;
        ClearTransientState();
        bool noMod = (modifiers & (Keys.Control | Keys.Alt)) == 0;
        if (key == Keys.Return && (modifiers & Keys.Alt) != 0) { ToggleFullscreen(); Invalidate(); return; }
        if (key == Keys.Return && (modifiers & Keys.Control) != 0) { PlayGame(); Invalidate(); return; }
        if (key == Keys.Cancel || (key == Keys.C && (modifiers & (Keys.Control | Keys.Alt)) == Keys.Control))
        {
            if (CanCancelTask) CancelBuild(!fromGamepad);
            Invalidate();
            return;
        }
        if (key == Keys.Tab && noMod) { SwitchPage((modifiers & Keys.Shift) != 0 ? -1 : 1); Invalidate(); return; }
        if (key == Keys.F11) { ToggleFullscreen(); Invalidate(); return; }
        if (key == Keys.F5) { PlayGame(); Invalidate(); return; }
        switch (key)
        {
            case Keys.Left:
            case Keys.A:
                if (key == Keys.A && !noMod) break;
                if (inPage && !ChangeValue(-1)) inPage = false;
                break;
            case Keys.Right:
            case Keys.D:
                if (key == Keys.D && !noMod) break;
                if (!inPage) Accept();
                else ChangeValue(1);
                break;
            case Keys.Q:
            case Keys.PageUp:
                if (key == Keys.Q && !noMod) break;
                SwitchPage(-1);
                break;
            case Keys.E:
            case Keys.PageDown:
                if (key == Keys.E && !noMod) break;
                SwitchPage(1);
                break;
            case Keys.Up:
            case Keys.W:
                if (key == Keys.W && !noMod) break;
                if (!inPage) SwitchPage(-1);
                else { row = Wrap(row - 1, Rows.Length); ClampScroll(); }
                break;
            case Keys.Down:
            case Keys.S:
                if (key == Keys.S && !noMod) break;
                if (!inPage) SwitchPage(1);
                else { row = Wrap(row + 1, Rows.Length); ClampScroll(); }
                break;
            case Keys.Return:
            case Keys.Space:
                Accept();
                break;
            case Keys.Play:
                PlayGame(); // the pad's START only
                break;
            case Keys.Escape:
                Back(true);
                break;
            case Keys.Back:
                Back(false); // Backspace steps out to tabs but never quits the window unexpectedly
                break;
        }
        Invalidate();
    }

    // A form without controls would otherwise spend the arrow/Tab keys on focus moves.
    protected override bool ProcessDialogKey(Keys keyData) { return false; }
    protected override void OnKeyDown(KeyEventArgs e)
    {
        base.OnKeyDown(e);
        if (e.KeyCode != Keys.Play) Press(e.KeyCode, e.Modifiers, false);
    }

    // Choosing or dropping a Disc 2 ISO selects it and starts the build right away.
    void UseDisc(string path)
    {
        if (build != null || installing || detecting) { notice = "Wait for the current task to finish"; return; }
        gameSource = path;
        chooseGame.Info = SourceName();
        menu = GamePage; inPage = true; row = 2; scroll = 0; scrollPx = 0;
        StartBuild();
    }

    static string Dropped(DragEventArgs e)
    {
        var files = e.Data.GetData(DataFormats.FileDrop) as string[];
        return files != null && files.Length > 0 && (Game.IsIso(files[0]) || Game.IsCardImage(files[0]) || files[0].EndsWith(".cue", StringComparison.OrdinalIgnoreCase) || Directory.Exists(files[0]) || IsDiscArchiveFile(files[0])) ? files[0] : null;
    }
    protected override void OnDragEnter(DragEventArgs e) { if (Dropped(e) != null) e.Effect = DragDropEffects.Copy; }
    protected override void OnDragDrop(DragEventArgs e)
    {
        string rawPath = Dropped(e);
        if (rawPath == null) return;
        string path = NormalizeDiscPick(rawPath);
        DetectDiscAsync(path, delegate (string game)
        {
            if (game == "doa3" || game == "doa4" || game == "doa5" || game == "doaxbv" || game == "doax2" || game == "doad" || game == "playstation")
            {
                if (Doa1uSelected) notice = "Soundtrack and costume imports are for DOA2 Ultimate; switch Title to DOA2 Ultimate first";
                else ImportDisc(path, game);
            }
            else if (game == "doa2u" && Directory.Exists(path)) notice = "That is a Disc 2 folder; choose your Disc 2 .iso or .xiso on the Game page to build.";
            else if (Directory.Exists(path)) notice = Path.GetFileName(path.TrimEnd('\\', '/')) + " is not a recognized Dead or Alive 3, 4, Xtreme Beach Volleyball, Xtreme 2, or Dimensions folder.";
            else if (Game.IsCardImage(path)) notice = "Choose a decrypted Dead or Alive Dimensions .cci or .3ds image to import.";
            // Unknown (no Python, or detection failed) keeps the old behaviour: build it.
            else UseDisc(path);
        });
        Activate();
        Invalidate();
    }

    int ReadPadButtons()
    {
        int sdlButtons;
        bool ps;
        if (SdlPad.Poll(out sdlButtons, out ps))
        {
            if (ps != playstationPad) { playstationPad = ps; if (gamepadMode) Invalidate(); }
            return sdlButtons;
        }
        try { return Pad.Buttons(); }
        catch (DllNotFoundException) { return 0; }
    }

    // D-pad or left stick, A/Cross, START plays, B/Circle or BACK, X/Square cancels, LB/RB or L1/R1 switch pages.
    void PadTick()
    {
        int buttons = ReadPadButtons();
        // Keep padHeld current even while unfocused so returning from a dialog never fires stale edges.
        if (ActiveForm != this)
        {
            padHeld = buttons;
            padDirX = padDirY = 0;
            return;
        }
        int pressed = buttons & ~padHeld;
        padHeld = buttons;

        // Edge-triggered non-directional buttons (processed independently so simultaneous presses are never dropped).
        if ((pressed & 0x1000) != 0) Press(Keys.Return, Keys.None, true);
        if ((pressed & 0x10) != 0) Press(Keys.Play, Keys.None, true);
        if ((pressed & 0x2000) != 0 || (pressed & 0x20) != 0) Press(Keys.Escape, Keys.None, true);
        if ((pressed & 0x4000) != 0) Press(Keys.Cancel, Keys.None, true);
        if ((pressed & 0x100) != 0) Press(Keys.PageUp, Keys.None, true);
        if ((pressed & 0x200) != 0) Press(Keys.PageDown, Keys.None, true);

        // Directions with hold-repeat; diagonals prioritize horizontal (matching launcher_sdl.cpp).
        int dx = ((buttons & 0x8) != 0 ? 1 : 0) - ((buttons & 0x4) != 0 ? 1 : 0);
        int dy = ((buttons & 0x2) != 0 ? 1 : 0) - ((buttons & 0x1) != 0 ? 1 : 0);
        if (dx != 0) dy = 0;
        DateTime now = DateTime.UtcNow;
        if (dx != padDirX || dy != padDirY)
        {
            padDirX = dx; padDirY = dy;
            padRepeat = now.AddMilliseconds(350);
            if (dx != 0) Press(dx < 0 ? Keys.Left : Keys.Right, Keys.None, true);
            else if (dy != 0) Press(dy < 0 ? Keys.Up : Keys.Down, Keys.None, true);
        }
        else if ((dx != 0 || dy != 0) && now >= padRepeat)
        {
            padRepeat = now.AddMilliseconds(120);
            if (dx != 0) Press(dx < 0 ? Keys.Left : Keys.Right, Keys.None, true);
            else Press(dy < 0 ? Keys.Up : Keys.Down, Keys.None, true);
        }
    }

    // Maps any client pixel coordinate back into the 960x540 logical scene.
    PointF LayoutPoint(Point p)
    {
        return new PointF((p.X - (ClientSize.Width - W * sceneScale) / 2f) / sceneScale,
            (p.Y - (ClientSize.Height - H * sceneScale) / 2f) / sceneScale);
    }

    int HitCap(float x, float y)
    {
        if (caps == null) return -1;
        for (int c = 0; c < caps.Length; c++) if (caps[c].Contains(x, y)) return c;
        return -1;
    }

    void PressCap(int c)
    {
        if (c == 0 && animTimer.Enabled) return;
        if (c == 0) WindowState = FormWindowState.Minimized;
        else if (c == 1) ToggleFullscreen();
        else Close();
    }

    // A borderless window covering the whole monitor is fullscreen, taskbar included.
    void ToggleFullscreen()
    {
        if (animTimer.Enabled) return;
        if (!fullscreen)
        {
            fullscreen = true;
            restoreBounds = Bounds;
            Rectangle target = Screen.FromControl(this).Bounds;
            StartZoom(sceneScale, Math.Min(target.Width / (float)W, target.Height / (float)H), true);
            MoveWindowNoCopy(target);
        }
        else
        {
            float restoreScale = Math.Min(restoreBounds.Width / (float)W, restoreBounds.Height / (float)H);
            StartZoom(sceneScale, restoreScale, false);
        }
    }

    void StartZoom(float from, float to, bool enter)
    {
        // Render a clean 1x snapshot into animFrame without mutating fullscreen or hit-test rectangles.
        using (Graphics g = Graphics.FromImage(animFrame))
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
            g.InterpolationMode = InterpolationMode.HighQualityBilinear;
            PaintScene(g, false);
        }
        animFrom = from; animTo = to; animMax = enter; animStart = DateTime.Now;
        animTimer.Start();
    }

    void AnimTick()
    {
        float t = (float)(DateTime.Now - animStart).TotalMilliseconds / AnimMs;
        if (t >= 1)
        {
            animTimer.Stop();
            if (!animMax) { fullscreen = false; MoveWindowNoCopy(restoreBounds); }
            UpdateSceneScale();
        }
        else sceneScale = animFrom + (animTo - animFrom) * (t * t * (3 - 2 * t));
        Invalidate();
    }

    int HitTab(float x, float y)
    {
        if (tabs == null) return -1;
        for (int m = 0; m < tabs.Length; m++) if (!tabs[m].IsEmpty && tabs[m].Contains(x, y)) return m;
        return -1;
    }

    int HitRow(float x, float y)
    {
        if (rowRects == null || y < ListStartY || y >= ListBottom) return -1;
        for (int i = 0; i < rowRects.Length; i++)
            if (!rowRects[i].IsEmpty && rowRects[i].Contains(x, y)) return i;
        return -1;
    }

    int HitSegment(int rowIndex, float x, float y)
    {
        if (segRects == null || rowIndex < 0 || rowIndex >= segRects.Length || segRects[rowIndex] == null) return -1;
        RectangleF[] segs = segRects[rowIndex];
        for (int s = 0; s < segs.Length; s++)
            if (segs[s].Contains(x, y)) return s;
        return -1;
    }

    protected override void OnMouseMove(MouseEventArgs e)
    {
        // Borderless window drag on left button only; drop drag if button was released outside.
        if (drag.HasValue)
        {
            if (fullscreen || (e.Button & MouseButtons.Left) == 0) { drag = null; return; }
            Location = new Point(Left + e.X - drag.Value.X, Top + e.Y - drag.Value.Y);
            return;
        }
        PointF p = LayoutPoint(e.Location);
        int cap = HitCap(p.X, p.Y);
        int m = HitTab(p.X, p.Y);
        int i = HitRow(p.X, p.Y);
        int seg = HitSegment(i, p.X, p.Y);
        bool overCancel = !cancelBtn.IsEmpty && cancelBtn.Contains(p);
        bool overPlay = !playBtn.IsEmpty && playBtn.Contains(p);
        bool overReset = !resetBtn.IsEmpty && resetBtn.Contains(p);
        bool overDiscord = discord.Contains(p);
        Cursor = (overDiscord || overCancel || overPlay || overReset || cap >= 0 || m >= 0 || i >= 0) ? Cursors.Hand : Cursors.Default;

        bool dirty = false;
        if (cap != hoverCap) { hoverCap = cap; dirty = true; }
        // Hovering a nav item highlights it visually without stealing the active page.
        if (m != hoverTab) { hoverTab = m; dirty = true; }
        if (overCancel != hoverCancel) { hoverCancel = overCancel; dirty = true; }
        if (overPlay != hoverPlay) { hoverPlay = overPlay; dirty = true; }
        if (overReset != hoverReset) { hoverReset = overReset; dirty = true; }
        if (overDiscord != hoverDiscord) { hoverDiscord = overDiscord; dirty = true; }
        if (i != hoverRow || seg != hoverSeg) { hoverRow = i; hoverSeg = seg; dirty = true; }
        if (i >= 0 && (!inPage || i != row)) { inPage = true; row = i; dirty = true; }
        if (dirty) Invalidate();
    }

    protected override void OnMouseDown(MouseEventArgs e)
    {
        if (gamepadMode) { gamepadMode = false; Invalidate(); }
        if (fullscreen || e.Button != MouseButtons.Left) return;
        PointF p = LayoutPoint(e.Location);
        if (p.Y < TopH && HitCap(p.X, p.Y) < 0) drag = e.Location;
    }

    protected override void OnMouseUp(MouseEventArgs e) { drag = null; }

    protected override void OnMouseDoubleClick(MouseEventArgs e)
    {
        if (e.Button != MouseButtons.Left) return;
        PointF p = LayoutPoint(e.Location);
        if (p.Y < TopH && HitCap(p.X, p.Y) < 0) ToggleFullscreen();
    }

    protected override void OnMouseWheel(MouseEventArgs e)
    {
        base.OnMouseWheel(e);
        if (maxScrollPx <= 0.5f) return;
        float next = Math.Max(0f, Math.Min(maxScrollPx, scrollPx + (e.Delta > 0 ? -48f : 48f)));
        if (Math.Abs(next - scrollPx) > 0.5f) { scrollPx = next; scroll = (int)Math.Round(scrollPx); Invalidate(); }
    }

    protected override void OnMouseLeave(EventArgs e)
    {
        base.OnMouseLeave(e);
        if (hoverCap >= 0 || hoverTab >= 0 || hoverRow >= 0 || hoverCancel || hoverPlay || hoverReset || hoverDiscord)
        {
            hoverCap = hoverTab = hoverRow = hoverSeg = -1;
            hoverCancel = hoverPlay = hoverReset = hoverDiscord = false;
            Invalidate();
        }
    }

    protected override void OnResize(EventArgs e)
    {
        base.OnResize(e);
        if (!animTimer.Enabled) UpdateSceneScale();
        Invalidate();
    }

    protected override void OnMouseClick(MouseEventArgs e)
    {
        if (e.Button != MouseButtons.Left) return; // Right-click never closes the launcher.
        if (gamepadMode) gamepadMode = false;
        ClearTransientState();
        PointF p = LayoutPoint(e.Location);
        if (HitCap(p.X, p.Y) >= 0) { PressCap(HitCap(p.X, p.Y)); return; }
        if (discord.Contains(p)) { OpenDiscord(); Invalidate(); return; }
        if (!playBtn.IsEmpty && playBtn.Contains(p)) { PressPrimaryCta(); Invalidate(); return; }
        if (!resetBtn.IsEmpty && resetBtn.Contains(p)) { ResetCurrentPageDefaults(); Invalidate(); return; }
        if (!cancelBtn.IsEmpty && cancelBtn.Contains(p)) { CancelBuild(true); Invalidate(); return; }
        int m = HitTab(p.X, p.Y);
        if (m >= 0)
        {
            if (m != menu) { menu = m; row = 0; scroll = 0; scrollPx = 0; hoverRow = -1; hoverSeg = -1; resetArmedPage = -1; }
            inPage = true;
            Invalidate();
            return;
        }
        int i = HitRow(p.X, p.Y);
        if (i < 0) return;
        Row[] rows = Rows;
        if (i >= rows.Length) return;
        inPage = true; row = i;
        Row r = rows[i];
        if (r.Action != null) { Accept(); Invalidate(); return; }
        if (r.IsToggle) { ChangeValue(1); Invalidate(); return; }
        int seg = HitSegment(i, p.X, p.Y);
        if (seg >= 0 && seg < r.Names.Length)
        {
            r.Index = seg;
            if (r == voiceSetting && build != null) hitVoicesEditedDuringTask = true;
            if (r == voiceChat) voiceChatEdited = true;
            if (r == textChat) textChatEdited = true;
            if (r == cpuCostumes) cpuCostumesEdited = true;
            if (r == gameRow || r == renderer) RefreshGameState();
        }
        else ChangeValue(1);
        Invalidate();
    }
}

class KeyBindingsDialog : Form
{
    struct BindingSpec
    {
        public string JsonKey, Label, DefaultKey;
        public BindingSpec(string jsonKey, string label, string defaultKey)
        {
            JsonKey = jsonKey; Label = label; DefaultKey = defaultKey;
        }
    }

    static readonly BindingSpec[] Specs = new[] {
        new BindingSpec("a", "A", "Z"),
        new BindingSpec("b", "B", "X"),
        new BindingSpec("x", "X", "A"),
        new BindingSpec("y", "Y", "S"),
        new BindingSpec("white", "White", "Q"),
        new BindingSpec("black", "Black", "W"),
        new BindingSpec("ltrig", "L Trigger", "E"),
        new BindingSpec("rtrig", "R Trigger", "R"),
        new BindingSpec("up", "D-Pad Up", "Up"),
        new BindingSpec("down", "D-Pad Down", "Down"),
        new BindingSpec("left", "D-Pad Left", "Left"),
        new BindingSpec("right", "D-Pad Right", "Right"),
        new BindingSpec("start", "Start", "Enter"),
        new BindingSpec("back", "Back", "Backspace"),
        // The menus' Confirm and Cancel: A and B outside fights, so they may share keys with the buttons.
        new BindingSpec("confirm", "Confirm", "Z"),
        new BindingSpec("cancel", "Cancel", "X"),
    };
    const int FirstMenuKey = 14;

    // Buttons and menu keys are bound apart: a key is taken from another binding of its own kind.
    static bool SameKind(int i, int j) { return (i >= FirstMenuKey) == (j >= FirstMenuKey); }

    readonly string[] bound = new string[Specs.Length];
    readonly Button[] buttons = new Button[Specs.Length];
    readonly Label hint;
    int listening = -1;

    public KeyBindingsDialog()
    {
        Text = "Key Bindings";
        FormBorderStyle = FormBorderStyle.FixedDialog;
        MaximizeBox = false;
        MinimizeBox = false;
        StartPosition = FormStartPosition.CenterParent;
        KeyPreview = true;
        BackColor = Color.FromArgb(24, 20, 18);
        ForeColor = Color.FromArgb(240, 232, 224);
        ClientSize = new Size(460, 380);

        LoadBindings();

        var labelFont = new Font("Arial", 10, FontStyle.Bold);
        var keyFont = new Font("Arial", 9.5f, FontStyle.Bold);
        for (int i = 0; i < Specs.Length; i++)
        {
            int col = i / 8, r = i % 8;
            int x = 18 + col * 220, y = 18 + r * 36;
            Controls.Add(new Label {
                Text = Specs[i].Label, Font = labelFont, ForeColor = Color.FromArgb(228, 218, 208),
                Location = new Point(x, y + 5), Size = new Size(88, 22), TextAlign = ContentAlignment.MiddleLeft
            });
            int index = i;
            var btn = new Button {
                Font = keyFont, FlatStyle = FlatStyle.Flat, BackColor = Color.FromArgb(44, 36, 32),
                ForeColor = Color.FromArgb(248, 240, 230), Location = new Point(x + 92, y), Size = new Size(106, 28),
                TabStop = false
            };
            btn.FlatAppearance.BorderColor = Color.FromArgb(110, 92, 80);
            btn.Click += delegate { ToggleListen(index); };
            buttons[i] = btn;
            Controls.Add(btn);
        }

        hint = new Label {
            Text = "Click a key to rebind it. Click it again to cancel.",
            Font = new Font("Arial", 9, FontStyle.Italic), ForeColor = Color.FromArgb(196, 180, 166),
            Location = new Point(18, 312), Size = new Size(424, 20)
        };
        Controls.Add(hint);

        var resetBtn = MakeActionButton("Defaults", 18, 340, 100);
        resetBtn.Click += delegate { ResetDefaults(); };
        var cancelBtn = MakeActionButton("Cancel", 246, 340, 92);
        cancelBtn.Click += delegate { DialogResult = DialogResult.Cancel; Close(); };
        var saveBtn = MakeActionButton("Save", 346, 340, 96);
        saveBtn.BackColor = Color.FromArgb(164, 58, 36);
        saveBtn.Click += delegate { SaveBindings(); DialogResult = DialogResult.OK; Close(); };
        Controls.Add(resetBtn);
        Controls.Add(cancelBtn);
        Controls.Add(saveBtn);

        RefreshButtons();
    }

    static Button MakeActionButton(string text, int x, int y, int w)
    {
        var btn = new Button {
            Text = text, Font = new Font("Arial", 9.5f, FontStyle.Bold), FlatStyle = FlatStyle.Flat,
            BackColor = Color.FromArgb(52, 42, 38), ForeColor = Color.FromArgb(248, 240, 230),
            Location = new Point(x, y), Size = new Size(w, 28), TabStop = false
        };
        btn.FlatAppearance.BorderColor = Color.FromArgb(120, 98, 84);
        return btn;
    }

    // As the game's set_menu_key: the other menu key holding key takes this one's old key.
    static void SetMenuKey(string[] menu, int m, string key)
    {
        for (int k = 0; k < menu.Length; k++)
            if (string.Equals(menu[k], key, StringComparison.OrdinalIgnoreCase)) menu[k] = menu[m];
        menu[m] = key;
    }

    void LoadBindings()
    {
        for (int i = 0; i < Specs.Length; i++) bound[i] = Specs[i].DefaultKey;
        string path = Game.Private("keyboard.json");
        if (!File.Exists(path)) return;
        try
        {
            var data = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(path));
            if (data == null) return;
            var given = new bool[Specs.Length];
            for (int i = 0; i < Specs.Length; i++)
            {
                object val;
                if (data.TryGetValue(Specs[i].JsonKey, out val) && val is string)
                {
                    string name = CanonicalKeyName((string)val);
                    if (name != null || ((string)val).Length == 0)
                    {
                        bound[i] = name ?? "";
                        given[i] = true;
                    }
                }
            }
            // Replay the game's menu keys: A's and B's keys from a file before them, then "confirm" and
            // "cancel" in file order, each swapping with the other menu key that held it.
            var menu = new string[Specs.Length - FirstMenuKey];
            for (int m = 0; m < menu.Length; m++) menu[m] = Specs[FirstMenuKey + m].DefaultKey;
            for (int m = 0; m < menu.Length; m++)
                if (given[m] && bound[m].Length > 0) SetMenuKey(menu, m, bound[m]);
            foreach (var entry in data)
                for (int m = 0; m < menu.Length; m++)
                    if (entry.Key == Specs[FirstMenuKey + m].JsonKey && given[FirstMenuKey + m] && bound[FirstMenuKey + m].Length > 0)
                        SetMenuKey(menu, m, bound[FirstMenuKey + m]);
            for (int m = 0; m < menu.Length; m++)
            {
                bound[FirstMenuKey + m] = menu[m];
                given[FirstMenuKey + m] = true;
            }
            for (int i = 0; i < Specs.Length; i++)
                for (int j = 0; j < Specs.Length; j++)
                    if (!given[i] && given[j] && SameKind(i, j) && bound[i].Length > 0 &&
                        string.Equals(bound[i], bound[j], StringComparison.OrdinalIgnoreCase))
                        bound[i] = "";
        }
        catch (Exception) { }
    }

    void SaveBindings()
    {
        Directory.CreateDirectory(Game.Private(""));
        var sb = new StringBuilder();
        sb.Append("{\n");
        for (int i = 0; i < Specs.Length; i++)
        {
            // The game refuses an empty Confirm or Cancel, so write the default instead.
            string key = bound[i] ?? "";
            if (key.Length == 0 && i >= FirstMenuKey) key = Specs[i].DefaultKey;
            sb.AppendFormat("  \"{0}\": \"{1}\"{2}\n", Specs[i].JsonKey, key, i + 1 < Specs.Length ? "," : "");
        }
        sb.Append("}\n");
        File.WriteAllText(Game.Private("keyboard.json"), sb.ToString(), new UTF8Encoding(false));
    }

    void ResetDefaults()
    {
        listening = -1;
        for (int i = 0; i < Specs.Length; i++) bound[i] = Specs[i].DefaultKey;
        hint.Text = "Defaults restored. Click Save to keep them.";
        RefreshButtons();
    }

    void ToggleListen(int index)
    {
        listening = listening == index ? -1 : index;
        hint.Text = listening >= 0
            ? "Press the new key for " + Specs[listening].Label + "..."
            : "Click a key to rebind it. Click it again to cancel.";
        RefreshButtons();
    }

    void RefreshButtons()
    {
        for (int i = 0; i < Specs.Length; i++)
        {
            bool active = i == listening;
            buttons[i].Text = active ? "Press a key..." : (bound[i].Length > 0 ? bound[i] : "-");
            buttons[i].BackColor = active ? Color.FromArgb(164, 58, 36) : Color.FromArgb(44, 36, 32);
        }
    }

    static string CanonicalKeyName(string name)
    {
        if (string.IsNullOrEmpty(name)) return null;
        if (name.Length == 1)
        {
            char c = char.ToUpperInvariant(name[0]);
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return c.ToString();
            return null;
        }
        string[] named = {
            "Backspace", "Tab", "Enter", "Shift", "Ctrl", "Esc", "Space",
            "Left", "Up", "Right", "Down",
            "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F12"
        };
        foreach (string each in named)
            if (string.Equals(each, name, StringComparison.OrdinalIgnoreCase)) return each;
        return null;
    }

    static string KeyNameFromCode(Keys code)
    {
        if (code >= Keys.A && code <= Keys.Z) return ((char)('A' + (code - Keys.A))).ToString();
        if (code >= Keys.D0 && code <= Keys.D9) return ((char)('0' + (code - Keys.D0))).ToString();
        switch (code)
        {
            case Keys.Back: return "Backspace";
            case Keys.Tab: return "Tab";
            case Keys.Return: return "Enter";
            case Keys.ShiftKey: case Keys.LShiftKey: case Keys.RShiftKey: return "Shift";
            case Keys.ControlKey: case Keys.LControlKey: case Keys.RControlKey: return "Ctrl";
            case Keys.Escape: return "Esc";
            case Keys.Space: return "Space";
            case Keys.Left: return "Left";
            case Keys.Up: return "Up";
            case Keys.Right: return "Right";
            case Keys.Down: return "Down";
            case Keys.F1: return "F1"; case Keys.F2: return "F2"; case Keys.F3: return "F3";
            case Keys.F4: return "F4"; case Keys.F5: return "F5"; case Keys.F6: return "F6";
            case Keys.F7: return "F7"; case Keys.F8: return "F8"; case Keys.F9: return "F9";
            case Keys.F12: return "F12";
            default: return null;
        }
    }

    protected override bool ProcessCmdKey(ref Message msg, Keys keyData)
    {
        if (listening >= 0)
        {
            string name = KeyNameFromCode(keyData & Keys.KeyCode);
            if (name != null)
            {
                for (int i = 0; i < Specs.Length; i++)
                    if (i != listening && SameKind(i, listening) &&
                        string.Equals(bound[i], name, StringComparison.OrdinalIgnoreCase))
                        bound[i] = bound[listening];
                bound[listening] = name;
                listening = -1;
                hint.Text = "Click a key to rebind it. Click it again to cancel.";
                RefreshButtons();
                return true;
            }
        }
        return base.ProcessCmdKey(ref msg, keyData);
    }
}

class OptionalDiscEntry
{
    public string Id;
    public string Title;
    public string Summary;
    public bool Imported;
    public string Path;
}

delegate bool OptionalDiscChecker(string discId, string path, out string error);

class OptionalDiscsDialog : Form
{
    readonly List<OptionalDiscEntry> entries;
    readonly OptionalDiscChecker checker;
    readonly string[] found;
    readonly Label[] statusLabels;
    readonly Button[] pickButtons;
    const string HintText = "You can also import optional discs later from the Game page.";
    readonly Label hint;
    readonly Button useAllBtn;
    readonly Timer padTimer = new Timer { Interval = 16 };
    Button continueBtn;
    int padHeld, padDirY;
    DateTime padRepeat;

    public OptionalDiscsDialog(List<OptionalDiscEntry> entries, OptionalDiscChecker checker)
    {
        this.entries = entries;
        this.checker = checker;
        statusLabels = new Label[entries.Count];
        pickButtons = new Button[entries.Count];

        Text = "Optional Game Discs";
        FormBorderStyle = FormBorderStyle.FixedDialog;
        MaximizeBox = false;
        MinimizeBox = false;
        StartPosition = FormStartPosition.CenterParent;
        BackColor = Color.FromArgb(24, 20, 18);
        ForeColor = Color.FromArgb(240, 232, 224);

        int rowHeight = 82;
        int height = 148 + entries.Count * rowHeight;
        ClientSize = new Size(540, height);

        var introFont = new Font("Arial", 9.5f);
        var titleFont = new Font("Arial", 10.5f, FontStyle.Bold);
        var metaFont = new Font("Arial", 8.5f);
        var btnFont = new Font("Arial", 9.5f, FontStyle.Bold);

        Controls.Add(new Label {
            Text = "The build imports music and extras from the game images listed here. Skip any you do not want, or add missing ones.",
            Font = introFont, ForeColor = Color.FromArgb(228, 218, 208),
            Location = new Point(18, 16), Size = new Size(504, 38)
        });

        for (int i = 0; i < entries.Count; i++)
        {
            int index = i;
            int y = 64 + i * rowHeight;
            OptionalDiscEntry entry = entries[i];

            Controls.Add(new Label {
                Text = entry.Title, Font = titleFont, ForeColor = Color.FromArgb(248, 240, 230),
                Location = new Point(18, y), Size = new Size(370, 20)
            });
            Controls.Add(new Label {
                Text = entry.Summary, Font = metaFont, ForeColor = Color.FromArgb(182, 168, 156),
                Location = new Point(18, y + 21), Size = new Size(370, 28)
            });
            var status = new Label {
                Font = metaFont, Location = new Point(18, y + 51), Size = new Size(370, 16)
            };
            statusLabels[i] = status;
            Controls.Add(status);

            var btn = new Button {
                Font = btnFont, FlatStyle = FlatStyle.Flat,
                BackColor = Color.FromArgb(44, 36, 32), ForeColor = Color.FromArgb(248, 240, 230),
                Location = new Point(402, y + 18), Size = new Size(120, 30), TabStop = true, TabIndex = index
            };
            btn.FlatAppearance.BorderColor = Color.FromArgb(110, 92, 80);
            btn.Click += delegate
            {
                if (string.IsNullOrEmpty(entry.Path)) { PickDisc(index); return; }
                entry.Path = null;
                hint.ForeColor = Color.FromArgb(196, 180, 166);
                hint.Text = HintText;
                RefreshRows();
            };
            pickButtons[i] = btn;
            Controls.Add(btn);
        }

        hint = new Label {
            Text = HintText,
            Font = new Font("Arial", 8.5f, FontStyle.Italic), ForeColor = Color.FromArgb(196, 180, 166),
            Location = new Point(18, height - 74), Size = new Size(504, 24)
        };
        Controls.Add(hint);

        found = entries.Select(entry => entry.Path).ToArray();
        useAllBtn = MakeButton("Use All", 212, height - 42, 96, Color.FromArgb(52, 42, 38), entries.Count);
        useAllBtn.Click += delegate
        {
            // Takes back any Skip; a disc the player picked in its place stays.
            for (int i = 0; i < entries.Count; i++) entries[i].Path = entries[i].Path ?? found[i];
            DialogResult = DialogResult.OK;
            Close();
        };
        var cancelBtn = MakeButton("Cancel", 316, height - 42, 96, Color.FromArgb(52, 42, 38), entries.Count + 1);
        cancelBtn.Click += delegate { DialogResult = DialogResult.Cancel; Close(); };
        continueBtn = MakeButton("Continue", 420, height - 42, 102, Color.FromArgb(164, 58, 36), entries.Count + 2);
        continueBtn.Click += delegate { DialogResult = DialogResult.OK; Close(); };
        Controls.Add(useAllBtn);
        Controls.Add(cancelBtn);
        Controls.Add(continueBtn);
        AcceptButton = continueBtn;
        CancelButton = cancelBtn;

        RefreshRows();
        padTimer.Tick += delegate { PadTick(); };
    }

    static Button MakeButton(string text, int x, int y, int w, Color back, int tabIndex)
    {
        var btn = new Button {
            Text = text, Font = new Font("Arial", 9.5f, FontStyle.Bold), FlatStyle = FlatStyle.Flat,
            BackColor = back, ForeColor = Color.FromArgb(248, 240, 230),
            Location = new Point(x, y), Size = new Size(w, 28), TabStop = true, TabIndex = tabIndex
        };
        btn.FlatAppearance.BorderColor = Color.FromArgb(120, 98, 84);
        return btn;
    }

    // A controller-only player can still answer: A/Cross or START clicks the focused button,
    // B/Circle or BACK cancels, and up/down moves focus with hold-repeat.
    protected override void OnShown(EventArgs e)
    {
        base.OnShown(e);
        padHeld = ReadPadButtons(); // the button that opened the dialog is not a press in it
        padTimer.Start();
    }

    protected override void OnFormClosed(FormClosedEventArgs e)
    {
        padTimer.Stop();
        base.OnFormClosed(e);
    }

    static int ReadPadButtons()
    {
        int sdlButtons;
        bool ps;
        if (SdlPad.Poll(out sdlButtons, out ps)) return sdlButtons;
        try { return Pad.Buttons(); }
        catch (DllNotFoundException) { return 0; }
    }

    void PadTick()
    {
        int buttons = ReadPadButtons();
        if (ActiveForm != this)
        {
            padHeld = buttons;
            padDirY = 0;
            return;
        }
        int pressed = buttons & ~padHeld;
        padHeld = buttons;
        if ((pressed & 0x1000) != 0 || (pressed & 0x10) != 0) { ActivateFocused(); return; }
        if ((pressed & 0x2000) != 0 || (pressed & 0x20) != 0)
        {
            DialogResult = DialogResult.Cancel;
            Close();
            return;
        }
        int dy = ((buttons & 0x2) != 0 ? 1 : 0) - ((buttons & 0x1) != 0 ? 1 : 0);
        if (dy == 0) { padDirY = 0; return; }
        DateTime now = DateTime.UtcNow;
        if (dy != padDirY) { padDirY = dy; padRepeat = now.AddMilliseconds(350); MoveFocus(dy); }
        else if (now >= padRepeat) { padRepeat = now.AddMilliseconds(120); MoveFocus(dy); }
    }

    void MoveFocus(int direction)
    {
        Control from = ActiveControl;
        if (from == null) { continueBtn.Focus(); return; }
        SelectNextControl(from, direction > 0, true, true, true);
    }

    void ActivateFocused()
    {
        var button = ActiveControl as Button;
        if (button == null) { continueBtn.Focus(); return; }
        button.PerformClick();
    }

    void PickDisc(int index)
    {
        OptionalDiscEntry entry = entries[index];
        using (var dialog = new OpenFileDialog {
            Title = "Choose your " + entry.Title + " image",
            Filter = entry.Id == "doad" ? "Decrypted Nintendo 3DS image|*.cci;*.3ds|All files|*.*"
                : "Xbox or Xbox 360 ISO|*.iso;*.xiso|All files|*.*"
        })
        {
            if (dialog.ShowDialog(this) != DialogResult.OK) return;
            string error;
            Cursor = Cursors.WaitCursor;
            bool ok;
            try { ok = checker(entry.Id, dialog.FileName, out error); }
            finally { Cursor = Cursors.Default; }
            if (!ok)
            {
                hint.ForeColor = Color.FromArgb(244, 132, 114);
                hint.Text = error ?? ("Selected file is not " + entry.Title + ".");
                return;
            }
            entry.Path = dialog.FileName;
            hint.ForeColor = Color.FromArgb(196, 180, 166);
            hint.Text = "Added " + entry.Title + ": " + System.IO.Path.GetFileName(entry.Path);
            RefreshRows();
        }
    }

    void RefreshRows()
    {
        useAllBtn.Enabled = entries.Where((entry, i) => !entry.Imported && !string.IsNullOrEmpty(entry.Path ?? found[i])).Any();
        for (int i = 0; i < entries.Count; i++)
        {
            OptionalDiscEntry entry = entries[i];
            if (entry.Imported)
            {
                statusLabels[i].ForeColor = Color.FromArgb(148, 206, 152);
                statusLabels[i].Text = "Already imported";
                pickButtons[i].Text = "Imported";
                pickButtons[i].Enabled = false;
            }
            else if (!string.IsNullOrEmpty(entry.Path))
            {
                statusLabels[i].ForeColor = Color.FromArgb(229, 181, 123);
                statusLabels[i].Text = "Disc: " + System.IO.Path.GetFileName(entry.Path);
                pickButtons[i].Text = "Skip";
                pickButtons[i].Enabled = true;
            }
            else
            {
                statusLabels[i].ForeColor = Color.FromArgb(176, 162, 150);
                statusLabels[i].Text = "Not included";
                pickButtons[i].Text = "Add Disc";
                pickButtons[i].Enabled = true;
            }
        }
    }
}

static class Program
{
    [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr value);
    [DllImport("user32.dll")] static extern bool SetProcessDPIAware();

    static void EnableDpiAwareness()
    {
        // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 (-4) on Windows 10 1703+, fallback to system DPI aware.
        try { if (SetProcessDpiAwarenessContext(new IntPtr(-4))) return; }
        catch (EntryPointNotFoundException) { }
        catch (DllNotFoundException) { }
        try { SetProcessDPIAware(); }
        catch (EntryPointNotFoundException) { }
        catch (DllNotFoundException) { }
    }

    [STAThread]
    static void Main(string[] args)
    {
        EnableDpiAwareness();
        Application.EnableVisualStyles();
        try
        {
#if PLAY_ONLY
            var saved = Game.LoadSettings();
            string game = Game.Str(saved, "game", "doa2u") == "doa1u" ? "doa1u" : "doa2u";
            bool sdlGpu = Game.Bool(saved, "vulkan", false);
            if ((game == "doa1u" && Game.DiscMissingDoa1u()) || !File.Exists(Game.RunnerFor(game, sdlGpu)) || Game.NeedsUpdateRebuild(game))
            {
                Process.Start(Path.Combine(Game.Root, "Launcher.exe"));
                return;
            }
#else
            using (var form = new LauncherForm(args.Length > 0 && Game.IsIso(args[0]) ? args[0] : null))
            {
                Application.Run(form);
                if (form.Tag as string != "play") return;
            }
#endif
            string error = Game.Play();
            if (error != null) MessageBox.Show(error, Game.Title);
        }
        catch (Exception e) { MessageBox.Show(e.Message, Game.Title); }
    }
}
