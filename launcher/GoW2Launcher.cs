// God of War II PC Recomp - launcher: sets the game up from the player's own disc, edits the settings and
// starts it. Built with the C# compiler that ships with Windows (.NET Framework, C# 5), so it runs on a PC
// before anything has been built. See scripts/make-release.ps1.
//
// SPDX-License-Identifier: GPL-3.0-or-later
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows.Forms;

[assembly: AssemblyTitle("God of War II PC Recomp - Launcher")]
[assembly: AssemblyProduct("GoW2 Recomp")]
[assembly: AssemblyVersion("0.1.0.0")]
[assembly: AssemblyFileVersion("0.1.0.0")]

namespace GoW2Launcher
{
    // gow2recomp.ini, edited in place: comments, order and unknown keys are kept.
    internal sealed class IniFile
    {
        private readonly List<string> lines = new List<string>();

        public static IniFile Load(string path)
        {
            IniFile ini = new IniFile();
            if (File.Exists(path))
                ini.lines.AddRange(File.ReadAllLines(path, Encoding.UTF8));
            return ini;
        }

        public bool IsEmpty { get { return lines.Count == 0; } }

        public string Get(string section, string key, string fallback)
        {
            int index = FindKey(section, key);
            if (index < 0)
                return fallback;
            string line = lines[index];
            return line.Substring(line.IndexOf('=') + 1).Trim();
        }

        public void Set(string section, string key, string value)
        {
            int index = FindKey(section, key);
            string line = key + " = " + value;
            if (index >= 0)
            {
                lines[index] = line;
                return;
            }
            int header = FindSection(section);
            if (header < 0)
            {
                if (lines.Count > 0 && lines[lines.Count - 1].Trim().Length > 0)
                    lines.Add(string.Empty);
                lines.Add("[" + section + "]");
                lines.Add(line);
                return;
            }
            int end = header + 1;
            while (end < lines.Count && !lines[end].TrimStart().StartsWith("["))
                end++;
            while (end > header + 1 && lines[end - 1].Trim().Length == 0)
                end--;
            lines.Insert(end, line);
        }

        public void Save(string path)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            File.WriteAllLines(path, lines.ToArray(), new UTF8Encoding(false));
        }

        private int FindSection(string section)
        {
            for (int i = 0; i < lines.Count; i++)
                if (string.Equals(lines[i].Trim(), "[" + section + "]", StringComparison.OrdinalIgnoreCase))
                    return i;
            return -1;
        }

