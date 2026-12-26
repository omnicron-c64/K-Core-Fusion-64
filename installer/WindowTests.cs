/* Clicks through the window on a test folder and draws each page:
   window-tests.exe EMPTY_FOLDER */
using System;
using System.Collections.Generic;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Threading;
using System.Windows.Forms;
using KCore;

static class WindowTests
{
    static Window w; static string dir; static int bad, shots; static readonly List<string> asked = new List<string>();
    static IEnumerable<Control> All(Control c) { return new[] { c }.Concat(c.Controls.Cast<Control>().SelectMany(All)); }
    static T Get<T>(string text) where T : Control { return All(w).OfType<T>().First(c => c.Text == text || c.AccessibleName == text); }
    static void Wait() { for (int i = 0; i < 20; i++) { Application.DoEvents(); Thread.Sleep(10); } DateTime t = DateTime.Now; while (!All(w).OfType<ComboBox>().First().Enabled && (DateTime.Now - t).TotalSeconds < 20) { Application.DoEvents(); Thread.Sleep(10); } Application.DoEvents(); }
    static void Click(string b) { Button x = Get<Button>(b); if (!x.Enabled) { Is(false, b + " is off"); return; } x.PerformClick(); Wait(); }
    static void Page(string n) { TabControl t = All(w).OfType<TabControl>().First(); t.SelectedTab = t.TabPages.Cast<TabPage>().First(p => p.Text == n); Wait(); }
    static void Shot(string n)
    {
        using (Bitmap b = new Bitmap(w.Width, w.Height)) { w.DrawToBitmap(b, new Rectangle(0, 0, w.Width, w.Height)); b.Save(Path.Combine(dir, ++shots + "-" + n + ".png")); }
        foreach (Control c in All(w).Where(c => c.Visible && c.Parent != null && !(c is TabPage) && (c is Label || c is Button || c is RadioButton || c is CheckBox || c is ComboBox)))
            if (c.Right > c.Parent.ClientSize.Width + 1 || c.Bottom > c.Parent.ClientSize.Height + 1) Is(false, "cut off on " + n + ": " + c.Text);
    }
    static void Is(bool ok, string t) { if (!ok) bad++; Console.WriteLine((ok ? "ok    " : "FAIL  ") + t); }
    static bool Shows(string t) { return All(w).OfType<Label>().Any(l => l.Visible && l.Text.Contains(t)); }

    /* With real cards in the PC the window chooses nothing by itself. */
    static void Pick()
    {
        ComboBox c = All(w).OfType<ComboBox>().First(x => x.Items.Count > 0 && x.Items[0].ToString().StartsWith("Test folder"));
        if (c.SelectedIndex != 0) { Is(c.SelectedIndex < 0, "no card chosen by itself"); c.SelectedIndex = 0; Wait(); }
        picked = c;
    }
    static ComboBox picked;

    [STAThread]
    static int Main(string[] a)
    {
        dir = Path.GetFullPath(a[0]); string card = Path.Combine(dir, "card"), vice = Path.Combine(dir, "VICE-test"); Directory.CreateDirectory(card);
        Application.EnableVisualStyles();
        Window.Ask = (x, q, careful) => { asked.Add(q); return true; };
        w = new Window(card, Path.Combine(dir, "backups")); w.Show(); Wait(); Pick();
        if (picked.SelectedIndex != 0 || !picked.Text.Contains(card)) { Console.WriteLine("The test folder is not chosen: stopped, so that no real card is touched."); return 1; }
        Is(Shows("empty and ready"), "empty card"); Shot("install");
        Page("ROMs"); Shot("roms");
        byte[] rom = new byte[16384]; new Random(1).NextBytes(rom); string f = Path.Combine(dir, "dos1541.rom"); File.WriteAllBytes(f, rom);
        ListView l = Get<ListView>("ROM files");
        typeof(Window).GetMethod("DropRoms", System.Reflection.BindingFlags.NonPublic | System.Reflection.BindingFlags.Instance).Invoke(w, new object[] { new[] { f }, new Point(-5, -5) });
        Is(l.Items[0].SubItems[2].Text.StartsWith("Ready"), "a ROM file dropped"); Shot("rom-ready");
        Page("Install"); Click("Install");
        Is(asked.Count == 1 && asked[0].Contains("1541"), "asked first: " + asked.FirstOrDefault());
        Is(Shows("is on this card") && Shows("Done"), "installed"); Is(new Card(card).RomOnCard(RomSlot.All[0]) != null, "with the ROM"); Shot("done");
        File.Copy(Directory.GetFiles(card, "kcore-*.img")[0], Path.Combine(card, "kcore-older.img")); Click("Refresh");
        Page("Versions"); ListView v = Get<ListView>("Versions on the card"); Is(v.Items.Count == 2, "two versions");
        v.Items[1].Selected = true; Wait(); Click("Use this version"); Is(new Card(card).ActiveCore == "kcore-older.img", "switched back"); Shot("versions");
        Page("Backup"); Click("Quick backup"); Click("Full backup"); Is(Directory.GetFiles(Path.Combine(dir, "backups")).Length == 2, "two backups"); Shot("backup");
        File.Delete(Path.Combine(card, "start.elf")); Click("Restore…"); Is(File.Exists(Path.Combine(card, "start.elf")) && Shows("The backup is on the card"), "restored"); Shot("restored");
        w.Close(); Console.WriteLine(bad == 0 ? "all right" : bad + " wrong"); return bad;
    }
}
