// SPDX-License-Identifier: GPL-3.0-only
// PEUSSOK uninstaller (1.2.2): removes the files the installer put into this folder (installed-files.txt), the shortcuts and the installed-apps entry.
// Anything else in the folder stays.
// The settings and the NVIDIA VFG runtime (%LOCALAPPDATA%\Peussok) stay unless the person chooses to remove them.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Text;
using System.Windows.Forms;
using Microsoft.Win32;

[assembly: AssemblyTitle("PEUSSOK Uninstall")]
[assembly: AssemblyProduct("PEUSSOK")]
[assembly: AssemblyVersion("1.2.2.0")]
[assembly: AssemblyFileVersion("1.2.2.0")]

static class Uninstall
{
    // the files that were installed; without a list (an installation before 12-26) the names every version had
    static List<string> Files(string dir)
    {
        List<string> l = new List<string>();
        string list = Path.Combine(dir, "installed-files.txt");
        string[] lines = File.Exists(list) ? File.ReadAllLines(list, Encoding.UTF8)
            : new[] { "Peussok.exe", "nvngx_dlssnr.dll", "LICENSE", "LICENSE.txt", "LICENSE-EXCEPTION.txt", "THIRD-PARTY-NOTICES.txt", "설명서.txt" };
        foreach (string rel in lines)
            try
            {
                if (rel.Length == 0 || Path.IsPathRooted(rel)) continue;
                string f = Path.GetFullPath(Path.Combine(dir, rel));
                if (f.StartsWith(dir + "\\", StringComparison.OrdinalIgnoreCase)) l.Add(f);
            }
            catch { }
        string engine = Path.Combine(dir, "engine"); // the installer's own folder: replaced as a whole by every version
        if (Directory.Exists(engine) && File.Exists(Path.Combine(engine, "peussok_engine.dll"))) l.AddRange(Directory.GetFiles(engine, "*", SearchOption.AllDirectories));
        l.Add(list);
        return l;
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
    [STAThread]
    static int Main(string[] args)
    {
        bool quiet = Array.IndexOf(args, "/S") >= 0;
        string dir = Path.GetDirectoryName(Assembly.GetExecutingAssembly().Location);
        string data = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Peussok");
        // only a folder the installer made (named Peussok, with the program in it)
        if (!File.Exists(Path.Combine(dir, "Peussok.exe")) || !string.Equals(Path.GetFileName(dir), "Peussok", StringComparison.OrdinalIgnoreCase)) { if (!quiet) MessageBox.Show("프쏙 설치 폴더가 아니에요.", "PEUSSOK"); return 1; }
        if (Process.GetProcessesByName("Peussok").Length > 0) { if (!quiet) MessageBox.Show("프쏙이 실행 중이에요. 끄고 다시 해 주세요.\nPEUSSOK is running.", "PEUSSOK"); return 1; }
        bool all = false;
        if (!quiet)
        {
            if (MessageBox.Show("프쏙을 제거할까요?\nUninstall PEUSSOK?\n\n" + dir, "PEUSSOK", MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return 1;
            all = Directory.Exists(data) && MessageBox.Show("설정과 NVIDIA VFG 파일도 지울까요?\n(" + data + ")\n\n'아니요'를 누르면 남겨 둬요.", "PEUSSOK", MessageBoxButtons.YesNo, MessageBoxIcon.Question, MessageBoxDefaultButton.Button2) == DialogResult.Yes;
        }
        foreach (string lnk in new[] {
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Programs), "프쏙 PEUSSOK.lnk"),
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), "프쏙 PEUSSOK.lnk") })
            try { if (File.Exists(lnk)) File.Delete(lnk); } catch { }
        try { Registry.CurrentUser.DeleteSubKeyTree(@"Software\Microsoft\Windows\CurrentVersion\Uninstall\Peussok", false); } catch { }
        if (all) try { Directory.Delete(data, true); } catch { }
        string me = Assembly.GetExecutingAssembly().Location;
        foreach (string f in Files(dir)) if (!string.Equals(f, me, StringComparison.OrdinalIgnoreCase)) try { if (File.Exists(f)) { File.SetAttributes(f, FileAttributes.Normal); File.Delete(f); } } catch { }
        try { DropEmpty(dir); } catch { }
        // this file is still running: it goes after it ends, and the folder with it when nothing else is left in it.
        // Windows' own cmd and ping by their full paths, and no path inside the command.
        string sys = Environment.SystemDirectory;
        string cmd = "/d /c \"\"" + Path.Combine(sys, "ping.exe") + "\" 127.0.0.1 -n 3 >nul & del /q Uninstall.exe & cd .. & rmdir Peussok\"";
        Process.Start(new ProcessStartInfo(Path.Combine(sys, "cmd.exe"), cmd) { UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = dir });
        if (!quiet) MessageBox.Show("프쏙을 제거했어요." + (Directory.GetFileSystemEntries(dir).Length > 1 ? "\n\n프쏙이 만들지 않은 파일은 남겨 뒀어요.\n" + dir : ""), "PEUSSOK");
        return 0;
    }
}
