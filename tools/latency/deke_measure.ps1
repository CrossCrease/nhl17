# Press-to-pixels latency: sends right-stick dekes through the pad pipe (as SDL gamepad events,
# the real-controller path) and times the first visible change in a region of the game window,
# grabbed from the composed desktop (what the monitor gets).
# deke_measure.ps1 -GamePid <pid> -X <client x> -Y <client y> [-Size 200] [-Trials 16] [-Setup "padqueue flood"]
# -LoadHz 500: keeps the pad queue busy like a moving stick (small L2 analog changes, no on-screen effect).
param([int]$GamePid, [int]$X, [int]$Y, [int]$Size = 200, [int]$Trials = 16, [string]$Setup = '',
      [int]$HoldMs = 300, [string]$Out = '', [int]$LoadHz = 0)
$ErrorActionPreference = 'Stop'
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Collections.Generic;

public static class Deke {
    [DllImport("user32.dll")] static extern bool ClientToScreen(IntPtr h, ref POINT p);
    [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr c);
    [StructLayout(LayoutKind.Sequential)] struct POINT { public int X, Y; }

    static NamedPipeClientStream pipe; static StreamReader reader; static StreamWriter writer;
    static readonly object sendLock = new object(); static volatile bool loadOn;
    public static string Send(string line) { lock (sendLock) { writer.WriteLine(line); writer.Flush(); return reader.ReadLine(); } }
    static void Load(int hz) {
        var w = Stopwatch.StartNew(); long k = 0;
        while (loadOn) {
            Send("l2axis " + (2 + (k % 10))); k++;
            while (loadOn && w.Elapsed.TotalMilliseconds < k * 1000.0 / hz) System.Threading.Thread.SpinWait(50);
        }
        Send("l2axis 0");
    }

    static byte[] Grab(Graphics g, Bitmap bmp, int sx, int sy, int n) {
        g.CopyFromScreen(sx, sy, 0, 0, new Size(n, n));
        var d = bmp.LockBits(new Rectangle(0, 0, n, n), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
        var buf = new byte[n * n * 4];
        Marshal.Copy(d.Scan0, buf, 0, buf.Length);
        bmp.UnlockBits(d);
        var lum = new byte[n * n];
        for (int i = 0; i < n * n; i++) lum[i] = (byte)((buf[i*4] + 2*buf[i*4+1] + buf[i*4+2]) >> 2);
        return lum;
    }
    static int Changed(byte[] a, byte[] b) {
        int c = 0; for (int i = 0; i < a.Length; i++) if (Math.Abs(a[i] - b[i]) > 24) c++; return c;
    }

    public static List<string> Run(int pid, IntPtr hwnd, int cx, int cy, int n, int trials, int holdMs, int loadHz) {
        SetProcessDpiAwarenessContext((IntPtr)(-4));
        var p = new POINT { X = cx - n / 2, Y = cy - n / 2 }; ClientToScreen(hwnd, ref p);
        pipe = new NamedPipeClientStream(".", "shadps4-pad-" + pid, PipeDirection.InOut);
        pipe.Connect(3000); reader = new StreamReader(pipe); writer = new StreamWriter(pipe);
        var results = new List<string>();
        var bmp = new Bitmap(n, n, PixelFormat.Format32bppArgb); var g = Graphics.FromImage(bmp);
        System.Threading.Thread loader = null;
        if (loadHz > 0) { loadOn = true; loader = new System.Threading.Thread(() => Load(loadHz)); loader.Start(); System.Threading.Thread.Sleep(500); }
        var sw = Stopwatch.StartNew();
        for (int t = 0; t < trials; t++) {
            // Noise: changes between grabs while nothing is pressed (crowd, other players).
            int noise = 0; byte[] prev = Grab(g, bmp, p.X, p.Y, n), baseline = prev;
            double ns0 = sw.Elapsed.TotalMilliseconds;
            while (sw.Elapsed.TotalMilliseconds - ns0 < 150) {
                var cur = Grab(g, bmp, p.X, p.Y, n); noise = Math.Max(noise, Changed(prev, cur)); prev = cur; baseline = cur;
            }
            int threshold = Math.Max(noise * 3, n * n / 100);
            int value = (t % 2 == 0) ? 32000 : -32000;
            double t0 = sw.Elapsed.TotalMilliseconds;
            Send("sdlstick rightx " + value + " " + holdMs + " 250 0");
            double sent = sw.Elapsed.TotalMilliseconds - t0;
            double reaction = -1; int grabs = 0; double lastGrab = 0;
            while (sw.Elapsed.TotalMilliseconds - t0 < 400) {
                var cur = Grab(g, bmp, p.X, p.Y, n); grabs++;
                double now = sw.Elapsed.TotalMilliseconds - t0;
                if (Changed(baseline, cur) > threshold) { reaction = now; break; }
                lastGrab = now;
            }
            results.Add(String.Format(System.Globalization.CultureInfo.InvariantCulture, "trial {0} {1}: reaction {2:F1} ms (send {3:F1} ms, grabs {4}, noise {5}, threshold {6})",
                t + 1, value > 0 ? "right" : "left", reaction, sent, grabs, noise, threshold));
            System.Threading.Thread.Sleep(holdMs + 900);
        }
        if (loader != null) { loadOn = false; loader.Join(); }
        g.Dispose(); bmp.Dispose(); pipe.Dispose();
        return results;
    }
}
'@
$proc = Get-Process -Id $GamePid
$pipeSetup = New-Object System.IO.Pipes.NamedPipeClientStream('.', "shadps4-pad-$GamePid", 'InOut')
$pipeSetup.Connect(3000); $w = New-Object System.IO.StreamWriter($pipeSetup); $r = New-Object System.IO.StreamReader($pipeSetup)
foreach ($line in ($Setup -split '\|' | Where-Object { $_ })) { $w.WriteLine($line); $w.Flush(); [void]$r.ReadLine() }
$pipeSetup.Dispose()
$lines = [Deke]::Run($GamePid, $proc.MainWindowHandle, $X, $Y, $Size, $Trials, $HoldMs, $LoadHz)
$values = @($lines | ForEach-Object { if ($_ -match 'reaction ([\d.]+) ms') { [double]$Matches[1] } } | Sort-Object)
$lines
if ($values.Count) {
  [string]::Format([Globalization.CultureInfo]::InvariantCulture, "found {0}/{1}; median {2:F1} ms; p25 {3:F1}; p75 {4:F1}", $values.Count, $Trials, $values[[int]($values.Count/2)], $values[[int]($values.Count/4)], $values[[int]($values.Count*3/4)])
}
