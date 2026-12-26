/* SPDX-License-Identifier: GPL-3.0-or-later
 * K-Core Fusion 64 card installer: the window. */
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Threading;
using System.Windows.Forms;

namespace KCore
{
    class Drive
    {
        public string Root, Text, Problem;
        public bool Folder;
        public override string ToString() { return Text; }
    }

    class Window : Form
    {
        static readonly Color Ink = Color.FromArgb(28, 33, 48), Accent = Color.FromArgb(74, 63, 176), Soft = Color.FromArgb(244, 245, 250),
            Good = Color.FromArgb(24, 120, 70), Warn = Color.FromArgb(170, 90, 0), Bad = Color.FromArgb(180, 30, 40);
        readonly ComboBox drives = new ComboBox(), tv = new ComboBox(), backups = new ComboBox();
        readonly Label info = new Label(), news = new Label(), status = new Label(), romNote = new Label(), restoreNote = new Label();
        readonly Button go, refresh, eject, openRelease, use, vice, romFolder, quick, full, restore, openBackups, otherBackup;
        readonly CheckBox withSettings = new CheckBox();
        readonly RadioButton rSettings = new RadioButton(), rCore = new RadioButton(), rAll = new RadioButton();
        readonly ListView cores = new ListView(), roms = new ListView();
        readonly NumericUpDown keep = new NumericUpDown();
        readonly ProgressBar bar = new ProgressBar();
        readonly TabControl tabs = new TabControl();
        readonly Dictionary<RomSlot, string> chosen = new Dictionary<RomSlot, string>();
        readonly string testFolder;
        readonly string backupDir;
        Release release; Card card; bool busy; volatile bool stopWork; bool canStop;
        Thread worker;

        public Window(string folder, string backupTo)
        {
            testFolder = folder;
            backupDir = backupTo ?? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), "K-Core Fusion 64", "Backups");
            Text = "K-Core Fusion 64 Installer";
            Font = new Font("Segoe UI", 9.75f); BackColor = Color.White; ForeColor = Ink;
            AutoScaleDimensions = new SizeF(96, 96); AutoScaleMode = AutoScaleMode.Dpi;
            ClientSize = new Size(760, 750); MinimumSize = new Size(740, 750); StartPosition = FormStartPosition.CenterScreen;
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch (Exception) { }

            go = Make("Install", 0); refresh = Make("Refresh", 90); eject = Make("Eject card", 110); openRelease = Make("Other version…", 130);
            use = Make("Use this version", 150); vice = Make("Get from VICE…", 140); romFolder = Make("Search a folder…", 150);
            quick = Make("Quick backup", 130); full = Make("Full backup", 130); restore = Make("Restore…", 110);
            openBackups = Make("Open backup folder", 160); otherBackup = Make("Other file…", 110);
            go.BackColor = Accent; go.ForeColor = Color.White; go.FlatStyle = FlatStyle.Flat; go.FlatAppearance.BorderSize = 0;
            go.Font = new Font(Font, FontStyle.Bold); go.Size = new Size(170, 38);

            TableLayoutPanel page = Column(); page.Dock = DockStyle.Fill; page.Padding = new Padding(0);
            page.RowStyles.Add(new RowStyle(SizeType.AutoSize)); page.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            page.RowStyles.Add(new RowStyle(SizeType.Percent, 100)); page.RowStyles.Add(new RowStyle(SizeType.AutoSize));

            Label title = new Label { Text = "K-Core Fusion 64", Font = new Font("Segoe UI Semibold", 17), ForeColor = Color.White, AutoSize = true, Margin = new Padding(16, 10, 0, 10) };
            FlowLayoutPanel head = new FlowLayoutPanel { Dock = DockStyle.Fill, BackColor = Ink, AutoSize = true, Margin = new Padding(0), WrapContents = false };
            head.Controls.Add(title);
            head.Controls.Add(new Label { Text = "SD card installer", ForeColor = Color.FromArgb(190, 196, 220), AutoSize = true, Margin = new Padding(8, 20, 0, 0) });
            page.Controls.Add(head);

