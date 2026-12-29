using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using System.Threading.Tasks;
using System.Windows.Forms;

// FL 26.2.1.5875 only. Treat all plugin state as opaque except the two
// wrapper flags. Offsets in the plan are absolute byte positions.
internal static class PitchNetFLProject
{
    const string Title = "PitchNet • Stars Clique";
    static readonly byte[] Cid = { 1, 0xef, 0xcd, 0xab, 0x82, 0x91, 0xeb, 0xfa,
        0x53, 0x4c, 0x50, 0x53, 0x50, 0x54, 0x53, 0x43 };
    static readonly byte[] Name = Encoding.ASCII.GetBytes("PitchNet (by Stars Clique)");
    // The product name before January 2027. Projects saved then still carry it.
    static readonly byte[] OldName = Encoding.ASCII.GetBytes("PitchNet (Stars Clique ver)");
    static readonly byte[] Wrapper = Encoding.Unicode.GetBytes("Fruity Wrapper\0");
    static readonly byte[] Version = Encoding.ASCII.GetBytes("26.2.1.5875\0");

    sealed class Plan
    {
        public int Count;
        public int AllowedCount;
        public readonly Dictionary<long, byte> Changes = new Dictionary<long, byte>();
        public bool Clear(BinaryReader reader, long offset)
        {
            reader.BaseStream.Position = offset;
            byte value = reader.ReadByte();
            // Smart disable is bit 5 of u16. Allow is bit 29 of u32,
            // i.e. bit 5 in the fourth byte of that little-endian word.
            if ((value & 32) == 0) return false;
            Changes.Add(offset, (byte)(value & ~32));
            return true;
        }
    }

    static string L(string ru, string en)
    {
        return CultureInfo.CurrentUICulture.TwoLetterISOLanguageName == "ru" ? ru : en;
    }

    static void Require(bool ok)
    {
        if (!ok) throw new InvalidDataException(L(
            "Нужен целый проект FL Studio 26.2.1.5875 в формате FLP. Проверьте версию и файл.",
            "Expected an intact FL Studio 26.2.1.5875 project. Check the version and FLP file."));
    }

    static bool Match(BinaryReader reader, long length, byte[] expected)
    {
        if (length != expected.Length) return false;
        foreach (byte b in expected) if (reader.ReadByte() != b) return false;
        return true;
    }

    static long Size(BinaryReader r, int type)
    {
        if (type < 3) return 1 << type;
        long size = 0;
        for (int shift = 0; shift <= 28; shift += 7)
        {
            byte b = r.ReadByte();
            size |= (long)(b & 127) << shift;
            if (b < 128) return size;
        }
        throw new InvalidDataException();
    }

    static void ReadWrapper(BinaryReader r, long end, long wrapper, Plan plan)
    {
        Stream s = r.BaseStream;
        Require(end - s.Position >= 4 && r.ReadUInt32() == 13);
        bool cid = false, name = false, state = false;
        long allow = -1;
        var seen = new HashSet<uint>();
        while (s.Position < end)
        {
            Require(end - s.Position >= 12);
            uint id = r.ReadUInt32();
            ulong length = r.ReadUInt64();
            Require(length <= (ulong)(end - s.Position));
            long next = s.Position + (long)length;
            if (id == 52 || id == 54 || id == 2 || id == 53) Require(seen.Add(id));
            if (id == 52) cid = Match(r, (long)length, Cid);
            if (id == 54)
            {
                long start = s.Position;
                name = Match(r, (long)length, Name);
                s.Position = start;
                name = name || Match(r, (long)length, OldName);
            }
            if (id == 53) state = length > 0;
            if (id == 2 && length == 25) allow = s.Position + 9 + 3;
            if (s.Position != next) s.Position = next;
        }
        if (!cid || !name) return;
        Require(allow >= 0 && state);
        plan.Count++;
        plan.Clear(r, wrapper + 16);
        if (plan.Clear(r, allow)) plan.AllowedCount++;
    }

