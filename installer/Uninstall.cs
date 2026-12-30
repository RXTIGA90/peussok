// SPDX-License-Identifier: GPL-3.0-only
// PEUSSOK uninstaller (1.2.3): removes the files the installer put into this folder (installed-files.txt), the shortcuts and the installed-apps entry.
// Anything else in the folder stays.
// The settings and the NVIDIA VFG runtime (%LOCALAPPDATA%\Peussok) stay unless the person chooses to remove them.
// In a folder that needs administrator rights (C:\Program Files) the files are removed by a second run of this program with them (/files).
using System;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Windows.Forms;
using Microsoft.Win32;

[assembly: AssemblyTitle("PEUSSOK Uninstall")]
[assembly: AssemblyProduct("PEUSSOK")]
[assembly: AssemblyVersion("1.2.3.0")]
[assembly: AssemblyFileVersion("1.2.3.0")]

static class Uninstall
{
    static string me = Assembly.GetExecutingAssembly().Location, dir = Path.GetDirectoryName(me);

    static int Files(bool quiet)
    {
        Common.Remove(dir, me);
        if (!quiet) MessageBox.Show("프쏙을 제거했어요." + (Directory.GetFileSystemEntries(dir).Length > 1 ? "\n\n프쏙이 만들지 않은 파일은 남겨 뒀어요.\n" + dir : ""), "PEUSSOK");
        // this file is still running: it goes after it ends, and the folder with it when nothing else is left in it.
        // Windows' own cmd and ping by their full paths, and no path inside the command.
        string sys = Environment.SystemDirectory;
        string cmd = "/d /c \"\"" + Path.Combine(sys, "ping.exe") + "\" 127.0.0.1 -n 3 >nul & del /q Uninstall.exe & cd .. & rmdir Peussok\"";
        Process.Start(new ProcessStartInfo(Path.Combine(sys, "cmd.exe"), cmd) { UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = dir });
        return 0;
    }

    [STAThread]
    static int Main(string[] args)
    {
        bool quiet = Array.IndexOf(args, "/S") >= 0;
        string data = Common.DataDir;
        // only a folder the installer made (named Peussok, with the program in it)
        if (!File.Exists(Path.Combine(dir, "Peussok.exe")) || !string.Equals(Path.GetFileName(dir), "Peussok", StringComparison.OrdinalIgnoreCase)) { if (!quiet) MessageBox.Show("프쏙 설치 폴더가 아니에요.", "PEUSSOK"); return 1; }
        if (Process.GetProcessesByName("Peussok").Length > 0) { if (!quiet) MessageBox.Show("프쏙이 실행 중이에요. 끄고 다시 해 주세요.\nPEUSSOK is running.", "PEUSSOK"); return 1; }
        if (Array.IndexOf(args, "/files") >= 0) // the second run: the first one ends by itself
        {
            foreach (string a in args) if (a.StartsWith("/pid=")) try { using (Process p = Process.GetProcessById(int.Parse(a.Substring(5)))) p.WaitForExit(30000); } catch { }
            return Files(quiet);
        }
        bool all = false;
        if (!quiet)
        {
            if (MessageBox.Show("프쏙을 제거할까요?\nUninstall PEUSSOK?\n\n" + dir, "PEUSSOK", MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return 1;
            all = Directory.Exists(data) && MessageBox.Show("설정과 NVIDIA VFG 파일도 지울까요?\n(" + data + ")\n\n'아니요'를 누르면 남겨 둬요.", "PEUSSOK", MessageBoxButtons.YesNo, MessageBoxIcon.Question, MessageBoxDefaultButton.Button2) == DialogResult.Yes;
        }
        bool admin = !Common.CanWrite(dir);
        if (admin) // asked before anything is removed: "No" leaves the program as it was
        {
            Process p = Common.Elevate("/files /pid=" + Process.GetCurrentProcess().Id + (quiet ? " /S" : ""));
            if (p == null) { if (!quiet) MessageBox.Show("관리자 허락이 없어서 제거하지 않았어요.\nNot removed: administrator permission was not given.", "PEUSSOK"); return 1; }
        }
        foreach (string lnk in new[] { Path.Combine(Common.StartMenu, Common.LinkName), Path.Combine(Common.Desktop, Common.LinkName) })
            try { if (File.Exists(lnk)) File.Delete(lnk); } catch { }
        try { Registry.CurrentUser.DeleteSubKeyTree(Common.UninstallKey, false); } catch { }
        Common.Autostart(dir, null);
        if (all) try { Directory.Delete(data, true); } catch { }
        return admin ? 0 : Files(quiet);
    }
}
