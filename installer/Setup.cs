// SPDX-License-Identifier: GPL-3.0-only
// PEUSSOK installer (1.2.4). One file: the program is a zip inside this exe (resource "payload.zip").
// C:\Program Files\Peussok unless another folder is chosen; Windows asks for administrator rights only when that folder needs them.
// The asking run keeps what belongs to the person (shortcuts, the installed-apps entry, the VFG runtime); a second run of this same
// program (/files) with the rights puts only the program's files, and reports through a pipe.
// A copy at another place (up to 1.2.2: %LOCALAPPDATA%\Programs\Peussok) is removed after the new one is there.
// The NVIDIA VFG runtime (payload folder "nvidia-vfg") goes to %LOCALAPPDATA%\Peussok\nvidia-vfg, where the installed program looks for it.
// Settings (%LOCALAPPDATA%\Peussok) are kept on update and on uninstall.
// Build: installer\Build-Installer.ps1 (csc.exe of .NET Framework 4, part of Windows).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.IO.Compression;
using System.IO.Pipes;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using Microsoft.Win32;

[assembly: AssemblyTitle("PEUSSOK Setup")]
[assembly: AssemblyProduct("PEUSSOK")]
[assembly: AssemblyVersion("1.2.4.0")]
[assembly: AssemblyFileVersion("1.2.4.0")]

