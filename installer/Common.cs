// SPDX-License-Identifier: GPL-3.0-only
// What the installer and the uninstaller share: the folders they use, which files belong to an installed copy, and asking Windows
// for administrator rights only when the chosen folder needs them (C:\Program Files does, a folder of one's own does not).
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Text;
using Microsoft.Win32;

static class Common
{
#if TEST // a test build works in a folder of its own and never touches the installed copy
    static string T(string n) { return Path.Combine(Environment.GetEnvironmentVariable("PKSETUP_TEST"), n); }
    public static string Local { get { return T("Local"); } }
    public static string ProgramFiles { get { return T("Program Files"); } }
    public static string StartMenu { get { return T("StartMenu"); } }
    public static string Desktop { get { return T("Desktop"); } }
    public static string Pinned { get { return T("Pinned"); } }
    public const string UninstallKey = @"Software\PeussokSetupTest\Uninstall";
    public const string RunKey = @"Software\PeussokSetupTest\Run";
#else
    static string F(Environment.SpecialFolder f) { return Environment.GetFolderPath(f); }
    public static string Local { get { return F(Environment.SpecialFolder.LocalApplicationData); } }
    public static string ProgramFiles { get { return F(Environment.SpecialFolder.ProgramFiles); } }
    public static string StartMenu { get { return F(Environment.SpecialFolder.Programs); } }
    public static string Desktop { get { return F(Environment.SpecialFolder.DesktopDirectory); } }
    public static string Pinned { get { return Path.Combine(F(Environment.SpecialFolder.ApplicationData), @"Microsoft\Internet Explorer\Quick Launch\User Pinned\TaskBar"); } }
    public const string UninstallKey = @"Software\Microsoft\Windows\CurrentVersion\Uninstall\Peussok";
    public const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";
#endif
    public const string ListName = "installed-files.txt";
    public const string LinkName = "프쏙 PEUSSOK.lnk";
    // settings, logs and the NVIDIA VFG runtime: always here, wherever the program is
    public static string DataDir { get { return Path.Combine(Local, "Peussok"); } }
    // where versions up to 1.2.2 were installed
    public static string OldDir { get { return Path.Combine(Local, "Programs", "Peussok"); } }

    public static bool Same(string a, string b) { return string.Equals(Path.GetFullPath(a).TrimEnd('\\'), Path.GetFullPath(b).TrimEnd('\\'), StringComparison.OrdinalIgnoreCase); }
    // a line of the list stays inside the program's folder
    public static bool Inside(string dir, string rel)
    {
        try { return rel.Length > 0 && !Path.IsPathRooted(rel) && Path.GetFullPath(Path.Combine(dir, rel)).StartsWith(dir + "\\", StringComparison.OrdinalIgnoreCase); } catch { return false; }
    }
    // a folder the installer made: named Peussok, with the program and its uninstaller, not a portable copy
    public static bool IsInstalled(string dir)
    {
        return string.Equals(Path.GetFileName(dir), "Peussok", StringComparison.OrdinalIgnoreCase) && File.Exists(Path.Combine(dir, "Peussok.exe"))
            && File.Exists(Path.Combine(dir, "Uninstall.exe")) && !File.Exists(Path.Combine(dir, "portable.txt"));
    }

    // Can this person write there? Tried for real (folder and file), then taken back. Only "access denied" counts as no:
    // a full or missing disk is reported by the installation itself.
    public static bool CanWrite(string dir)
    {
#if TEST
        string no = Environment.GetEnvironmentVariable("PKSETUP_DENY");
        if (!string.IsNullOrEmpty(no) && dir.StartsWith(no, StringComparison.OrdinalIgnoreCase)) return false;
#endif
        List<string> made = new List<string>();
        try
        {
            for (string d = dir; d != null && !Directory.Exists(d); d = Path.GetDirectoryName(d)) made.Add(d);
            Directory.CreateDirectory(dir);
            using (new FileStream(Path.Combine(dir, "peussok-" + Guid.NewGuid().ToString("N") + ".tmp"), FileMode.CreateNew, FileAccess.Write, FileShare.None, 16, FileOptions.DeleteOnClose)) { }
            return true;
        }
        catch (UnauthorizedAccessException) { return false; }
        finally { foreach (string d in made) try { if (Directory.Exists(d)) Directory.Delete(d); } catch { } }
    }

