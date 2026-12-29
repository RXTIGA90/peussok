// SPDX-License-Identifier: GPL-3.0-only
// PEUSSOK installer (1.2.2). One file: the program is a zip inside this exe (resource "payload.zip").
// Per user, no administrator rights: %LOCALAPPDATA%\Programs\Peussok, Start menu + desktop shortcut, an entry in Windows' installed apps.
// The NVIDIA VFG runtime (payload folder "nvidia-vfg") goes to %LOCALAPPDATA%\Peussok\nvidia-vfg, where the installed program looks for it.
// Settings (%LOCALAPPDATA%\Peussok) are kept on update and on uninstall.
// Build: installer\Build-Installer.ps1 (csc.exe of .NET Framework 4, part of Windows).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.IO.Compression;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using Microsoft.Win32;

[assembly: AssemblyTitle("PEUSSOK Setup")]
[assembly: AssemblyProduct("PEUSSOK")]
[assembly: AssemblyVersion("1.2.2.0")]
[assembly: AssemblyFileVersion("1.2.2.0")]

static class Setup
{
    public const string Version = "1.2.2";
    const string UninstallKey = @"Software\Microsoft\Windows\CurrentVersion\Uninstall\Peussok";
    static string DefaultDir { get { return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Programs", "Peussok"); } }
    static string DataDir { get { return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Peussok"); } }

    static bool quiet;
    // a problem: a message, or with /S a line in %TEMP%\PeussokSetup.log
    static void Tell(string text, MessageBoxIcon icon)
    {
        if (quiet) { try { File.AppendAllText(Path.Combine(Path.GetTempPath(), "PeussokSetup.log"), DateTime.Now.ToString("s") + " " + text.Replace("\n", " ") + "\r\n"); } catch { } }
        else MessageBox.Show(text, "PEUSSOK", MessageBoxButtons.OK, icon);
    }

    [STAThread]
    static int Main(string[] args)
    {
        Application.EnableVisualStyles();
        quiet = Array.IndexOf(args, "/S") >= 0;
        string dir = DefaultDir;
        for (int i = 0; i < args.Length; i++) if (args[i].StartsWith("/D=")) dir = args[i].Substring(3);
        if (quiet) return Install(dir, true, null) ? 0 : 1;
        Application.Run(new Window(dir));
        return 0;
    }

    static bool Running()
    {
        foreach (Process p in Process.GetProcessesByName("Peussok")) { p.Dispose(); return true; }
        return false;
    }

    // progress: 0-100, or null
    public const string ListName = "installed-files.txt";
    // a line of the list stays inside the program's folder
    static bool Inside(string dir, string rel)
    {
        try { return !Path.IsPathRooted(rel) && Path.GetFullPath(Path.Combine(dir, rel)).StartsWith(dir + "\\", StringComparison.OrdinalIgnoreCase); } catch { return false; }
    }
    static bool Same(string a, string b) { return string.Equals(Path.GetFullPath(a).TrimEnd('\\'), Path.GetFullPath(b).TrimEnd('\\'), StringComparison.OrdinalIgnoreCase); }
    // Not into a folder that holds something else: the recordings, the settings, a portable copy, a person's own files.
    static string Refuse(string dir)
    {
        string videos = Environment.GetFolderPath(Environment.SpecialFolder.MyVideos);
        string other = "이 폴더에는 설치할 수 없어요. 다른 위치를 골라 주세요.\nChoose another folder.\n\n" + dir + "\n\n";
        if (Same(dir, DataDir)) return other + "프쏙 설정이 저장되는 폴더예요.\nPEUSSOK keeps its settings here.";
        if (videos.Length > 0 && Same(dir, Path.Combine(videos, "Peussok"))) return other + "프쏙 녹화가 저장되는 폴더예요.\nPEUSSOK keeps its recordings here.";
        if (!Directory.Exists(dir) || Directory.GetFileSystemEntries(dir).Length == 0) return null;
        if (File.Exists(Path.Combine(dir, "portable.txt"))) return other + "포터블 버전이 들어 있는 폴더예요.\nA portable copy is in it.";
        if (!File.Exists(Path.Combine(dir, "Peussok.exe")) || !File.Exists(Path.Combine(dir, "Uninstall.exe"))) return other + "다른 파일이 들어 있어요.\nThere are other files in it.";
        return null;
    }

    public static string Installed; // the folder the last Install() used
    public static bool Install(string dir, bool desktop, Action<int, string> progress)
    {
        Action<int, string> say = progress ?? ((a, b) => { });
        if (Running()) { Tell("프쏙이 실행 중이에요. 프쏙을 끄고 다시 설치해 주세요.\nPEUSSOK is running. Close it and try again.", MessageBoxIcon.Warning); return false; }
        try
        {
            // always a folder of its own
            dir = Path.GetFullPath(dir.TrimEnd('\\'));
            if (!string.Equals(Path.GetFileName(dir), "Peussok", StringComparison.OrdinalIgnoreCase)) dir = Path.Combine(dir, "Peussok");
            string no = Refuse(dir);
            if (no != null) { Tell(no, MessageBoxIcon.Warning); return false; }
            Directory.CreateDirectory(dir);
            // an older version: its engine folder is replaced as a whole; the settings stay (they are in %LOCALAPPDATA%\Peussok)
            string engine = Path.Combine(dir, "engine");
            if (Directory.Exists(engine)) Directory.Delete(engine, true);
            using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream("payload.zip"))
            using (ZipArchive z = new ZipArchive(s, ZipArchiveMode.Read))
            {
                long total = 0, done = 0;
                foreach (ZipArchiveEntry e in z.Entries) total += e.Length;
                byte[] buf = new byte[1 << 20];
                foreach (ZipArchiveEntry e in z.Entries)
                {
                    string rel = e.FullName.Replace('/', '\\');
                    string target = rel.StartsWith("nvidia-vfg\\") ? Path.Combine(DataDir, rel) : Path.Combine(dir, rel);
                    if (rel.EndsWith("\\")) { Directory.CreateDirectory(target); continue; }
                    if (rel.StartsWith("nvidia-vfg\\") && File.Exists(target) && new FileInfo(target).Length == e.Length) { done += e.Length; continue; } // already there
                    Directory.CreateDirectory(Path.GetDirectoryName(target));
                    say((int)(done * 100 / Math.Max(1, total)), rel);
                    using (Stream i = e.Open())
                    using (FileStream o = File.Create(target))
                    {
                        int n;
                        while ((n = i.Read(buf, 0, buf.Length)) > 0) { o.Write(buf, 0, n); done += n; say((int)(done * 100 / Math.Max(1, total)), rel); }
                    }
                }
            }
            // what was put here: the uninstaller removes these files and nothing else
            string list = Path.Combine(dir, ListName);
            HashSet<string> now = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream("payload.zip"))
            using (ZipArchive z = new ZipArchive(s, ZipArchiveMode.Read))
                foreach (ZipArchiveEntry e in z.Entries)
                {
                    string rel = e.FullName.Replace('/', '\\');
                    if (!rel.EndsWith("\\") && !rel.StartsWith("nvidia-vfg\\")) now.Add(rel);
                }
            if (File.Exists(list)) // files only the version before had
            {
                foreach (string rel in File.ReadAllLines(list, Encoding.UTF8))
                    if (rel.Length > 0 && !now.Contains(rel) && Inside(dir, rel)) try { File.Delete(Path.Combine(dir, rel)); } catch { }
            }
            else // over a version that kept no list: what those versions put here
            {
                foreach (string sub in new[] { "bench", "licenses" })
                    if (Directory.Exists(Path.Combine(dir, sub)))
                        foreach (string f in Directory.GetFiles(Path.Combine(dir, sub), "*", SearchOption.AllDirectories)) now.Add(f.Substring(dir.Length + 1));
                foreach (string f in Directory.GetFiles(dir, "변경사항-*.txt")) now.Add(Path.GetFileName(f));
            }
            File.WriteAllLines(list, now, Encoding.UTF8);
            string exe = Path.Combine(dir, "Peussok.exe");
            string programs = Environment.GetFolderPath(Environment.SpecialFolder.Programs);
            Shortcut(Path.Combine(programs, "프쏙 PEUSSOK.lnk"), exe, dir);
            string desk = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), "프쏙 PEUSSOK.lnk");
            if (desktop) Shortcut(desk, exe, dir); else if (File.Exists(desk)) try { File.Delete(desk); } catch { }
            long size = 0;
            foreach (string f in Directory.GetFiles(dir, "*", SearchOption.AllDirectories)) size += new FileInfo(f).Length;
            using (RegistryKey k = Registry.CurrentUser.CreateSubKey(UninstallKey))
            {
                k.SetValue("DisplayName", "프쏙 PEUSSOK");
                k.SetValue("DisplayVersion", Version);
                k.SetValue("Publisher", "RXTIGA90");
                k.SetValue("DisplayIcon", exe);
                k.SetValue("InstallLocation", dir);
                k.SetValue("UninstallString", "\"" + Path.Combine(dir, "Uninstall.exe") + "\"");
                k.SetValue("QuietUninstallString", "\"" + Path.Combine(dir, "Uninstall.exe") + "\" /S");
                k.SetValue("EstimatedSize", (int)(size / 1024), RegistryValueKind.DWord);
                k.SetValue("NoModify", 1, RegistryValueKind.DWord);
                k.SetValue("NoRepair", 1, RegistryValueKind.DWord);
            }
            Installed = dir;
            say(100, "");
            return true;
        }
        catch (Exception ex)
        {
            Tell("설치하지 못했어요.\nInstallation failed.\n\n" + ex.ToString(), MessageBoxIcon.Error);
            return false;
        }
    }

