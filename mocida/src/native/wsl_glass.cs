// Windows side of Liquid Glass when the Linux view runs under WSLg.
// The compositor there does not expose the desktop, and each Wayland window is
// an msrdc window on the Windows desktop. This helper moves that window and
// reads the pixels behind it. Coordinates on the wire are Linux pixels:
// Windows virtual-screen origin maps to 0,0.
using System;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;

static class WslGlass {
    delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr l);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint procId);
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
    [DllImport("user32.dll")] static extern bool GetCursorPos(out POINT p);
    [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr h, int cmd);
    [DllImport("msvcrt.dll", CallingConvention = CallingConvention.Cdecl)] static extern int _setmode(int fd, int mode);
    [StructLayout(LayoutKind.Sequential)] struct RECT { public int L, T, R, B; }
    [StructLayout(LayoutKind.Sequential)] struct POINT { public int X, Y; }

    static IntPtr hwnd = IntPtr.Zero;
    static string want = "";
    static int wantW, wantH;

    static void Origin(out int ox, out int oy) {
        ox = int.MaxValue; oy = int.MaxValue;
        foreach (Screen s in Screen.AllScreens) {
            if (s.Bounds.X < ox) ox = s.Bounds.X;
            if (s.Bounds.Y < oy) oy = s.Bounds.Y;
        }
        if (ox == int.MaxValue) { ox = 0; oy = 0; }
    }

    static string TitleOf(IntPtr h) {
        var sb = new StringBuilder(512);
        GetWindowText(h, sb, 512);
        return sb.ToString();
    }

    static bool IsMsrdc(IntPtr h) {
        uint procId;
        GetWindowThreadProcessId(h, out procId);
        try { return Process.GetProcessById((int)procId).ProcessName == "msrdc"; }
        catch { return false; }
    }

    static IntPtr Find() {
        if (hwnd != IntPtr.Zero) {
            RECT kept;
            if (GetWindowRect(hwnd, out kept) && IsMsrdc(hwnd)) return hwnd;
            hwnd = IntPtr.Zero;
        }
        IntPtr bySize = IntPtr.Zero;
        EnumWindows((h, l) => {
            if (!IsWindowVisible(h) || !IsMsrdc(h)) return true;
            RECT r; GetWindowRect(h, out r);
            int w = r.R - r.L, hh = r.B - r.T;
            /* Title lookup can wait on the Linux UI thread, which may itself
             * be waiting for this helper. Size is enough for the glass window. */
            if (wantW > 0 && Math.Abs(w - wantW) <= 16 && Math.Abs(hh - wantH) <= 48) bySize = h;
            return bySize == IntPtr.Zero;
        }, IntPtr.Zero);
        return bySize;
    }

    static bool ReadExact(Stream s, byte[] buf, int n) {
        int got = 0;
        while (got < n) {
            int r = s.Read(buf, got, n - got);
            if (r <= 0) return false;
            got += r;
        }
        return true;
    }

    static int I32(byte[] b, int o) { return BitConverter.ToInt32(b, o); }

    public static int Main() {
        _setmode(0, 0x8000);
        _setmode(1, 0x8000);
        Stream inn = Console.OpenStandardInput();
        Stream outp = Console.OpenStandardOutput();
        byte[] hdr = new byte[4];
        while (ReadExact(inn, hdr, 4)) {
            int cmd = I32(hdr, 0);
            if (cmd == 1) {
                int ox, oy; Origin(out ox, out oy);
                Screen[] screens = Screen.AllScreens;
                WriteI32(outp, screens.Length);
                foreach (Screen s in screens) {
                    WriteI32(outp, s.Bounds.X - ox);
                    WriteI32(outp, s.Bounds.Y - oy);
                    WriteI32(outp, s.Bounds.Width);
                    WriteI32(outp, s.Bounds.Height);
                    WriteI32(outp, s.Primary ? 1 : 0);
                }
            } else if (cmd == 2) {
                POINT p; GetCursorPos(out p);
                int ox, oy; Origin(out ox, out oy);
                WriteI32(outp, 1);
                WriteI32(outp, p.X - ox);
                WriteI32(outp, p.Y - oy);
            } else if (cmd == 3) {
                byte[] nbuf = new byte[4];
                if (!ReadExact(inn, nbuf, 4)) break;
                int n = I32(nbuf, 0);
                if (n < 0 || n > 512) break;
                byte[] raw = new byte[n];
                if (n > 0 && !ReadExact(inn, raw, n)) break;
                byte[] sz = new byte[8];
                if (!ReadExact(inn, sz, 8)) break;
                want = Encoding.UTF8.GetString(raw);
                wantW = I32(sz, 0); wantH = I32(sz, 4);
                hwnd = Find();
                WriteI32(outp, hwnd != IntPtr.Zero ? 1 : 0);
            } else if (cmd == 4) {
                byte[] a = new byte[16];
                if (!ReadExact(inn, a, 16)) break;
                if (hwnd == IntPtr.Zero) hwnd = Find();
                int ox, oy; Origin(out ox, out oy);
                int ok = 0;
                if (hwnd != IntPtr.Zero) {
                    ok = SetWindowPos(hwnd, IntPtr.Zero, I32(a, 0) + ox, I32(a, 4) + oy, I32(a, 8), I32(a, 12), 0x0014) ? 1 : 0;
                }
                WriteI32(outp, ok);
            } else if (cmd == 5) {
                if (hwnd == IntPtr.Zero || !IsWindowVisible(hwnd)) hwnd = Find();
                RECT r;
                if (hwnd == IntPtr.Zero || !GetWindowRect(hwnd, out r)) { WriteI32(outp, 0); continue; }
                int ox, oy; Origin(out ox, out oy);
                WriteI32(outp, 1);
                WriteI32(outp, r.L - ox);
                WriteI32(outp, r.T - oy);
                WriteI32(outp, r.R - r.L);
                WriteI32(outp, r.B - r.T);
            } else if (cmd == 6) {
                byte[] a = new byte[16];
                if (!ReadExact(inn, a, 16)) break;
                int x = I32(a, 0), y = I32(a, 4), w = I32(a, 8), h = I32(a, 12);
                if (w < 1 || h < 1 || w > 8192 || h > 8192) { WriteI32(outp, 0); continue; }
                int ox, oy; Origin(out ox, out oy);
                try {
                    using (Bitmap bmp = new Bitmap(w, h, PixelFormat.Format32bppArgb))
                    using (Graphics g = Graphics.FromImage(bmp)) {
                        g.CopyFromScreen(x + ox, y + oy, 0, 0, bmp.Size, CopyPixelOperation.SourceCopy);
                        BitmapData data = bmp.LockBits(new Rectangle(0, 0, w, h), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
                        byte[] px = new byte[w * h * 4];
                        for (int row = 0; row < h; row++)
                            Marshal.Copy(data.Scan0 + row * data.Stride, px, row * w * 4, w * 4);
                        bmp.UnlockBits(data);
                        WriteI32(outp, 1);
                        WriteI32(outp, w);
                        WriteI32(outp, h);
                        outp.Write(px, 0, px.Length);
                    }
                } catch {
                    WriteI32(outp, 0);
                }
            } else if (cmd == 7) {
                byte[] a = new byte[4];
                if (!ReadExact(inn, a, 4)) break;
                if (hwnd == IntPtr.Zero) hwnd = Find();
                int ok = 0;
                if (hwnd != IntPtr.Zero) ok = ShowWindow(hwnd, I32(a, 0) != 0 ? 5 : 0) ? 1 : 0;
                WriteI32(outp, ok);
            } else break;
            outp.Flush();
        }
        return 0;
    }

    static void WriteI32(Stream s, int v) {
        byte[] b = BitConverter.GetBytes(v);
        s.Write(b, 0, 4);
    }
}
