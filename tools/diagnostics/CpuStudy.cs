// SPDX-License-Identifier: GPL-2.0-or-later
using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Windows.Forms;

namespace CrossCrease.Diagnostics
{
    internal static partial class CpuStudy
    {
        const string Kind = "avx-reciprocal-v1";
        [DllImport("user32.dll")]
        static extern bool SetProcessDpiAwarenessContext(IntPtr context);

        static void SetDpi()
        {
            try { SetProcessDpiAwarenessContext(new IntPtr(-4)); } catch (EntryPointNotFoundException) {}
            Application.EnableVisualStyles();
        }

        static string Read(string path) { return File.Exists(path) ? File.ReadAllText(path) : ""; }

        static string Run(string operation)
        {
            string helper = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "crosscrease-cpu.exe");
            var start = new ProcessStartInfo(helper, operation) {
                UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true
            };
            using (var child = Process.Start(start))
            {
                var output = child.StandardOutput.ReadToEndAsync();
                if (!child.WaitForExit(operation == "probe" ? 3000 : 90000))
                {
                    child.Kill();
                    throw new TimeoutException();
                }
                if (child.ExitCode != 0) throw new InvalidDataException();
                return output.Result.Trim();
            }
        }

    }
}
