// SPDX-License-Identifier: GPL-2.0-or-later
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;
using System.Windows.Forms;

namespace CrossCrease.Diagnostics
{
    internal static partial class CpuStudy
    {
        const string ReportTitle = "CrossCrease NHL 17 | Faceoff diagnostics";

        static string Hash(Stream input)
        {
            using (var sha = SHA256.Create())
                return BitConverter.ToString(sha.ComputeHash(input)).Replace("-", "").ToLowerInvariant();
        }

        static string FileHash(string path)
        {
            try
            {
                if (String.IsNullOrEmpty(path) || !File.Exists(path)) return null;
                using (var stream = File.OpenRead(path)) return Hash(stream);
            }
            catch (IOException) { return null; }
            catch (UnauthorizedAccessException) { return null; }
        }

        static byte[] Measure(out long mismatches)
        {
            string[] lines = Run("measure").Split('\n');
            if (lines.Length != 2 || lines[1].Length != 98304) throw new InvalidDataException();
            byte[] table = new byte[49152];
            for (int i = 0; i < table.Length; i += 4)
            {
                uint value = uint.Parse(lines[1].Substring(i * 2, 8), NumberStyles.HexNumber,
                                        CultureInfo.InvariantCulture);
                Buffer.BlockCopy(BitConverter.GetBytes(value), 0, table, i, 4);
            }
            mismatches = long.Parse(lines[0], CultureInfo.InvariantCulture);
            return table;
        }

        static Dictionary<string, string> Arithmetic()
        {
            var values = new Dictionary<string, string>();
            foreach (string line in Run("extended").Split('\n'))
            {
                var parts = line.Trim().Split(' ');
                if (parts.Length != 2 || !Regex.IsMatch(parts[0], @"\A[a-z0-9-]{1,24}\z") ||
                    !Regex.IsMatch(parts[1], @"\A[0-9a-f-]{8,19}\z")) throw new InvalidDataException();
                values.Add(parts[0], parts[1]);
            }
            return values;
        }

