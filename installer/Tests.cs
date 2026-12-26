/* Tests of Card.cs on plain folders: tests.exe RELEASE.zip WORK_FOLDER */
using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using KCore;

static class Tests
{
    static int good, bad; static string work; static int dirs;
    static readonly Report Quiet = delegate { };
    static readonly Encoding L = Encoding.GetEncoding(28591);
    static void Is(bool ok, string what) { if (ok) good++; else { bad++; Console.WriteLine("FAIL " + what); } }
    static void Fails(string part, string what, Action a)
    {
        try { a(); Is(false, what + ": no error"); }
        catch (CardException e) { Is(e.Message.IndexOf(part, StringComparison.OrdinalIgnoreCase) >= 0, what + ": " + e.Message); }
        catch (Exception e) { Is(false, what + ": " + e.GetType().Name + " " + e.Message); }
    }
    static string Dir() { string d = Path.Combine(work, "t" + dirs++); Directory.CreateDirectory(d); return d; }
    static void Put(string f, byte[] d) { Directory.CreateDirectory(Path.GetDirectoryName(f)); File.WriteAllBytes(f, d); }
    static byte[] Rom(int n) { byte[] b = new byte[n]; new Random(n).NextBytes(b); return b; }
    static readonly Dictionary<RomSlot, string> NoRoms = new Dictionary<RomSlot, string>();
    static bool SameTree(string a, string b, params string[] except)
    {
        Func<string, Dictionary<string, string>> all = d => Directory.GetFiles(d, "*", SearchOption.AllDirectories)
            .Select(f => f.Substring(d.Length + 1)).Where(f => !except.Contains(f)).ToDictionary(f => f, f => Card.Hex(Card.Sha(File.ReadAllBytes(Path.Combine(d, f)))));
        Dictionary<string, string> x = all(a), y = all(b);
        return x.Count == y.Count && x.All(p => y.ContainsKey(p.Key) && y[p.Key] == p.Value);
    }
    static void Copy(string a, string b) { foreach (string f in Directory.GetFiles(a, "*", SearchOption.AllDirectories)) Put(Path.Combine(b, f.Substring(a.Length + 1)), File.ReadAllBytes(f)); }

    /* The release again as another version. */
    static Release As(Release r, string v)
    {
        Release n = new Release(); n.Version = v; n.Core = "kcore-" + v + ".img";
        foreach (KeyValuePair<string, byte[]> f in r.Files)
            if (f.Key != r.Core) n.Files[f.Key] = f.Value;
            else n.Files[n.Core] = L.GetBytes(L.GetString(f.Value).Replace("K-Core Fusion 64 " + r.Version + " ", "K-Core Fusion 64 " + v + " "));
        return n;
    }