static class Setup
{
    public const string Version = "1.2.4";
    // the place it is already at (another disk, for example); the old place of versions up to 1.2.2 becomes Program Files
    static string DefaultDir
    {
        get
        {
            string at = InstalledAt();
            return at != null && !Common.Same(at, Common.OldDir) ? at : Path.Combine(Common.ProgramFiles, "Peussok");
        }
    }
    static string InstalledAt()
    {
        try
        {
            using (RegistryKey k = Registry.CurrentUser.OpenSubKey(Common.UninstallKey))
            {
                string v = k == null ? null : k.GetValue("InstallLocation") as string;
                if (!string.IsNullOrEmpty(v) && Common.IsInstalled(v.TrimEnd('\\'))) return Path.GetFullPath(v.TrimEnd('\\'));
            }
        }
        catch { }
        return Common.IsInstalled(Common.OldDir) ? Common.OldDir : null;
    }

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
        string dir = null, old = null, pipe = null;
        foreach (string a in args)
            if (a.StartsWith("/D=")) dir = a.Substring(3);
            else if (a.StartsWith("/old=")) old = a.Substring(5);
            else if (a.StartsWith("/pipe=")) pipe = a.Substring(6);
        if (pipe != null) return Second(dir, old, pipe);
        if (dir == null) dir = DefaultDir;
        if (quiet) return Install(dir, true, null) ? 0 : 1;
        Application.Run(new Window(dir));
        return 0;
    }

    static bool Running()
    {
        foreach (Process p in Process.GetProcessesByName("Peussok")) { p.Dispose(); return true; }
        return false;
    }

    // Not into a folder that holds something else: the recordings, the settings, a portable copy, a person's own files.
    static string Refuse(string dir)
    {
        string videos = Environment.GetFolderPath(Environment.SpecialFolder.MyVideos);
        string other = "이 폴더에는 설치할 수 없어요. 다른 위치를 골라 주세요.\nChoose another folder.\n\n" + dir + "\n\n";
        if (Common.Same(dir, Common.DataDir)) return other + "프쏙 설정이 저장되는 폴더예요.\nPEUSSOK keeps its settings here.";
        if (videos.Length > 0 && Common.Same(dir, Path.Combine(videos, "Peussok"))) return other + "프쏙 녹화가 저장되는 폴더예요.\nPEUSSOK keeps its recordings here.";
        if (!Directory.Exists(dir) || Directory.GetFileSystemEntries(dir).Length == 0) return null;
        if (File.Exists(Path.Combine(dir, "portable.txt"))) return other + "포터블 버전이 들어 있는 폴더예요.\nA portable copy is in it.";
        if (!File.Exists(Path.Combine(dir, "Peussok.exe")) || !File.Exists(Path.Combine(dir, "Uninstall.exe"))) return other + "다른 파일이 들어 있어요.\nThere are other files in it.";
        return null;
    }

    // What was typed as a full path with a folder of its own at the end. "E:" and "E:\" are the top of that disk
    // (GetFullPath("E:") alone would be whatever folder is current there).
    static string Normal(string dir)
    {
        dir = dir.Trim().Trim('"').Replace('/', '\\');
        if (dir.Length == 2 && dir[1] == ':') dir += "\\";
        if (dir.Length < 3 || dir[1] != ':' || dir[2] != '\\') return null;
        dir = Path.GetFullPath(dir);
        if (dir.Length > 3) dir = dir.TrimEnd('\\');
        return string.Equals(Path.GetFileName(dir), "Peussok", StringComparison.OrdinalIgnoreCase) ? dir : Path.Combine(dir, "Peussok");
    }
    static bool IsRuntime(string rel) { return rel.StartsWith("nvidia-vfg\\"); }
    static ZipArchive Payload() { return new ZipArchive(Assembly.GetExecutingAssembly().GetManifestResourceStream("payload.zip"), ZipArchiveMode.Read); }
    static bool There(ZipArchiveEntry e, string target) { return File.Exists(target) && new FileInfo(target).Length == e.Length; }

    // the disk: there, not a network place, and room for the program (and for the VFG runtime where the settings are)
    static string Disk(string dir)
    {
        long program = 0, runtime = 0;
        int longest = 0;
        using (ZipArchive z = Payload())
            foreach (ZipArchiveEntry e in z.Entries)
            {
                string rel = e.FullName.Replace('/', '\\');
                if (!IsRuntime(rel)) { program += e.Length; longest = Math.Max(longest, rel.Length); }
                else if (!There(e, Path.Combine(Common.DataDir, rel))) runtime += e.Length;
            }
        if (dir.Length + 1 + longest >= 259) return "폴더 이름이 너무 길어요. 더 짧은 위치를 골라 주세요.\nThe folder's path is too long.\n\n" + dir;
        DriveInfo d = new DriveInfo(dir.Substring(0, 1)), l = new DriveInfo(Path.GetPathRoot(Common.DataDir).Substring(0, 1));
        if (!d.IsReady || d.DriveType == DriveType.Network || d.DriveType == DriveType.CDRom || d.DriveType == DriveType.NoRootDirectory)
            return "이 디스크에는 설치할 수 없어요. PC에 연결된 다른 디스크를 골라 주세요.\nPEUSSOK cannot be installed on this disk.\n\n" + d.Name;
        bool one = d.Name == l.Name;
        long spare = 50L << 20;
        if (d.AvailableFreeSpace < program + spare + (one ? runtime : 0)) return Room(d, program + spare + (one ? runtime : 0));
        if (!one && l.AvailableFreeSpace < runtime + spare) return Room(l, runtime + spare);
        return null;
    }
    static string Room(DriveInfo d, long need) { return string.Format("{0} 디스크에 빈 공간이 모자라요. {1:N0}MB가 필요한데 {2:N0}MB 남았어요.\nNot enough free space on {0}", d.Name, need >> 20, d.AvailableFreeSpace >> 20); }

    static void Copy(ZipArchiveEntry e, string target, Action<int> part)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(target));
        byte[] buf = new byte[1 << 20];
        using (Stream i = e.Open())
        using (FileStream o = File.Create(target)) { int n; while ((n = i.Read(buf, 0, buf.Length)) > 0) { o.Write(buf, 0, n); part(n); } }
    }
    // the program's own files; nothing here depends on who is signed in
    static void Program_(string dir, Action<long> done)
    {
        Directory.CreateDirectory(dir);
        // an older version: its engine folder is replaced as a whole
        string engine = Path.Combine(dir, "engine"), list = Path.Combine(dir, Common.ListName);
        if (Directory.Exists(engine)) Directory.Delete(engine, true);
        HashSet<string> now = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        using (ZipArchive z = Payload())
            foreach (ZipArchiveEntry e in z.Entries)
            {
                string rel = e.FullName.Replace('/', '\\');
                if (IsRuntime(rel) || rel.EndsWith("\\")) continue;
                Copy(e, Path.Combine(dir, rel), n => done(n));
                now.Add(rel);
            }
        // files only the version before had; then what was put here: the uninstaller removes these files and nothing else
        if (File.Exists(list))
        {
            foreach (string rel in File.ReadAllLines(list, Encoding.UTF8))
                if (!now.Contains(rel) && Common.Inside(dir, rel)) try { File.Delete(Path.Combine(dir, rel)); } catch { }
        }
        else // over a version that kept no list: what those versions put here
            foreach (string f in Common.Files(dir)) if (File.Exists(f)) now.Add(f.Substring(dir.Length + 1));
        File.WriteAllLines(list, now, Encoding.UTF8);
    }

    // the second run, with administrator rights: the program's files, and the copy they replace when it is at such a place too
    static int Second(string dir, string old, string pipe)
    {
        using (NamedPipeClientStream c = new NamedPipeClientStream(".", pipe, PipeDirection.Out))
        {
            c.Connect(15000);
            StreamWriter w = new StreamWriter(c, new UTF8Encoding(false)) { AutoFlush = true };
            try
            {
                if (dir != null)
                {
                    if (Normal(dir) != dir) throw new ArgumentException(dir);
                    string no = Refuse(dir);
                    if (no != null) throw new IOException(no);
                    long sum = 0, told = 0;
                    Program_(dir, n => { sum += n; if (sum - told > 4 << 20) { told = sum; w.WriteLine("p" + sum); } });
                }
                if (old != null && Common.IsInstalled(old)) Common.Remove(old, null);
                w.WriteLine("ok");
                return 0;
            }
            catch (Exception ex) { w.WriteLine("e" + ex.ToString().Replace("\r", "").Replace("\n", "\t")); return 1; }
        }
    }
    // false: the person did not give the permission
    static bool WithRights(string dir, string old, Action<long> at)
    {
        string name = "peussok-setup-" + Guid.NewGuid().ToString("N"), end = null;
        using (NamedPipeServerStream s = new NamedPipeServerStream(name, PipeDirection.In, 1, PipeTransmissionMode.Byte, PipeOptions.Asynchronous))
        {
            Process p = Common.Elevate("/pipe=" + name + (dir != null ? " \"/D=" + dir + "\"" : "") + (old != null ? " \"/old=" + old + "\"" : ""));
            if (p == null) return false;
            IAsyncResult wait = s.BeginWaitForConnection(null, null);
            while (!wait.AsyncWaitHandle.WaitOne(200)) if (p.HasExited) throw new IOException("the installer with administrator rights ended: " + p.ExitCode);
            s.EndWaitForConnection(wait);
            using (StreamReader r = new StreamReader(s, Encoding.UTF8))
                for (string l; (l = r.ReadLine()) != null;) if (l.StartsWith("p")) at(long.Parse(l.Substring(1))); else end = l;
        }
        if (end != "ok") throw new IOException(end == null ? "the installer with administrator rights stopped" : end.Substring(1).Replace("\t", "\n"));
        return true;
    }

    public static string Installed; // the folder the last Install() used
    // progress: 0-100, or null
    public static bool Install(string typed, bool desktop, Action<int, string> progress)
    {
        Action<int, string> say = progress ?? ((a, b) => { });
        if (Running()) { Tell("프쏙이 실행 중이에요. 프쏙을 끄고 다시 설치해 주세요.\nPEUSSOK is running. Close it and try again.", MessageBoxIcon.Warning); return false; }
        try
        {
            string dir = Normal(typed);
            if (dir == null) { Tell("설치 위치를 C:\\Program Files처럼 디스크 이름부터 적어 주세요.\nType a full path, such as C:\\Program Files.\n\n" + typed, MessageBoxIcon.Warning); return false; }
            string no = Disk(dir) ?? Refuse(dir);
            if (no != null) { Tell(no, MessageBoxIcon.Warning); return false; }
            string old = InstalledAt();
            if (old != null && Common.Same(old, dir)) old = null;
            bool rights = !Common.CanWrite(dir), oldRights = old != null && !Common.CanWrite(old);

            long total = 0, done = 0;
            using (ZipArchive z = Payload()) foreach (ZipArchiveEntry e in z.Entries) total += e.Length;
            Action<long> show = n => say((int)Math.Min(99, n * 100 / Math.Max(1, total)), "");
            if (!rights) Program_(dir, n => { done += n; show(done); });
            else
            {
                say(0, "Windows가 허락을 물어봐요. \"예\"를 눌러 주세요.");
                if (!WithRights(dir, oldRights ? old : null, n => { done = n; show(n); }))
                {
                    Tell("관리자 허락이 없어서 설치하지 않았어요. 다시 설치를 누르고 \"예\"를 고르거나, 다른 위치를 골라 주세요.\nNot installed: administrator permission was not given.", MessageBoxIcon.Warning);
                    return false;
                }
            }
            using (ZipArchive z = Payload())
                foreach (ZipArchiveEntry e in z.Entries)
                {
                    string rel = e.FullName.Replace('/', '\\'), target = Path.Combine(Common.DataDir, rel);
                    if (!IsRuntime(rel) || rel.EndsWith("\\")) continue;
                    if (There(e, target)) { done += e.Length; show(done); continue; }
                    Copy(e, target, n => { done += n; show(done); });
                }

            string exe = Path.Combine(dir, "Peussok.exe");
            Shortcut(Path.Combine(Common.StartMenu, Common.LinkName), exe, dir);
            string desk = Path.Combine(Common.Desktop, Common.LinkName);
            if (desktop) Shortcut(desk, exe, dir); else if (File.Exists(desk)) try { File.Delete(desk); } catch { }
            long size = 0;
            foreach (string f in Directory.GetFiles(dir, "*", SearchOption.AllDirectories)) size += new FileInfo(f).Length;
            using (RegistryKey k = Registry.CurrentUser.CreateSubKey(Common.UninstallKey))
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
            if (old != null) // the new copy is complete: what named the old one follows, and its files go
            {
                Common.Autostart(old, dir);
                Repin(Path.Combine(old, "Peussok.exe"), exe, dir);
                if (!oldRights) Common.Remove(old, null);
                else if (!rights && !WithRights(null, old, n => { })) Tell("예전 위치의 파일은 남아 있어요. 필요 없으면 지워 주세요.\nThe old copy is still there.\n\n" + old, MessageBoxIcon.Information);
            }
            Installed = dir;
            say(100, "");
            return true;
        }
        catch (PathTooLongException) { Tell("폴더 이름이 너무 길어요. 더 짧은 위치를 골라 주세요.\nThe folder's path is too long.\n\n" + typed, MessageBoxIcon.Warning); return false; }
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

    // the taskbar button a person pinned is a shortcut too
    static void Repin(string from, string to, string dir)
    {
        try
        {
            if (!Directory.Exists(Common.Pinned)) return;
            foreach (string f in Directory.GetFiles(Common.Pinned, "*.lnk"))
            {
                IShellLinkW l = (IShellLinkW)new ShellLink();
                ((IPersistFile)l).Load(f, 2);
                StringBuilder t = new StringBuilder(1024);
                l.GetPath(t, t.Capacity, IntPtr.Zero, 0);
                if (string.Equals(t.ToString(), from, StringComparison.OrdinalIgnoreCase)) { l.SetPath(to); l.SetWorkingDirectory(dir); l.SetIconLocation(to, 0); ((IPersistFile)l).Save(f, true); }
                Marshal.ReleaseComObject(l);
            }
        }
        catch { }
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
            string old = InstalledAt();
            Text = "프쏙 PEUSSOK " + Version + " 설치";
            try { Icon = Icon.ExtractAssociatedIcon(Assembly.GetExecutingAssembly().Location); } catch { }
            FormBorderStyle = FormBorderStyle.FixedDialog;
            MaximizeBox = false;
            StartPosition = FormStartPosition.CenterScreen;
            AutoScaleMode = AutoScaleMode.Dpi;
            ClientSize = new Size(520, 250);
            Font = new Font("Malgun Gothic", 9f);
            Controls.Add(new Label { Text = "프쏙 " + Version + "을 설치해요. 설정은 지워지지 않아요.\n"
                + (old != null && !Common.Same(old, dir) ? "예전 위치에 있던 프쏙은 여기로 옮겨요. Windows가 허락을 한 번 물어봐요." : "Program Files에 설치할 때는 Windows가 허락을 한 번 물어봐요."), Location = new Point(16, 14), Size = new Size(490, 40) });
            Controls.Add(new Label { Text = "설치 위치", Location = new Point(16, 64), AutoSize = true });
            path.Text = dir;
            path.Location = new Point(16, 84);
            path.Size = new Size(400, 24);
            browse.Text = "찾아보기";
            browse.Location = new Point(424, 82);
            browse.Size = new Size(80, 27);
            browse.Click += (a, b) => { using (FolderBrowserDialog d = new FolderBrowserDialog()) { if (d.ShowDialog(this) == DialogResult.OK) path.Text = Normal(d.SelectedPath) ?? d.SelectedPath; } };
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
                    BeginInvoke((Action)(() => { bar.Value = Math.Min(100, Math.Max(0, p)); status.Text = file.Length > 0 ? file : p < 100 ? "설치 중... " + p + "%" : "완료"; }));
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
