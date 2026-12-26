/* SPDX-License-Identifier: GPL-3.0-or-later
 * K-Core Fusion 64 card installer: everything that touches the SD card.
 * Rules: files are written under a temporary name, read back past the PC's
 * cache and compared, then renamed. config.txt, which chooses the core, comes
 * last. Nothing unknown is ever deleted. */
using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;

namespace KCore
{
    public class CardException : Exception { public CardException(string m) : base(m) { } }

    public delegate void Report(int percent, string text);

    static class Disk
    {
        [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern IntPtr CreateFile(string name, uint access, uint share, IntPtr sec, uint how, uint flags, IntPtr template);
        [DllImport("kernel32", SetLastError = true)]
        static extern bool ReadFile(IntPtr h, IntPtr buffer, uint n, out uint got, IntPtr ov);
        [DllImport("kernel32")] static extern bool CloseHandle(IntPtr h);
        [DllImport("kernel32")] static extern IntPtr VirtualAlloc(IntPtr at, UIntPtr n, uint type, uint protect);
        [DllImport("kernel32")] static extern bool VirtualFree(IntPtr at, UIntPtr n, uint type);
        [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern bool MoveFileEx(string from, string to, uint flags);
        [DllImport("kernel32", SetLastError = true)]
        static extern bool DeviceIoControl(IntPtr h, uint code, IntPtr i, uint ni, IntPtr o, uint no, out uint got, IntPtr ov);
        static readonly IntPtr Bad = new IntPtr(-1);

        /* SHA-256 of what is on the medium, not in Windows' cache. */
        public static byte[] Hash(string path)
        {
            const uint Block = 1 << 20;
            IntPtr h = CreateFile(path, 0x80000000, 3, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero);
            if (h == Bad) throw new CardException("Cannot read back " + Path.GetFileName(path) + ".");
            IntPtr mem = VirtualAlloc(IntPtr.Zero, new UIntPtr(Block), 0x3000, 4);
            try {
                using (SHA256 sha = SHA256.Create()) {
                    byte[] b = new byte[Block];
                    for (;;) {
                        uint got;
                        if (!ReadFile(h, mem, Block, out got, IntPtr.Zero)) {
                            if (Marshal.GetLastWin32Error() == 38) break;   /* end of file */
                            throw new CardException("The card cannot be read: " + Path.GetFileName(path) + ".");
                        }
                        if (got == 0) break;
                        Marshal.Copy(mem, b, 0, (int)got);
                        sha.TransformBlock(b, 0, (int)got, null, 0);
                    }
                    sha.TransformFinalBlock(b, 0, 0);
                    return sha.Hash;
                }
            }
            finally { VirtualFree(mem, UIntPtr.Zero, 0x8000); CloseHandle(h); }
        }

        public static void Replace(string from, string to)
        {
            if (File.Exists(to)) File.SetAttributes(to, FileAttributes.Normal);
            if (!MoveFileEx(from, to, 1 | 8)) throw new CardException("Cannot put " + Path.GetFileName(to) + " in place. Is it open in another program?");
        }

        public static bool Eject(string root)
        {
            IntPtr h = CreateFile(@"\\.\" + root.Substring(0, 2), 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
            if (h == Bad) return false;
            try {
                uint got; bool locked = false;
                for (int i = 0; i < 10 && !locked; i++) {
                    locked = DeviceIoControl(h, 0x90018, IntPtr.Zero, 0, IntPtr.Zero, 0, out got, IntPtr.Zero);
                    if (!locked) System.Threading.Thread.Sleep(300);
                }
                return locked && DeviceIoControl(h, 0x90020, IntPtr.Zero, 0, IntPtr.Zero, 0, out got, IntPtr.Zero)
                    && DeviceIoControl(h, 0x2D4808, IntPtr.Zero, 0, IntPtr.Zero, 0, out got, IntPtr.Zero);
            }
            finally { CloseHandle(h); }
        }
    }

    /* A release: a zip with kcore-release.txt, notes.txt and card/... */
    public class Release
    {
        public string Version = "", Core = "", Notes = "";
        public readonly Dictionary<string, byte[]> Files = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);

        public static Release Load(Stream s)
        {
            Release r = new Release();
            Dictionary<string, string> sums = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            try {
                using (ZipArchive z = new ZipArchive(s, ZipArchiveMode.Read)) {
                    ZipArchiveEntry m = z.GetEntry("kcore-release.txt");
                    if (m == null) throw new CardException("This is not a K-Core Fusion 64 release file.");
                    foreach (string l in Encoding.UTF8.GetString(Bytes(m)).Split('\n')) {
                        string t = l.Trim(); int e = t.IndexOf('=');
                        if (e < 0) continue;
                        string k = t.Substring(0, e), v = t.Substring(e + 1);
                        if (k == "version") r.Version = v;
                        else if (k == "core") r.Core = v;
                        else if (k == "sha256" && v.Length > 65) sums[v.Substring(65)] = v.Substring(0, 64);
                    }
                    ZipArchiveEntry n = z.GetEntry("notes.txt");
                    if (n != null) r.Notes = Encoding.UTF8.GetString(Bytes(n));
                    foreach (ZipArchiveEntry f in z.Entries) {
                        if (!f.FullName.StartsWith("card/") || f.FullName.EndsWith("/")) continue;
                        string rel = Card.SafeName(f.FullName.Substring(5));
                        byte[] d = Bytes(f); string want;
                        if (!sums.TryGetValue(rel, out want) || !want.Equals(Card.Hex(Card.Sha(d)), StringComparison.OrdinalIgnoreCase))
                            throw new CardException("The release file is damaged: " + rel + " is not right. Download it again.");
                        r.Files[rel] = d;
                    }
                }
            }
            catch (InvalidDataException) { throw new CardException("This is not a K-Core Fusion 64 release file, or it is damaged."); }
            if (!Regex.IsMatch(r.Version, @"^\d+\.\d+[0-9A-Za-z.\-]*$") || !Regex.IsMatch(r.Core, @"^[0-9A-Za-z.\-]+\.img$")
                || !r.Files.ContainsKey(r.Core) || !r.Files.ContainsKey("config.txt") || sums.Count != r.Files.Count)
                throw new CardException("The release file is not complete. Download it again.");
            return r;
        }

        static byte[] Bytes(ZipArchiveEntry e)
        {
            if (e.Length > 64 << 20) throw new CardException("The release file holds something far too big.");
            using (Stream s = e.Open()) using (MemoryStream m = new MemoryStream()) { s.CopyTo(m); return m.ToArray(); }
        }
    }

    public class RomSlot
    {
        public string File, Title, Use; public int Size; public string[] Also; public bool Extra;
        public RomSlot(string file, int size, string title, string use, bool extra, params string[] also)
        { File = file; Size = size; Title = title; Use = use; Extra = extra; Also = also; }

        public static readonly RomSlot[] All = {
            new RomSlot("1541.rom", 16384, "1541 drive", "Internal drive for D64 and G64 disks. Nearly everyone wants this one.", false, "1541.bin", "dos1541.rom", "dos1541-325302-01+901229-05.bin", "1541-II.251968-03.bin"),
            new RomSlot("1581.rom", 32768, "1581 drive", "D81 disks.", false, "1581.bin", "dos1581.rom", "dos1581-318045-02.bin"),
            new RomSlot("1581-fat12.rom", 32768, "1581 with FAT12", "720 KB PC disks.", true, "JiffyDOS_1581-FAT12.bin", "1581-318045-02-16K-CBM-FAT12.bin", "1581-318045-02-8K-CBM-FAT12.bin"),
            new RomSlot("1581-hd.rom", 32768, "1581 HD", "High-density disks.", true, "1581-HD-REV02-27C256-32K.bin"),
            new RomSlot("dd2_kernal.rom", 8192, "DolphinDOS 2 KERNAL", "Fast parallel loading; needs both DolphinDOS files.", true),
            new RomSlot("dd2_1541.rom", 32768, "DolphinDOS 2 drive", "Fast parallel loading; needs both DolphinDOS files.", true),
            new RomSlot("JiffyDOS_C64.bin", 8192, "JiffyDOS KERNAL", "Choose it in the K-Core menu: F2, ROMs.", true, "JiffyDOS_Kernal.bin"),
            new RomSlot("JiffyDOS_1541-II.bin", 16384, "JiffyDOS 1541", "Choose it in the K-Core menu: F2, ROMs.", true, "JiffyDOS_C1541.bin"),
            new RomSlot("JiffyDOS_1581.bin", 32768, "JiffyDOS 1581", "Used for D81 disks if there is no 1581 ROM.", true),
            new RomSlot("kernal.rom", 8192, "C64 KERNAL", "Only if the C64's own chip is bad or missing.", true, "kernal.bin", "kernal.901227-03.bin", "901227-03.bin", "kernal"),
            new RomSlot("basic.rom", 8192, "C64 BASIC", "Only if the C64's own chip is bad or missing.", true, "basic.bin", "basic.901226-01.bin", "901226-01.bin", "basic"),
            new RomSlot("chargen.rom", 4096, "C64 characters", "Only if the C64's own chip is bad or missing.", true, "chargen.bin", "characters.901225-01.bin", "901225-01.bin", "chargen"),
        };

        /* Null if the file fits, else what is wrong with it. */
        public string Check(string path)
        {
            long n = new FileInfo(path).Length;
            if (n != Size) return string.Format("{0} has {1:N0} bytes, but the {2} ROM has {3:N0}.", Path.GetFileName(path), n, Title, Size);
            byte[] d = System.IO.File.ReadAllBytes(path);
            if (d.All(b => b == d[0])) return Path.GetFileName(path) + " is empty: every byte is the same.";
            return null;
        }

        /* A VICE folder holds the standard drive ROMs in DRIVES. New VICE
           versions have part numbers in the names, old ones none. */
        static readonly string[][] ViceNames = {
            new[] { "dos1541-325302-01+901229-05.bin", "dos1541ii-251968-03.bin", "dos1541", "dos1541II", "d1541II" },
            new[] { "dos1581-318045-02.bin", "dos1581", "dos1581.bin" } };

        public static Dictionary<RomSlot, string> FromVice(string folder)
        {
            Dictionary<RomSlot, string> r = new Dictionary<RomSlot, string>();
            foreach (string sub in new[] { "DRIVES", @"data\DRIVES", @"lib\vice\DRIVES", @"share\vice\DRIVES", "" }) {
                string d = Path.Combine(folder, sub);
                if (!Directory.Exists(d)) continue;
                for (int i = 0; i < 2; i++) foreach (string n in ViceNames[i]) {
                    string f = Path.Combine(d, n);
                    try { if (!r.ContainsKey(All[i]) && System.IO.File.Exists(f) && All[i].Check(f) == null) r[All[i]] = f; } catch (Exception) { }
                }
            }
            return r;
        }

        /* Where people have VICE on Windows: mostly a folder unzipped somewhere. */
        public static List<string> FindVice(IEnumerable<string> places)
        {
            List<string> found = new List<string>();
            foreach (string p in places.Where(x => !string.IsNullOrEmpty(x)).Distinct(StringComparer.OrdinalIgnoreCase)) {
                string[] dirs; try { dirs = Directory.GetDirectories(p); } catch (Exception) { continue; }
                foreach (string d in dirs.Where(x => Path.GetFileName(x).IndexOf("vice", StringComparison.OrdinalIgnoreCase) >= 0)) {
                    if (FromVice(d).Count > 0) { found.Add(d); continue; }
                    try { found.AddRange(Directory.GetDirectories(d).Where(x => FromVice(x).Count > 0)); } catch (Exception) { }
                }
            }
            return found;
        }

        public static List<string> VicePlaces()
        {
            Func<Environment.SpecialFolder, string> f = Environment.GetFolderPath;
            string home = f(Environment.SpecialFolder.UserProfile);
            return new List<string> {
                f(Environment.SpecialFolder.ProgramFiles), f(Environment.SpecialFolder.ProgramFilesX86),
                Path.Combine(f(Environment.SpecialFolder.LocalApplicationData), "Programs"), Path.Combine(home, "Downloads"),
                f(Environment.SpecialFolder.DesktopDirectory), f(Environment.SpecialFolder.MyDocuments), home,
                Path.Combine(home, @"scoop\apps"), Path.Combine(f(Environment.SpecialFolder.CommonApplicationData), @"chocolatey\lib"),
                Path.GetPathRoot(f(Environment.SpecialFolder.System)) };
        }

        /* ROM files in a folder and the folders in it, by name and size. */
        public static Dictionary<RomSlot, string> Find(string folder)
        {
            Dictionary<RomSlot, string> r = new Dictionary<RomSlot, string>();
            List<string> dirs = new List<string>(); dirs.Add(folder);
            for (int level = 0, from = 0; level < 3; level++) {
                int to = dirs.Count;
                for (; from < to && dirs.Count < 500; from++) try { dirs.AddRange(Directory.GetDirectories(dirs[from])); } catch (Exception) { }
            }
            foreach (string d in dirs) {
                string[] files; try { files = Directory.GetFiles(d); } catch (Exception) { continue; }
                foreach (RomSlot s in All) {
                    if (r.ContainsKey(s)) continue;
                    foreach (string n in new[] { s.File }.Concat(s.Also)) {
                        string f = files.FirstOrDefault(x => Path.GetFileName(x).Equals(n, StringComparison.OrdinalIgnoreCase));
                        try { if (f != null && s.Check(f) == null) { r[s] = f; break; } } catch (Exception) { }
                    }
                }
            }
            return r;
        }
    }

    public class CoreFile { public string Name, Version; public DateTime Date; public bool Active, HasSettings; }

    public enum CardState { Empty, KCore, Other }
    public enum RestoreMode { Settings, Core, Everything }

    public class Card
    {
        public const string Settings = "rad-kawari.cfg", Tv = "kcore-tv.txt", Config = "config.txt", Key = "network-key.txt", Own = "kcore";
        static readonly string[] Boot = { "bootcode.bin", "start.elf", "fixup.dat", "start_cd.elf", "fixup_cd.dat", "rad-prefetch.bin" };
        static readonly string[] SettingFiles = { Settings, Tv, Key };
        static readonly Encoding Latin = Encoding.GetEncoding(28591);
        public static readonly string[] TvNames = { "Keep as it is", "HDMI, 50 Hz (PAL C64)", "HDMI, 60 Hz (NTSC C64)", "Composite, PAL", "Composite, NTSC" };
        static readonly string[] TvText = { "",
            "hdmi_ignore_hotplug=0\nhdmi_force_hotplug=1\nhdmi_group=1\nhdmi_mode=31\n",
            "hdmi_ignore_hotplug=0\nhdmi_force_hotplug=1\nhdmi_group=1\nhdmi_mode=16\n",
            "hdmi_force_hotplug=0\nhdmi_ignore_hotplug=1\nenable_tvout=1\nsdtv_mode=18\nsdtv_aspect=1\ndisable_overscan=1\n",
            "hdmi_force_hotplug=0\nhdmi_ignore_hotplug=1\nenable_tvout=1\nsdtv_mode=16\nsdtv_aspect=1\ndisable_overscan=1\n" };

        public readonly string Root;
        public CardState State; public string Version = "", ActiveCore = "";
        public readonly List<CoreFile> Cores = new List<CoreFile>();
        public readonly List<string> Strangers = new List<string>();
        public static Action<string> BeforeStep = delegate { };     /* the tests stop the work here */

        public Card(string root) { Root = root.EndsWith("\\") ? root : root + "\\"; Look(); }
        public string At(string rel) { return Path.Combine(Root, rel.Replace('/', '\\')); }

        public static byte[] Sha(byte[] d) { using (SHA256 s = SHA256.Create()) return s.ComputeHash(d); }
        public static string Hex(byte[] d) { return BitConverter.ToString(d).Replace("-", "").ToLowerInvariant(); }

        /* A name from a zip must stay inside the card. */
        public static string SafeName(string n)
        {
            string t = n.Replace('\\', '/');
            if (t.Length == 0 || t.StartsWith("/") || t.IndexOfAny(new[] { ':', '*', '?', '"', '<', '>', '|', '\0' }) >= 0
                || t.Split('/').Any(p => p.Length == 0 || p.Trim('.', ' ').Length == 0))
                throw new CardException("The file holds a name that is not allowed: " + n);
            return t;
        }

        public static string CoreVersion(string path)
        {
            try {
                if (new FileInfo(path).Length > 32 << 20) return null;
                string t = Latin.GetString(File.ReadAllBytes(path));
                Match m = Regex.Match(t, @"K-Core Fusion 64 (\d+\.\d+[0-9A-Za-z.]*)[ \0]");
                if (m.Success) return m.Groups[1].Value;
                if (!t.Contains("RAD Kawari") && !t.Contains("K-Core Fusion")) return null;
                m = Regex.Match(Path.GetFileName(path), @"(\d+\.\d+)");
                return m.Success ? m.Groups[1].Value : "unknown";
            }
            catch (IOException) { return null; }
        }

        static readonly Regex KernelLine = new Regex(@"^[ \t]*kernel[ \t]*=[ \t]*([^\r\n]*?)[ \t]*(?=\r?$)", RegexOptions.Multiline);

        public void Look()
        {
            State = CardState.Empty; Version = ActiveCore = ""; Cores.Clear(); Strangers.Clear();
            string cfg = File.Exists(At(Config)) ? File.ReadAllText(At(Config), Latin) : "";
            MatchCollection k = KernelLine.Matches(cfg);
            if (k.Count > 0) ActiveCore = k[k.Count - 1].Groups[1].Value;
            foreach (string f in Directory.GetFiles(Root, "*.img")) {
                string v = CoreVersion(f), n = Path.GetFileName(f);
                if (v == null) continue;
                CoreFile c = new CoreFile();
                c.Name = n; c.Version = v; c.Date = File.GetLastWriteTime(f);
                c.Active = n.Equals(ActiveCore, StringComparison.OrdinalIgnoreCase);
                c.HasSettings = File.Exists(At(SavedSettings(n)));
                if (c.Active) { State = CardState.KCore; Version = v; }
                Cores.Add(c);
            }
            Cores.Sort((a, b) => a.Active != b.Active ? (a.Active ? -1 : 1) : b.Date.CompareTo(a.Date));
            foreach (string f in Directory.GetFileSystemEntries(Root)) {
                string n = Path.GetFileName(f);
                if (n.Equals("System Volume Information", StringComparison.OrdinalIgnoreCase) || n.StartsWith("$") || n.StartsWith("~kcore")) continue;
                Strangers.Add(n);
            }
            if (State != CardState.KCore && Strangers.Count > 0) State = CardState.Other;
        }

        public string RomOnCard(RomSlot s)
        {
            foreach (string dir in new[] { "roms/", "flash/" })
                foreach (string n in new[] { s.File }.Concat(s.Also)) {
                    FileInfo f = new FileInfo(At(dir + n));
                    if (f.Exists && f.Length == s.Size) return dir + n;
                }
            return null;
        }

        static string SavedSettings(string core) { return Own + "/" + core + ".settings"; }

        /* ---- writing ---- */
        class Job { public string Rel, Temp; public byte[] Sum; }
        readonly List<Job> staged = new List<Job>();

        void Stage(string rel, byte[] data) { using (MemoryStream m = new MemoryStream(data)) Stage(rel, m); }
        void Stage(string rel, Stream from)
        {
            BeforeStep("write " + rel);
            Job j = new Job(); j.Rel = rel; j.Temp = At("~kcore" + staged.Count + ".tmp");
            staged.Add(j);
            using (SHA256 sha = SHA256.Create()) {
                using (FileStream f = new FileStream(j.Temp, FileMode.Create, FileAccess.Write, FileShare.None, 1 << 16, FileOptions.WriteThrough)) {
                    byte[] b = new byte[1 << 18]; int n;
                    while ((n = from.Read(b, 0, b.Length)) > 0) { f.Write(b, 0, n); sha.TransformBlock(b, 0, n, null, 0); }
                    f.Flush(true);
                }
                sha.TransformFinalBlock(new byte[0], 0, 0); j.Sum = sha.Hash;
            }
            if (!Disk.Hash(j.Temp).SequenceEqual(j.Sum))
                throw new CardException(rel + " reads back differently from what was written. The card or the card reader may be faulty.");
        }

        /* Everything is on the card and right: put it in place, config.txt last. */
        void Commit()
        {
            foreach (Job j in staged.OrderBy(x => x.Rel.Equals(Config, StringComparison.OrdinalIgnoreCase) ? 1 : 0)) {
                BeforeStep("place " + j.Rel);
                string to = At(j.Rel);
                Directory.CreateDirectory(Path.GetDirectoryName(to));
                Disk.Replace(j.Temp, to);
            }
            staged.Clear();
        }

        void Guard(Action work)
        {
            staged.Clear();
            try {
                foreach (string f in Directory.GetFiles(Root, "~kcore*.tmp")) File.Delete(f);
                work();
            }
            catch (UnauthorizedAccessException) { throw new CardException("Windows does not allow writing to the card. Is its lock switch on?"); }
            catch (IOException e) { throw new CardException("The card could not be written or read: " + e.Message); }
            finally {
                foreach (Job j in staged) try { File.Delete(j.Temp); } catch (Exception) { }
                staged.Clear();
                try { Look(); } catch (Exception) { }
            }
        }

        bool Same(string rel, byte[] d)
        {
            FileInfo f = new FileInfo(At(rel));
            return f.Exists && f.Length == d.Length && Sha(File.ReadAllBytes(f.FullName)).SequenceEqual(Sha(d));
        }

        public static string WithKernel(string cfg, string core)
        {
            MatchCollection m = KernelLine.Matches(cfg);
            if (m.Count > 0) { Group g = m[m.Count - 1].Groups[1]; return cfg.Substring(0, g.Index) + core + cfg.Substring(g.Index + g.Length); }
            return "kernel=" + core + (cfg.Contains("\r\n") ? "\r\n" : "\n") + cfg;
        }

        static string WithInclude(string cfg)
        {
            if (cfg.Contains("include " + Tv)) return cfg;
            string nl = cfg.Contains("\r\n") ? "\r\n" : "\n";
            return cfg + nl + "[all]" + nl + "include " + Tv + nl;
        }

        static string WithSetting(string cfg, string name, string value)
        {
            Regex r = new Regex("^" + Regex.Escape(name) + "=[^\r\n]*", RegexOptions.Multiline);
            if (r.IsMatch(cfg)) return r.Replace(cfg, name + "=" + value);
            if (cfg.Length == 0) cfg = "# K-Core Fusion 64 settings\n";
            return cfg + (cfg.EndsWith("\n") ? "" : "\n") + name + "=" + value + "\n";
        }

        /* Settings that belong to the core in use, for a later way back. */
        void KeepSettings()
        {
            if (State == CardState.KCore && File.Exists(At(Settings))) Stage(SavedSettings(ActiveCore), File.ReadAllBytes(At(Settings)));
        }

        public long Needed(Release r, Dictionary<RomSlot, string> roms)
        { return r.Files.Values.Sum(f => (long)f.Length) + roms.Keys.Sum(s => (long)s.Size) + (4 << 20); }

        /* tv: 0 = keep, else as TvNames. Returns the backup's path, or null. */
        public string Install(Release r, int tv, Dictionary<RomSlot, string> roms, int keep, string backupDir, Report say)
        {
            string saved = null;
            Guard(delegate {
                foreach (KeyValuePair<RomSlot, string> p in roms) { string e = p.Key.Check(p.Value); if (e != null) throw new CardException(e); }
                bool update = State == CardState.KCore;
                if (State != CardState.Empty) { say(2, "Backing up the card's settings and core"); saved = Backup(backupDir, false, delegate { }); }
                if (update) KeepSettings();
                int n = 0, all = r.Files.Count + roms.Count + 3;
                foreach (KeyValuePair<string, byte[]> f in r.Files) {
                    say(10 + 75 * n++ / all, "Writing " + f.Key);
                    if (f.Key.Equals(Config, StringComparison.OrdinalIgnoreCase) || Same(f.Key, f.Value)) continue;
                    if (f.Key.Equals(r.Core, StringComparison.OrdinalIgnoreCase) && f.Key.Equals(ActiveCore, StringComparison.OrdinalIgnoreCase))
                        say(10 + 75 * n / all, "Replacing the same version");
                    Stage(f.Key, f.Value);
                }
                foreach (KeyValuePair<RomSlot, string> p in roms) {
                    say(10 + 75 * n++ / all, "Writing the " + p.Key.Title + " ROM");
                    Stage("roms/" + p.Key.File, File.ReadAllBytes(p.Value));
                }
                if (tv == 0 && !File.Exists(At(Tv))) tv = 1;
                if (tv > 0) {
                    Stage(Tv, Latin.GetBytes("# K-Core Fusion 64: TV Output, set by the installer. Without a picture: empty this file.\n" + TvText[tv]));
                    string s = File.Exists(At(Settings)) ? File.ReadAllText(At(Settings), Latin) : "";
                    Stage(Settings, Latin.GetBytes(WithSetting(s, "tv_out", tv.ToString())));
                }
                /* On an update the user's own config.txt stays, except for the core's name. */
                string had = File.Exists(At(Config)) ? File.ReadAllText(At(Config), Latin) : null;
                string cfg = update ? had : Latin.GetString(r.Files[Config]);
                if (!update && had != null) Stage("config-before-kcore.txt", Latin.GetBytes(had));
                Stage(Config, Latin.GetBytes(WithInclude(WithKernel(cfg, r.Core))));
                say(88, "Switching to version " + r.Version);
                foreach (string d in new[] { "roms", "flash", "saves" }) Directory.CreateDirectory(At(d));
                Commit();
                Look();
                /* Only cores this program put there, oldest first, never the active one. */
                List<CoreFile> old = Cores.Where(c => !c.Active && Regex.IsMatch(c.Name, @"^kcore-\d.*\.img$", RegexOptions.IgnoreCase)).ToList();
                foreach (CoreFile c in old.Skip(Math.Max(0, keep - 1))) {
                    say(95, "Removing old version " + c.Version);
                    File.Delete(At(c.Name));
                    if (File.Exists(At(SavedSettings(c.Name)))) File.Delete(At(SavedSettings(c.Name)));
                }
                say(100, "Version " + r.Version + " is on the card");
            });
            return saved;
        }

        public void UseCore(CoreFile c, bool settings, Report say)
        {
            Guard(delegate {
                if (CoreVersion(At(c.Name)) == null) throw new CardException(c.Name + " is damaged or missing.");
                say(20, "Checking " + c.Name);
                KeepSettings();
                if (settings && File.Exists(At(SavedSettings(c.Name)))) Stage(Settings, File.ReadAllBytes(At(SavedSettings(c.Name))));
                Stage(Config, Latin.GetBytes(WithKernel(File.ReadAllText(At(Config), Latin), c.Name)));
                Commit();
                say(100, "Version " + c.Version + " starts next time");
            });
        }

        /* ---- backups on the PC ---- */
        IEnumerable<string> AllFiles(string rel)
        {
            foreach (string f in Directory.GetFiles(At(rel))) {
                string n = Path.GetFileName(f);
                if (!n.StartsWith("~kcore")) yield return rel + n;
            }
            foreach (string d in Directory.GetDirectories(At(rel))) {
                string n = Path.GetFileName(d);
                if (rel == "" && (n.Equals("System Volume Information", StringComparison.OrdinalIgnoreCase) || n.StartsWith("$"))) continue;
                foreach (string f in AllFiles(rel + n + "/")) yield return f;
            }
        }

        public string Backup(string dir, bool full, Report say, Func<bool> stop = null)
        {
            Directory.CreateDirectory(dir);
            List<string> files = full ? AllFiles("").ToList()
                : Boot.Concat(SettingFiles).Concat(new[] { Config, ActiveCore }).Where(f => f != "" && File.Exists(At(f)))
                    .Concat(new[] { "roms/", "flash/", Own + "/" }.Where(d => Directory.Exists(At(d))).SelectMany(d => AllFiles(d)))
                    .Distinct(StringComparer.OrdinalIgnoreCase).ToList();
            if (files.Count == 0 && !full)
                files = Directory.GetFiles(Root).Select(f => Path.GetFileName(f)).Where(f => new FileInfo(At(f)).Length < 32 << 20).ToList();
            long total = files.Sum(f => new FileInfo(At(f)).Length), done = 0;
            DriveInfo pc = new DriveInfo(Path.GetPathRoot(Path.GetFullPath(dir)));
            if (pc.AvailableFreeSpace < total + (50 << 20)) throw new CardException("There is not enough room on the PC for the backup.");
            string name = string.Format("K-Core backup {0:yyyy-MM-dd HH-mm-ss} {1}{2}", DateTime.Now, Version == "" ? "" : Version + " ", full ? "full" : "quick");
            string path = Path.Combine(dir, name + ".zip"), part = path + ".part";
            for (int i = 2; File.Exists(path); i++) path = Path.Combine(dir, name + " " + i + ".zip");
            try {
                using (FileStream o = new FileStream(part, FileMode.Create)) using (ZipArchive z = new ZipArchive(o, ZipArchiveMode.Create)) {
                    using (StreamWriter w = new StreamWriter(z.CreateEntry("kcore-backup.txt").Open()))
                        w.Write("K-Core Fusion 64 card backup\r\nkind={0}\r\nversion={1}\r\nfiles={2}\r\n\r\nPrivate: holds your network key and your ROM files. Do not share it.\r\n", full ? "full" : "quick", Version, files.Count);
                    byte[] b = new byte[1 << 18];
                    foreach (string f in files) {
                        ZipArchiveEntry e = z.CreateEntry("card/" + f, CompressionLevel.Fastest);
                        DateTime t = File.GetLastWriteTime(At(f));
                        if (t.Year >= 1980 && t.Year < 2107) e.LastWriteTime = t;
                        using (Stream i = File.OpenRead(At(f))) using (Stream s = e.Open()) {
                            int n;
                            while ((n = i.Read(b, 0, b.Length)) > 0) {
                                if (stop != null && stop()) throw new OperationCanceledException();
                                s.Write(b, 0, n); done += n;
                                say((int)(done * 95 / Math.Max(1, total)), "Backing up " + f);
                            }
                        }
                    }
                }
                say(96, "Checking the backup");
                byte[] junk = new byte[1 << 18]; int count = 0;
                using (ZipArchive z = ZipFile.OpenRead(part)) foreach (ZipArchiveEntry e in z.Entries) {
                    if (stop != null && stop()) throw new OperationCanceledException();
                    long n = 0; int g;
                    using (Stream s = e.Open()) while ((g = s.Read(junk, 0, junk.Length)) > 0) n += g;
                    if (n != e.Length) throw new CardException("The backup is damaged. Try again.");
                    count++;
                }
                if (count != files.Count + 1) throw new CardException("The backup is not complete. Try again.");
                File.Move(part, path);
            }
            finally { try { if (File.Exists(part)) File.Delete(part); } catch (IOException) { } }
            say(100, "Backup saved");
            return path;
        }

        static bool Wanted(string rel, RestoreMode mode, string core)
        {
            if (mode == RestoreMode.Everything) return true;
            if (SettingFiles.Contains(rel, StringComparer.OrdinalIgnoreCase)) return true;
            return mode == RestoreMode.Core && (Boot.Contains(rel, StringComparer.OrdinalIgnoreCase)
                || rel.Equals(Config, StringComparison.OrdinalIgnoreCase) || rel.Equals(core, StringComparison.OrdinalIgnoreCase));
        }

        static List<KeyValuePair<string, ZipArchiveEntry>> Contents(ZipArchive z, RestoreMode mode)
        {
            if (z.GetEntry("kcore-backup.txt") == null) throw new CardException("This is not a K-Core backup.");
            string core = "";
            ZipArchiveEntry c = z.GetEntry("card/" + Config);
            if (c != null) using (StreamReader r = new StreamReader(c.Open(), Latin)) {
                MatchCollection k = KernelLine.Matches(r.ReadToEnd());
                if (k.Count > 0) core = k[k.Count - 1].Groups[1].Value;
            }
            return z.Entries.Where(e => e.FullName.StartsWith("card/") && !e.FullName.EndsWith("/"))
                .Select(e => new KeyValuePair<string, ZipArchiveEntry>(SafeName(e.FullName.Substring(5)), e))
                .Where(p => Wanted(p.Key, mode, core)).ToList();
        }

        /* What a restore would write: names, and which of them exist already. */
        public void Preview(string zip, RestoreMode mode, out List<string> write, out List<string> over)
        {
            try { using (ZipArchive z = ZipFile.OpenRead(zip)) write = Contents(z, mode).Select(p => p.Key).ToList(); }
            catch (InvalidDataException) { throw new CardException("This backup file is damaged."); }
            over = write.Where(f => File.Exists(At(f))).ToList();
        }

        public void Restore(string zip, RestoreMode mode, Report say)
        {
            Guard(delegate {
                try {
                    using (ZipArchive z = ZipFile.OpenRead(zip)) {
                        List<KeyValuePair<string, ZipArchiveEntry>> list = Contents(z, mode);
                        if (list.Count == 0) throw new CardException("The backup holds none of these files.");
                        long total = list.Sum(p => p.Value.Length), done = 0;
                        long free = new DriveInfo(Path.GetPathRoot(Root)).AvailableFreeSpace;
                        /* Big restores go file by file, so that they need no second copy's room. */
                        bool big = total > 64 << 20;
                        long room = big ? list.Sum(p => File.Exists(At(p.Key)) ? 0 : p.Value.Length) + list.Max(p => p.Value.Length) : total;
                        if (room + (1 << 20) > free) throw new CardException("There is not enough room on the card.");
                        foreach (KeyValuePair<string, ZipArchiveEntry> p in list.OrderBy(x => x.Key.Equals(Config, StringComparison.OrdinalIgnoreCase) ? 1 : 0)) {
                            say((int)(done * 95 / Math.Max(1, total)), "Restoring " + p.Key);
                            using (Stream s = p.Value.Open()) Stage(p.Key, s);
                            if (big) Commit();
                            done += p.Value.Length;
                        }
                        Commit();
                    }
                }
                catch (InvalidDataException) { throw new CardException("This backup file is damaged."); }
                say(100, "Restored");
            });
        }
    }
}