    static int Main(string[] a)
    {
        work = Path.Combine(a[1], "run-" + DateTime.Now.ToString("HHmmssfff")); Directory.CreateDirectory(work);
        string back = Path.Combine(work, "backups");
        Release r; using (Stream s = File.OpenRead(a[0])) r = Release.Load(s);
        Release r2 = As(r, "3.90"), r3 = As(r, "3.91"), r4 = As(r, "3.92");
        byte[] userCfg = L.GetBytes("# K-Core Fusion 64 settings\nscheme=1\nturbo=48\ntv_out=2\n");

        /* damaged and foreign release files */
        byte[] z = File.ReadAllBytes(a[0]);
        Fails("not a K-Core", "junk release", () => Release.Load(new MemoryStream(Rom(5000))));
        using (MemoryStream m = new MemoryStream()) {
            using (ZipArchive o = new ZipArchive(m, ZipArchiveMode.Create, true)) using (ZipArchive i = new ZipArchive(new MemoryStream(z)))
                foreach (ZipArchiveEntry e in i.Entries) using (Stream f = e.Open()) using (MemoryStream b = new MemoryStream()) {
                    f.CopyTo(b); byte[] d = b.ToArray(); if (e.FullName == "card/start.elf") d[1000] ^= 1;
                    using (Stream w = o.CreateEntry(e.FullName).Open()) w.Write(d, 0, d.Length);
                }
            m.Position = 0; Fails("damaged", "one wrong bit in a release", () => Release.Load(m));
        }
        foreach (string n in new[] { "../x", "a/../../x", "/x", "C:/x", "a//b", "..\\x", "a/. /b", "" }) { string q = n; Fails("not allowed", "name " + n, () => Card.SafeName(q)); }
        Is(Card.SafeName("a\\b.c") == "a/b.c", "good name");

        /* empty card */
        string c1 = Dir(); Card c = new Card(c1);
        Is(c.State == CardState.Empty, "empty state");
        Is(c.Install(r, 2, NoRoms, 3, back, Quiet) == null, "no backup of an empty card");
        Is(c.State == CardState.KCore && c.Version == r.Version && c.ActiveCore == r.Core, "installed: " + c.State + " " + c.Version);
        string cfg = File.ReadAllText(Path.Combine(c1, "config.txt"));
        Is(cfg.Contains("kernel=" + r.Core) && cfg.Contains("include kcore-tv.txt"), "config.txt");
        Is(File.ReadAllText(Path.Combine(c1, "kcore-tv.txt")).Contains("hdmi_mode=16"), "60 Hz");
        Is(File.ReadAllText(Path.Combine(c1, "rad-kawari.cfg")).Contains("tv_out=2"), "tv_out");
        Is(Directory.GetFiles(c1, "~*").Length == 0, "no leftovers");
        Is(r.Files.Where(f => f.Key != "config.txt").All(f => File.ReadAllBytes(Path.Combine(c1, f.Key)).SequenceEqual(f.Value)), "files as in the release");

        /* update keeps what is the user's */
        Put(Path.Combine(c1, "rad-kawari.cfg"), userCfg); Put(Path.Combine(c1, "games", "a.d64"), Rom(174848)); Put(Path.Combine(c1, "network-key.txt"), Rom(32));
        File.AppendAllText(Path.Combine(c1, "config.txt"), "\r\n# my own line\r\n");
        string was = Dir(); Copy(c1, was);
        string b1 = new Card(c1).Install(r2, 0, NoRoms, 3, back, Quiet);
        c = new Card(c1);
        Is(b1 != null && File.Exists(b1), "backup before the update");
        Is(c.Version == "3.90" && c.Cores.Count == 2, "updated");
        Is(File.ReadAllText(Path.Combine(c1, "config.txt")).Contains("# my own line"), "own config line kept");
        Is(SameTree(was, c1, "config.txt", "kcore-3.90.img", "kcore\\" + r.Core + ".settings"), "nothing else changed by an update");

        /* back to the old one, with its settings */
        Put(Path.Combine(c1, "rad-kawari.cfg"), L.GetBytes("turbo=64\n"));
        c.UseCore(c.Cores.First(x => x.Version == r.Version), true, Quiet);
        Is(new Card(c1).Version == r.Version && File.ReadAllBytes(Path.Combine(c1, "rad-kawari.cfg")).SequenceEqual(userCfg), "old version and settings");
        c.UseCore(c.Cores.First(x => x.Version == "3.90"), true, Quiet);
        Is(c.Version == "3.90" && File.ReadAllText(Path.Combine(c1, "rad-kawari.cfg")) == "turbo=64\n", "forward again");

        /* only the last ones stay, and only ours go */
        Put(Path.Combine(c1, "kernel8-machine-2.00.img"), r.Files[r.Core]);
        c.Install(r3, 0, NoRoms, 2, back, Quiet);
        Is(c.Cores.Count(x => x.Name.StartsWith("kcore-")) == 2 && File.Exists(Path.Combine(c1, "kcore-3.90.img")) && !File.Exists(Path.Combine(c1, r.Core)), "keeps two");
        Is(File.Exists(Path.Combine(c1, "kernel8-machine-2.00.img")), "a core with another name stays");

        /* stopped at every step: the card must start either version */
        string b0 = Dir(); Copy(c1, b0); int steps = 0;
        for (int stop = 1; ; stop++) {
            string t = Dir(); Copy(b0, t); int n = 0;
            Card.BeforeStep = delegate(string s) { if (++n == stop) throw new IOException("test: card pulled at " + s); };
            bool cut = false;
            try { new Card(t).Install(r4, 3, NoRoms, 3, back, Quiet); } catch (CardException) { cut = true; }
            Card.BeforeStep = delegate { };
            Card q = new Card(t);
            Is(q.State == CardState.KCore && (q.Version == "3.91" && cut || q.Version == "3.92"), "stopped at step " + stop + ": " + q.State + " " + q.Version);
            Is(Directory.GetFiles(t, "~*").Length == 0, "leftovers after step " + stop);
            bool more = cut; Directory.Delete(t, true);
            if (!more) break; steps++;
        }
        Is(steps >= 6, "steps tried: " + steps); Console.WriteLine("installation stopped at " + steps + " places");

        /* a card with other files */
        string c2 = Dir(); Put(Path.Combine(c2, "config.txt"), L.GetBytes("arm_freq=1400\nkernel=other.img\n")); Put(Path.Combine(c2, "photo.jpg"), Rom(999)); Put(Path.Combine(c2, "start.elf"), Rom(777));
        c = new Card(c2); Is(c.State == CardState.Other && c.Strangers.Count == 3, "other card");
        string b2 = c.Install(r, 1, NoRoms, 3, back, Quiet);
        Is(c.State == CardState.KCore && File.ReadAllBytes(Path.Combine(c2, "photo.jpg")).SequenceEqual(Rom(999)) && File.ReadAllText(Path.Combine(c2, "config-before-kcore.txt")).Contains("other.img")
            && !File.ReadAllText(Path.Combine(c2, "config.txt")).Contains("arm_freq=1400"), "other card installed");
        using (ZipArchive q = ZipFile.OpenRead(b2)) Is(q.GetEntry("card/start.elf").Length == 777 && q.GetEntry("card/config.txt") != null, "old start file is in the backup");

        /* full backup and restore */
        string full = new Card(c1).Backup(back, true, Quiet), c3 = Dir();
        new Card(c3).Restore(full, RestoreMode.Everything, Quiet);
        Is(SameTree(c1, c3), "full backup on a new card");
        Put(Path.Combine(c3, "rad-kawari.cfg"), L.GetBytes("broken")); Put(Path.Combine(c3, "games", "a.d64"), Rom(5)); Put(Path.Combine(c3, "new.txt"), Rom(6)); File.Delete(Path.Combine(c3, "start.elf"));
        List<string> pw, po; new Card(c3).Preview(full, RestoreMode.Settings, out pw, out po); Is(pw.Count == 3 && po.Count == 3, "preview: " + string.Join(",", pw));
        new Card(c3).Restore(full, RestoreMode.Settings, Quiet);
        Is(File.ReadAllText(Path.Combine(c3, "rad-kawari.cfg")) == "turbo=64\n" && !File.Exists(Path.Combine(c3, "start.elf")) && new FileInfo(Path.Combine(c3, "games", "a.d64")).Length == 5, "settings only");
        new Card(c3).Restore(full, RestoreMode.Core, Quiet);
        Is(File.Exists(Path.Combine(c3, "start.elf")) && new FileInfo(Path.Combine(c3, "games", "a.d64")).Length == 5, "settings and core");
        new Card(c3).Restore(full, RestoreMode.Everything, Quiet);
        Is(new FileInfo(Path.Combine(c3, "games", "a.d64")).Length == 174848 && File.Exists(Path.Combine(c3, "new.txt")), "everything; a new file stays");

        /* backups that must be refused, a stopped backup */
        string evil = Path.Combine(work, "evil.zip");
        using (ZipArchive q = ZipFile.Open(evil, ZipArchiveMode.Create)) {
            q.CreateEntry("kcore-backup.txt"); using (Stream s = q.CreateEntry("card/../../outside.txt").Open()) s.WriteByte(1); }
        Fails("not allowed", "a name outside the card", () => new Card(c3).Restore(evil, RestoreMode.Everything, Quiet));
        Is(!File.Exists(Path.Combine(work, "outside.txt")) && !File.Exists(Path.Combine(a[1], "outside.txt")), "nothing outside the card");
        Fails("not a K-Core backup", "a release as a backup", () => new Card(c3).Restore(a[0], RestoreMode.Everything, Quiet));
        int before = Directory.GetFiles(back).Length;
        try { new Card(c1).Backup(back, true, Quiet, () => true); Is(false, "stop"); } catch (OperationCanceledException) { }
        Is(Directory.GetFiles(back).Length == before, "a stopped backup leaves nothing");
        try { File.SetAttributes(Path.Combine(c1, "config.txt"), FileAttributes.ReadOnly); new Card(c1).Install(r4, 0, NoRoms, 3, back, Quiet); Is(new Card(c1).Version == "3.92", "write-protected config.txt"); } catch (Exception e) { Is(false, "write-protected config.txt: " + e.Message); }

        /* ROMs, also from VICE */
        string v = Dir(); RomSlot s41 = RomSlot.All[0], s81 = RomSlot.All[1];
        Put(Path.Combine(v, "GTK3VICE-3.9-win64", "DRIVES", "dos1541-325302-01+901229-05.bin"), Rom(16384)); Put(Path.Combine(v, "GTK3VICE-3.9-win64", "DRIVES", "dos1581-318045-02.bin"), Rom(32768));
        Put(Path.Combine(v, "WinVICE", "WinVICE-2.4", "DRIVES", "dos1541"), Rom(16384)); Put(Path.Combine(v, "device manuals", "x.txt"), Rom(3));
        List<string> found = RomSlot.FindVice(new[] { v, "Z:\\nothing", null });
        Is(found.Count == 2 && RomSlot.FromVice(found.First(x => x.Contains("GTK3"))).Count == 2 && RomSlot.FromVice(found.First(x => x.Contains("2.4"))).Count == 1, "VICE found: " + string.Join(", ", found));
        string m1 = Path.Combine(v, "short.bin"), m2 = Path.Combine(v, "blank.bin"); Put(m1, Rom(100)); Put(m2, new byte[16384]);
        Is(s41.Check(m1) != null && s41.Check(m2) != null, "wrong ROM files refused");
        Dictionary<RomSlot, string> want = RomSlot.FromVice(found.First(x => x.Contains("GTK3")));
        new Card(c2).Install(r, 0, want, 3, back, Quiet); c = new Card(c2);
        Is(c.RomOnCard(s41) == "roms/1541.rom" && c.RomOnCard(s81) == "roms/1581.rom" && File.ReadAllBytes(c.At("roms/1541.rom")).SequenceEqual(Rom(16384)), "ROMs on the card");
        want[s41] = m1; Fails("bytes", "installing a wrong ROM", () => new Card(c2).Install(r, 0, want, 3, back, Quiet));
        string rf = Dir(); Put(Path.Combine(rf, "a", "b", "JiffyDOS_C64.bin"), Rom(8192)); Put(Path.Combine(rf, "dd2_1541.rom"), Rom(32768)); Is(RomSlot.Find(rf).Count == 2, "ROMs in a folder");

        /* the real VICE on this PC, if there is one: names only */
        foreach (string f in RomSlot.FindVice(RomSlot.VicePlaces())) Console.WriteLine("VICE here: " + Path.GetFileName(f) + ", " + string.Join(" and ", RomSlot.FromVice(f).Keys.Select(x => x.Title)));
        Directory.Delete(work, true);
        Console.WriteLine("{0} right, {1} wrong", good, bad); return bad == 0 ? 0 : 1;
    }
}