        private int FindKey(string section, string key)
        {
            int header = FindSection(section);
            if (header < 0)
                return -1;
            for (int i = header + 1; i < lines.Count; i++)
            {
                string text = lines[i].Trim();
                if (text.StartsWith("["))
                    break;
                if (text.StartsWith(";") || text.StartsWith("#"))
                    continue;
                int equals = text.IndexOf('=');
                if (equals > 0 && string.Equals(text.Substring(0, equals).Trim(), key, StringComparison.OrdinalIgnoreCase))
                    return i;
            }
            return -1;
        }
    }

    // A drop-down bound to the values written to the settings file.
    internal sealed class Choice : ComboBox
    {
        private readonly List<string> values = new List<string>();

        public Choice(params string[] valueThenLabel)
        {
            DropDownStyle = ComboBoxStyle.DropDownList;
            Width = 300;
            for (int i = 0; i + 1 < valueThenLabel.Length; i += 2)
                Add(valueThenLabel[i], valueThenLabel[i + 1]);
        }

        public void Add(string value, string label)
        {
            values.Add(value);
            Items.Add(label);
        }

        public string Value
        {
            get { return SelectedIndex >= 0 ? values[SelectedIndex] : values[0]; }
            set
            {
                int index = values.FindIndex(delegate(string v) { return string.Equals(v, value, StringComparison.OrdinalIgnoreCase); });
                if (index < 0 && !string.IsNullOrEmpty(value))
                {
                    Add(value, value + " (from the settings file)");
                    index = values.Count - 1;
                }
                SelectedIndex = Math.Max(0, index);
            }
        }
    }

    internal sealed class LauncherForm : Form
    {
        private const string ProjectUrl = "https://github.com/Arboff/GoW2-Recomp";

        private readonly string root;
        private readonly string installDir;
        private readonly string iniPath;

        private readonly TabControl tabs = new TabControl();
        private readonly TextBox isoBox = new TextBox();
        private readonly Label vsStatus = new Label();
        private readonly Label gitStatus = new Label();
        private readonly LinkLabel vsLink = new LinkLabel();
        private readonly LinkLabel gitLink = new LinkLabel();
        private readonly Button installButton = new Button();
        private readonly Button cancelButton = new Button();
        private readonly Label stepLabel = new Label();
        private readonly ProgressBar progress = new ProgressBar();
        private readonly TextBox logBox = new TextBox();
        private readonly Button playButton = new Button();

        private readonly Choice renderer = new Choice("gpu", "GPU (recommended)", "software", "Software (very slow)");
        private readonly Choice resolution = new Choice("1280x720", "1280 x 720", "1600x900", "1600 x 900",
            "1920x1080", "1920 x 1080", "2560x1440", "2560 x 1440", "3840x2160", "3840 x 2160");
        private readonly CheckBox fullscreen = new CheckBox();
        private readonly CheckBox vsync = new CheckBox();
        private readonly Choice fpsCap = new Choice("60", "60 (recommended)", "120", "120", "144", "144 (blurry with frame generation)",
            "0", "Monitor refresh rate");
        private readonly Choice frameGen = new Choice("off", "Off (the game's own frames)", "2x", "2x", "3x", "3x",
            "max", "Max (fill the frame rate)");
        private readonly Choice aspect = new Choice("original", "Original 4:3", "stretch", "Stretch to the window",
            "integer", "Integer scale");
        private readonly Choice filter = new Choice("fsr1", "FSR 1 (sharper)", "bilinear", "Bilinear", "nearest", "Nearest (pixels)");
        private readonly TrackBar sharpness = new TrackBar();
        private readonly Label sharpnessValue = new Label();
        private readonly TrackBar volume = new TrackBar();
        private readonly Label volumeValue = new Label();
        private readonly CheckBox rumble = new CheckBox();
        private readonly CheckBox keyboard = new CheckBox();

        private Process build;
        private StreamWriter buildLog;
        private bool cancelled;
        private string installTestResult; // set by --install-test

        public LauncherForm(string rootFolder)
        {
            root = rootFolder;
            installDir = Path.Combine(root, "install");
            iniPath = Path.Combine(installDir, "gow2recomp.ini");

            Text = "God of War II - PC Recomp";
            Font = new Font("Segoe UI", 9f);
            AutoScaleDimensions = new SizeF(96f, 96f);
            AutoScaleMode = AutoScaleMode.Dpi;
            ClientSize = new Size(760, 640);
            MinimumSize = new Size(700, 600);
            StartPosition = FormStartPosition.CenterScreen;

            BuildLayout();
            LoadSettings();
            CheckRequirements();
            UpdateButtons();
            FormClosing += OnClosing;
        }

        // --- Layout ---------------------------------------------------------------------------------------------
        private void BuildLayout()
        {
            Panel header = new Panel();
            header.Dock = DockStyle.Top;
            header.Height = 66;
            header.BackColor = Color.FromArgb(28, 24, 24);
            Label title = new Label();
            title.Text = "God of War II  -  PC Recomp";
            title.Font = new Font("Segoe UI", 16f, FontStyle.Bold);
            title.ForeColor = Color.White;
            title.AutoSize = true;
            title.Location = new Point(14, 8);
            Label subtitle = new Label();
            subtitle.Text = "Version " + Version() + "  |  work in progress  |  built on your PC from your own disc";
            subtitle.ForeColor = Color.Gainsboro;
            subtitle.AutoSize = true;
            subtitle.Location = new Point(17, 40);
            header.Controls.Add(title);
            header.Controls.Add(subtitle);

            Panel footer = new Panel();
            footer.Dock = DockStyle.Bottom;
            footer.Height = 58;
            playButton.Text = "Play";
            playButton.Font = new Font("Segoe UI", 12f, FontStyle.Bold);
            playButton.Size = new Size(160, 40);
            playButton.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            playButton.Location = new Point(760 - 174, 9);
            playButton.Click += delegate { Play(); };
            LinkLabel folderLink = MakeLink("Open game folder", delegate
            {
                Directory.CreateDirectory(installDir);
                Open(installDir);
            });
            folderLink.Location = new Point(14, 21);
            LinkLabel issuesLink = MakeLink("Known issues", delegate { Open(ProjectUrl + "#known-issues"); });
            issuesLink.Location = new Point(140, 21);
            LinkLabel pageLink = MakeLink("GitHub page", delegate { Open(ProjectUrl); });
            pageLink.Location = new Point(240, 21);
            footer.Controls.Add(playButton);
            footer.Controls.Add(folderLink);
            footer.Controls.Add(issuesLink);
            footer.Controls.Add(pageLink);
            footer.Resize += delegate { playButton.Left = footer.Width - playButton.Width - 14; };

            tabs.Dock = DockStyle.Fill;
            TabPage gamePage = new TabPage("Game");
            TabPage settingsPage = new TabPage("Settings");
            tabs.TabPages.Add(gamePage);
            tabs.TabPages.Add(settingsPage);
            BuildGamePage(gamePage);
            BuildSettingsPage(settingsPage);

            Controls.Add(tabs);
            Controls.Add(header);
            Controls.Add(footer);
        }

        private void BuildGamePage(TabPage page)
        {
            TableLayoutPanel table = new TableLayoutPanel();
            table.Dock = DockStyle.Fill;
            table.Padding = new Padding(8);
            table.ColumnCount = 1;
            table.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100f));

            Label discLabel = new Label();
            discLabel.Text = "Your God of War II disc image (Europe, SCES-54206). It stays where it is; the game reads from it.";
            discLabel.AutoSize = true;
            discLabel.Margin = new Padding(3, 4, 3, 2);

            TableLayoutPanel discRow = new TableLayoutPanel();
            discRow.ColumnCount = 2;
            discRow.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100f));
            discRow.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            discRow.AutoSize = true;
            discRow.Dock = DockStyle.Fill;
            isoBox.Dock = DockStyle.Fill;
            isoBox.TextChanged += delegate { UpdateButtons(); };
            Button browse = new Button();
            browse.Text = "Browse...";
            browse.AutoSize = true;
            browse.Click += delegate { BrowseIso(); };
            discRow.Controls.Add(isoBox, 0, 0);
            discRow.Controls.Add(browse, 1, 0);

            GroupBox needs = new GroupBox();
            needs.Text = "Needed to build the game (free)";
            needs.Dock = DockStyle.Fill;
            needs.Height = 84;
            vsStatus.AutoSize = true;
            vsStatus.Location = new Point(12, 24);
            gitStatus.AutoSize = true;
            gitStatus.Location = new Point(12, 50);
            vsLink.Text = "Download Visual Studio Build Tools";
            vsLink.AutoSize = true;
            vsLink.Location = new Point(420, 24);
            vsLink.LinkClicked += delegate { Open("https://aka.ms/vs/17/release/vs_BuildTools.exe"); };
            gitLink.Text = "Download Git";
            gitLink.AutoSize = true;
            gitLink.Location = new Point(420, 50);
            gitLink.LinkClicked += delegate { Open("https://git-scm.com/download/win"); };
            Button recheck = new Button();
            recheck.Text = "Check again";
            recheck.AutoSize = true;
            recheck.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            recheck.Location = new Point(600, 44);
            recheck.Click += delegate { CheckRequirements(); UpdateButtons(); };
            needs.Controls.Add(vsStatus);
            needs.Controls.Add(gitStatus);
            needs.Controls.Add(vsLink);
            needs.Controls.Add(gitLink);
            needs.Controls.Add(recheck);
            needs.Resize += delegate { recheck.Left = needs.Width - recheck.Width - 10; };

            FlowLayoutPanel actions = new FlowLayoutPanel();
            actions.AutoSize = true;
            actions.Dock = DockStyle.Fill;
            installButton.Text = "Install / update the game";
            installButton.AutoSize = true;
            installButton.Padding = new Padding(10, 4, 10, 4);
            installButton.Click += delegate { StartBuild(); };
            cancelButton.Text = "Cancel";
            cancelButton.AutoSize = true;
            cancelButton.Padding = new Padding(6, 4, 6, 4);
            cancelButton.Click += delegate { CancelBuild(); };
            Label hint = new Label();
            hint.Text = "The first time downloads libraries and takes 15-40 minutes (about 3 GB of disk).";
            hint.AutoSize = true;
            hint.Margin = new Padding(10, 10, 3, 3);
            actions.Controls.Add(installButton);
            actions.Controls.Add(cancelButton);
            actions.Controls.Add(hint);

            stepLabel.AutoSize = true;
            stepLabel.Margin = new Padding(3, 6, 3, 2);
            progress.Dock = DockStyle.Fill;
            progress.Maximum = 1000;

            logBox.Multiline = true;
            logBox.ReadOnly = true;
            logBox.ScrollBars = ScrollBars.Vertical;
            logBox.Dock = DockStyle.Fill;
            logBox.Font = new Font("Consolas", 8.5f);
            logBox.BackColor = Color.White;

            Control[] rows = { discLabel, discRow, needs, actions, stepLabel, progress, logBox };
            table.RowCount = rows.Length;
            for (int i = 0; i < rows.Length; i++)
            {
                table.RowStyles.Add(rows[i] == logBox ? new RowStyle(SizeType.Percent, 100f) : new RowStyle(SizeType.AutoSize));
                table.Controls.Add(rows[i], 0, i);
            }
            page.Controls.Add(table);
        }

        private void BuildSettingsPage(TabPage page)
        {
            TableLayoutPanel table = new TableLayoutPanel();
            table.Dock = DockStyle.Fill;
            table.AutoScroll = true;
            table.Padding = new Padding(10);
            table.ColumnCount = 2;
            table.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 170f));
            table.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100f));

            Row(table, "Graphics renderer", renderer);
            Row(table, "Window size", resolution);
            fullscreen.Text = "Borderless fullscreen (F11 switches in game)";
            fullscreen.AutoSize = true;
            Row(table, "", fullscreen);
            vsync.Text = "V-sync";
            vsync.AutoSize = true;
            Row(table, "", vsync);
            Row(table, "Frame rate on screen", fpsCap);
            Row(table, "Frame generation", frameGen);
            Label note = new Label();
            note.Text = "Frame generation makes in-between pictures (F4 switches it in game). It adds input delay, " +
                        "controls don't respond faster, and fast motion can blur - at 144 noticeably (known issue).";
            note.ForeColor = Color.DimGray;
            note.AutoSize = true;
            note.MaximumSize = new Size(500, 0);
            Row(table, "", note);
            Row(table, "Aspect ratio", aspect);
            Row(table, "Upscaling filter", filter);
            Row(table, "FSR sharpness", Slider(sharpness, sharpnessValue, 0, 20, delegate
            {
                return (sharpness.Value / 10.0).ToString("0.0", CultureInfo.InvariantCulture) + "  (0 = sharpest)";
            }));
            Row(table, "Volume", Slider(volume, volumeValue, 0, 100, delegate { return volume.Value + "%"; }));
            rumble.Text = "Controller rumble";
            rumble.AutoSize = true;
            Row(table, "", rumble);
            keyboard.Text = "Keyboard controls (a controller works either way)";
            keyboard.AutoSize = true;
            Row(table, "", keyboard);
            Row(table, "", new Label()); // takes up the leftover height, so the rows above keep their size
            page.Controls.Add(table);
        }

        private static void Row(TableLayoutPanel table, string text, Control control)
        {
            int row = table.RowCount++;
            table.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            Label label = new Label();
            label.Text = text;
            label.AutoSize = true;
            label.Anchor = AnchorStyles.Left;
            control.Anchor = AnchorStyles.Left;
            control.Margin = new Padding(3, 4, 3, 4);
            table.Controls.Add(label, 0, row);
            table.Controls.Add(control, 1, row);
        }

        private delegate string Describe();

        private static Control Slider(TrackBar bar, Label value, int min, int max, Describe describe)
        {
            FlowLayoutPanel panel = new FlowLayoutPanel();
            panel.AutoSize = true;
            panel.WrapContents = false;
            bar.Minimum = min;
            bar.Maximum = max;
            bar.AutoSize = false;
            bar.Size = new Size(300, 30);
            bar.TickFrequency = Math.Max(1, (max - min) / 10);
            value.AutoSize = true;
            value.Margin = new Padding(8, 8, 3, 3);
            bar.ValueChanged += delegate { value.Text = describe(); };
            value.Text = describe();
            panel.Controls.Add(bar);
            panel.Controls.Add(value);
            return panel;
        }

        private static LinkLabel MakeLink(string text, LinkLabelLinkClickedEventHandler clicked)
        {
            LinkLabel link = new LinkLabel();
            link.Text = text;
            link.AutoSize = true;
            link.LinkClicked += clicked;
            return link;
        }

        // --- Settings -------------------------------------------------------------------------------------------
        internal void LoadSettings()
        {
            IniFile ini = IniFile.Load(iniPath);
            isoBox.Text = ini.Get("paths", "iso", "");
            renderer.Value = ini.Get("video", "renderer", "gpu");
            resolution.Value = ini.Get("video", "window_width", "1920") + "x" + ini.Get("video", "window_height", "1080");
            fullscreen.Checked = IsTrue(ini.Get("video", "fullscreen", "false"));
            vsync.Checked = IsTrue(ini.Get("video", "vsync", "true"));
            fpsCap.Value = ini.Get("video", "fps_cap", "60");
            frameGen.Value = ini.Get("video", "frame_gen", "off");
            aspect.Value = ini.Get("video", "aspect", "original");
            filter.Value = ini.Get("video", "filter", "fsr1");
            sharpness.Value = Clamp((int)Math.Round(Number(ini.Get("video", "fsr_sharpness", "0.25"), 0.25) * 10), 0, 20);
            volume.Value = Clamp((int)Math.Round(Number(ini.Get("audio", "master_volume", "1"), 1.0) * 100), 0, 100);
            rumble.Checked = IsTrue(ini.Get("input", "rumble", "true"));
            keyboard.Checked = IsTrue(ini.Get("input", "keyboard", "true"));
        }

        internal void SaveSettings()
        {
            IniFile ini = IniFile.Load(iniPath);
            if (isoBox.Text.Trim().Length > 0 && File.Exists(isoBox.Text.Trim()))
                ini.Set("paths", "iso", Path.GetFullPath(isoBox.Text.Trim()));
            ini.Set("video", "renderer", renderer.Value);
            string[] size = resolution.Value.Split('x');
            if (size.Length == 2)
            {
                ini.Set("video", "window_width", size[0]);
                ini.Set("video", "window_height", size[1]);
            }
            ini.Set("video", "fullscreen", fullscreen.Checked ? "true" : "false");
            ini.Set("video", "vsync", vsync.Checked ? "true" : "false");
            ini.Set("video", "fps_cap", fpsCap.Value);
            ini.Set("video", "frame_gen", frameGen.Value);
            ini.Set("video", "aspect", aspect.Value);
            ini.Set("video", "filter", filter.Value);
            // Keep the file's value unless the slider moved away from it (the slider steps in 0.1).
            double oldSharpness = Number(ini.Get("video", "fsr_sharpness", "0.25"), 0.25);
            if ((int)Math.Round(oldSharpness * 10) != sharpness.Value)
                ini.Set("video", "fsr_sharpness", (sharpness.Value / 10.0).ToString("0.0#", CultureInfo.InvariantCulture));
            ini.Set("audio", "master_volume", (volume.Value / 100.0).ToString("0.##", CultureInfo.InvariantCulture));
            ini.Set("input", "rumble", rumble.Checked ? "true" : "false");
            ini.Set("input", "keyboard", keyboard.Checked ? "true" : "false");
            ini.Save(iniPath);
        }

        private static bool IsTrue(string value)
        {
            string v = value.Trim().ToLowerInvariant();
            return v == "true" || v == "1" || v == "yes" || v == "on";
        }

        private static double Number(string text, double fallback)
        {
            double value;
            return double.TryParse(text, NumberStyles.Float, CultureInfo.InvariantCulture, out value) ? value : fallback;
        }

        private static int Clamp(int value, int min, int max)
        {
            return Math.Max(min, Math.Min(max, value));
        }

        // --- Requirements ---------------------------------------------------------------------------------------
        private bool hasVisualStudio;
        private bool hasGit;

        private void CheckRequirements()
        {
            string vswhere = Path.Combine(Environment.GetEnvironmentVariable("ProgramFiles(x86)") ?? @"C:\Program Files (x86)",
                @"Microsoft Visual Studio\Installer\vswhere.exe");
            string output = File.Exists(vswhere)
                ? RunForOutput(vswhere, "-latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 " +
                                   "Microsoft.VisualStudio.Component.VC.CMake.Project -property installationPath")
                : null;
            hasVisualStudio = !string.IsNullOrWhiteSpace(output);
            hasGit = RunForOutput("git", "--version") != null;
            Show(vsStatus, hasVisualStudio, "Visual Studio C++ build tools with CMake");
            Show(gitStatus, hasGit, "Git");
            vsLink.Visible = !hasVisualStudio;
            gitLink.Visible = !hasGit;
        }

        private static void Show(Label label, bool found, string what)
        {
            label.Text = (found ? "Found:    " : "Missing:  ") + what;
            label.ForeColor = found ? Color.DarkGreen : Color.Firebrick;
        }

        private static string RunForOutput(string program, string arguments)
        {
            try
            {
                ProcessStartInfo info = new ProcessStartInfo(program, arguments);
                info.UseShellExecute = false;
                info.RedirectStandardOutput = true;
                info.CreateNoWindow = true;
                using (Process process = Process.Start(info))
                {
                    string output = process.StandardOutput.ReadToEnd();
                    process.WaitForExit(10000);
                    return process.ExitCode == 0 ? output : null;
                }
            }
            catch (Exception)
            {
                return null;
            }
        }

        // --- Building -------------------------------------------------------------------------------------------
        private void BrowseIso()
        {
            using (OpenFileDialog dialog = new OpenFileDialog())
            {
                dialog.Title = "Your God of War II disc image";
                dialog.Filter = "Disc images (*.iso)|*.iso|All files|*.*";
                if (File.Exists(isoBox.Text))
                    dialog.InitialDirectory = Path.GetDirectoryName(isoBox.Text);
                if (dialog.ShowDialog(this) == DialogResult.OK)
                    isoBox.Text = dialog.FileName;
            }
        }

        private void StartBuild()
        {
            string iso = isoBox.Text.Trim().Trim('"');
            if (!File.Exists(iso))
            {
                MessageBox.Show(this, "Choose your God of War II disc image first.", Text, MessageBoxButtons.OK,
                    MessageBoxIcon.Information);
                return;
            }
            CheckRequirements();
            if (!hasVisualStudio || !hasGit)
            {
                MessageBox.Show(this, "Install the missing tools first (links on this page). In the Visual Studio installer " +
                    "choose 'Desktop development with C++'.", Text, MessageBoxButtons.OK, MessageBoxIcon.Information);
                return;
            }
            string script = Path.Combine(root, @"scripts\build.ps1");
            if (!File.Exists(script))
            {
                MessageBox.Show(this, "scripts\\build.ps1 is missing. Keep the launcher in the folder it came in.", Text,
                    MessageBoxButtons.OK, MessageBoxIcon.Error);
                return;
            }
            if (root.Length > 90)
            {
                MessageBox.Show(this, "This folder's path is long, and the build can hit Windows' path limit. " +
                    "Move the whole folder somewhere short, such as C:\\GoW2Recomp.", Text, MessageBoxButtons.OK,
                    MessageBoxIcon.Warning);
                return;
            }
            SaveSettings();

            string powershell = Path.Combine(Environment.SystemDirectory, @"WindowsPowerShell\v1.0\powershell.exe");
            ProcessStartInfo info = new ProcessStartInfo(powershell,
                "-NoProfile -ExecutionPolicy Bypass -File \"" + script + "\" -Iso \"" + Path.GetFullPath(iso) + "\"");
            info.WorkingDirectory = root;
            info.UseShellExecute = false;
            info.CreateNoWindow = true;
            info.RedirectStandardOutput = true;
            info.RedirectStandardError = true;

            Directory.CreateDirectory(installDir);
            buildLog = new StreamWriter(Path.Combine(installDir, "build.log"), false, new UTF8Encoding(false));
            logBox.Clear();
            progress.Value = 0;
            stepLabel.Text = "Starting...";
            cancelled = false;

            build = new Process();
            build.StartInfo = info;
            build.EnableRaisingEvents = true;
            build.OutputDataReceived += delegate(object s, DataReceivedEventArgs e) { OnBuildLine(e.Data); };
            build.ErrorDataReceived += delegate(object s, DataReceivedEventArgs e) { OnBuildLine(e.Data); };
            build.Exited += delegate
            {
                build.WaitForExit(); // let the remaining output arrive
                int code = build.ExitCode;
                if (IsHandleCreated)
                    BeginInvoke(new MethodInvoker(delegate { OnBuildFinished(code); }));
            };
            try
            {
                build.Start();
            }
            catch (Exception error)
            {
                build = null;
                buildLog.Close();
                MessageBox.Show(this, "Could not start the build: " + error.Message, Text, MessageBoxButtons.OK, MessageBoxIcon.Error);
                return;
            }
            build.BeginOutputReadLine();
            build.BeginErrorReadLine();
            UpdateButtons();
        }

        private static readonly Regex StepLine = new Regex(@"^==> \[(\d+)/(\d+)\] (.*)$");
        private static readonly Regex NinjaLine = new Regex(@"^\[(\d+)/(\d+)\] ");
        private int step, steps = 6;

        private void OnBuildLine(string line)
        {
            if (line == null)
                return;
            line = Regex.Replace(line, "\x1b\\[[0-9;]*m", "");
            lock (this)
            {
                if (buildLog != null)
                {
                    buildLog.WriteLine(line);
                    buildLog.Flush();
                }
            }
            if (!IsHandleCreated)
                return;
            BeginInvoke(new MethodInvoker(delegate
            {
                Match m = StepLine.Match(line.Trim());
                if (m.Success)
                {
                    step = int.Parse(m.Groups[1].Value);
                    steps = int.Parse(m.Groups[2].Value);
                    stepLabel.Text = "Step " + step + " of " + steps + ": " + m.Groups[3].Value;
                    progress.Value = Clamp((step - 1) * 1000 / steps, 0, 1000);
                }
                else if (step == steps && (m = NinjaLine.Match(line)).Success)
                {
                    double part = double.Parse(m.Groups[1].Value) / Math.Max(1.0, double.Parse(m.Groups[2].Value));
                    progress.Value = Clamp((int)(((step - 1) + part) * 1000 / steps), progress.Value, 1000);
                }
                if (logBox.TextLength > 200000)
                    logBox.Text = logBox.Text.Substring(logBox.TextLength - 100000);
                logBox.AppendText(line + Environment.NewLine);
            }));
        }

        private void OnBuildFinished(int code)
        {
            lock (this)
            {
                if (buildLog != null)
                    buildLog.Close();
                buildLog = null;
            }
            build = null;
            if (code == 0)
            {
                progress.Value = 1000;
                stepLabel.Text = "The game is installed. Press Play.";
            }
            else
            {
                stepLabel.Text = cancelled ? "Cancelled." : "The build failed. The last lines below say why (full log: install\\build.log).";
            }
            LoadSettings();
            UpdateButtons();
            if (installTestResult != null)
            {
                File.WriteAllText(installTestResult, "exit=" + code + Environment.NewLine + "status=" + stepLabel.Text +
                    Environment.NewLine + "progress=" + progress.Value + Environment.NewLine + "play=" + playButton.Enabled +
                    Environment.NewLine);
                Close();
            }
        }

        private void CancelBuild()
        {
            if (build == null)
                return;
            cancelled = true;
            try
            {
                // The script starts compilers of its own; stop the whole tree.
                ProcessStartInfo info = new ProcessStartInfo("taskkill", "/PID " + build.Id + " /T /F");
                info.UseShellExecute = false;
                info.CreateNoWindow = true;
                Process.Start(info);
            }
            catch (Exception)
            {
            }
        }

        private void OnClosing(object sender, FormClosingEventArgs e)
        {
            if (build != null)
            {
                if (MessageBox.Show(this, "The game is still being built. Stop and close?", Text, MessageBoxButtons.YesNo,
                        MessageBoxIcon.Question) != DialogResult.Yes)
                {
                    e.Cancel = true;
                    return;
                }
                CancelBuild();
            }
            else if (File.Exists(iniPath))
            {
                SaveSettings();
            }
        }

        // --- Playing --------------------------------------------------------------------------------------------
        private string GameExe { get { return Path.Combine(installDir, "GoW2Recomp.exe"); } }

        private void UpdateButtons()
        {
            bool building = build != null;
            installButton.Enabled = !building;
            cancelButton.Visible = building;
            playButton.Enabled = !building && File.Exists(GameExe);
            if (!building && string.IsNullOrEmpty(stepLabel.Text))
                stepLabel.Text = File.Exists(GameExe)
                    ? "The game is installed. Press Play."
                    : "Choose your disc image, then press Install.";
        }

        private void Play()
        {
            if (!File.Exists(GameExe))
                return;
            SaveSettings();
            try
            {
                ProcessStartInfo info = new ProcessStartInfo(GameExe);
                info.WorkingDirectory = installDir;
                info.UseShellExecute = false;
                Process game = Process.Start(info);
                WindowState = FormWindowState.Minimized;
                game.EnableRaisingEvents = true;
                game.Exited += delegate
                {
                    if (IsHandleCreated)
                        BeginInvoke(new MethodInvoker(delegate
                        {
                            WindowState = FormWindowState.Normal;
                            LoadSettings();
                        }));
                };
            }
            catch (Exception error)
            {
                MessageBox.Show(this, "Could not start the game: " + error.Message, Text, MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }

        private void Open(string target)
        {
            try
            {
                Process.Start(target);
            }
            catch (Exception error)
            {
                MessageBox.Show(this, "Could not open " + target + ": " + error.Message, Text);
            }
        }

        private static string Version()
        {
            Version v = Assembly.GetExecutingAssembly().GetName().Version;
            return v.Major + "." + v.Minor + "." + v.Build;
        }

        // --- Test hooks -----------------------------------------------------------------------------------------
        // Renders only this window to PNG files (no screen capture), for checking the layout.
        internal void SaveScreenshots(string prefix)
        {
            ShowInTaskbar = false;
            StartPosition = FormStartPosition.Manual;
            Location = new Point(-4000, -4000);
            Show();
            for (int i = 0; i < tabs.TabPages.Count; i++)
            {
                tabs.SelectedIndex = i;
                Application.DoEvents();
                using (Bitmap bitmap = new Bitmap(Width, Height))
                {
                    DrawToBitmap(bitmap, new Rectangle(0, 0, Width, Height));
                    bitmap.Save(prefix + "_" + tabs.TabPages[i].Text.ToLowerInvariant() + ".png", ImageFormat.Png);
                }
            }
            Close();
        }

        // Presses Install off screen and, when the build ends, writes the outcome to install-test.txt.
        internal void PrepareInstallTest(string iso)
        {
            installTestResult = Path.Combine(root, "install-test.txt");
            ShowInTaskbar = false;
            StartPosition = FormStartPosition.Manual;
            Location = new Point(-4000, -4000);
            isoBox.Text = iso;
            Shown += delegate
            {
                StartBuild();
                if (build == null)
                {
                    File.WriteAllText(installTestResult, "exit=not-started" + Environment.NewLine);
                    Close();
                }
            };
        }

        // Changes every setting, saves, reloads in a second window and compares.
        internal static int SelfTest(string folder)
        {
            string ini = Path.Combine(folder, @"install\gow2recomp.ini");
            Directory.CreateDirectory(Path.GetDirectoryName(ini));
            File.WriteAllText(ini, "; my comment\r\n[paths]\r\niso = \r\ngame_dir = X\r\n\r\n[video]\r\n; keep me\r\n" +
                "window_width = 800\r\nwindow_height = 600\r\nfsr_sharpness = 0.25\r\nunknown_key = 7\r\n\r\n[keyboard]\r\ncross = Space\r\n");
            LauncherForm first = new LauncherForm(folder);
            List<string> failures = new List<string>();
            if (first.resolution.Value != "800x600") failures.Add("custom size not kept: " + first.resolution.Value);
            first.renderer.Value = "software";
            first.resolution.Value = "2560x1440";
            first.fullscreen.Checked = true;
            first.vsync.Checked = false;
            first.fpsCap.Value = "144";
            first.frameGen.Value = "max";
            first.aspect.Value = "stretch";
            first.filter.Value = "bilinear";
            first.volume.Value = 40;
            first.rumble.Checked = false;
            first.keyboard.Checked = false;
            first.SaveSettings();
            LauncherForm second = new LauncherForm(folder);
            if (second.renderer.Value != "software") failures.Add("renderer");
            if (second.resolution.Value != "2560x1440") failures.Add("resolution");
            if (!second.fullscreen.Checked || second.vsync.Checked) failures.Add("fullscreen/vsync");
            if (second.fpsCap.Value != "144" || second.frameGen.Value != "max") failures.Add("frame rate");
            if (second.aspect.Value != "stretch" || second.filter.Value != "bilinear") failures.Add("aspect/filter");
            if (second.volume.Value != 40 || second.rumble.Checked || second.keyboard.Checked) failures.Add("audio/input");
            string text = File.ReadAllText(ini);
            foreach (string kept in new string[] { "; my comment", "; keep me", "unknown_key = 7", "cross = Space",
                                                   "game_dir = X", "fsr_sharpness = 0.25" })
                if (text.IndexOf(kept, StringComparison.Ordinal) < 0) failures.Add("lost: " + kept);
            File.WriteAllText(Path.Combine(folder, "selftest.txt"),
                failures.Count == 0 ? "PASS" + Environment.NewLine + text : "FAIL " + string.Join(", ", failures.ToArray()) + Environment.NewLine + text);
            return failures.Count == 0 ? 0 : 1;
        }
    }

    internal static class Program
    {
        [DllImport("user32.dll")]
        private static extern bool SetProcessDPIAware();

        [STAThread]
        private static int Main(string[] args)
        {
            SetProcessDPIAware();
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            string root = Path.GetDirectoryName(Application.ExecutablePath);
            if (args.Length == 2 && args[0] == "--selftest")
                return LauncherForm.SelfTest(Path.GetFullPath(args[1]));
            if (args.Length >= 2 && args[0] == "--screenshot")
            {
                LauncherForm form = new LauncherForm(args.Length > 2 ? Path.GetFullPath(args[2]) : root);
                form.SaveScreenshots(Path.GetFullPath(args[1]));
                return 0;
            }
            if (args.Length == 2 && args[0] == "--install-test")
            {
                LauncherForm form = new LauncherForm(root);
                form.PrepareInstallTest(Path.GetFullPath(args[1]));
                Application.Run(form);
                return 0;
            }
            Application.Run(new LauncherForm(root));
            return 0;
        }
    }
}
