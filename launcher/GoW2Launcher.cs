// God of War II PC Recomp - launcher: checks the player's own disc, sets the game up from it, edits the settings,
// adds a desktop shortcut and starts the game. Built with the C# compiler that ships with Windows (.NET Framework,
// C# 5), so it runs on a PC before anything has been built. See scripts/build-launcher.ps1.
//
// SPDX-License-Identifier: GPL-3.0-or-later
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Drawing.Text;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Windows.Forms;

[assembly: AssemblyTitle("God of War II PC Recomp - Launcher")]
[assembly: AssemblyProduct("GoW2 Recomp")]
[assembly: AssemblyVersion("0.1.1.0")]
[assembly: AssemblyFileVersion("0.1.1.0")]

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

    // Reads the disc image's boot executable and compares its SHA-256 with the dumps the installer accepts
    // (common/include/gow2/known_dumps.h), so the player knows straight away whether the disc will work.
    internal sealed class DiscCheck
    {
        public bool Ok;
        public string Message;

        private const int Sector = 2048;

        public static DiscCheck Run(string iso, string root)
        {
            DiscCheck result = new DiscCheck();
            try
            {
                result.Message = Verify(iso, root, out result.Ok);
            }
            catch (Exception error)
            {
                result.Ok = false;
                result.Message = "Could not read the disc image: " + error.Message;
            }
            return result;
        }

        private static string Verify(string iso, string root, out bool ok)
        {
            ok = false;
            if (string.IsNullOrEmpty(iso))
                return "Choose your God of War II disc image (.iso).";
            if (!File.Exists(iso))
                return "The disc image isn't there any more. Choose it again.";
            using (FileStream file = new FileStream(iso, FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 16))
            {
                byte[] volume = ReadAt(file, 16L * Sector, Sector);
                if (volume[0] != 1 || Encoding.ASCII.GetString(volume, 1, 5) != "CD001")
                    return "This isn't a disc image (no ISO 9660 volume).";
                uint dirLba = U32(volume, 156 + 2), dirSize = U32(volume, 156 + 10);

                uint lba, size;
                bool isDir;
                if (!Find(file, dirLba, dirSize, "SYSTEM.CNF", out lba, out size, out isDir) || isDir)
                    return "No SYSTEM.CNF on this disc. Is it a PS2 game?";
                string cnf = Encoding.ASCII.GetString(ReadAt(file, (long)lba * Sector, (int)Math.Min(size, 4096u)));
                Match boot = Regex.Match(cnf, @"BOOT2\s*=\s*cdrom0:\\?([^\r\n;]+)");
                if (!boot.Success)
                    return "This disc has no PS2 boot program.";
                string bootPath = boot.Groups[1].Value.Trim();
                string bootName = bootPath;
                foreach (string part in bootPath.Split('\\', '/'))
                {
                    if (part.Length == 0)
                        continue;
                    if (!Find(file, dirLba, dirSize, part, out lba, out size, out isDir))
                        return "The boot program " + bootPath + " is missing (bad dump?).";
                    dirLba = lba;
                    dirSize = size;
                    bootName = part;
                }
                if (isDir || size < 4 || size > 64u << 20)
                    return "The boot program " + bootPath + " is unreadable (bad dump?).";
                byte[] elf = ReadAt(file, (long)lba * Sector, (int)size);
                if (elf[0] != 0x7f || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F')
                    return "The boot program " + bootPath + " is damaged (bad dump?).";
                string hash;
                using (SHA256 sha = SHA256.Create())
                    hash = BitConverter.ToString(sha.ComputeHash(elf)).Replace("-", "").ToLowerInvariant();

                string known = Path.Combine(root, @"common\include\gow2\known_dumps.h");
                if (!File.Exists(known))
                    return "Can't check the disc: common\\include\\gow2\\known_dumps.h is missing from this folder.";
                MatchCollection dumps = Regex.Matches(File.ReadAllText(known),
                    "KnownDump\\{\\s*\"([^\"]+)\",\\s*\"([^\"]+)\",\\s*\"([^\"]+)\",\\s*\"([0-9a-f]{64})\",\\s*\"[^\"]*\",\\s*(true|false)\\s*\\}");
                foreach (Match dump in dumps)
                {
                    if (dump.Groups[4].Value != hash)
                        continue;
                    string region = dump.Groups[3].Value;
                    int paren = region.IndexOf(" (");
                    if (paren > 0)
                        region = region.Substring(0, paren);
                    if (dump.Groups[5].Value != "true")
                        return "God of War II " + dump.Groups[1].Value + " (" + region + ") isn't supported yet.";
                    ok = true;
                    return "God of War II  \u00b7  " + region + "  \u00b7  " + dump.Groups[1].Value + "  \u00b7  verified";
                }
                foreach (Match dump in dumps)
                    if (string.Equals(dump.Groups[2].Value, bootName, StringComparison.OrdinalIgnoreCase))
                        return "Looks like " + dump.Groups[1].Value + ", but the game files differ (bad or modified dump?).";
                return "Not a supported God of War II disc (boot program " + bootName + ").";
            }
        }

        private static bool Find(FileStream file, uint dirLba, uint dirSize, string name, out uint lba, out uint size,
                                 out bool isDir)
        {
            lba = size = 0;
            isDir = false;
            byte[] dir = ReadAt(file, (long)dirLba * Sector, (int)Math.Min(dirSize, 1u << 20));
            int pos = 0;
            while (pos < dir.Length)
            {
                int length = dir[pos];
                if (length == 0)
                {
                    pos = (pos / Sector + 1) * Sector; // records don't cross sectors
                    continue;
                }
                int nameLength = pos + 33 <= dir.Length ? dir[pos + 32] : 0;
                if (length < 34 || pos + 33 + nameLength > dir.Length)
                    break;
                string entry = Encoding.ASCII.GetString(dir, pos + 33, nameLength);
                int version = entry.IndexOf(';');
                if (version >= 0)
                    entry = entry.Substring(0, version);
                entry = entry.TrimEnd('.');
                if (string.Equals(entry, name, StringComparison.OrdinalIgnoreCase))
                {
                    lba = U32(dir, pos + 2);
                    size = U32(dir, pos + 10);
                    isDir = (dir[pos + 25] & 2) != 0;
                    return true;
                }
                pos += length;
            }
            return false;
        }

        private static byte[] ReadAt(FileStream file, long offset, int count)
        {
            byte[] buffer = new byte[count];
            file.Position = offset;
            int read = 0;
            while (read < count)
            {
                int n = file.Read(buffer, read, count - read);
                if (n <= 0)
                    throw new EndOfStreamException("the file ends early");
                read += n;
            }
            return buffer;
        }

        private static uint U32(byte[] b, int o)
        {
            return (uint)(b[o] | b[o + 1] << 8 | b[o + 2] << 16 | b[o + 3] << 24);
        }
    }

    // The desktop shortcut starts the game directly, with the settings the launcher saved next to it.
    internal static class Shortcut
    {
        public static string DesktopPath
        {
            get
            {
                return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory),
                    "God of War II.lnk");
            }
        }

        public static void Create(string lnkPath, string gameExe, string iconSource)
        {
            Type shellType = Type.GetTypeFromProgID("WScript.Shell");
            object shell = Activator.CreateInstance(shellType);
            try
            {
                object link = shellType.InvokeMember("CreateShortcut", BindingFlags.InvokeMethod, null, shell,
                    new object[] { lnkPath });
                try
                {
                    Type linkType = link.GetType();
                    Set(linkType, link, "TargetPath", gameExe);
                    Set(linkType, link, "WorkingDirectory", Path.GetDirectoryName(gameExe));
                    Set(linkType, link, "IconLocation", iconSource + ",0");
                    Set(linkType, link, "Description", "God of War II - PC Recomp");
                    linkType.InvokeMember("Save", BindingFlags.InvokeMethod, null, link, null);
                }
                finally
                {
                    Marshal.ReleaseComObject(link);
                }
            }
            finally
            {
                Marshal.ReleaseComObject(shell);
            }
        }

        // Only removes a shortcut that starts this game.
        public static void Remove(string lnkPath)
        {
            if (!File.Exists(lnkPath))
                return;
            Type shellType = Type.GetTypeFromProgID("WScript.Shell");
            object shell = Activator.CreateInstance(shellType);
            try
            {
                object link = shellType.InvokeMember("CreateShortcut", BindingFlags.InvokeMethod, null, shell,
                    new object[] { lnkPath });
                string target = (string)link.GetType().InvokeMember("TargetPath", BindingFlags.GetProperty, null, link, null);
                Marshal.ReleaseComObject(link);
                if (target != null && target.EndsWith("GoW2Recomp.exe", StringComparison.OrdinalIgnoreCase))
                    File.Delete(lnkPath);
            }
            finally
            {
                Marshal.ReleaseComObject(shell);
            }
        }

        private static void Set(Type type, object target, string property, string value)
        {
            type.InvokeMember(property, BindingFlags.SetProperty, null, target, new object[] { value });
        }
    }

    // --- Look ------------------------------------------------------------------------------------------------------
    internal static class Ui
    {
        public static float Scale = 1f;

        public static readonly Color Text = Color.FromArgb(238, 230, 216);
        public static readonly Color Dim = Color.FromArgb(172, 164, 152);
        public static readonly Color Faint = Color.FromArgb(124, 118, 110);
        public static readonly Color Red = Color.FromArgb(178, 30, 22);
        public static readonly Color RedHot = Color.FromArgb(214, 46, 32);
        public static readonly Color Gold = Color.FromArgb(214, 168, 88);
        public static readonly Color Good = Color.FromArgb(128, 204, 120);
        public static readonly Color Bad = Color.FromArgb(240, 110, 88);
        public static readonly Color Field = Color.FromArgb(20, 18, 17);
        public static readonly Color LogBack = Color.FromArgb(14, 13, 12);

        public static Font Brand, Tag, Caption, Body, Small, ButtonFont, PlayFont, Mono;

        // Scale for the screen's DPI, shrunk if the window wouldn't fit. Call before making any control.
        public static void Setup(float width, float height)
        {
            float dpi;
            using (Graphics g = Graphics.FromHwnd(IntPtr.Zero))
                dpi = g.DpiX;
            Rectangle work = Screen.PrimaryScreen.WorkingArea;
            float scale = Math.Min(dpi / 96f, Math.Min(work.Width * 0.96f / width, work.Height * 0.96f / height));
            Init(Math.Max(0.75f, scale));
        }

        private static void Init(float scale)
        {
            Scale = scale;
            Brand = Px("Palatino Linotype", 38, FontStyle.Bold);
            Tag = Px("Segoe UI Semibold", 12, FontStyle.Regular);
            Caption = Px("Segoe UI Semibold", 11, FontStyle.Regular);
            Body = Px("Segoe UI", 13.5f, FontStyle.Regular);
            Small = Px("Segoe UI", 12, FontStyle.Regular);
            ButtonFont = Px("Segoe UI Semibold", 12.5f, FontStyle.Regular);
            PlayFont = Px("Palatino Linotype", 24, FontStyle.Bold);
            Mono = Px("Consolas", 12, FontStyle.Regular);
        }

        public static int S(float v) { return (int)Math.Round(v * Scale); }

        public static Rectangle R(float x, float y, float w, float h) { return new Rectangle(S(x), S(y), S(w), S(h)); }

        private static Font Px(string face, float px, FontStyle style)
        {
            return new Font(face, px * Scale, style, GraphicsUnit.Pixel);
        }

        public static Color Alpha(int a, Color c) { return Color.FromArgb(a, c.R, c.G, c.B); }

        private static readonly StringFormat Tight = MakeTight();

        private static StringFormat MakeTight()
        {
            StringFormat format = (StringFormat)StringFormat.GenericTypographic.Clone();
            format.FormatFlags |= StringFormatFlags.MeasureTrailingSpaces;
            return format;
        }

        // Letter-spaced text (GDI+ has no tracking of its own); x and y in pixels.
        public static float SpacedWidth(Graphics g, string text, Font font, float spacing)
        {
            float width = 0;
            foreach (char c in text)
                width += g.MeasureString(c.ToString(), font, PointF.Empty, Tight).Width + spacing;
            return Math.Max(0, width - spacing);
        }

        public static void Spaced(Graphics g, string text, Font font, Color color, float x, float y, float spacing)
        {
            TextRenderingHint old = g.TextRenderingHint;
            g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
            using (SolidBrush brush = new SolidBrush(color))
                foreach (char c in text)
                {
                    string s = c.ToString();
                    g.DrawString(s, font, brush, x, y, Tight);
                    x += g.MeasureString(s, font, PointF.Empty, Tight).Width + spacing;
                }
            g.TextRenderingHint = old;
        }

        public const TextFormatFlags Keep = TextFormatFlags.PreserveGraphicsClipping |
                                            TextFormatFlags.PreserveGraphicsTranslateTransform | TextFormatFlags.NoPrefix;

        public static void Write(Graphics g, string text, Font font, Color color, Rectangle box, TextFormatFlags flags)
        {
            TextRenderer.DrawText(g, text, font, box, color, flags | Keep);
        }

        public static void Fill(Graphics g, Color color, Rectangle box)
        {
            using (SolidBrush brush = new SolidBrush(color))
                g.FillRectangle(brush, box);
        }

        public static void Frame(Graphics g, Color color, Rectangle box)
        {
            using (Pen pen = new Pen(color))
                g.DrawRectangle(pen, box.X, box.Y, box.Width - 1, box.Height - 1);
        }

        public static void Chevron(Graphics g, Color color, float cx, float cy, float size, bool right)
        {
            using (Pen pen = new Pen(color, Math.Max(1.5f, 1.6f * Scale)))
            {
                pen.StartCap = pen.EndCap = LineCap.Round;
                float d = right ? size * 0.5f : -size * 0.5f;
                g.DrawLines(pen, new PointF[] {
                    new PointF(cx - d, cy - size), new PointF(cx + d, cy), new PointF(cx - d, cy + size) });
            }
        }
    }

    // Owner-drawn controls painted over the artwork (their background is the form's).
    internal class Widget : Control
    {
        protected bool hot, pressed;

        public Widget()
        {
            SetStyle(ControlStyles.SupportsTransparentBackColor | ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint |
                     ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            BackColor = Color.Transparent;
            ForeColor = Ui.Text;
            Cursor = Cursors.Hand;
        }

        protected override void OnMouseEnter(EventArgs e) { hot = true; Invalidate(); base.OnMouseEnter(e); }
        protected override void OnMouseLeave(EventArgs e) { hot = pressed = false; Invalidate(); base.OnMouseLeave(e); }
        protected override void OnEnabledChanged(EventArgs e) { Invalidate(); base.OnEnabledChanged(e); }
        protected override void OnGotFocus(EventArgs e) { Invalidate(); base.OnGotFocus(e); }
        protected override void OnLostFocus(EventArgs e) { Invalidate(); base.OnLostFocus(e); }
        protected override void OnTextChanged(EventArgs e) { Invalidate(); base.OnTextChanged(e); }

        protected override void OnMouseDown(MouseEventArgs e)
        {
            if (e.Button == MouseButtons.Left)
            {
                pressed = true;
                Focus();
                Invalidate();
            }
            base.OnMouseDown(e);
        }

        protected override void OnMouseUp(MouseEventArgs e)
        {
            pressed = false;
            Invalidate();
            base.OnMouseUp(e);
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            if (e.KeyCode == Keys.Space || e.KeyCode == Keys.Enter)
                Activate();
            base.OnKeyDown(e);
        }

        protected virtual void Activate() { OnClick(EventArgs.Empty); }

        protected static Graphics Smooth(PaintEventArgs e)
        {
            e.Graphics.SmoothingMode = SmoothingMode.AntiAlias;
            e.Graphics.PixelOffsetMode = PixelOffsetMode.HighQuality;
            return e.Graphics;
        }
    }

    internal enum ButtonKind { Primary, Secondary, Play }

    internal sealed class FlatButton : Widget
    {
        public ButtonKind Kind;

        public FlatButton(string text, ButtonKind kind)
        {
            Text = text;
            Kind = kind;
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = Smooth(e);
            Rectangle box = ClientRectangle;
            Color textColor = Ui.Text;
            if (!Enabled)
            {
                Ui.Fill(g, Color.FromArgb(150, 40, 36, 34), box);
                Ui.Frame(g, Color.FromArgb(40, 255, 255, 255), box);
                textColor = Ui.Faint;
            }
            else if (Kind == ButtonKind.Secondary)
            {
                Ui.Fill(g, Color.FromArgb(pressed ? 8 : hot ? 34 : 16, 255, 255, 255), box);
                Ui.Frame(g, Color.FromArgb(hot || Focused ? 130 : 70, 255, 255, 255), box);
            }
            else
            {
                Color top = pressed ? Ui.Red : hot ? Color.FromArgb(232, 60, 40) : Ui.RedHot;
                Color bottom = pressed ? Color.FromArgb(120, 18, 12) : Ui.Red;
                using (LinearGradientBrush brush = new LinearGradientBrush(box, top, bottom, LinearGradientMode.Vertical))
                    g.FillRectangle(brush, box);
                Ui.Frame(g, hot || Focused ? Ui.Alpha(230, Ui.Gold) : Color.FromArgb(90, 255, 200, 150), box);
                textColor = Color.White;
            }
            Font font = Kind == ButtonKind.Play ? Ui.PlayFont : Ui.ButtonFont;
            float spacing = Kind == ButtonKind.Play ? 7 * Ui.Scale : 1.4f * Ui.Scale;
            float width = Ui.SpacedWidth(g, Text, font, spacing);
            float height = font.GetHeight(g);
            Ui.Spaced(g, Text, font, textColor, (box.Width - width) / 2f, (box.Height - height) / 2f, spacing);
        }
    }

    internal sealed class LinkButton : Widget
    {
        public Color Normal = Ui.Dim;

        public LinkButton(string text)
        {
            Text = text;
            Size = TextRenderer.MeasureText(text, Ui.Small, Size.Empty, Ui.Keep);
        }

        protected override void OnTextChanged(EventArgs e)
        {
            Size = TextRenderer.MeasureText(Text, Ui.Small, Size.Empty, Ui.Keep);
            base.OnTextChanged(e);
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Color color = !Enabled ? Ui.Faint : hot || Focused ? Ui.Text : Normal;
            Ui.Write(e.Graphics, Text, Ui.Small, color, ClientRectangle, TextFormatFlags.Left | TextFormatFlags.VerticalCenter);
            if (hot && Enabled)
                using (Pen pen = new Pen(Ui.Alpha(160, color)))
                    e.Graphics.DrawLine(pen, 0, Height - 1, Width, Height - 1);
        }
    }

    internal sealed class NavTab : Widget
    {
        private bool active;

        public NavTab(string text) { Text = text; }

        public bool Active
        {
            get { return active; }
            set { active = value; Invalidate(); }
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = Smooth(e);
            Color color = active ? Ui.Text : hot || Focused ? Color.FromArgb(214, 206, 194) : Ui.Faint;
            Ui.Spaced(g, Text, Ui.Tag, color, 0, Ui.S(5), 2.4f * Ui.Scale);
            if (active)
                Ui.Fill(g, Ui.RedHot, new Rectangle(0, Height - Ui.S(3), (int)Ui.SpacedWidth(g, Text, Ui.Tag, 2.4f * Ui.Scale), Ui.S(2)));
        }
    }

    internal sealed class WindowButton : Widget
    {
        private readonly bool close;

        public WindowButton(bool closeButton)
        {
            close = closeButton;
            TabStop = false;
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = Smooth(e);
            if (hot)
                Ui.Fill(g, close ? Ui.Red : Color.FromArgb(40, 255, 255, 255), ClientRectangle);
            float cx = Width / 2f, cy = Height / 2f, r = 5 * Ui.Scale;
            using (Pen pen = new Pen(hot ? Color.White : Ui.Dim, Math.Max(1f, 1.2f * Ui.Scale)))
            {
                if (close)
                {
                    g.DrawLine(pen, cx - r, cy - r, cx + r, cy + r);
                    g.DrawLine(pen, cx - r, cy + r, cx + r, cy - r);
                }
                else
                {
                    g.DrawLine(pen, cx - r, cy, cx + r, cy);
                }
            }
        }
    }

    // A setting with a fixed list of values: click the left half or Left for the previous one, the right half or
    // Right for the next (it wraps), or use the mouse wheel. Values are what the settings file holds.
    internal sealed class Stepper : Widget
    {
        private readonly List<string> values = new List<string>();
        private readonly List<string> labels = new List<string>();
        private int index;
        private int hotSide;
        public event EventHandler Changed;

        public Stepper(params string[] valueThenLabel)
        {
            for (int i = 0; i + 1 < valueThenLabel.Length; i += 2)
                Add(valueThenLabel[i], valueThenLabel[i + 1]);
        }

        private void Add(string value, string label)
        {
            values.Add(value);
            labels.Add(label);
        }

        public string Value
        {
            get { return values[index]; }
            set
            {
                int found = values.FindIndex(delegate(string v) { return string.Equals(v, value, StringComparison.OrdinalIgnoreCase); });
                if (found < 0 && !string.IsNullOrEmpty(value))
                {
                    Add(value, value.Replace("x", " x ") + " (custom)");
                    found = values.Count - 1;
                }
                index = Math.Max(0, found);
                Invalidate();
            }
        }

        private void Step(int delta)
        {
            index = (index + delta + values.Count) % values.Count;
            Invalidate();
            if (Changed != null)
                Changed(this, EventArgs.Empty);
        }

        protected override bool IsInputKey(Keys key)
        {
            return key == Keys.Left || key == Keys.Right || base.IsInputKey(key);
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            if (e.KeyCode == Keys.Left) Step(-1);
            else if (e.KeyCode == Keys.Right) Step(1);
            base.OnKeyDown(e);
        }

        protected override void Activate() { Step(1); }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            int side = e.X < Width / 2 ? -1 : 1;
            if (side != hotSide)
            {
                hotSide = side;
                Invalidate();
            }
            base.OnMouseMove(e);
        }

        protected override void OnMouseLeave(EventArgs e) { hotSide = 0; base.OnMouseLeave(e); }

        protected override void OnMouseDown(MouseEventArgs e)
        {
            base.OnMouseDown(e);
            if (e.Button == MouseButtons.Left)
                Step(e.X < Width / 2 ? -1 : 1);
        }

        protected override void OnMouseWheel(MouseEventArgs e)
        {
            Step(e.Delta > 0 ? -1 : 1);
            base.OnMouseWheel(e);
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = Smooth(e);
            Rectangle box = ClientRectangle;
            Ui.Fill(g, Color.FromArgb(hot ? 30 : 16, 255, 255, 255), box);
            Ui.Frame(g, Color.FromArgb(Focused ? 140 : hot ? 80 : 44, 255, 255, 255), box);
            float arrow = 4 * Ui.Scale, pad = 14 * Ui.Scale;
            Ui.Chevron(g, hot && hotSide < 0 ? Ui.Gold : Ui.Faint, pad, Height / 2f, arrow, false);
            Ui.Chevron(g, hot && hotSide > 0 ? Ui.Gold : Ui.Faint, Width - pad, Height / 2f, arrow, true);
            Rectangle text = Rectangle.Inflate(box, -Ui.S(26), 0);
            Ui.Write(g, labels[index], Ui.Body, Enabled ? Ui.Text : Ui.Faint, text,
                TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis);
        }
    }

    internal sealed class Toggle : Widget
    {
        private bool on;
        public event EventHandler CheckedChanged;

        public Toggle(string text) { Text = text; }

        public bool Checked
        {
            get { return on; }
            set
            {
                if (on == value)
                    return;
                on = value;
                Invalidate();
                if (CheckedChanged != null)
                    CheckedChanged(this, EventArgs.Empty);
            }
        }

        protected override void OnClick(EventArgs e)
        {
            Checked = !Checked;
            base.OnClick(e);
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = Smooth(e);
            float w = 38 * Ui.Scale, h = 20 * Ui.Scale, y = (Height - h) / 2f;
            using (GraphicsPath pill = new GraphicsPath())
            {
                pill.AddArc(0.5f, y, h, h, 90, 180);
                pill.AddArc(w - h - 0.5f, y, h, h, 270, 180);
                pill.CloseFigure();
                using (SolidBrush fill = new SolidBrush(on ? (hot ? Ui.RedHot : Ui.Red) : Color.FromArgb(hot ? 60 : 38, 255, 255, 255)))
                    g.FillPath(fill, pill);
                using (Pen edge = new Pen(on ? Ui.Alpha(Focused ? 255 : 150, Ui.Gold) : Color.FromArgb(Focused ? 150 : 70, 255, 255, 255)))
                    g.DrawPath(edge, pill);
            }
            float knob = h - 6 * Ui.Scale;
            float kx = on ? w - h + 3 * Ui.Scale : 3 * Ui.Scale;
            using (SolidBrush brush = new SolidBrush(on ? Color.White : Color.FromArgb(200, 196, 188)))
                g.FillEllipse(brush, kx, y + 3 * Ui.Scale, knob, knob);
            if (Text.Length > 0)
                Ui.Write(g, Text, Ui.Body, Enabled ? Ui.Text : Ui.Faint,
                    new Rectangle((int)(w + 10 * Ui.Scale), 0, Width - (int)(w + 10 * Ui.Scale), Height),
                    TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis);
        }
    }

    internal sealed class Slider : Widget
    {
        public delegate string Describe(int value);

        private int value;
        private bool dragging;
        public int Minimum, Maximum = 100;
        public Describe Label;

        public int Value
        {
            get { return value; }
            set
            {
                this.value = Math.Max(Minimum, Math.Min(Maximum, value));
                Invalidate();
            }
        }

        private float TrackLeft { get { return 8 * Ui.Scale; } }
        private float TrackRight { get { return Width - 62 * Ui.Scale; } }

        private void SetFromX(int x)
        {
            float t = (x - TrackLeft) / Math.Max(1f, TrackRight - TrackLeft);
            Value = Minimum + (int)Math.Round(Math.Max(0f, Math.Min(1f, t)) * (Maximum - Minimum));
        }

        protected override void OnMouseDown(MouseEventArgs e)
        {
            base.OnMouseDown(e);
            if (e.Button == MouseButtons.Left)
            {
                dragging = true;
                SetFromX(e.X);
            }
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            if (dragging)
                SetFromX(e.X);
            base.OnMouseMove(e);
        }

        protected override void OnMouseUp(MouseEventArgs e)
        {
            dragging = false;
            base.OnMouseUp(e);
        }

        protected override bool IsInputKey(Keys key)
        {
            return key == Keys.Left || key == Keys.Right || base.IsInputKey(key);
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            if (e.KeyCode == Keys.Left) Value--;
            else if (e.KeyCode == Keys.Right) Value++;
            base.OnKeyDown(e);
        }

        protected override void Activate() { }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = Smooth(e);
            float cy = Height / 2f, left = TrackLeft, right = TrackRight;
            float t = Maximum > Minimum ? (value - Minimum) / (float)(Maximum - Minimum) : 0f;
            float x = left + t * (right - left);
            float thick = Math.Max(2f, 3 * Ui.Scale);
            using (SolidBrush track = new SolidBrush(Color.FromArgb(46, 255, 255, 255)))
                g.FillRectangle(track, left, cy - thick / 2, right - left, thick);
            using (SolidBrush fill = new SolidBrush(hot || dragging ? Ui.RedHot : Ui.Red))
                g.FillRectangle(fill, left, cy - thick / 2, x - left, thick);
            float knob = 13 * Ui.Scale;
            using (SolidBrush brush = new SolidBrush(Color.White))
                g.FillEllipse(brush, x - knob / 2, cy - knob / 2, knob, knob);
            using (Pen edge = new Pen(Focused || dragging ? Ui.Gold : Ui.Alpha(160, Ui.Red), Math.Max(1f, 1.5f * Ui.Scale)))
                g.DrawEllipse(edge, x - knob / 2, cy - knob / 2, knob, knob);
            if (Label != null)
                Ui.Write(g, Label(value), Ui.Body, Ui.Text,
                    new Rectangle((int)(right + 12 * Ui.Scale), 0, Width - (int)(right + 12 * Ui.Scale), Height),
                    TextFormatFlags.Left | TextFormatFlags.VerticalCenter);
        }
    }

    // --- The window --------------------------------------------------------------------------------------------------
    internal sealed class LauncherForm : Form
    {
        private const string ProjectUrl = "https://github.com/Arboff/GoW2-Recomp";
        public const float W = 1120, H = 660;  // layout units (pixels at 100% scaling)

        private readonly string root;
        private readonly string installDir;
        private readonly string iniPath;
        private readonly bool testMode;
        private Image art;
        private Bitmap backdrop;

        private enum Page { Home, Settings }
        private Page page = Page.Home;
        private bool showLog;
        private readonly List<Control> homeControls = new List<Control>();
        private readonly List<Control> settingsControls = new List<Control>();

        private readonly NavTab homeTab = new NavTab("HOME");
        private readonly NavTab settingsTab = new NavTab("SETTINGS");
        private readonly TextBox isoBox = new TextBox();
        private readonly FlatButton browseButton = new FlatButton("BROWSE", ButtonKind.Secondary);
        private readonly LinkButton recheckLink = new LinkButton("Check again");
        private readonly LinkButton vsLink = new LinkButton("Download");
        private readonly LinkButton gitLink = new LinkButton("Download");
        private readonly FlatButton installButton = new FlatButton("INSTALL GAME", ButtonKind.Primary);
        private readonly FlatButton cancelButton = new FlatButton("CANCEL", ButtonKind.Secondary);
        private readonly LinkButton logLink = new LinkButton("Show build log");
        private readonly Toggle shortcutToggle = new Toggle("Desktop shortcut (starts the game directly)");
        private readonly TextBox logBox = new TextBox();
        private readonly FlatButton playButton = new FlatButton("PLAY", ButtonKind.Play);

        private readonly Stepper renderer = new Stepper("gpu", "GPU (recommended)", "software", "Software (very slow)");
        private readonly Stepper resolution = new Stepper("1280x720", "1280 x 720", "1600x900", "1600 x 900",
            "1920x1080", "1920 x 1080", "2560x1440", "2560 x 1440", "3840x2160", "3840 x 2160");
        private readonly Toggle fullscreen = new Toggle("");
        private readonly Toggle vsync = new Toggle("");
        private readonly Stepper fpsCap = new Stepper("60", "60 (recommended)", "120", "120", "144", "144",
            "0", "Monitor refresh rate");
        private readonly Stepper frameGen = new Stepper("off", "Off", "2x", "2x", "3x", "3x", "max", "Max");
        private readonly Stepper aspect = new Stepper("original", "Original 4:3", "stretch", "Stretch", "integer", "Integer scale");
        private readonly Stepper filter = new Stepper("fsr1", "FSR 1 (sharper)", "bilinear", "Bilinear", "nearest", "Nearest");
        private readonly Slider sharpness = new Slider();
        private readonly Slider volume = new Slider();
        private readonly Toggle rumble = new Toggle("");
        private readonly Toggle keyboard = new Toggle("");

        private bool hasVisualStudio, hasGit;
        private DiscCheck disc;
        private int discGeneration;
        private readonly System.Windows.Forms.Timer discTimer = new System.Windows.Forms.Timer();
        private string stepText = "";
        private int progressValue; // 0-1000

        private Process build;
        private StreamWriter buildLog;
        private bool cancelled;
        private string installTestResult; // set by --install-test

        public LauncherForm(string rootFolder, bool test)
        {
            root = rootFolder;
            testMode = test;
            installDir = Path.Combine(root, "install");
            iniPath = Path.Combine(installDir, "gow2recomp.ini");

            Text = "God of War II - PC Recomp";
            FormBorderStyle = FormBorderStyle.None;
            MaximizeBox = false;
            StartPosition = FormStartPosition.CenterScreen;
            AutoScaleMode = AutoScaleMode.None;
            DoubleBuffered = true;
            BackColor = Color.FromArgb(12, 10, 10);
            try
            {
                Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath);
            }
            catch (Exception)
            {
            }

            ClientSize = new Size(Ui.S(W), Ui.S(H));

            using (Stream stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("GoW2Launcher.background.jpg"))
                if (stream != null)
                    art = Image.FromStream(stream);
            RenderBackdrop();

            BuildLayout();
            LoadSettings();
            discTimer.Stop(); // started by loading the disc path; checked below
            CheckRequirements();
            shortcutToggle.Checked = !File.Exists(GameExe) || File.Exists(Shortcut.DesktopPath);
            if (!testMode && File.Exists(GameExe) && File.Exists(Shortcut.DesktopPath))
                TryCreateShortcut(); // keeps it pointing here if the folder moved
            shortcutToggle.CheckedChanged += delegate { OnShortcutToggled(); };
            ShowPage(Page.Home);
            UpdateButtons();
            CheckDisc(testMode);
            FormClosing += OnClosing;
        }

        protected override CreateParams CreateParams
        {
            get
            {
                CreateParams cp = base.CreateParams;
                cp.Style |= 0x00020000 | 0x00080000;  // WS_MINIMIZEBOX | WS_SYSMENU: minimise from the taskbar
                cp.ClassStyle |= 0x00020000;          // CS_DROPSHADOW
                return cp;
            }
        }

        // Drag the window by its empty top part.
        protected override void WndProc(ref Message m)
        {
            base.WndProc(ref m);
            if (m.Msg == 0x84 && m.Result == (IntPtr)1) // WM_NCHITTEST, HTCLIENT
            {
                long lp = m.LParam.ToInt64();
                Point p = PointToClient(new Point((short)(lp & 0xffff), (short)((lp >> 16) & 0xffff)));
                if (p.Y < Ui.S(108))
                    m.Result = (IntPtr)2; // HTCAPTION
            }
        }

        // --- Layout ---------------------------------------------------------------------------------------------
        private void RenderBackdrop()
        {
            int w = ClientSize.Width, h = ClientSize.Height;
            backdrop = new Bitmap(w, h, PixelFormat.Format32bppPArgb);
            using (Graphics g = Graphics.FromImage(backdrop))
            {
                g.Clear(BackColor);
                if (art != null)
                {
                    // Cover the window with Kratos (the middle of the picture) right of the side panel.
                    float focus = w * 0.61f;
                    float scale = Math.Max((float)h / art.Height,
                                  Math.Max(2f * focus / art.Width, 2f * (w - focus) / art.Width));
                    float dw = art.Width * scale, dh = art.Height * scale;
                    g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                    g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                    g.DrawImage(art, focus - dw / 2f, (h - dh) * 0.3f, dw, dh);
                }
                Ui.Fill(g, Color.FromArgb(36, 0, 0, 0), new Rectangle(0, 0, w, h));

                // Side panel: dark on the left, fading out into the picture.
                Rectangle side = new Rectangle(0, 0, Ui.S(600), h);
                using (LinearGradientBrush brush = new LinearGradientBrush(side, Color.Black, Color.Black, LinearGradientMode.Horizontal))
                {
                    ColorBlend blend = new ColorBlend();
                    blend.Colors = new Color[] { Color.FromArgb(236, 9, 7, 7), Color.FromArgb(222, 9, 7, 7),
                                                 Color.FromArgb(120, 9, 7, 7), Color.FromArgb(0, 9, 7, 7) };
                    blend.Positions = new float[] { 0f, 0.75f, 0.88f, 1f };
                    brush.InterpolationColors = blend;
                    g.FillRectangle(brush, side);
                }
                Rectangle bottom = new Rectangle(0, h - Ui.S(190), w, Ui.S(190) + 1);
                using (LinearGradientBrush brush = new LinearGradientBrush(bottom, Color.FromArgb(0, 0, 0, 0),
                           Color.FromArgb(210, 6, 4, 4), LinearGradientMode.Vertical))
                    g.FillRectangle(brush, bottom);
                Rectangle top = new Rectangle(0, 0, w, Ui.S(70));
                using (LinearGradientBrush brush = new LinearGradientBrush(top, Color.FromArgb(130, 0, 0, 0),
                           Color.FromArgb(0, 0, 0, 0), LinearGradientMode.Vertical))
                    g.FillRectangle(brush, top);
                Ui.Frame(g, Color.FromArgb(70, 214, 168, 88), new Rectangle(0, 0, w, h));
            }
        }

        private void Place(Control control, float x, float y, float w, float h, List<Control> pageList)
        {
            control.Bounds = Ui.R(x, y, w, h);
            Controls.Add(control);
            if (pageList != null)
                pageList.Add(control);
        }

        private void PlaceLink(LinkButton link, float x, float y, List<Control> pageList)
        {
            link.Location = new Point(Ui.S(x), Ui.S(y));
            Controls.Add(link);
            if (pageList != null)
                pageList.Add(link);
        }

        private void BuildLayout()
        {
            WindowButton minimise = new WindowButton(false);
            minimise.Click += delegate { WindowState = FormWindowState.Minimized; };
            WindowButton close = new WindowButton(true);
            close.Click += delegate { Close(); };
            Place(minimise, W - 86, 0, 43, 32, null);
            Place(close, W - 43, 0, 43, 32, null);

            homeTab.Click += delegate { ShowPage(Page.Home); };
            settingsTab.Click += delegate { ShowPage(Page.Settings); };
            Place(homeTab, 40, 128, 64, 28, null);
            Place(settingsTab, 120, 128, 100, 28, null);

            // Home
            isoBox.BorderStyle = BorderStyle.None;
            isoBox.BackColor = Ui.Field;
            isoBox.ForeColor = Ui.Text;
            isoBox.Font = Ui.Body;
            Place(isoBox, 52, 0, 266, 20, homeControls);
            isoBox.Top = Ui.S(206) + (Ui.S(34) - isoBox.Height) / 2;
            isoBox.TextChanged += delegate { discTimer.Stop(); discTimer.Start(); };
            discTimer.Interval = 400;
            discTimer.Tick += delegate { discTimer.Stop(); CheckDisc(false); };
            browseButton.Click += delegate { BrowseIso(); };
            Place(browseButton, 336, 206, 92, 34, homeControls);

            recheckLink.Click += delegate { CheckRequirements(); UpdateButtons(); };
            PlaceLink(recheckLink, 0, 0, homeControls);
            recheckLink.Location = new Point(Ui.S(428) - recheckLink.Width, Ui.S(288) - recheckLink.Height / 2 + Ui.S(6));
            vsLink.Normal = gitLink.Normal = Ui.Gold;
            vsLink.Click += delegate { Open("https://aka.ms/vs/17/release/vs_BuildTools.exe"); };
            gitLink.Click += delegate { Open("https://git-scm.com/download/win"); };
            PlaceLink(vsLink, 0, 0, homeControls);
            PlaceLink(gitLink, 0, 0, homeControls);
            vsLink.Location = new Point(Ui.S(428) - vsLink.Width, Ui.S(320) - vsLink.Height / 2);
            gitLink.Location = new Point(Ui.S(428) - gitLink.Width, Ui.S(346) - gitLink.Height / 2);

            installButton.Click += delegate { StartBuild(); };
            cancelButton.Click += delegate { CancelBuild(); };
            Place(installButton, 40, 404, 170, 38, homeControls);
            Place(cancelButton, 218, 404, 100, 38, homeControls);
            logLink.Click += delegate { SetLogVisible(!showLog); };
            PlaceLink(logLink, 0, 0, homeControls);
            logLink.Location = new Point(Ui.S(428) - logLink.Width, Ui.S(423) - logLink.Height / 2);
            Place(shortcutToggle, 40, 548, 388, 26, homeControls);

            LinkButton folderLink = new LinkButton("Game folder");
            folderLink.Click += delegate
            {
                Directory.CreateDirectory(installDir);
                Open(installDir);
            };
            LinkButton issuesLink = new LinkButton("Known issues");
            issuesLink.Click += delegate { Open(ProjectUrl + "#known-issues"); };
            LinkButton pageLink = new LinkButton("GitHub");
            pageLink.Click += delegate { Open(ProjectUrl); };
            PlaceLink(folderLink, 40, 616, homeControls);
            PlaceLink(issuesLink, 0, 616, homeControls);
            issuesLink.Left = folderLink.Right + Ui.S(22);
            PlaceLink(pageLink, 0, 616, homeControls);
            pageLink.Left = issuesLink.Right + Ui.S(22);

            logBox.Multiline = true;
            logBox.ReadOnly = true;
            logBox.ScrollBars = ScrollBars.Vertical;
            logBox.BorderStyle = BorderStyle.None;
            logBox.BackColor = Ui.LogBack;
            logBox.ForeColor = Color.FromArgb(196, 190, 180);
            logBox.Font = Ui.Mono;
            logBox.WordWrap = true;
            Place(logBox, 600, 98, 478, 408, null);
            logBox.Visible = false;

            // Settings
            float y = 190, row = 32;
            SettingRow("Graphics renderer", renderer, ref y, row);
            SettingRow("Window size", resolution, ref y, row);
            SettingRow("Borderless fullscreen", fullscreen, ref y, row);
            SettingRow("V-sync", vsync, ref y, row);
            SettingRow("Frame rate on screen", fpsCap, ref y, row);
            SettingRow("Frame generation", frameGen, ref y, row);
            SettingRow("Aspect ratio", aspect, ref y, row);
            SettingRow("Upscaling filter", filter, ref y, row);
            sharpness.Minimum = 0;
            sharpness.Maximum = 20;
            sharpness.Label = delegate(int v) { return (v / 10.0).ToString("0.0", CultureInfo.InvariantCulture); };
            SettingRow("FSR sharpness", sharpness, ref y, row);
            y += 34;
            volume.Minimum = 0;
            volume.Maximum = 100;
            volume.Label = delegate(int v) { return v + "%"; };
            SettingRow("Volume", volume, ref y, row);
            SettingRow("Controller rumble", rumble, ref y, row);
            SettingRow("Keyboard controls", keyboard, ref y, row);

            playButton.Click += delegate { Play(); };
            Place(playButton, W - 268, H - 100, 228, 60, null);
        }

        private readonly List<KeyValuePair<string, float>> settingLabels = new List<KeyValuePair<string, float>>();

        private void SettingRow(string label, Control control, ref float y, float row)
        {
            settingLabels.Add(new KeyValuePair<string, float>(label, y));
            float width = control is Toggle ? 44 : control is Slider ? 222 : 222;
            Place(control, 206, y, width, 28, settingsControls);
            y += row;
        }

        private void ShowPage(Page which)
        {
            if (page == Page.Settings && which != Page.Settings && File.Exists(iniPath) && !testMode)
                SaveSettingsQuietly();
            page = which;
            homeTab.Active = which == Page.Home;
            settingsTab.Active = which == Page.Settings;
            SuspendLayout();
            foreach (Control c in homeControls)
                c.Visible = which == Page.Home;
            foreach (Control c in settingsControls)
                c.Visible = which == Page.Settings;
            if (which == Page.Home)
            {
                cancelButton.Visible = build != null;
                vsLink.Visible = !hasVisualStudio;
                gitLink.Visible = !hasGit;
            }
            ResumeLayout();
            Invalidate(true);
        }

        private void SetLogVisible(bool visible)
        {
            showLog = visible;
            logBox.Visible = visible;
            logLink.Text = visible ? "Hide build log" : "Show build log";
            logLink.Left = Ui.S(428) - logLink.Width;
            Invalidate(Ui.R(580, 60, 520, 470), true);
        }

        // --- Painting -------------------------------------------------------------------------------------------
        protected override void OnPaintBackground(PaintEventArgs e) { }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            Rectangle clip = e.ClipRectangle;
            if (backdrop != null)
                g.DrawImage(backdrop, clip, clip, GraphicsUnit.Pixel);
            g.SmoothingMode = SmoothingMode.AntiAlias;

            Ui.Spaced(g, "GOD OF WAR II", Ui.Brand, Ui.Text, Ui.S(37), Ui.S(38), 2.5f * Ui.Scale);
            float tagWidth = Ui.SpacedWidth(g, "PC RECOMP", Ui.Tag, 6 * Ui.Scale);
            Ui.Spaced(g, "PC RECOMP", Ui.Tag, Ui.RedHot, Ui.S(41), Ui.S(90), 6 * Ui.Scale);
            Ui.Write(g, "v" + Version() + "  \u00b7  work in progress", Ui.Small, Ui.Faint,
                new Rectangle(Ui.S(41) + (int)tagWidth + Ui.S(16), Ui.S(86), Ui.S(260), Ui.S(24)),
                TextFormatFlags.Left | TextFormatFlags.VerticalCenter);
            Ui.Fill(g, Color.FromArgb(34, 255, 255, 255), Ui.R(40, 160, 388, 1));

            if (page == Page.Home)
                PaintHome(g);
            else
                PaintSettings(g);
            if (showLog && page == Page.Home)
                PaintLogFrame(g);
            PaintPlayArea(g);
        }

        private static void Caption(Graphics g, string text, float x, float y)
        {
            Ui.Spaced(g, text, Ui.Caption, Ui.Gold, Ui.S(x), Ui.S(y), 2.2f * Ui.Scale);
        }

        private static void StatusDot(Graphics g, Color color, float x, float cy)
        {
            float r = 4 * Ui.Scale;
            using (SolidBrush brush = new SolidBrush(color))
                g.FillEllipse(brush, Ui.S(x) - r, Ui.S(cy) - r, 2 * r, 2 * r);
        }

        private void PaintHome(Graphics g)
        {
            Caption(g, "DISC IMAGE", 40, 182);
            Rectangle field = Ui.R(40, 206, 288, 34);
            Ui.Fill(g, Ui.Field, field);
            Ui.Frame(g, Color.FromArgb(isoBox.Focused ? 140 : 60, 255, 255, 255), field);
            Color discColor = disc == null ? Ui.Faint : disc.Ok ? Ui.Good : isoBox.TextLength == 0 ? Ui.Dim : Ui.Bad;
            string discText = disc == null ? "Checking the disc..." : disc.Message;
            StatusDot(g, discColor, 44, 256);
            Ui.Write(g, discText, Ui.Small, disc != null && disc.Ok ? Ui.Text : discColor, Ui.R(56, 246, 380, 20),
                TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis);

            Caption(g, "BUILD TOOLS", 40, 288);
            StatusDot(g, hasVisualStudio ? Ui.Good : Ui.Bad, 44, 320);
            Ui.Write(g, "Visual Studio C++ build tools" + (hasVisualStudio ? "" : "  (missing)"), Ui.Small,
                hasVisualStudio ? Ui.Text : Ui.Bad, Ui.R(56, 310, 300, 20), TextFormatFlags.Left | TextFormatFlags.VerticalCenter);
            StatusDot(g, hasGit ? Ui.Good : Ui.Bad, 44, 346);
            Ui.Write(g, "Git" + (hasGit ? "" : "  (missing)"), Ui.Small, hasGit ? Ui.Text : Ui.Bad, Ui.R(56, 336, 300, 20),
                TextFormatFlags.Left | TextFormatFlags.VerticalCenter);

            Caption(g, "INSTALL", 40, 380);
            Rectangle bar = Ui.R(40, 456, 388, 4);
            Ui.Fill(g, Color.FromArgb(38, 255, 255, 255), bar);
            if (progressValue > 0)
            {
                Rectangle done = new Rectangle(bar.X, bar.Y, Math.Max(1, bar.Width * progressValue / 1000), bar.Height);
                using (LinearGradientBrush brush = new LinearGradientBrush(new Rectangle(bar.X - 1, bar.Y, bar.Width + 2, bar.Height),
                           Ui.Red, Ui.Gold, LinearGradientMode.Horizontal))
                    g.FillRectangle(brush, done);
            }
            Ui.Write(g, stepText, Ui.Small, Ui.Text, Ui.R(40, 466, 388, 38),
                TextFormatFlags.Left | TextFormatFlags.Top | TextFormatFlags.WordBreak | TextFormatFlags.EndEllipsis);
            Ui.Write(g, "The first install downloads libraries: 15-40 minutes, about 4 GB of disk.", Ui.Small, Ui.Faint,
                Ui.R(40, 506, 388, 20), TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis);
        }

        private void PaintSettings(Graphics g)
        {
            Caption(g, "DISPLAY", 40, 170);
            foreach (KeyValuePair<string, float> label in settingLabels)
            {
                if (label.Key == "Volume")
                    Caption(g, "SOUND & CONTROLS", 40, label.Value - 22);
                Ui.Write(g, label.Key, Ui.Body, Ui.Dim, Ui.R(40, label.Value, 166, 28),
                    TextFormatFlags.Left | TextFormatFlags.VerticalCenter);
            }
            Ui.Write(g, "In game: F11 switches fullscreen, F4 frame generation. Frame generation adds a little input " +
                        "delay, and fast motion can blur at 144 FPS (known issue).", Ui.Small, Ui.Faint,
                Ui.R(40, 610, 400, 40), TextFormatFlags.Left | TextFormatFlags.Top | TextFormatFlags.WordBreak);
        }

        private void PaintLogFrame(Graphics g)
        {
            Rectangle frame = Ui.R(584, 62, 510, 456);
            Ui.Fill(g, Color.FromArgb(236, Ui.LogBack.R, Ui.LogBack.G, Ui.LogBack.B), frame);
            Ui.Frame(g, Color.FromArgb(60, 255, 255, 255), frame);
            Caption(g, "BUILD LOG", 600, 74);
            Ui.Write(g, "install\\build.log", Ui.Small, Ui.Faint, Ui.R(800, 70, 278, 20),
                TextFormatFlags.Right | TextFormatFlags.VerticalCenter);
        }

        private void PaintPlayArea(Graphics g)
        {
            string status;
            Color color = Ui.Dim;
            if (build != null)
            {
                status = "Installing...";
                color = Ui.Gold;
            }
            else if (File.Exists(GameExe))
            {
                status = "Ready to play";
                color = Ui.Text;
            }
            else
            {
                status = "Install the game first";
            }
            Ui.Write(g, status, Ui.Small, color, Ui.R(W - 468, H - 128, 428, 22),
                TextFormatFlags.Right | TextFormatFlags.VerticalCenter);
        }

        private void InvalidateHome()
        {
            if (page == Page.Home)
                Invalidate(Ui.R(30, 170, 410, 360), true);
            Invalidate(Ui.R(W - 470, H - 130, 432, 26), false);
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

        // The desktop shortcut reads the same file, so settings are saved whenever the player leaves them.
        private void SaveSettingsQuietly()
        {
            try
            {
                SaveSettings();
            }
            catch (Exception)
            {
            }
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

        // --- Disc and requirements ------------------------------------------------------------------------------
        private void CheckDisc(bool wait)
        {
            string iso = isoBox.Text.Trim().Trim('"');
            int generation = ++discGeneration;
            disc = null;
            InvalidateHome();
            if (wait)
            {
                disc = DiscCheck.Run(iso, root);
                UpdateButtons();
                return;
            }
            ThreadPool.QueueUserWorkItem(delegate
            {
                DiscCheck result = DiscCheck.Run(iso, root);
                if (!IsHandleCreated)
                    return;
                BeginInvoke(new MethodInvoker(delegate
                {
                    if (generation != discGeneration)
                        return;
                    disc = result;
                    UpdateButtons();
                }));
            });
        }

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
            vsLink.Visible = page == Page.Home && !hasVisualStudio;
            gitLink.Visible = page == Page.Home && !hasGit;
            InvalidateHome();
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
                {
                    isoBox.Text = dialog.FileName;
                    discTimer.Stop();
                    CheckDisc(false);
                }
            }
        }

        private void Tell(string message, MessageBoxIcon icon)
        {
            MessageBox.Show(this, message, Text, MessageBoxButtons.OK, icon);
        }

        private void StartBuild()
        {
            string iso = isoBox.Text.Trim().Trim('"');
            DiscCheck check = DiscCheck.Run(iso, root);
            disc = check;
            InvalidateHome();
            if (!check.Ok)
            {
                Tell(check.Message, MessageBoxIcon.Information);
                return;
            }
            CheckRequirements();
            if (!hasVisualStudio || !hasGit)
            {
                Tell("Install the missing build tools first (the Download links on this page). In the Visual Studio " +
                     "installer choose 'Desktop development with C++'.", MessageBoxIcon.Information);
                return;
            }
            string script = Path.Combine(root, @"scripts\build.ps1");
            if (!File.Exists(script))
            {
                Tell("scripts\\build.ps1 is missing. Keep the launcher in the folder it came in.", MessageBoxIcon.Error);
                return;
            }
            if (root.Length > 90)
            {
                Tell("This folder's path is long, and the build can hit Windows' path limit. Move the whole folder " +
                     "somewhere short, such as C:\\GoW2Recomp.", MessageBoxIcon.Warning);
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
            progressValue = 0;
            stepText = "Starting...";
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
                Tell("Could not start the build: " + error.Message, MessageBoxIcon.Error);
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
                    stepText = "Step " + step + " of " + steps + ": " + m.Groups[3].Value;
                    progressValue = Clamp((step - 1) * 1000 / steps, 0, 1000);
                    InvalidateHome();
                }
                else if (step == steps && (m = NinjaLine.Match(line)).Success)
                {
                    double part = double.Parse(m.Groups[1].Value) / Math.Max(1.0, double.Parse(m.Groups[2].Value));
                    int value = Clamp((int)(((step - 1) + part) * 1000 / steps), progressValue, 1000);
                    if (value != progressValue)
                    {
                        progressValue = value;
                        if (page == Page.Home)
                            Invalidate(Ui.R(36, 450, 396, 14), false);
                    }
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
                progressValue = 1000;
                stepText = "The game is installed. Press Play.";
                if (shortcutToggle.Checked && installTestResult == null && TryCreateShortcut())
                    stepText = "The game is installed, with a shortcut on your desktop. Press Play.";
            }
            else
            {
                stepText = cancelled ? "Cancelled." : "The build failed. The log says why (also in install\\build.log).";
                if (!cancelled && installTestResult == null)
                    SetLogVisible(true);
            }
            LoadSettings();
            UpdateButtons();
            if (installTestResult != null)
            {
                File.WriteAllText(installTestResult, "exit=" + code + Environment.NewLine + "status=" + stepText +
                    Environment.NewLine + "progress=" + progressValue + Environment.NewLine + "play=" + playButton.Enabled +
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
            else if (File.Exists(iniPath) && !testMode)
            {
                SaveSettingsQuietly();
            }
        }

        // --- Shortcut -------------------------------------------------------------------------------------------
        private bool TryCreateShortcut()
        {
            try
            {
                Shortcut.Create(Shortcut.DesktopPath, GameExe, Application.ExecutablePath);
                return true;
            }
            catch (Exception error)
            {
                Tell("Could not create the desktop shortcut: " + error.Message, MessageBoxIcon.Warning);
                return false;
            }
        }

        private void OnShortcutToggled()
        {
            if (testMode || !File.Exists(GameExe))
                return; // made when the install finishes
            if (shortcutToggle.Checked)
            {
                SaveSettingsQuietly();
                TryCreateShortcut();
                return;
            }
            try
            {
                Shortcut.Remove(Shortcut.DesktopPath);
            }
            catch (Exception error)
            {
                Tell("Could not remove the desktop shortcut: " + error.Message, MessageBoxIcon.Warning);
            }
        }

        // --- Playing --------------------------------------------------------------------------------------------
        private string GameExe { get { return Path.Combine(installDir, "GoW2Recomp.exe"); } }

        private void UpdateButtons()
        {
            bool building = build != null;
            bool installed = File.Exists(GameExe);
            installButton.Enabled = !building && disc != null && disc.Ok;
            installButton.Text = installed ? "UPDATE GAME" : "INSTALL GAME";
            installButton.Kind = installed ? ButtonKind.Secondary : ButtonKind.Primary;
            cancelButton.Visible = building && page == Page.Home;
            browseButton.Enabled = !building;
            isoBox.ReadOnly = building;
            playButton.Enabled = !building && installed;
            if (!building && string.IsNullOrEmpty(stepText))
                stepText = installed ? "The game is installed. Press Play." : "Choose your disc image, then press Install.";
            InvalidateHome();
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
                Tell("Could not start the game: " + error.Message, MessageBoxIcon.Error);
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
                Tell("Could not open " + target + ": " + error.Message, MessageBoxIcon.Warning);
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
            Location = new Point(-6000, -6000);
            Show();
            string[] names = { "home", "settings", "log" };
            for (int i = 0; i < names.Length; i++)
            {
                ShowPage(i == 1 ? Page.Settings : Page.Home);
                SetLogVisible(i == 2);
                if (i == 2)
                    logBox.Text = "==> [1/6] Checking build tools" + Environment.NewLine + "==> [2/6] Checking the disc" +
                                  Environment.NewLine + "[123/4567] Building CXX object ...";
                Application.DoEvents();
                using (Bitmap bitmap = new Bitmap(Width, Height))
                {
                    DrawToBitmap(bitmap, new Rectangle(0, 0, Width, Height));
                    bitmap.Save(prefix + "_" + names[i] + ".png", ImageFormat.Png);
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
            Location = new Point(-6000, -6000);
            isoBox.Text = iso;
            Shown += delegate
            {
                StartBuild();
                if (build == null)
                {
                    File.WriteAllText(installTestResult, "exit=not-started" + Environment.NewLine + "status=" +
                        (disc != null ? disc.Message : "") + Environment.NewLine);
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
            LauncherForm first = new LauncherForm(folder, true);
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
            LauncherForm second = new LauncherForm(folder, true);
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
            Ui.Setup(LauncherForm.W, LauncherForm.H);
            string root = Path.GetDirectoryName(Application.ExecutablePath);
            if (args.Length == 2 && args[0] == "--selftest")
                return LauncherForm.SelfTest(Path.GetFullPath(args[1]));
            if (args.Length >= 2 && args[0] == "--screenshot")
            {
                LauncherForm form = new LauncherForm(args.Length > 2 ? Path.GetFullPath(args[2]) : root, true);
                form.SaveScreenshots(Path.GetFullPath(args[1]));
                return 0;
            }
            if (args.Length >= 3 && args[0] == "--check-disc")
            {
                DiscCheck check = DiscCheck.Run(Path.GetFullPath(args[1]), args.Length > 3 ? Path.GetFullPath(args[3]) : root);
                File.WriteAllText(Path.GetFullPath(args[2]), (check.Ok ? "OK " : "FAIL ") + check.Message + Environment.NewLine);
                return check.Ok ? 0 : 1;
            }
            if (args.Length == 3 && args[0] == "--make-shortcut")
            {
                Shortcut.Create(Path.GetFullPath(args[1]), Path.GetFullPath(args[2]), Application.ExecutablePath);
                return 0;
            }
            if (args.Length == 2 && args[0] == "--install-test")
            {
                LauncherForm form = new LauncherForm(root, true);
                form.PrepareInstallTest(Path.GetFullPath(args[1]));
                Application.Run(form);
                return 0;
            }
            Application.Run(new LauncherForm(root, false));
            return 0;
        }
    }
}
