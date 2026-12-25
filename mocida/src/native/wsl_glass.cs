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
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr SendMessageTimeout(IntPtr h, uint msg, IntPtr w, IntPtr l, uint flags, uint timeout, out IntPtr result);
    [DllImport("user32.dll", CharSet = CharSet.Unicode, EntryPoint = "SendMessageTimeoutW")] static extern IntPtr SendMessageTimeoutText(IntPtr h, uint msg, IntPtr w, StringBuilder l, uint flags, uint timeout, out IntPtr result);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] static extern IntPtr GetTopWindow(IntPtr h);
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint procId);
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
    [DllImport("user32.dll")] static extern bool GetCursorPos(out POINT p);
    [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr h, int cmd);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] static extern bool BringWindowToTop(IntPtr h);
    [DllImport("user32.dll")] static extern bool AttachThreadInput(uint from, uint to, bool attach);
    [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
    [DllImport("user32.dll")] static extern bool AllowSetForegroundWindow(int pid);
    [DllImport("user32.dll")] static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extra);
    [DllImport("user32.dll")] static extern uint SendInput(uint n, INPUT[] inputs, int size);
    [DllImport("user32.dll")] static extern IntPtr GetWindow(IntPtr h, uint cmd);
    delegate IntPtr HookProc(int code, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] static extern IntPtr SetWindowsHookEx(int id, HookProc proc, IntPtr module, uint thread);
    [DllImport("user32.dll")] static extern IntPtr CallNextHookEx(IntPtr hook, int code, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] static extern short GetAsyncKeyState(int vk);
    [DllImport("kernel32.dll")] static extern IntPtr GetModuleHandle(string name);
    [StructLayout(LayoutKind.Sequential)] struct KBDLLHOOKSTRUCT { public uint vk; public uint scan; public uint flags; public uint time; public UIntPtr extra; }
    static HookProc hookProc;
    static IntPtr hook;
    static int hotkey;
    static readonly object hotkeyLock = new object();

    static IntPtr OnKey(int code, IntPtr w, IntPtr l) {
        if (code >= 0 && (w == (IntPtr)0x100 || w == (IntPtr)0x104)) {
            KBDLLHOOKSTRUCT info = (KBDLLHOOKSTRUCT)Marshal.PtrToStructure(l, typeof(KBDLLHOOKSTRUCT));
            bool alt = (GetAsyncKeyState(0x12) & 0x8000) != 0;
            if (info.vk == 0x20 && alt) {
                lock (hotkeyLock) hotkey = 1;
                return (IntPtr)1;
            }
        }
        return CallNextHookEx(hook, code, w, l);
    }

    static void WatchHotkey() {
        hookProc = OnKey;
        hook = SetWindowsHookEx(13, hookProc, GetModuleHandle(null), 0);
        Application.Run();
    }
    [DllImport("user32.dll")] static extern int GetWindowLong(IntPtr h, int index);
    [DllImport("dwmapi.dll")] static extern int DwmGetWindowAttribute(IntPtr h, int attr, out int value, int size);
    [DllImport("dwmapi.dll", EntryPoint = "DwmGetWindowAttribute")] static extern int DwmGetWindowRect(IntPtr h, int attr, out RECT value, int size);
    [DllImport("msvcrt.dll", CallingConvention = CallingConvention.Cdecl)] static extern int _setmode(int fd, int mode);
    [StructLayout(LayoutKind.Sequential)] struct RECT { public int L, T, R, B; }
    [StructLayout(LayoutKind.Sequential)] struct POINT { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)] struct INPUT { public uint type; public INPUTUNION u; }
    [StructLayout(LayoutKind.Explicit)] struct INPUTUNION {
        [FieldOffset(0)] public MOUSEINPUT mi;
        [FieldOffset(0)] public KEYBDINPUT ki;
    }
    [StructLayout(LayoutKind.Sequential)] struct MOUSEINPUT {
        public int dx, dy;
        public uint mouseData, flags, time;
        public IntPtr extra;
    }
    [StructLayout(LayoutKind.Sequential)] struct KEYBDINPUT {
        public ushort vk, scan;
        public uint flags, time;
        public IntPtr extra;
    }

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
        /* A plain GetWindowText waits for the window's thread. MoonFall's UI
         * thread can itself be waiting on this helper, so the title is read
         * with a timeout and an empty answer means the window is skipped. */
        IntPtr lenp;
        if (SendMessageTimeout(h, 0x000E, IntPtr.Zero, IntPtr.Zero, 2, 60, out lenp) == IntPtr.Zero) return "";
        int len = lenp.ToInt32();
        if (len <= 0 || len > 512) return "";
        var sb = new StringBuilder(len + 1);
        IntPtr copied;
        if (SendMessageTimeoutText(h, 0x000D, (IntPtr)(len + 1), sb, 2, 60, out copied) == IntPtr.Zero) return "";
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
        IntPtr closest = IntPtr.Zero;
        int closestScore = int.MaxValue;
        EnumWindows((h, l) => {
            if (!IsWindowVisible(h) || !IsMsrdc(h)) return true;
            RECT r; GetWindowRect(h, out r);
            int w = r.R - r.L, hh = r.B - r.T;
            /* Title lookup can wait on the Linux UI thread, which may itself
             * be waiting for this helper. Size is enough for the glass window. */
            if (wantW > 0 && Math.Abs(w - wantW) <= 16 && Math.Abs(hh - wantH) <= 48) {
                bySize = h;
                return false;
            }
            if (wantW > 0) {
                int score = Math.Abs(w - wantW) + Math.Abs(hh - wantH);
                if (score < closestScore) { closestScore = score; closest = h; }
            }
            return true;
        }, IntPtr.Zero);
        /* The Wayland window can still have its old size when the move is asked.
         * The closest Linux window is then resized to the requested frame. */
        return bySize != IntPtr.Zero ? bySize : closest;
    }

    static RECT BoundsOf(IntPtr h) {
        RECT frame;
        /* Extended frame bounds match the Windows glass capture, without the shadow. */
        if (DwmGetWindowRect(h, 9, out frame, Marshal.SizeOf(typeof(RECT))) != 0)
            GetWindowRect(h, out frame);
        return frame;
    }

    static bool Intersects(RECT a, Rectangle b) {
        return a.L < b.Right && a.R > b.Left && a.T < b.Bottom && a.B > b.Top;
    }

    /* Windows under the glass window, topmost first. The glass window itself is
     * left out, so the picture is the desktop the pill sits on. */
    static System.Collections.Generic.List<IntPtr> WindowsBelow(IntPtr glass, Rectangle target) {
        var below = new System.Collections.Generic.List<IntPtr>();
        IntPtr cur = GetTopWindow(IntPtr.Zero);
        bool seen = glass == IntPtr.Zero;
        int guard = 0;
        while (cur != IntPtr.Zero && guard < 512) {
            guard++;
            IntPtr next = GetWindow(cur, 2);
            if (cur == glass) seen = true;
            else if (seen && IsWindowVisible(cur) && !IsIconic(cur) && !Cloaked(cur)) {
                int ex = GetWindowLong(cur, -20);
                if ((ex & 0x20) == 0 && Intersects(BoundsOf(cur), target)) below.Add(cur);
            }
            cur = next;
        }
        return below;
    }

    static bool PaintWindow(Graphics dest, IntPtr window, Rectangle target) {
        RECT bounds = BoundsOf(window);
        int ww = bounds.R - bounds.L, wh = bounds.B - bounds.T;
        if (ww < 1 || wh < 1 || ww > 8192 || wh > 8192) return false;
        try {
            using (Bitmap shot = new Bitmap(ww, wh, PixelFormat.Format32bppArgb))
            using (Graphics wg = Graphics.FromImage(shot)) {
                IntPtr hdc = wg.GetHdc();
                bool ok = PrintWindow(window, hdc, 2);
                wg.ReleaseHdc(hdc);
                if (!ok) return false;
                int left = Math.Max(bounds.L, target.Left);
                int top = Math.Max(bounds.T, target.Top);
                int right = Math.Min(bounds.R, target.Right);
                int bottom = Math.Min(bounds.B, target.Bottom);
                if (right <= left || bottom <= top) return false;
                dest.DrawImage(shot,
                    new Rectangle(left - target.Left, top - target.Top, right - left, bottom - top),
                    new Rectangle(left - bounds.L, top - bounds.T, right - left, bottom - top),
                    GraphicsUnit.Pixel);
                return true;
            }
        } catch {
            return false;
        }
    }

    static void WriteBitmap(Stream outp, Bitmap bmp, int w, int h) {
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
        var watch = new System.Threading.Thread(WatchHotkey);
        watch.IsBackground = true;
        watch.SetApartmentState(System.Threading.ApartmentState.STA);
        watch.Start();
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
                    if (hwnd == IntPtr.Zero) hwnd = Find();
                    Rectangle target = new Rectangle(x + ox, y + oy, w, h);
                    using (Bitmap bmp = new Bitmap(w, h, PixelFormat.Format32bppArgb))
                    using (Graphics g = Graphics.FromImage(bmp)) {
                        g.Clear(Color.FromArgb(255, 16, 18, 22));
                        var below = WindowsBelow(hwnd, target);
                        int painted = 0;
                        for (int i = below.Count - 1; i >= 0; i--)
                            if (PaintWindow(g, below[i], target)) painted++;
                        /* PrintWindow can fail for a protected window. A see-through
                         * glass window then still leaves the desktop visible, so the
                         * composed screen is the picture behind it. */
                        if (painted == 0)
                            g.CopyFromScreen(target.X, target.Y, 0, 0, bmp.Size, CopyPixelOperation.SourceCopy);
                        WriteBitmap(outp, bmp, w, h);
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
            } else if (cmd == 8) {
                WriteList(outp);
            } else if (cmd == 9) {
                byte[] a = new byte[8];
                if (!ReadExact(inn, a, 8)) break;
                IntPtr target = new IntPtr(BitConverter.ToInt64(a, 0));
                int ok = 0;
                if (target != IntPtr.Zero) {
                    ShowWindow(target, 9);
                    AllowSetForegroundWindow(-1);
                    IntPtr front = GetForegroundWindow();
                    uint ignored;
                    uint self = GetCurrentThreadId();
                    uint fore = front != IntPtr.Zero ? GetWindowThreadProcessId(front, out ignored) : 0;
                    uint dest = GetWindowThreadProcessId(target, out ignored);
                    if (fore != 0) AttachThreadInput(self, fore, true);
                    if (dest != 0 && dest != fore) AttachThreadInput(self, dest, true);
                    BringWindowToTop(target);
                    ok = SetForegroundWindow(target) ? 1 : 0;
                    if (fore != 0) AttachThreadInput(self, fore, false);
                    if (dest != 0 && dest != fore) AttachThreadInput(self, dest, false);
                    if (ok == 0 && GetForegroundWindow() == target) ok = 1;
                }
                WriteI32(outp, ok);
            } else if (cmd == 10) {
                byte[] a = new byte[8];
                if (!ReadExact(inn, a, 8)) break;
                IntPtr target = new IntPtr(BitConverter.ToInt64(a, 0));
                RECT r;
                if (target == IntPtr.Zero || !GetWindowRect(target, out r)) { WriteI32(outp, 0); }
                else {
                    int ox, oy; Origin(out ox, out oy);
                    WriteI32(outp, 1);
                    WriteI32(outp, r.L - ox);
                    WriteI32(outp, r.T - oy);
                    WriteI32(outp, r.R - r.L);
                    WriteI32(outp, r.B - r.T);
                }
            } else if (cmd == 19) {
                int hit;
                lock (hotkeyLock) { hit = hotkey; hotkey = 0; }
                WriteI32(outp, hit);
            } else if (cmd == 18) {
                byte[] a = new byte[8];
                if (!ReadExact(inn, a, 8)) break;
                IntPtr target = new IntPtr(BitConverter.ToInt64(a, 0));
                int ok = target != IntPtr.Zero && PostMessage(target, 0x0010, IntPtr.Zero, IntPtr.Zero) ? 1 : 0;
                WriteI32(outp, ok);
            } else if (cmd == 11) {
                IntPtr front = GetForegroundWindow();
                WriteI32(outp, front != IntPtr.Zero ? 1 : 0);
                WriteI64(outp, front.ToInt64());
            } else if (cmd == 12) {
                byte[] a = new byte[8];
                if (!ReadExact(inn, a, 8)) break;
                int ox, oy; Origin(out ox, out oy);
                WriteI32(outp, SetCursorPos(I32(a, 0) + ox, I32(a, 4) + oy) ? 1 : 0);
            } else if (cmd == 13) {
                byte[] a = new byte[8];
                if (!ReadExact(inn, a, 8)) break;
                int button = I32(a, 0), count = I32(a, 4);
                uint down = button == 3 ? 0x0008u : button == 2 ? 0x0020u : 0x0002u;
                uint up = button == 3 ? 0x0010u : button == 2 ? 0x0040u : 0x0004u;
                if (count < 1) count = 1;
                if (count > 3) count = 3;
                for (int i = 0; i < count; i++) {
                    mouse_event(down, 0, 0, 0, UIntPtr.Zero);
                    mouse_event(up, 0, 0, 0, UIntPtr.Zero);
                }
                WriteI32(outp, 1);
            } else if (cmd == 17) {
                byte[] a = new byte[8];
                if (!ReadExact(inn, a, 8)) break;
                int button = I32(a, 0), down = I32(a, 4);
                uint flag = button == 3 ? (down != 0 ? 0x0008u : 0x0010u) : button == 2 ? (down != 0 ? 0x0020u : 0x0040u) : (down != 0 ? 0x0002u : 0x0004u);
                mouse_event(flag, 0, 0, 0, UIntPtr.Zero);
                WriteI32(outp, 1);
            } else if (cmd == 14) {
                byte[] a = new byte[8];
                if (!ReadExact(inn, a, 8)) break;
                int dx = I32(a, 0), dy = I32(a, 4);
                if (dy != 0) mouse_event(0x0800, 0, 0, unchecked((uint)(-dy)), UIntPtr.Zero);
                if (dx != 0) mouse_event(0x1000, 0, 0, unchecked((uint)dx), UIntPtr.Zero);
                WriteI32(outp, 1);
            } else if (cmd == 15 || cmd == 16) {
                byte[] nbuf = new byte[4];
                if (!ReadExact(inn, nbuf, 4)) break;
                int n = I32(nbuf, 0);
                if (n < 0 || n > 4096) break;
                byte[] raw = new byte[n];
                if (n > 0 && !ReadExact(inn, raw, n)) break;
                string text = Encoding.UTF8.GetString(raw);
                WriteI32(outp, cmd == 15 ? SendCombo(text) : SendText(text));
            } else break;
            outp.Flush();
        }
        return 0;
    }

    static void WriteI32(Stream s, int v) {
        byte[] b = BitConverter.GetBytes(v);
        s.Write(b, 0, 4);
    }

    static void WriteI64(Stream s, long v) {
        byte[] b = BitConverter.GetBytes(v);
        s.Write(b, 0, 8);
    }

    static void WriteText(Stream s, string text) {
        byte[] raw = Encoding.UTF8.GetBytes(text ?? "");
        WriteI32(s, raw.Length);
        if (raw.Length > 0) s.Write(raw, 0, raw.Length);
    }

    static bool Cloaked(IntPtr h) {
        int cloaked;
        return DwmGetWindowAttribute(h, 14, out cloaked, 4) == 0 && cloaked != 0;
    }

    static void WriteList(Stream outp) {
        var rows = new System.Collections.Generic.List<IntPtr>();
        EnumWindows((h, l) => {
            if (!IsWindowVisible(h) || Cloaked(h)) return true;
            if (GetWindow(h, 4) != IntPtr.Zero) return true;
            if ((GetWindowLong(h, -20) & 0x80) != 0) return true;
            if (hwnd != IntPtr.Zero && h == hwnd) return true;
            RECT r;
            if (!GetWindowRect(h, out r) || r.R - r.L < 40 || r.B - r.T < 40) return true;
            string title = TitleOf(h);
            if (title.Length == 0) return true;
            rows.Add(h);
            return true;
        }, IntPtr.Zero);
        int ox, oy; Origin(out ox, out oy);
        WriteI32(outp, 1);
        WriteI32(outp, rows.Count);
        foreach (IntPtr h in rows) {
            uint procId;
            GetWindowThreadProcessId(h, out procId);
            string program = "";
            try { program = Process.GetProcessById((int)procId).ProcessName.ToLowerInvariant(); } catch { }
            RECT r; GetWindowRect(h, out r);
            WriteI64(outp, h.ToInt64());
            WriteI32(outp, (int)procId);
            WriteI32(outp, r.L - ox);
            WriteI32(outp, r.T - oy);
            WriteI32(outp, r.R - r.L);
            WriteI32(outp, r.B - r.T);
            WriteText(outp, TitleOf(h));
            WriteText(outp, program);
        }
    }

    static ushort Vk(string key) {
        switch (key) {
            case "ctrl": return 0x11;
            case "alt": return 0x12;
            case "shift": return 0x10;
            case "win": case "cmd": return 0x5B;
            case "return": case "enter": return 0x0D;
            case "escape": case "esc": return 0x1B;
            case "tab": return 0x09;
            case "space": return 0x20;
            case "backspace": return 0x08;
            case "delete": return 0x2E;
            case "home": return 0x24;
            case "end": return 0x23;
            case "page-up": return 0x21;
            case "page-down": return 0x22;
            case "up": return 0x26;
            case "down": return 0x28;
            case "left": return 0x25;
            case "right": return 0x27;
            case "comma": return 0xBC;
            case "period": return 0xBE;
            case "slash": return 0xBF;
            case "backslash": return 0xDC;
            case "minus": return 0xBD;
            case "equal": return 0xBB;
            case "left-bracket": return 0xDB;
            case "right-bracket": return 0xDD;
            case "semicolon": return 0xBA;
            case "quote": return 0xDE;
            case "grave": return 0xC0;
        }
        if (key.Length == 1) {
            char c = char.ToUpperInvariant(key[0]);
            if (c >= 'A' && c <= 'Z') return c;
            if (c >= '0' && c <= '9') return c;
        }
        if (key.Length > 1 && key[0] == 'f') {
            int n;
            if (int.TryParse(key.Substring(1), out n) && n >= 1 && n <= 24) return (ushort)(0x70 + n - 1);
        }
        return 0;
    }

    static int SendCombo(string combo) {
        string[] keys = combo.Split('+');
        var vks = new System.Collections.Generic.List<ushort>();
        foreach (string key in keys) {
            ushort vk = Vk(key.Trim().ToLowerInvariant());
            if (vk == 0) return 0;
            vks.Add(vk);
        }
        foreach (ushort vk in vks) Key(vk, false);
        for (int i = vks.Count - 1; i >= 0; i--) Key(vks[i], true);
        return 1;
    }

    static int SendText(string text) {
        foreach (char c in text) {
            KeyUnicode(c, false);
            KeyUnicode(c, true);
        }
        return 1;
    }

    static void Key(ushort vk, bool up) {
        INPUT[] one = new INPUT[1];
        one[0].type = 1;
        one[0].u.ki.vk = vk;
        one[0].u.ki.flags = up ? 2u : 0u;
        SendInput(1, one, Marshal.SizeOf(typeof(INPUT)));
    }

    static void KeyUnicode(char c, bool up) {
        INPUT[] one = new INPUT[1];
        one[0].type = 1;
        one[0].u.ki.scan = c;
        one[0].u.ki.flags = 4u | (up ? 2u : 0u);
        SendInput(1, one, Marshal.SizeOf(typeof(INPUT)));
    }
}