    // The shell's own IShellLinkW (Unicode paths, also a desktop redirected to OneDrive). A shortcut that cannot be made is only noted.
    [ComImport, Guid("00021401-0000-0000-C000-000000000046")] class ShellLink { }
    [ComImport, InterfaceType(ComInterfaceType.InterfaceIsIUnknown), Guid("000214F9-0000-0000-C000-000000000046")]
    interface IShellLinkW
    {
        void GetPath([Out, MarshalAs(UnmanagedType.LPWStr)] System.Text.StringBuilder f, int n, IntPtr fd, int flags);
        void GetIDList(out IntPtr p);
        void SetIDList(IntPtr p);
        void GetDescription([Out, MarshalAs(UnmanagedType.LPWStr)] System.Text.StringBuilder s, int n);
        void SetDescription([MarshalAs(UnmanagedType.LPWStr)] string s);
        void GetWorkingDirectory([Out, MarshalAs(UnmanagedType.LPWStr)] System.Text.StringBuilder s, int n);
        void SetWorkingDirectory([MarshalAs(UnmanagedType.LPWStr)] string s);
        void GetArguments([Out, MarshalAs(UnmanagedType.LPWStr)] System.Text.StringBuilder s, int n);
        void SetArguments([MarshalAs(UnmanagedType.LPWStr)] string s);
        void GetHotkey(out short k);
        void SetHotkey(short k);
        void GetShowCmd(out int c);
        void SetShowCmd(int c);
        void GetIconLocation([Out, MarshalAs(UnmanagedType.LPWStr)] System.Text.StringBuilder s, int n, out int i);
        void SetIconLocation([MarshalAs(UnmanagedType.LPWStr)] string s, int i);
        void SetRelativePath([MarshalAs(UnmanagedType.LPWStr)] string s, int r);
        void Resolve(IntPtr hwnd, int flags);
        void SetPath([MarshalAs(UnmanagedType.LPWStr)] string s);
    }
    static void Shortcut(string lnk, string target, string dir)
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(lnk));
            IShellLinkW l = (IShellLinkW)new ShellLink();
            l.SetPath(target);
            l.SetWorkingDirectory(dir);
            l.SetIconLocation(target, 0);
            l.SetDescription("PEUSSOK " + Version);
            ((IPersistFile)l).Save(lnk, true);
            Marshal.ReleaseComObject(l);
        }
        catch (Exception ex) { Tell("바로 가기를 만들지 못했어요 (" + lnk + "): " + ex.Message, MessageBoxIcon.Warning); }
    }

    class Window : Form
    {
        TextBox path = new TextBox();
        CheckBox desktop = new CheckBox(), launch = new CheckBox();
        ProgressBar bar = new ProgressBar();
        Label status = new Label();
        Button go = new Button(), browse = new Button();

        public Window(string dir)
        {
            Text = "프쏙 PEUSSOK " + Version + " 설치";
            try { Icon = Icon.ExtractAssociatedIcon(Assembly.GetExecutingAssembly().Location); } catch { }
            FormBorderStyle = FormBorderStyle.FixedDialog;
            MaximizeBox = false;
            StartPosition = FormStartPosition.CenterScreen;
            AutoScaleMode = AutoScaleMode.Dpi;
            ClientSize = new Size(520, 250);
            Font = new Font("Malgun Gothic", 9f);
            Controls.Add(new Label { Text = "프쏙 " + Version + "을 설치해요. 관리자 권한은 필요 없어요.\n설정은 지워지지 않아요.", Location = new Point(16, 14), Size = new Size(490, 40) });
            Controls.Add(new Label { Text = "설치 위치", Location = new Point(16, 64), AutoSize = true });
            path.Text = dir;
            path.Location = new Point(16, 84);
            path.Size = new Size(400, 24);
            browse.Text = "찾아보기";
            browse.Location = new Point(424, 82);
            browse.Size = new Size(80, 27);
            browse.Click += (a, b) => { using (FolderBrowserDialog d = new FolderBrowserDialog()) { if (d.ShowDialog(this) == DialogResult.OK) path.Text = Path.Combine(d.SelectedPath, "Peussok"); } };
            desktop.Text = "바탕 화면에 바로 가기 만들기";
            desktop.Checked = true;
            desktop.Location = new Point(16, 118);
            desktop.AutoSize = true;
            launch.Text = "설치가 끝나면 실행";
            launch.Checked = true;
            launch.Location = new Point(16, 142);
            launch.AutoSize = true;
            bar.Location = new Point(16, 172);
            bar.Size = new Size(488, 18);
            status.Location = new Point(16, 194);
            status.Size = new Size(380, 40);
            go.Text = "설치";
            go.Location = new Point(404, 206);
            go.Size = new Size(100, 30);
            go.Click += (a, b) => Start();
            Controls.AddRange(new Control[] { path, browse, desktop, launch, bar, status, go });
            AcceptButton = go;
        }

        void Start()
        {
            string dir = path.Text.Trim();
            if (dir.Length == 0) return;
            bool desk = desktop.Checked, run = launch.Checked;
            foreach (Control c in Controls) c.Enabled = false;
            bar.Enabled = status.Enabled = true;
            int shown = -1;
            Thread t = new Thread(() =>
            {
                bool ok = Install(dir, desk, (p, file) =>
                {
                    if (p == shown) return;
                    shown = p;
                    BeginInvoke((Action)(() => { bar.Value = Math.Min(100, Math.Max(0, p)); status.Text = p < 100 ? "설치 중... " + p + "%" : "완료"; }));
                });
                Invoke((Action)(() =>
                {
                    if (ok)
                    {
                        if (run) Process.Start(new ProcessStartInfo(Path.Combine(Installed, "Peussok.exe")) { WorkingDirectory = Installed });
                        else MessageBox.Show(this, "설치했어요. 시작 메뉴나 바탕 화면의 '프쏙 PEUSSOK'으로 실행하세요.", "PEUSSOK");
                        Close();
                    }
                    else { foreach (Control c in Controls) c.Enabled = true; status.Text = ""; }
                }));
            });
            t.IsBackground = true;
            t.Start();
        }
    }
}