    static Plan Inspect(Stream s)
    {
        var plan = new Plan();
        s.Position = 0;
        var r = new BinaryReader(s, Encoding.UTF8, true);
        Require(r.ReadUInt32() == 0x64684c46 && r.ReadUInt32() == 6 && r.ReadUInt16() == 0);
        s.Position = 14;
        Require(r.ReadUInt32() == 0x74644c46 && r.ReadUInt32() == s.Length - 22);
        bool version = false, mixer = false, fruity = false, data = false;
        long wrapper = -1;
        uint slot = 0;
        var slots = new HashSet<ulong>();
        while (s.Position < s.Length)
        {
            int id = r.ReadByte();
            int type = id >> 6;
            if (id == 172)
            {
                type = (int)(r.ReadUInt32() >> 30);
                id = -1; // Extended IDs have a separate namespace.
            }
            long size = Size(r, type);
            long pos = s.Position, end = pos + size;
            Require(end <= s.Length);
            if (id == 199)
            {
                Require(!version && Match(r, size, Version));
                version = true;
            }
            if (id == 236)
            {
                Require(version && !mixer && size == 12);
                mixer = true;
            }
            if (mixer)
            {
                switch (id)
                {
                    case 201:
                        Require(wrapper < 0 && !fruity);
                        fruity = Match(r, size, Wrapper);
                        break;
                    case 212:
                        Require(wrapper < 0 && size == 52);
                        wrapper = pos;
                        uint track = r.ReadUInt32();
                        slot = r.ReadUInt32();
                        Require(slots.Add(((ulong)track << 32) | slot));
                        break;
                    case 213:
                        Require(wrapper >= 0 && !data);
                        if (fruity) ReadWrapper(r, end, wrapper, plan);
                        data = true;
                        break;
                    case 98:
                        Require(!fruity || data);
                        if (wrapper >= 0) Require(r.ReadUInt16() == slot);
                        wrapper = -1;
                        fruity = data = false;
                        break;
                    case 147:
                        Require(wrapper < 0 && !fruity);
                        mixer = false;
                        break;
                }
            }
            if (s.Position != end) s.Position = end;
        }
        Require(version && !mixer);
        return plan;
    }

    static void Copy(FileStream source, string output, Plan plan)
    {
        if (File.Exists(output) || Directory.Exists(output))
            throw new IOException(L("Файл уже существует. Выберите другое имя.", "File exists. Choose a different name."));
        string temp = Path.Combine(Path.GetDirectoryName(output), Path.GetRandomFileName());
        bool owned = false;
        try
        {
            using (var dest = new FileStream(temp, FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None))
            {
                owned = true;
                source.Position = 0;
                source.CopyTo(dest, 1024 * 1024);
                foreach (var edit in plan.Changes)
                {
                    dest.Position = edit.Key;
                    dest.WriteByte(edit.Value);
                }
                dest.Flush(true);
                Plan verify = Inspect(dest);
                Require(dest.Length == source.Length && verify.Count == plan.Count && verify.Changes.Count == 0);
            }
            File.Move(temp, output);
            owned = false;
        }
        finally { if (owned) File.Delete(temp); }
    }

    static string OutputName(string source)
    {
        string stem = Path.Combine(Path.GetDirectoryName(source), Path.GetFileNameWithoutExtension(source)) +
            " - PitchNet Smart Disable OFF";
        string path = stem + ".flp";
        for (int i = 2; File.Exists(path) || Directory.Exists(path); i++) path = stem + " (" + i + ").flp";
        return path;
    }

    static string Flp(string path)
    {
        path = Path.GetFullPath(path);
        Require(String.Equals(Path.GetExtension(path), ".flp", StringComparison.OrdinalIgnoreCase));
        return path;
    }