            TableLayoutPanel top = Column(); top.Dock = DockStyle.Fill; top.AutoSize = true; top.BackColor = Soft; top.Padding = new Padding(16, 10, 16, 10); top.Margin = new Padding(0);
            drives.DropDownStyle = ComboBoxStyle.DropDownList; drives.Width = 430; drives.Margin = new Padding(3, 5, 6, 3); drives.AccessibleName = "SD card";
            top.Controls.Add(Row(Text2("SD card"), drives, refresh));
            info.AutoSize = true; info.MaximumSize = new Size(700, 0); info.Margin = new Padding(3, 6, 3, 0);
            top.Controls.Add(info);
            page.Controls.Add(top);

            tabs.Dock = DockStyle.Fill; tabs.Margin = new Padding(12, 10, 12, 4); tabs.Padding = new Point(14, 6);
            tabs.TabPages.Add(InstallPage()); tabs.TabPages.Add(RomPage()); tabs.TabPages.Add(VersionPage()); tabs.TabPages.Add(BackupPage());
            page.Controls.Add(tabs);

            TableLayoutPanel foot = new TableLayoutPanel { Dock = DockStyle.Fill, AutoSize = true, ColumnCount = 2, Padding = new Padding(16, 4, 16, 12), Margin = new Padding(0) };
            foot.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100)); foot.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            status.AutoSize = true; status.MaximumSize = new Size(560, 0); status.Margin = new Padding(3, 4, 3, 4);
            bar.Dock = DockStyle.Fill; bar.Height = 14; bar.Margin = new Padding(3, 3, 12, 3);
            foot.Controls.Add(status, 0, 0); foot.Controls.Add(bar, 0, 1); foot.Controls.Add(eject, 1, 0); foot.SetRowSpan(eject, 2);
            page.Controls.Add(foot);
            Controls.Add(page);

            drives.SelectedIndexChanged += delegate { ReadCard(); };
            refresh.Click += delegate { FillDrives(); };
            eject.Click += delegate { if (canStop) { stopWork = true; Say(Warn, "Stopping…"); } else EjectCard(); };
            FormClosing += delegate(object o, FormClosingEventArgs e) {
                if (busy) { e.Cancel = true; Say(Warn, "Please wait until the work on the card is finished."); }
            };
            Shown += delegate { LoadBuiltIn(); FillDrives(); FillBackups(); };
        }

        /* ---- pages ---- */
        TabPage InstallPage()
        {
            TabPage p = Page("Install");
            TableLayoutPanel c = Column(); c.Dock = DockStyle.Fill; c.AutoSize = false;
            news.AutoSize = true; news.MaximumSize = new Size(660, 0);
            c.Controls.Add(Header("Version")); c.Controls.Add(news); c.Controls.Add(Row(openRelease));
            c.Controls.Add(Header("Picture"));
            tv.DropDownStyle = ComboBoxStyle.DropDownList; tv.Width = 260; tv.Margin = new Padding(3, 5, 3, 6); tv.AccessibleName = "Picture";
            tv.Items.AddRange(Card.TvNames); tv.SelectedIndex = 0;
            c.Controls.Add(Row(tv));
            c.Controls.Add(Note("Choose what your C64 and your monitor need. You can change it later in the K-Core menu. Composite comes from the Pi's 3.5 mm jack; HDMI then stays dark."));
            c.Controls.Add(Header("Old versions"));
            keep.Minimum = 2; keep.Maximum = 10; keep.Value = 3; keep.Width = 60; keep.Margin = new Padding(3, 5, 3, 6); keep.AccessibleName = "Versions to keep";
            c.Controls.Add(Row(Text2("Keep the last"), keep, Text2("versions on the card, so you can go back")));
            go.Margin = new Padding(3, 16, 3, 3);
            c.Controls.Add(go);
            c.Controls.Add(Note("The card is backed up to this PC first. Games, disks, saves and your settings are kept."));
            go.Click += delegate { Install(); };
            openRelease.Click += delegate { PickRelease(); };
            p.Controls.Add(c); return p;
        }

        TabPage RomPage()
        {
            TabPage p = Page("ROMs");
            TableLayoutPanel c = Column(); c.Dock = DockStyle.Fill;
            c.RowStyles.Add(new RowStyle(SizeType.AutoSize)); c.RowStyles.Add(new RowStyle(SizeType.AutoSize)); c.RowStyles.Add(new RowStyle(SizeType.Percent, 100)); c.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            c.Controls.Add(Note("The core reads the C64's own ROMs by itself. Only the internal drives need ROM files, which are not included. If you have the VICE emulator, the 1541 and 1581 ROMs can come from there. Double-click a line to choose a file, or drop files here."));
            c.Controls.Add(Row(vice, romFolder));
            roms.Dock = DockStyle.Fill; roms.View = View.Details; roms.FullRowSelect = true; roms.MultiSelect = false; roms.HideSelection = false; roms.AllowDrop = true; roms.ShowItemToolTips = true; roms.AccessibleName = "ROM files";
            roms.Columns.Add("ROM", 170); roms.Columns.Add("What it is for", 290); roms.Columns.Add("State", 200);
            ListViewGroup main = new ListViewGroup("For the internal drives"), extra = new ListViewGroup("Extras");
            roms.Groups.Add(main); roms.Groups.Add(extra);
            foreach (RomSlot s in RomSlot.All) roms.Items.Add(new ListViewItem(new[] { s.Title, s.Use, "" }, s.Extra ? extra : main) { Tag = s, ToolTipText = s.Use });
            c.Controls.Add(roms);
            romNote.AutoSize = true; romNote.MaximumSize = new Size(660, 0); romNote.Margin = new Padding(3, 6, 3, 3);
            c.Controls.Add(romNote);
            roms.DoubleClick += delegate { PickRom(); };
            roms.KeyDown += delegate(object o, KeyEventArgs e) {
                if (e.KeyCode == Keys.Enter) PickRom();
                else if (e.KeyCode == Keys.Delete && roms.SelectedItems.Count > 0) { chosen.Remove((RomSlot)roms.SelectedItems[0].Tag); ShowRoms(); }
            };
            roms.DragEnter += delegate(object o, DragEventArgs e) { e.Effect = !busy && e.Data.GetDataPresent(DataFormats.FileDrop) ? DragDropEffects.Copy : DragDropEffects.None; };
            roms.DragDrop += delegate(object o, DragEventArgs e) { DropRoms((string[])e.Data.GetData(DataFormats.FileDrop), roms.PointToClient(new Point(e.X, e.Y))); };
            vice.Click += delegate { FromVice(); };
            romFolder.Click += delegate {
                string d = AskFolder("Choose the folder with your ROM files");
                if (d != null) Take(RomSlot.Find(d), "in this folder");
            };
            p.Controls.Add(c); return p;
        }

        TabPage VersionPage()
        {
            TabPage p = Page("Versions");
            TableLayoutPanel c = Column(); c.Dock = DockStyle.Fill;
            c.RowStyles.Add(new RowStyle(SizeType.AutoSize)); c.RowStyles.Add(new RowStyle(SizeType.Percent, 100)); c.RowStyles.Add(new RowStyle(SizeType.AutoSize)); c.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            c.Controls.Add(Note("These versions are on the card. Choose an older one to go back to it; nothing is removed."));
            cores.Dock = DockStyle.Fill; cores.View = View.Details; cores.FullRowSelect = true; cores.MultiSelect = false; cores.HideSelection = false; cores.AccessibleName = "Versions on the card";
            cores.Columns.Add("Version", 100); cores.Columns.Add("File", 230); cores.Columns.Add("Date", 150); cores.Columns.Add("", 170);
            c.Controls.Add(cores);
            withSettings.Text = "Also bring back the settings last used with it"; withSettings.AutoSize = true; withSettings.Enabled = false;
            c.Controls.Add(withSettings); c.Controls.Add(Row(use));
            cores.SelectedIndexChanged += delegate { ShowCoreChoice(); };
            use.Click += delegate {
                CoreFile f = (CoreFile)cores.SelectedItems[0].Tag; bool s = withSettings.Checked; Card k = card;
                Work("Version " + f.Version + " starts next time you switch on.", false, delegate(Report r) { k.UseCore(f, s, r); });
            };
            p.Controls.Add(c); return p;
        }

        TabPage BackupPage()
        {
            TabPage p = Page("Backup");
            TableLayoutPanel c = Column(); c.Dock = DockStyle.Fill;
            c.Controls.Add(Header("Back up the card to this PC"));
            c.Controls.Add(Row(quick, Text2("Core, settings and ROMs. Takes a few seconds.")));
            c.Controls.Add(Row(full, Text2("Everything, with games, disks and saves.")));
            c.Controls.Add(Note("Backups hold your network key and your ROM files. Keep them to yourself."));
            c.Controls.Add(Header("Restore"));
            backups.DropDownStyle = ComboBoxStyle.DropDownList; backups.Width = 500; backups.Margin = new Padding(3, 5, 6, 6); backups.AccessibleName = "Backup"; backups.DisplayMember = "Name";
            c.Controls.Add(Row(backups, otherBackup));
            foreach (RadioButton r in new[] { rSettings, rCore, rAll }) { r.AutoSize = true; r.Margin = new Padding(6, 3, 3, 3); }
            rSettings.Text = "Settings only"; rCore.Text = "Settings and core"; rAll.Text = "Everything in the backup"; rCore.Checked = true;
            c.Controls.Add(rSettings); c.Controls.Add(rCore); c.Controls.Add(rAll);
            c.Controls.Add(Row(restore, openBackups));
            c.Controls.Add(Note("You see what will be replaced before anything is written. Files that are not in the backup stay on the card."));
            quick.Click += delegate { DoBackup(false); }; full.Click += delegate { DoBackup(true); };
            restore.Click += delegate { DoRestore(); };
            openBackups.Click += delegate { Directory.CreateDirectory(backupDir); Process.Start("explorer.exe", "\"" + backupDir + "\""); };
            otherBackup.Click += delegate {
                using (OpenFileDialog d = new OpenFileDialog { Filter = "K-Core backups (*.zip)|*.zip", Title = "Choose a backup" })
                    if (d.ShowDialog(this) == DialogResult.OK) { backups.Items.Insert(0, new FileInfo(d.FileName)); backups.SelectedIndex = 0; ShowButtons(); }
            };
            p.Controls.Add(c); return p;
        }

        /* ---- small parts ---- */
        Button Make(string t, int w) { return new Button { Text = t, Width = Math.Max(w, 90), Height = 30, UseVisualStyleBackColor = true }; }
        static TableLayoutPanel Column() { TableLayoutPanel t = new TableLayoutPanel { ColumnCount = 1 }; t.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100)); return t; }
        static TabPage Page(string t) { return new TabPage(t) { BackColor = Color.White, Padding = new Padding(12, 8, 12, 8) }; }
        static Label Text2(string t) { return new Label { Text = t, AutoSize = true, Margin = new Padding(3, 9, 6, 3) }; }
        Label Header(string t) { return new Label { Text = t, AutoSize = true, Font = new Font("Segoe UI Semibold", 11), ForeColor = Accent, Margin = new Padding(3, 10, 3, 2) }; }
        static Label Note(string t) { return new Label { Text = t, AutoSize = true, MaximumSize = new Size(670, 0), ForeColor = Color.FromArgb(90, 96, 115), Margin = new Padding(3, 3, 3, 6) }; }
        static FlowLayoutPanel Row(params Control[] c) { FlowLayoutPanel f = new FlowLayoutPanel { AutoSize = true, WrapContents = false, Margin = new Padding(0) }; f.Controls.AddRange(c); return f; }
        /* The tests answer by themselves. */
        internal static Func<Window, string, bool, bool> Ask = (w, q, careful) => MessageBox.Show(w, q, w.Text, MessageBoxButtons.OKCancel, MessageBoxIcon.Question, careful ? MessageBoxDefaultButton.Button2 : MessageBoxDefaultButton.Button1) == DialogResult.OK;
        void Say(Color c, string t) { status.ForeColor = c; status.Text = t; }

        string AskFolder(string title)
        {
            using (FolderBrowserDialog d = new FolderBrowserDialog { Description = title, ShowNewFolderButton = false })
                return d.ShowDialog(this) == DialogResult.OK ? d.SelectedPath : null;
        }

        /* ---- the card ---- */
        void FillDrives()
        {
            Drive before = drives.SelectedItem as Drive;
            drives.Items.Clear();
            if (testFolder != null) drives.Items.Add(new Drive { Root = testFolder, Folder = true, Text = "Test folder: " + testFolder });
            string system = Path.GetPathRoot(Environment.GetFolderPath(Environment.SpecialFolder.System));
            foreach (DriveInfo d in DriveInfo.GetDrives()) {
                if (d.DriveType != DriveType.Removable || d.Name.Equals(system, StringComparison.OrdinalIgnoreCase)) continue;
                try {
                    if (!d.IsReady) continue;
                    string p = null;
                    if (d.DriveFormat != "FAT32")
                        p = "This card uses " + d.DriveFormat + ", but the Raspberry Pi needs FAT32. Copy off anything you want to keep, then format it as FAT32, for example with the Raspberry Pi Imager (choose \"Erase\"). Formatting deletes everything on the card.";
                    drives.Items.Add(new Drive { Root = d.Name, Problem = p, Text = string.Format("{0}  {1}  ({2:0.0} GB, {3})", d.Name, d.VolumeLabel == "" ? "no name" : d.VolumeLabel, d.TotalSize / 1e9, d.DriveFormat) });
                }
                catch (IOException) { } catch (UnauthorizedAccessException) { }
            }
            foreach (Drive d in drives.Items) if (before != null && d.Root == before.Root) { drives.SelectedItem = d; break; }
            if (drives.SelectedItem == null && drives.Items.Count == 1) drives.SelectedIndex = 0;
            if (drives.SelectedItem == null) {
                card = null; info.ForeColor = Ink;
                info.Text = drives.Items.Count == 0 ? "No SD card found. Put the card in your card reader and click Refresh." : "Choose your SD card. Check the name and the size, so that it is the right one.";
                ShowCard();
            }
        }

        void ReadCard()
        {
            Drive d = drives.SelectedItem as Drive;
            card = null;
            if (d == null) { ShowCard(); return; }
            info.ForeColor = Ink; info.Text = "Reading the card…";
            if (d.Problem != null) { info.ForeColor = Bad; info.Text = d.Problem; ShowCard(); return; }
            Card got = null;
            Work(null, false, delegate { got = new Card(d.Root); }, delegate { card = got; ShowCard(); });
        }

        void ShowCard()
        {
            cores.Items.Clear();
            if (card != null) {
                info.ForeColor = Ink;
                if (card.State == CardState.Empty) info.Text = "This card is empty and ready for K-Core.";
                else if (card.State == CardState.KCore) { info.ForeColor = Good; info.Text = "K-Core Fusion 64 " + card.Version + " is on this card."; }
                else {
                    info.ForeColor = Warn;
                    info.Text = "K-Core is not on this card yet, but other files are: " + string.Join(", ", card.Strangers.Take(5)) + (card.Strangers.Count > 5 ? " and " + (card.Strangers.Count - 5) + " more" : "") + ". They stay, except for start files with the same names, which are backed up first.";
                }
                foreach (CoreFile f in card.Cores) cores.Items.Add(new ListViewItem(new[] { f.Version, f.Name, f.Date.ToString("g"), f.Active ? "In use" : f.HasSettings ? "Settings saved" : "" }) { Tag = f, Font = f.Active ? new Font(Font, FontStyle.Bold) : Font });
            }
            if (card != null && card.State != CardState.KCore && tv.SelectedIndex == 0) tv.SelectedIndex = 1;
            if (card != null && card.State == CardState.KCore) tv.SelectedIndex = 0;
            ShowRoms(); ShowCoreChoice();
        }

        void ShowButtons()
        {
            bool ok = card != null && !busy;
            go.Enabled = ok && release != null; go.BackColor = go.Enabled ? Accent : Color.FromArgb(190, 190, 205);
            bool update = card != null && card.State == CardState.KCore;
            go.Text = !update ? "Install" : release != null && release.Version == card.Version ? "Install again" : "Install this version";
            refresh.Enabled = drives.Enabled = openRelease.Enabled = vice.Enabled = romFolder.Enabled = roms.Enabled = cores.Enabled = tv.Enabled = keep.Enabled = otherBackup.Enabled = !busy;
            quick.Enabled = full.Enabled = ok && card.State != CardState.Empty;
            restore.Enabled = ok && backups.SelectedItem != null;
            use.Enabled = ok && cores.SelectedItems.Count > 0 && !((CoreFile)cores.SelectedItems[0].Tag).Active;
            Drive d = drives.SelectedItem as Drive;
            eject.Text = canStop ? "Stop" : "Eject card"; eject.Enabled = canStop || !busy && d != null && !d.Folder;
        }

        void ShowCoreChoice()
        {
            CoreFile f = cores.SelectedItems.Count > 0 ? (CoreFile)cores.SelectedItems[0].Tag : null;
            withSettings.Enabled = f != null && !f.Active && f.HasSettings; if (!withSettings.Enabled) withSettings.Checked = false;
            ShowButtons();
        }

        void EjectCard()
        {
            Drive d = (Drive)drives.SelectedItem;
            bool done = false;
            Work(null, false, delegate { done = Disk.Eject(d.Root); }, delegate {
                if (done) { card = null; FillDrives(); Say(Good, "You can take the card out now."); }
                else Say(Bad, "Windows is still using the card. Close windows that show it, then try again.");
            });
        }

        /* ---- work on the card, off the window's thread ---- */
        void Work(string done, bool stoppable, Action<Report> job, Action after = null)
        {
            busy = true; canStop = stoppable; stopWork = false; bar.Value = 0; ShowButtons();
            if (done != null) Say(Ink, "Working…");
            Report say = delegate(int p, string t) { BeginInvoke((Action)delegate { if (!busy) return; bar.Value = Math.Max(0, Math.Min(100, p)); if (!stopWork) Say(Ink, t); }); };
            worker = new Thread((ThreadStart)delegate {
                Exception bad = null;
                try { job(say); } catch (Exception e) { bad = e; }
                BeginInvoke((Action)delegate {
                    busy = canStop = false;
                    bar.Value = bad == null && done != null ? 100 : 0;
                    if (bad is OperationCanceledException) Say(Warn, "Stopped. Nothing on the card was changed.");
                    else if (bad != null) Say(Bad, bad is CardException ? bad.Message : bad is UnauthorizedAccessException || bad is IOException ? "The card cannot be read or written. Is it still in the reader?" : "Something went wrong: " + bad.Message);
                    else if (done != null) Say(Good, done);
                    if (bad == null && after != null) after(); else if (done != null) ShowCard(); else { if (bad != null) info.Text = ""; ShowCard(); }
                    ShowButtons();
                });
            });
            worker.IsBackground = false; worker.Start();
        }

        void LoadBuiltIn()
        {
            using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream("release.zip"))
                if (s != null) try { release = Release.Load(s); } catch (CardException e) { Say(Bad, e.Message); }
            ShowRelease();
        }

        void ShowRelease()
        {
            news.Text = release == null ? "No version chosen yet. Choose a release file." : "K-Core Fusion 64 " + release.Version + (release.Notes == "" ? "" : "\n" + release.Notes.Trim());
            ShowButtons();
        }

        void PickRelease()
        {
            using (OpenFileDialog d = new OpenFileDialog { Filter = "K-Core releases (*.zip)|*.zip", Title = "Choose a K-Core release file" }) {
                if (d.ShowDialog(this) != DialogResult.OK) return;
                try { using (Stream s = File.OpenRead(d.FileName)) release = Release.Load(s); ShowRelease(); Say(Good, "Version " + release.Version + " is ready to install."); }
                catch (CardException e) { Say(Bad, e.Message); } catch (IOException e) { Say(Bad, e.Message); }
            }
        }

        void Install()
        {
            Dictionary<RomSlot, string> r = new Dictionary<RomSlot, string>(chosen);
            string what = card.State == CardState.KCore
                ? (release.Version == card.Version ? "Install version " + card.Version + " again" : "Change K-Core from " + card.Version + " to " + release.Version)
                : "Install K-Core Fusion 64 " + release.Version;
            string q = what + " on " + ((Drive)drives.SelectedItem).Text + "?";
            if (r.Count > 0) q += "\n\nROMs to copy: " + string.Join(", ", r.Keys.Select(s => s.Title)) + ".";
            if (card.RomOnCard(RomSlot.All[0]) == null && !r.ContainsKey(RomSlot.All[0])) q += "\n\nThere is no 1541 ROM yet. K-Core works without it, but the internal drive stays off. You can add it later on the ROMs page.";
            if (!Ask(this, q, false)) return;
            Card c = card; Release rel = release; int t = tv.SelectedIndex, k = (int)keep.Value;
            DriveInfo d = new DriveInfo(Path.GetPathRoot(Path.GetFullPath(c.Root)));
            if (d.AvailableFreeSpace < c.Needed(rel, r)) { Say(Bad, "There is not enough room on the card."); return; }
            Work("Done: version " + rel.Version + " is on the card. Eject it before you take it out.", false,
                delegate(Report s) { c.Install(rel, t, r, k, backupDir, s); },
                delegate { chosen.Clear(); FillBackups(); ShowCard(); });
        }

        /* ---- ROMs ---- */
        void ShowRoms()
        {
            foreach (ListViewItem i in roms.Items) {
                RomSlot s = (RomSlot)i.Tag; string f, on = card == null ? null : card.RomOnCard(s);
                i.UseItemStyleForSubItems = false;
                if (chosen.TryGetValue(s, out f)) { i.SubItems[2].Text = "Ready: " + Path.GetFileName(f); i.SubItems[2].ForeColor = Accent; i.ToolTipText = f; }
                else { i.SubItems[2].Text = on != null ? "On the card" : s.Extra ? "Optional" : "Missing"; i.SubItems[2].ForeColor = on != null ? Good : s.Extra ? Color.Gray : Warn; i.ToolTipText = s.Use; }
            }
            romNote.Text = chosen.Count == 0 ? "" : chosen.Count + (chosen.Count == 1 ? " ROM is" : " ROMs are") + " ready. Click Install on the first page to copy " + (chosen.Count == 1 ? "it." : "them.");
        }

        void Take(Dictionary<RomSlot, string> f, string where)
        {
            foreach (KeyValuePair<RomSlot, string> p in f) chosen[p.Key] = p.Value;
            ShowRoms();
            if (f.Count == 0) Say(Warn, "No ROM files that K-Core knows were found " + where + ".");
            else Say(Good, "Found " + where + ": " + string.Join(", ", f.Keys.Select(s => s.Title)) + ".");
        }

        void FromVice()
        {
            Say(Ink, "Looking for VICE…"); Refresh();
            List<string> v = RomSlot.FindVice(RomSlot.VicePlaces());
            if (v.Count > 0) {
                string best = v.OrderByDescending(d => RomSlot.FromVice(d).Count).ThenByDescending(d => Directory.GetLastWriteTime(d)).First();
                Take(RomSlot.FromVice(best), "in " + best); return;
            }
            Say(Warn, "VICE was not found by itself. Choose its folder.");
            string f = AskFolder("Choose the VICE folder (the one with the folder DRIVES in it)");
            if (f != null) Take(RomSlot.FromVice(f), "in this folder");
        }

        void PickRom()
        {
            if (busy || roms.SelectedItems.Count == 0) return;
            RomSlot s = (RomSlot)roms.SelectedItems[0].Tag;
            using (OpenFileDialog d = new OpenFileDialog { Title = "Choose the " + s.Title + " ROM (" + s.Size.ToString("N0") + " bytes)", Filter = "All files (*.*)|*.*" })
                if (d.ShowDialog(this) == DialogResult.OK) SetRom(s, d.FileName);
        }

        void SetRom(RomSlot s, string file)
        {
            string e; try { e = s.Check(file); } catch (Exception x) { e = x.Message; }
            if (e != null) { Say(Bad, e); return; }
            chosen[s] = file; ShowRoms(); Say(Good, "The " + s.Title + " ROM is ready.");
        }

        void DropRoms(string[] files, Point at)
        {
            ListViewItem hit = roms.GetItemAt(at.X, at.Y);
            if (files.Length == 1 && File.Exists(files[0]) && hit != null) { SetRom((RomSlot)hit.Tag, files[0]); return; }
            Dictionary<RomSlot, string> r = new Dictionary<RomSlot, string>();
            foreach (string f in files) {
                if (Directory.Exists(f)) { foreach (KeyValuePair<RomSlot, string> p in RomSlot.Find(f)) r[p.Key] = p.Value; continue; }
                foreach (RomSlot s in RomSlot.All)
                    if (new[] { s.File }.Concat(s.Also).Contains(Path.GetFileName(f), StringComparer.OrdinalIgnoreCase) && s.Check(f) == null) r[s] = f;
            }
            Take(r, "among these files");
        }

        /* ---- backups ---- */
        void FillBackups()
        {
            backups.Items.Clear();
            if (Directory.Exists(backupDir))
                foreach (FileInfo f in new DirectoryInfo(backupDir).GetFiles("*.zip").OrderByDescending(x => x.LastWriteTime)) backups.Items.Add(f);
            if (backups.Items.Count > 0) backups.SelectedIndex = 0;
            ShowButtons();
        }

        void DoBackup(bool all)
        {
            Card c = card; string path = null;
            Work("Saved in " + backupDir, true, delegate(Report r) { path = c.Backup(backupDir, all, r, () => stopWork); }, delegate { FillBackups(); });
        }

        void DoRestore()
        {
            RestoreMode m = rSettings.Checked ? RestoreMode.Settings : rCore.Checked ? RestoreMode.Core : RestoreMode.Everything;
            string zip = ((FileInfo)backups.SelectedItem).FullName; List<string> write, over;
            try { card.Preview(zip, m, out write, out over); }
            catch (Exception e) { Say(Bad, e.Message); return; }
            if (write.Count == 0) { Say(Warn, "The backup holds none of these files."); return; }
            string q = string.Format("Write {0} files to {1}?\n\n", write.Count, ((Drive)drives.SelectedItem).Text);
            q += over.Count == 0 ? "Nothing is replaced." : over.Count + " of them replace files on the card:\n" + string.Join("\n", over.Take(12)) + (over.Count > 12 ? "\n… and " + (over.Count - 12) + " more" : "");
            if (!Ask(this, q, true)) return;
            Card c = card;
            Work("The backup is on the card. Eject it before you take it out.", false, delegate(Report r) { c.Restore(zip, m, r); });
        }

        [STAThread]
        static void Main(string[] a)
        {
            string folder = null, to = null;
            for (int i = 0; i + 1 < a.Length; i++) { if (a[i] == "--folder") folder = Path.GetFullPath(a[i + 1]); if (a[i] == "--backups") to = Path.GetFullPath(a[i + 1]); }
            Application.EnableVisualStyles(); Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new Window(folder, to));
        }
    }
}
