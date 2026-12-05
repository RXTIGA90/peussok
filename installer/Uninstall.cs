// SPDX-License-Identifier: GPL-3.0-only
// PEUSSOK uninstaller (1.1.1): removes the program folder (this file's folder), the shortcuts and the installed-apps entry.
// The settings and the NVIDIA VFG runtime (%LOCALAPPDATA%\Peussok) stay unless the person chooses to remove them.
using System;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Windows.Forms;
using Microsoft.Win32;

[assembly: AssemblyTitle("PEUSSOK Uninstall")]
[assembly: AssemblyProduct("PEUSSOK")]
[assembly: AssemblyVersion("1.1.1.0")]
[assembly: AssemblyFileVersion("1.1.1.0")]

static class Uninstall
{
    [STAThread]
    static int Main(string[] args)
    {
        bool quiet = Array.IndexOf(args, "/S") >= 0;
        string dir = Path.GetDirectoryName(Assembly.GetExecutingAssembly().Location);
        string data = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Peussok");
        // only a folder the installer made (named Peussok, with the program in it) is removed as a whole
        if (!File.Exists(Path.Combine(dir, "Peussok.exe")) || !string.Equals(Path.GetFileName(dir), "Peussok", StringComparison.OrdinalIgnoreCase)) { if (!quiet) MessageBox.Show("프쏙 설치 폴더가 아니에요.", "PEUSSOK"); return 1; }
        if (Process.GetProcessesByName("Peussok").Length > 0) { if (!quiet) MessageBox.Show("프쏙이 실행 중이에요. 끄고 다시 해 주세요.\nPEUSSOK is running.", "PEUSSOK"); return 1; }
        bool all = false;
        if (!quiet)
        {
            if (MessageBox.Show("프쏙을 제거할까요?\nUninstall PEUSSOK?", "PEUSSOK", MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) return 1;
            all = Directory.Exists(data) && MessageBox.Show("설정과 NVIDIA VFG 파일도 지울까요?\n(" + data + ")\n\n'아니요'를 누르면 남겨 둬요.", "PEUSSOK", MessageBoxButtons.YesNo, MessageBoxIcon.Question, MessageBoxDefaultButton.Button2) == DialogResult.Yes;
        }
        foreach (string lnk in new[] {
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Programs), "프쏙 PEUSSOK.lnk"),
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), "프쏙 PEUSSOK.lnk") })
            try { if (File.Exists(lnk)) File.Delete(lnk); } catch { }
        try { Registry.CurrentUser.DeleteSubKeyTree(@"Software\Microsoft\Windows\CurrentVersion\Uninstall\Peussok", false); } catch { }
        if (all) try { Directory.Delete(data, true); } catch { }
        // this file is still running: the folder goes after it ends
        string cmd = "/c ping 127.0.0.1 -n 3 >nul & rmdir /s /q \"" + dir + "\"";
        Process.Start(new ProcessStartInfo("cmd.exe", cmd) { WindowStyle = ProcessWindowStyle.Hidden, CreateNoWindow = true, WorkingDirectory = Path.GetTempPath() });
        if (!quiet) MessageBox.Show("프쏙을 제거했어요.", "PEUSSOK");
        return 0;
    }
}