    static int ProcessProject(string source, bool check, string destination, out string message)
    {
        message = "";
        try
        {
            source = Flp(source);
            string output = null;
            Plan plan;
            using (var input = new FileStream(source, FileMode.Open, FileAccess.Read, FileShare.Read))
            {
                plan = Inspect(input);
                if (plan.Count == 0)
                {
                    message = L("В микшере нет PitchNet (by Stars Clique).",
                        "No PitchNet (by Stars Clique) found in the mixer.") + "\n" + source;
                    return 11;
                }
                // FL can save a dormant slot request after the global macro.
                // The wrapper's Allow flag is what protects the next playback.
                if (check) return plan.AllowedCount == 0 ? 0 : 10;
                if (destination == null && plan.AllowedCount == 0)
                {
                    message = L(
                        "Allow smart disable уже выключен для всех экземпляров PitchNet. Копия не нужна.",
                        "Allow smart disable is already off for every PitchNet instance. No copy needed.") +
                        "\n\n" + source;
                    return 0;
                }
                output = destination == null ? OutputName(source) : Flp(destination);
                Copy(input, output, plan);
            }
            message = String.Format(L(
                "В копии отключены Smart disable и Allow smart disable. Обработано экземпляров PitchNet — {0}. Закройте старый проект и откройте копию в FL Studio.",
                "Smart disable and Allow smart disable are off for {0} PitchNet instances. Close the old project and open this copy in FL Studio."),
                plan.Count) + "\n\n" + output;
            return 0;
        }
        catch (Exception ex)
        {
            message = L("Не удалось создать копию.", "Could not create the copy.") +
                "\n" + source + "\n\n" + ex.Message;
            return ex is InvalidDataException || ex is EndOfStreamException ? 12 : 13;
        }
    }

    [STAThread]
    static int Main(string[] args)
    {
        string ignored;
        if (args.Length == 2 && args[0] == "--check")
            return ProcessProject(args[1], true, null, out ignored);
        if (args.Length == 3 && args[0] == "--copy")
            return ProcessProject(args[1], false, args[2], out ignored);
        if (args.Length > 1 || (args.Length == 1 && args[0].StartsWith("--"))) return 2;

        // Keep a taskbar owner for both native dialogs. Copying large FLPs
        // runs off the UI thread, with no need to load a project into memory.
        Application.EnableVisualStyles();
        int result = 0;
        using (var window = new Form {
            Text = "PitchNet — Smart Disable", StartPosition = FormStartPosition.CenterScreen,
            FormBorderStyle = FormBorderStyle.FixedDialog, MaximizeBox = false,
            AutoScaleMode = AutoScaleMode.Font, Font = System.Drawing.SystemFonts.MessageBoxFont,
            AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink })
        using (var dialog = new OpenFileDialog { Filter = "FL Studio (*.flp)|*.flp",
            Title = L("Выберите проект для создания копии", "Select a project to copy") })
        {
            var body = new FlowLayoutPanel { FlowDirection = FlowDirection.TopDown, WrapContents = false,
                AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink, Padding = new Padding(15) };
            var info = new Label { AutoSize = true, MaximumSize = new System.Drawing.Size(420, 0),
                Text = L("Создайте копию проекта с отключённым Smart Disable для PitchNet. Оригинал останется без изменений.\n\nПоддерживаются файлы FLP из FL Studio 26.2.1.5875.",
                         "Create a copy with Smart Disable turned off for PitchNet. The original stays unchanged.\n\nSupports FLP files from FL Studio 26.2.1.5875.") };
            var choose = new Button { Text = L("Выбрать проект FLP…", "Choose FLP project…"), AutoSize = true,
                Padding = new Padding(8, 3, 8, 3), Margin = new Padding(3, 12, 3, 3) };
            var progress = new ProgressBar { Width = 390, Style = ProgressBarStyle.Marquee, Visible = false };
            body.Controls.Add(info);
            body.Controls.Add(choose);
            body.Controls.Add(progress);
            window.Controls.Add(body);
            window.AcceptButton = choose;
            window.Shown += (s, e) => { window.MinimumSize = window.Size; };
            bool busy = false;
            window.FormClosing += (s, e) => { if (busy && e.CloseReason == CloseReason.UserClosing) e.Cancel = true; };
            Func<string, Task> process = async source => {
                busy = true;
                choose.Visible = false;
                info.Text = L("Проверяю проект и создаю копию, если это нужно…",
                              "Checking the project and creating a copy if needed…");
                progress.Visible = true;
                string message = null;
                result = await Task.Run(() => ProcessProject(source, false, null, out message));
                progress.Visible = false;
                MessageBox.Show(window, message, Title, MessageBoxButtons.OK,
                    result >= 12 ? MessageBoxIcon.Error : MessageBoxIcon.Information);
                busy = false;
                window.Close();
            };
            choose.Click += async (s, e) => {
                if (dialog.ShowDialog(window) == DialogResult.OK) await process(dialog.FileName);
            };
            if (args.Length == 1) window.Shown += async (s, e) => await process(args[0]);
            Application.Run(window);
        }
        return result;
    }
}