    // This same program again with administrator rights (Windows asks). null: the person said no.
    public static Process Elevate(string args)
    {
#if TEST // no question in a test: PKSETUP_NO stands for the answer "No"
        if (Environment.GetEnvironmentVariable("PKSETUP_NO") != null) return null;
        return Process.Start(new ProcessStartInfo(Assembly.GetExecutingAssembly().Location, args) { UseShellExecute = false });
#else
        try { return Process.Start(new ProcessStartInfo(Assembly.GetExecutingAssembly().Location, args) { UseShellExecute = true, Verb = "runas" }); }
        catch (Win32Exception e) { if (e.NativeErrorCode == 1223) return null; throw; }
#endif
    }

    // The files of an installed copy; without a list (an installation before 12-26) the names every version had
    public static List<string> Files(string dir)
    {
        HashSet<string> l = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        string list = Path.Combine(dir, ListName);
        if (File.Exists(list)) foreach (string rel in File.ReadAllLines(list, Encoding.UTF8)) { if (Inside(dir, rel)) l.Add(Path.GetFullPath(Path.Combine(dir, rel))); }
        else
        {
            foreach (string rel in new[] { "Peussok.exe", "Uninstall.exe", "nvngx_dlssnr.dll", "LICENSE", "LICENSE.txt", "LICENSE-EXCEPTION.txt", "THIRD-PARTY-NOTICES.txt", "README.txt", "설명서.txt" }) l.Add(Path.Combine(dir, rel));
            foreach (string sub in new[] { "bench", "licenses" })
                if (Directory.Exists(Path.Combine(dir, sub))) l.UnionWith(Directory.GetFiles(Path.Combine(dir, sub), "*", SearchOption.AllDirectories));
            if (Directory.Exists(dir)) l.UnionWith(Directory.GetFiles(dir, "변경사항-*.txt"));
        }
        string engine = Path.Combine(dir, "engine"); // the installer's own folder: replaced as a whole by every version
        if (Directory.Exists(engine) && File.Exists(Path.Combine(engine, "peussok_engine.dll"))) l.UnionWith(Directory.GetFiles(engine, "*", SearchOption.AllDirectories));
        l.Add(list);
        return new List<string>(l);
    }
    // Deletes those files (not `keep`) and the folders left empty. Anything else in the folder stays.
    public static void Remove(string dir, string keep)
    {
        foreach (string f in Files(dir))
            if (keep == null || !string.Equals(f, keep, StringComparison.OrdinalIgnoreCase))
                try { if (File.Exists(f)) { File.SetAttributes(f, FileAttributes.Normal); File.Delete(f); } } catch { }
        try { DropEmpty(dir); if (Directory.GetFileSystemEntries(dir).Length == 0) Directory.Delete(dir); } catch { }
    }
    static void DropEmpty(string dir)
    {
        foreach (string d in Directory.GetDirectories(dir))
        {
            if ((File.GetAttributes(d) & FileAttributes.ReparsePoint) != 0) continue; // a link to somewhere else
            DropEmpty(d);
            try { if (Directory.GetFileSystemEntries(d).Length == 0) Directory.Delete(d); } catch { }
        }
    }

    // "Start with Windows" names the program by its full path: it follows the program (to == null: it goes with it)
    public static void Autostart(string from, string to)
    {
        try
        {
            using (RegistryKey k = Registry.CurrentUser.OpenSubKey(RunKey, true))
            {
                string v = k == null ? null : k.GetValue("Peussok") as string;
                if (v == null || v.IndexOf(from + "\\", StringComparison.OrdinalIgnoreCase) < 0) return;
                if (to == null) k.DeleteValue("Peussok", false); else k.SetValue("Peussok", "\"" + Path.Combine(to, "Peussok.exe") + "\"");
            }
        }
        catch { }
    }
}