        static void ReadLog(string path, string session, Dictionary<string, object> report)
        {
            if (!File.Exists(path)) return;
            var styles = new List<string>();
            var style = new Regex(@"CCD1 T ([0-9]{1,8} [0-9]{1,3})\s*$");
            var clocks = new List<string>();
            var math = new List<string>();
            var frames = new List<string>();
            var packets = new List<string>();
            var targets = new List<string>();
            var targetTrace = new Regex(@"CCD8 T ([12] [01](?: [0-9]{1,10}){5} [0-9a-f]{6} [0-9a-f]{136})\s*$");
            var headingWrites = new List<string>();
            var heading = new Regex(@"CCD7 H ([12] [01](?: [0-9]{1,10}){5} [0-9a-f]{6} [0-9a-f]{136})\s*$");
            var goalChanges = new List<string>();
            var goal = new Regex(@"CCD6 G ([12](?: [0-9]{1,10}){4} [0-9a-f]{8} [0-9]{1,10} [0-9a-f]{8} (?:36000|359[147]0) [0-9]{1,10} [0-9]{1,10} [0-9a-f]{112}(?:[0-9a-f]{64})?)\s*$");
            var projections = new List<string>();
            var projection = new Regex(@"CCD5 P ([12] [0-9]{1,4} (?:[0-9a-f]{96}){1,10})\s*$");
            var drops = new List<string>();
            var drop = new Regex(@"CCD4 D (1 [12] [0-9]{1,4} [0-9]{1,10} [0-9]{1,5} (?:[0-9a-f]{88}){1,12})\s*$");
            var sync = new List<string>();
            var resets = new List<string>();
            var reset = new Regex(@"CCD3 R ([0-9]{1,4} [0-9]{1,8} [0-9]{1,6} [0-9]{1,10} [0-9]{1,10})\s*$");
            var failures = new List<string>();
            var record = new Regex(@"CCD3 S ([0-9]{1,4} [0-9]{1,8} [0-9]{1,4} [0-9]{1,6} [0-9]{1,4} [0-9]{1,3} [0-9a-f]{8} [0-9]{1,10} [0-9a-f]{8} (?:[0-9a-f]{984}|-))\s*$");
            var failure = new Regex(@"CCD3 E ([0-9]{1,4} [0-9]{1,8} [0-9]{1,10} [0-9]{1,10} [0-9]{1,6} [234](?: [0-9]{1,3} [0-9a-f]{8} [0-9]{1,10}){2})\s*$");
            var frame = new Regex(@"CCD2 F ([0-9]{1,14} [0-9]{1,4} [0-9]{1,8} [0-9] [0-9]{1,6} [0-9]{1,10} [0-9]{1,16} [0-9]{1,5} [a-f0-9]{16} [a-f0-9]{360})\s*$");
            var packet = new Regex(@"CCD2 N ([0-9]{1,14} [0-9]{1,4} [sr] [0-9]{1,5} [a-f0-9]{16})\s*$");
            var begin = new Regex(@"CCD1 BEGIN ([a-f0-9]{32}) (CUSA[0-9]{5}) ([0-9]{1,2}\.[0-9]{2})");
            var coverage = new Regex(@"CrossCrease CPU sync: (\d{1,6})/(\d{1,6}) decoded vector estimates replaced");
            var trace = new Regex(@"CCD1 S ([0-9]{1,12} [0-9]{1,20} [a-f0-9]{1,8} [a-f0-9]{1,8}(?: [a-f0-9]{16}){3})\s*$");
            var clock = new Regex(@"CCD1 C ([0-9]{1,12} \d{1,8} \d \d{1,6} -?\d{1,5} -?\d{1,5})\s*$");
            var title = new Regex(@"title_id = (CUSA[0-9]{5})_");
            bool active = false;
            using (var file = File.Open(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            using (var reader = new StreamReader(file))
            {
                // Keep the session marker even when unrelated warnings fill the log.
                if (session == null && file.Length > 67108864) file.Seek(-67108864, SeekOrigin.End);
                string line;
                while ((line = reader.ReadLine()) != null)
                {
                    if (line.Length > 1500) continue;
                    if (line.Contains("CCD1 BEGIN "))
                    {
                        var b = begin.Match(line);
                        active = b.Success && (session == null || b.Groups[1].Value == session);
                        if (!active) continue;
                        styles.Clear();
                        clocks.Clear();
                        math.Clear();
                        frames.Clear();
                        packets.Clear();
                        targets.Clear();
                        headingWrites.Clear();
                        goalChanges.Clear();
                        projections.Clear();
                        drops.Clear();
                        sync.Clear();
                        failures.Clear();
                        resets.Clear();
                        report["titleId"] = b.Groups[2].Value;
                        report["gameVersion"] = b.Groups[3].Value;
                    }
                    else if (active && line.Contains("CCD1 T ") && styles.Count < 32)
                    {
                        var m = style.Match(line);
                        if (m.Success) styles.Add(m.Groups[1].Value);
                    }
                    else if (active && line.Contains("CCD8 T ") && targets.Count < 2048)
                    {
                        var m = targetTrace.Match(line);
                        if (m.Success) targets.Add(m.Groups[1].Value);
                    }
                    else if (active && line.Contains("CCD7 H ") && headingWrites.Count < 2048)
                    {
                        var m = heading.Match(line);
                        if (m.Success) headingWrites.Add(m.Groups[1].Value);
                    }
                    else if (active && line.Contains("CCD6 G ") && goalChanges.Count < 2048)
                    {
                        var m = goal.Match(line);
                        if (m.Success) goalChanges.Add(m.Groups[1].Value);
                    }
                    else if (active && line.Contains("CCD5 P ") && projections.Count < 1640)
                    {
                        var m = projection.Match(line);
                        if (m.Success) projections.Add(m.Groups[1].Value);
                    }
                    else if (active && line.Contains("CCD4 D ") && drops.Count < 5462)
                    {
                        var m = drop.Match(line);
                        if (m.Success) drops.Add(m.Groups[1].Value);
                    }
                    else if (active && line.Contains("CCD3 S ") && sync.Count < 512)
                    {
                        var m = record.Match(line);
                        if (m.Success) sync.Add(m.Groups[1].Value);
                    }
                    else if (active && line.Contains("CCD3 R ") && resets.Count < 32)
                    {
                        var m = reset.Match(line);
                        if (m.Success) resets.Add(m.Groups[1].Value);
                    }
                    else if (active && line.Contains("CCD3 E ") && failures.Count < 32)
                    {
                        var m = failure.Match(line);
                        if (m.Success) failures.Add(m.Groups[1].Value);
                    }
                    else if (active && line.Contains("CCD2 F ") && frames.Count < 7200)
                    {
                        var m = frame.Match(line);
                        if (m.Success) frames.Add(m.Groups[1].Value);
                    }
                    else if (active && line.Contains("CCD2 N ") && packets.Count < 12288)
                    {
                        var m = packet.Match(line);
                        if (m.Success) packets.Add(m.Groups[1].Value);
                    }
                    else if (active && line.Contains("CCD1 S ") && math.Count < 8192)
                    {
                        var m = trace.Match(line);
                        if (m.Success) math.Add(m.Groups[1].Value);
                    }
                    else if (active && line.Contains("CCD1 C ") && clocks.Count < 4096)
                    {
                        var m = clock.Match(line);
                        if (m.Success) clocks.Add(m.Groups[1].Value);
                    }
                    else if (line.Contains("CrossCrease CPU sync:"))
                    {
                        var m = coverage.Match(line);
                        if (m.Success) report["coverage"] = new { found = int.Parse(m.Groups[2].Value),
                            replaced = int.Parse(m.Groups[1].Value) };
                    }
                    else if (session == null && line.Contains("title_id = "))
                    {
                        var m = title.Match(line);
                        if (m.Success) report["titleId"] = m.Groups[1].Value;
                    }
                }
            }
            report["gameStyleCandidates"] = styles;
            report["clock"] = clocks;
            report["math"] = math;
            report["frames"] = frames;
            report["datagrams"] = packets;
            report["destinationWrites"] = targets;
            report["headingWrites"] = headingWrites;
            report["goalChanges"] = goalChanges;
            report["projections"] = projections;
            report["dropCalls"] = drops;
            report["nativeSync"] = sync;
            report["resetCounters"] = resets;
            report["syncFailures"] = failures;
        }

        static void Session(string data, string session, Dictionary<string, object> report)
        {
            try
            {
                string run = Path.Combine(data, "logs", "online.run.json");
                if (File.Exists(run) && new FileInfo(run).Length < 65536)
                {
                    var fields = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(run));
                    object value;
                    if (fields.TryGetValue("ExecutableSha256", out value) && value is string &&
                        Regex.IsMatch((string)value, @"\A[0-9a-fA-F]{64}\z")) report["runtimeSha256"] = value;
                    DateTime start;
                    if (fields.TryGetValue("StartedUtc", out value) && value is string &&
                        DateTime.TryParse((string)value, CultureInfo.InvariantCulture, DateTimeStyles.RoundtripKind, out start))
                        report["startedUtc"] = start.ToUniversalTime().ToString("s") + "Z";
                    foreach (string key in new[] {"VblankFrequency","FastShaderMath","PatchEnabled","GpuReadbacksMode"})
                        if (fields.TryGetValue(key, out value) && (value is int || value is bool)) report[key] = value;
                }
                ReadLog(Path.Combine(data, "user", "log", "nhl17_log.txt"), session, report);
            }
            catch (Exception) { report["partialLog"] = true; }
        }

        internal static int LocalReport(string data, string game, string session, bool baseOnly)
        {
            try
            {
                SetDpi();
                if (MessageBox.Show("Run a CPU test and save a local report for this NHL 17 session?\n\n" +
                    "Includes CPU type and features, arithmetic results, runtime and game checksums when available, " +
                    "session time, patch counts, Game Style values, game clock, player and puck positions, simulation fingerprints, " +
                    "puck-drop math inputs and outputs, position and projection components, goal-area movement, angles, speed, destination writes and heading calculations, " +
                    "native sync positions, timers, packet numbers, mismatch reasons, reset counters, " +
                    "random API call counts and packet timing, sizes and checksums. No packet contents. " +
                    "No player names, paths, raw logs or game files. Nothing is uploaded.\n\n" +
                    "After saving, share the JSON with CrossCrease support if you choose.",
                    ReportTitle, MessageBoxButtons.YesNo, MessageBoxIcon.Question,
                    MessageBoxDefaultButton.Button2) != DialogResult.Yes) return 0;
                using (var save = new SaveFileDialog { Filter = "CrossCrease report (*.json)|*.json",
                    Title = ReportTitle, InitialDirectory = Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory),
                    FileName = "CrossCrease-nhl17-" + DateTime.UtcNow.ToString("yyyyMMdd-HHmmss") + "-" +
                               Guid.NewGuid().ToString("N").Substring(0, 6) + ".json" })
                {
                    if (save.ShowDialog() != DialogResult.OK) return 0;
                    var report = new Dictionary<string, object>();
                    report["game"] = "nhl17";
                    report["kind"] = Kind;
                    report["format"] = "faceoff-1";
                    report["source"] = session == null ? "last-launch" : "F8";
                    if (session != null) {
                        report["version"] = Read(Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "VERSION")).Trim();
                        report["baseOnly"] = baseOnly;
                        report["selectedEbootSha256"] = FileHash(Directory.Exists(game) ? Path.Combine(game, "eboot.bin") : game);
                    }
                    Session(data, session, report);
                    var features = Arithmetic();
                    report["features"] = features;
                    report["processors"] = Environment.ProcessorCount;
                    try { report["model"] = Run("probe"); }
                    catch (InvalidDataException) { report["model"] = "unavailable"; }
                    long mismatches;
                    byte[] table = Measure(out mismatches);
                    report["mismatches"] = mismatches;
                    report["table"] = Convert.ToBase64String(table);
                    using (var stream = new MemoryStream(table)) report["sha256"] = Hash(stream);
                    var json = new JavaScriptSerializer {MaxJsonLength = 16000000};
                    File.WriteAllText(save.FileName, json.Serialize(report), new UTF8Encoding(false));
                    MessageBox.Show("Report saved. Share this JSON and tell us whether the faceoff repeated " +
                        "or the match played normally. Both players should send a report from the same match.", ReportTitle);
                }
                return 0;
            }
            catch (Exception)
            {
                MessageBox.Show("Could not save this report. Keep both diagnostic programs together, choose a writable folder and retry.", ReportTitle);
                return 1;
            }
        }
    }
}
