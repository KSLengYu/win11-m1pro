// Copyright (c) 2026 KSLengYu
// SPDX-License-Identifier: MIT

using System;
using System.Drawing;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;

namespace AuroraNotchGuard {
    static class Native {
        public const int ABM_NEW = 0x00000000;
        public const int ABM_REMOVE = 0x00000001;
        public const int ABM_QUERYPOS = 0x00000002;
        public const int ABM_SETPOS = 0x00000003;
        public const int ABE_TOP = 1;
        public const int ABN_POSCHANGED = 0x00000001;
        public const int WM_DISPLAYCHANGE = 0x007E;

        public const int GWL_STYLE = -16;
        public const int GWL_EXSTYLE = -20;
        public const int WS_CHILD = 0x40000000;

        public const int WS_EX_TOPMOST = 0x00000008;
        public const int WS_EX_TOOLWINDOW = 0x00000080;
        public const int WS_EX_NOACTIVATE = 0x08000000;
        public const int WS_EX_TRANSPARENT = 0x00000020;
        public const int WS_EX_LAYERED = 0x00080000;

        public const uint GA_ROOT = 2;

        public const uint EVENT_SYSTEM_FOREGROUND = 0x0003;
        public const uint EVENT_SYSTEM_MOVESIZEEND = 0x000B;
        public const uint EVENT_OBJECT_LOCATIONCHANGE = 0x800B;
        public const uint WINEVENT_OUTOFCONTEXT = 0x0000;
        public const uint WINEVENT_SKIPOWNPROCESS = 0x0002;

        public const uint SWP_NOSIZE = 0x0001;
        public const uint SWP_NOZORDER = 0x0004;
        public const uint SWP_NOACTIVATE = 0x0010;
        public const uint SWP_FRAMECHANGED = 0x0020;
        public const uint SWP_ASYNCWINDOWPOS = 0x4000;

        public static readonly IntPtr HWND_TOPMOST = new IntPtr(-1);
        public static readonly IntPtr DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = new IntPtr(-4);

        [StructLayout(LayoutKind.Sequential)]
        public struct RECT {
            public int left;
            public int top;
            public int right;
            public int bottom;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct APPBARDATA {
            public int cbSize;
            public IntPtr hWnd;
            public int uCallbackMessage;
            public int uEdge;
            public RECT rc;
            public IntPtr lParam;
        }

        public delegate void WinEventDelegate(
            IntPtr hWinEventHook,
            uint eventType,
            IntPtr hwnd,
            int idObject,
            int idChild,
            uint dwEventThread,
            uint dwmsEventTime);

        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        public struct DISPLAY_DEVICE {
            public int cb;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)]
            public string DeviceName;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)]
            public string DeviceString;
            public int StateFlags;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)]
            public string DeviceID;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)]
            public string DeviceKey;
        }

        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        public static extern bool EnumDisplayDevices(string lpDevice, uint iDevNum, ref DISPLAY_DEVICE lpDisplayDevice, uint dwFlags);

        [DllImport("user32.dll", SetLastError = true)]
        public static extern bool SetProcessDpiAwarenessContext(IntPtr dpiContext);

        [DllImport("shell32.dll")]
        public static extern uint SHAppBarMessage(int dwMessage, ref APPBARDATA pData);

        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        public static extern int RegisterWindowMessage(string lpString);

        [DllImport("user32.dll")]
        public static extern IntPtr SetWinEventHook(
            uint eventMin,
            uint eventMax,
            IntPtr hmodWinEventProc,
            WinEventDelegate lpfnWinEventProc,
            uint idProcess,
            uint idThread,
            uint dwFlags);

        [DllImport("user32.dll")]
        public static extern bool UnhookWinEvent(IntPtr hWinEventHook);

        [DllImport("user32.dll")]
        public static extern bool IsWindowVisible(IntPtr hWnd);

        [DllImport("user32.dll")]
        public static extern bool IsZoomed(IntPtr hWnd);

        [DllImport("user32.dll")]
        public static extern bool IsIconic(IntPtr hWnd);

        [DllImport("user32.dll")]
        public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);

        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        public static extern int GetClassName(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);

        [DllImport("user32.dll")]
        public static extern bool SetWindowPos(IntPtr hWnd, IntPtr hWndInsertAfter, int X, int Y, int cx, int cy, uint uFlags);

        [DllImport("user32.dll")]
        public static extern IntPtr GetForegroundWindow();

        [DllImport("user32.dll")]
        public static extern IntPtr GetAncestor(IntPtr hWnd, uint gaFlags);

        [DllImport("user32.dll", EntryPoint = "GetWindowLongPtr")]
        static extern IntPtr GetWindowLongPtr64(IntPtr hWnd, int nIndex);

        [DllImport("user32.dll", EntryPoint = "GetWindowLong")]
        static extern int GetWindowLong32(IntPtr hWnd, int nIndex);

        public static long GetWindowLongVal(IntPtr hWnd, int nIndex) {
            if (IntPtr.Size == 8)
                return GetWindowLongPtr64(hWnd, nIndex).ToInt64();
            return GetWindowLong32(hWnd, nIndex);
        }
    }

    static class NotchGeometry {
        public static bool IsNotchedPanelSize(Rectangle bounds) {
            if (bounds.Width == 3456 && bounds.Height == 2234)
                return true;
            if (bounds.Width >= 2560 && (bounds.Width % 16) == 0) {
                int below = (bounds.Width / 16) * 10;
                int diff = bounds.Height - below;
                if (diff >= 32 && diff <= 96)
                    return true;
            }
            return false;
        }

        public static Rectangle? FindNotchedScreenBounds(out Screen matchedScreen) {
            matchedScreen = null;
            Screen[] screens = Screen.AllScreens;
            for (int i = 0; i < screens.Length; i++) {
                Native.DISPLAY_DEVICE dd = new Native.DISPLAY_DEVICE();
                dd.cb = Marshal.SizeOf(typeof(Native.DISPLAY_DEVICE));
                if (Native.EnumDisplayDevices(screens[i].DeviceName, 0, ref dd, 0)) {
                    if (!string.IsNullOrEmpty(dd.DeviceID) &&
                        dd.DeviceID.IndexOf("APP1414", StringComparison.OrdinalIgnoreCase) >= 0) {
                        matchedScreen = screens[i];
                        return screens[i].Bounds;
                    }
                }
            }
            for (int i = 0; i < screens.Length; i++) {
                if (IsNotchedPanelSize(screens[i].Bounds)) {
                    matchedScreen = screens[i];
                    return screens[i].Bounds;
                }
            }
            return null;
        }

        public static Rectangle[] GetAllBounds() {
            Screen[] screens = Screen.AllScreens;
            Rectangle[] all = new Rectangle[screens.Length];
            for (int i = 0; i < screens.Length; i++)
                all[i] = screens[i].Bounds;
            return all;
        }

        public static bool HasUpperMonitorCovering(Rectangle notchedBounds, Rectangle[] allBounds, int winLeft, int winRight) {
            if (allBounds == null)
                return false;
            for (int i = 0; i < allBounds.Length; i++) {
                Rectangle other = allBounds[i];
                if (other == notchedBounds)
                    continue;
                if (other.Bottom <= notchedBounds.Top + 4 &&
                    other.Right > winLeft && other.Left < winRight &&
                    other.Right > notchedBounds.Left && other.Left < notchedBounds.Right) {
                    return true;
                }
            }
            return false;
        }

        public static bool ShouldClampFullscreen(Rectangle b, int notchHeight, Native.RECT rc) {
            if (rc.right <= b.Left || rc.left >= b.Right || rc.bottom <= b.Top || rc.top >= b.Bottom)
                return false;
            int safeTop = b.Top + notchHeight;
            return rc.left <= b.Left + 2 &&
                   rc.right >= b.Right - 2 &&
                   rc.bottom >= b.Bottom - 2 &&
                   rc.top >= b.Top - 16 &&
                   rc.top < safeTop;
        }

        public static bool ShouldClampNormalMove(Rectangle b, Rectangle[] allBounds, int notchHeight, Native.RECT rc) {
            if (rc.right <= b.Left || rc.left >= b.Right || rc.bottom <= b.Top || rc.top >= b.Bottom)
                return false;
            int safeTop = b.Top + notchHeight;
            if (rc.bottom >= b.Bottom - 2 || rc.top >= safeTop)
                return false;
            if (rc.top < b.Top && HasUpperMonitorCovering(b, allBounds, rc.left, rc.right))
                return false;
            return true;
        }

        public static bool NeedsFullscreenMask(Rectangle b, int notchHeight, Native.RECT rc) {
            int safeTop = b.Top + notchHeight;
            return rc.left <= b.Left + 2 &&
                   rc.right >= b.Right - 2 &&
                   rc.bottom >= b.Bottom - 2 &&
                   rc.top >= b.Top - 16 &&
                   rc.top <= safeTop + 2;
        }

        static Native.RECT MkRect(int l, int t, int r, int b) {
            Native.RECT rc;
            rc.left = l;
            rc.top = t;
            rc.right = r;
            rc.bottom = b;
            return rc;
        }

        public static int RunSelfTest() {
            int fail = 0;
            Action<string, bool, bool> check = (name, got, exp) => {
                if (got != exp) {
                    Console.WriteLine("FAIL " + name + " got=" + got + " exp=" + exp);
                    fail++;
                } else {
                    Console.WriteLine("PASS " + name);
                }
            };

            int nh = 74;
            Rectangle internal0 = new Rectangle(0, 0, 3456, 2234);
            Rectangle upper = new Rectangle(0, -1440, 2560, 1440);
            Rectangle[] single = new Rectangle[] { internal0 };
            Rectangle[] stackedUpper = new Rectangle[] { internal0, upper };
            Rectangle side = new Rectangle(-2560, 0, 2560, 1440);
            Rectangle[] sideBySide = new Rectangle[] { internal0, side };
            Rectangle extPrimary = new Rectangle(0, 0, 2560, 1440);
            Rectangle internalBelow = new Rectangle(0, 1440, 3456, 2234);
            Rectangle[] extAbove = new Rectangle[] { extPrimary, internalBelow };

            // 1. Single monitor normal clamp
            check("1_single_normal", ShouldClampNormalMove(internal0, single, nh, MkRect(100, 20, 1200, 800)), true);
            // 2. Stacked upper, window completely on upper
            check("2_upper_only_normal", ShouldClampNormalMove(internal0, stackedUpper, nh, MkRect(100, -1200, 1200, -200)), false);
            check("2_upper_only_fs", ShouldClampFullscreen(internal0, nh, MkRect(100, -1200, 1200, -200)), false);
            // 3. Stacked upper, window dragged upward straddling seam
            check("3_upper_straddle_normal", ShouldClampNormalMove(internal0, stackedUpper, nh, MkRect(100, -150, 1200, 650)), false);
            // 4. Stacked upper, window dropped inside internal notch band
            check("4_upper_internal_notch_normal", ShouldClampNormalMove(internal0, stackedUpper, nh, MkRect(100, 30, 1200, 800)), true);
            // 5. Stacked upper, fullscreen on internal vs spanning both
            check("5_upper_fs_internal", ShouldClampFullscreen(internal0, nh, MkRect(0, 0, 3456, 2234)), true);
            check("5_upper_fs_span", ShouldClampFullscreen(internal0, nh, MkRect(0, -1440, 3456, 2234)), false);
            // 6. Side-by-side, window pushed above internal top bezel (no upper monitor)
            check("6_side_above_top_normal", ShouldClampNormalMove(internal0, sideBySide, nh, MkRect(100, -10, 1200, 700)), true);
            // 7. External primary above, internal below
            check("7_ext_primary_on_ext", ShouldClampNormalMove(internalBelow, extAbove, nh, MkRect(100, 20, 1200, 800)), false);
            check("7_ext_primary_straddle", ShouldClampNormalMove(internalBelow, extAbove, nh, MkRect(100, 1300, 1200, 2000)), false);
            check("7_ext_primary_internal_notch", ShouldClampNormalMove(internalBelow, extAbove, nh, MkRect(100, 1460, 1200, 2200)), true);
            // Bonus: NeedsFullscreenMask check for upper vs internal
            check("mask_internal_fs", NeedsFullscreenMask(internal0, nh, MkRect(0, 0, 3456, 2234)), true);
            check("mask_span_fs", NeedsFullscreenMask(internal0, nh, MkRect(0, -1440, 3456, 2234)), false);
            // Bonus: window straddling upper beyond upper's right edge (no upper monitor covering win)
            check("8_upper_no_x_overlap", ShouldClampNormalMove(internal0, stackedUpper, nh, MkRect(2700, -10, 3400, 700)), true);

            return fail == 0 ? 0 : 1;
        }
    }

    class NotchForm : Form {
        const string LogPath = @"C:\Aurora\NotchGuard.log";
        int callbackMsg;
        bool appBarRegistered;
        int forcedNotchHeight;
        int currentNotchHeight;
        IntPtr hookMoveFg;
        IntPtr hookLocation;
        Native.WinEventDelegate winEventProc;
        System.Windows.Forms.Timer pollTimer;
        bool positioning;
        bool maskOpaque;
        bool hasNotchedScreen;
        Rectangle notchedBounds;
        string lastLoggedState;

        IntPtr lastClampHwnd = IntPtr.Zero;
        long lastClampTick;
        long clampBurstStartTick;
        int clampBurstCount;

        static readonly string[] IgnoredClasses = new string[] {
            "Progman",
            "WorkerW",
            "Shell_TrayWnd",
            "Shell_SecondaryTrayWnd",
            "XamlExplorerHostIslandWindow",
            "Windows.UI.Core.CoreWindow",
            "ControlCenterWindow",
            "ForegroundStaging",
            "MultitaskingViewFrame",
            "LockScreenBackstopFrame"
        };

        public NotchForm(int forcedHeight) {
            forcedNotchHeight = forcedHeight;
            FormBorderStyle = FormBorderStyle.None;
            BackColor = Color.Black;
            Opacity = 0.0;
            maskOpaque = false;
            ShowInTaskbar = false;
            StartPosition = FormStartPosition.Manual;
            TopMost = true;
            Text = "AuroraNotchGuard";
            Size = new Size(100, 10);
            Location = new Point(0, 0);
        }

        protected override CreateParams CreateParams {
            get {
                CreateParams cp = base.CreateParams;
                cp.ExStyle |= Native.WS_EX_TOOLWINDOW | Native.WS_EX_NOACTIVATE | Native.WS_EX_TOPMOST | Native.WS_EX_LAYERED | Native.WS_EX_TRANSPARENT;
                return cp;
            }
        }

        protected override bool ShowWithoutActivation {
            get { return true; }
        }

        static void Log(string msg) {
            try {
                Directory.CreateDirectory(@"C:\Aurora");
                File.AppendAllText(LogPath, DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss") + " " + msg + Environment.NewLine);
            } catch {
            }
        }

        int ComputeNotchHeight(Rectangle bounds) {
            if (forcedNotchHeight > 0)
                return forcedNotchHeight;
            if (bounds.Width == 3456 && bounds.Height == 2234)
                return 74;
            if (bounds.Width >= 2560 && (bounds.Width % 16) == 0) {
                int below = (bounds.Width / 16) * 10;
                int diff = bounds.Height - below;
                if (diff >= 32 && diff <= 96)
                    return diff;
            }
            return 74;
        }

        protected override void OnHandleCreated(EventArgs e) {
            base.OnHandleCreated(e);
            callbackMsg = Native.RegisterWindowMessage("AuroraNotchGuardAppBarMsg");
            RegisterAppBar();

            winEventProc = new Native.WinEventDelegate(OnWinEvent);
            hookMoveFg = Native.SetWinEventHook(
                Native.EVENT_SYSTEM_FOREGROUND,
                Native.EVENT_SYSTEM_MOVESIZEEND,
                IntPtr.Zero,
                winEventProc,
                0,
                0,
                Native.WINEVENT_OUTOFCONTEXT | Native.WINEVENT_SKIPOWNPROCESS);
            hookLocation = Native.SetWinEventHook(
                Native.EVENT_OBJECT_LOCATIONCHANGE,
                Native.EVENT_OBJECT_LOCATIONCHANGE,
                IntPtr.Zero,
                winEventProc,
                0,
                0,
                Native.WINEVENT_OUTOFCONTEXT | Native.WINEVENT_SKIPOWNPROCESS);

            pollTimer = new System.Windows.Forms.Timer();
            pollTimer.Interval = 250;
            pollTimer.Tick += delegate {
                IntPtr fg = Native.GetForegroundWindow();
                if (fg != IntPtr.Zero)
                    TryClampWindow(fg, false);
                UpdateFullscreenMask();
            };
            pollTimer.Start();

            Log("Hook fg/move=" + hookMoveFg.ToInt64() + " loc=" + hookLocation.ToInt64() + " fullscreenClamp=1");
            IntPtr initFg = Native.GetForegroundWindow();
            if (initFg != IntPtr.Zero)
                TryClampWindow(initFg, false);
            UpdateFullscreenMask();
        }

        protected override void OnFormClosing(FormClosingEventArgs e) {
            if (pollTimer != null) {
                pollTimer.Stop();
                pollTimer.Dispose();
                pollTimer = null;
            }
            if (hookLocation != IntPtr.Zero) {
                Native.UnhookWinEvent(hookLocation);
                hookLocation = IntPtr.Zero;
            }
            if (hookMoveFg != IntPtr.Zero) {
                Native.UnhookWinEvent(hookMoveFg);
                hookMoveFg = IntPtr.Zero;
            }
            UnregisterAppBar();
            base.OnFormClosing(e);
        }

        void RegisterAppBar() {
            Native.APPBARDATA abd = new Native.APPBARDATA();
            abd.cbSize = Marshal.SizeOf(typeof(Native.APPBARDATA));
            abd.hWnd = Handle;
            abd.uCallbackMessage = callbackMsg;
            Native.SHAppBarMessage(Native.ABM_NEW, ref abd);
            appBarRegistered = true;
            SetAppBarPosition();
        }

        void UnregisterAppBar() {
            if (!appBarRegistered) return;
            Native.APPBARDATA abd = new Native.APPBARDATA();
            abd.cbSize = Marshal.SizeOf(typeof(Native.APPBARDATA));
            abd.hWnd = Handle;
            Native.SHAppBarMessage(Native.ABM_REMOVE, ref abd);
            appBarRegistered = false;
        }

        void LogStateDedup(string key, string msg) {
            if (lastLoggedState == key)
                return;
            lastLoggedState = key;
            Log(msg);
        }

        void SetAppBarPosition() {
            if (positioning) return;
            positioning = true;
            try {
                Screen matchedScreen;
                Rectangle? found = NotchGeometry.FindNotchedScreenBounds(out matchedScreen);
                if (!found.HasValue) {
                    hasNotchedScreen = false;
                    if (maskOpaque) {
                        maskOpaque = false;
                        Opacity = 0.0;
                    }
                    if (appBarRegistered)
                        UnregisterAppBar();
                    LogStateDedup("none", "No active notched panel detected; AppBar unregistered");
                    return;
                }

                Rectangle b = found.Value;
                hasNotchedScreen = true;
                notchedBounds = b;
                currentNotchHeight = ComputeNotchHeight(b);

                if (!appBarRegistered) {
                    Native.APPBARDATA reg = new Native.APPBARDATA();
                    reg.cbSize = Marshal.SizeOf(typeof(Native.APPBARDATA));
                    reg.hWnd = Handle;
                    reg.uCallbackMessage = callbackMsg;
                    Native.SHAppBarMessage(Native.ABM_NEW, ref reg);
                    appBarRegistered = true;
                }

                Native.APPBARDATA abd = new Native.APPBARDATA();
                abd.cbSize = Marshal.SizeOf(typeof(Native.APPBARDATA));
                abd.hWnd = Handle;
                abd.uEdge = Native.ABE_TOP;
                abd.rc.left = b.Left;
                abd.rc.top = b.Top;
                abd.rc.right = b.Right;
                abd.rc.bottom = b.Top + currentNotchHeight;

                Native.SHAppBarMessage(Native.ABM_QUERYPOS, ref abd);
                abd.rc.top = b.Top;
                abd.rc.bottom = b.Top + currentNotchHeight;
                Native.SHAppBarMessage(Native.ABM_SETPOS, ref abd);

                int w = abd.rc.right - abd.rc.left;
                int h = abd.rc.bottom - abd.rc.top;
                Native.SetWindowPos(
                    Handle,
                    Native.HWND_TOPMOST,
                    abd.rc.left,
                    abd.rc.top,
                    w,
                    h,
                    Native.SWP_NOACTIVATE | Native.SWP_FRAMECHANGED);

                Rectangle wa = matchedScreen != null ? matchedScreen.WorkingArea : b;
                string key = b.Left + "," + b.Top + "," + b.Width + "x" + b.Height + "|" +
                             currentNotchHeight + "|" +
                             wa.Left + "," + wa.Top + "," + wa.Width + "x" + wa.Height + "|" +
                             abd.rc.left + "," + abd.rc.top + "," + abd.rc.right + "," + abd.rc.bottom;
                LogStateDedup(key,
                    "Notched=" + b.Left + "," + b.Top + " " + b.Width + "x" + b.Height +
                    " notchH=" + currentNotchHeight +
                    " AppBar=(" + abd.rc.left + "," + abd.rc.top + "," + abd.rc.right + "," + abd.rc.bottom + ")" +
                    " WorkingArea=(" + wa.Left + "," + wa.Top + "," + wa.Width + "," + wa.Height + ")" +
                    " transparent=1 fullscreenClamp=1 multiMon=1");
            } finally {
                positioning = false;
            }
        }

        bool IsClampableAppWindow(IntPtr hwnd) {
            if (hwnd == IntPtr.Zero || hwnd == Handle)
                return false;
            if (!Native.IsWindowVisible(hwnd) || Native.IsIconic(hwnd))
                return false;
            if (Native.GetAncestor(hwnd, Native.GA_ROOT) != hwnd)
                return false;

            long style = Native.GetWindowLongVal(hwnd, Native.GWL_STYLE);
            if ((style & Native.WS_CHILD) != 0)
                return false;
            long exStyle = Native.GetWindowLongVal(hwnd, Native.GWL_EXSTYLE);
            if ((exStyle & (Native.WS_EX_TOOLWINDOW | Native.WS_EX_NOACTIVATE | Native.WS_EX_TRANSPARENT)) != 0)
                return false;

            StringBuilder sb = new StringBuilder(128);
            Native.GetClassName(hwnd, sb, sb.Capacity);
            string cls = sb.ToString();
            for (int i = 0; i < IgnoredClasses.Length; i++) {
                if (cls == IgnoredClasses[i])
                    return false;
            }
            return true;
        }

        bool ShouldAllowFullscreenClamp(IntPtr hwnd) {
            long now = Environment.TickCount & 0x7FFFFFFF;
            if (hwnd != lastClampHwnd) {
                lastClampHwnd = hwnd;
                lastClampTick = now;
                clampBurstStartTick = now;
                clampBurstCount = 1;
                return true;
            }
            if (now - lastClampTick < 150) {
                if (now - clampBurstStartTick <= 600 && clampBurstCount >= 3)
                    return false;
            }
            if (now - clampBurstStartTick > 600) {
                clampBurstStartTick = now;
                clampBurstCount = 0;
            }
            lastClampTick = now;
            clampBurstCount++;
            return true;
        }

        void TryClampWindow(IntPtr hwnd, bool allowNormalMoveClamp) {
            if (!hasNotchedScreen || !IsClampableAppWindow(hwnd))
                return;

            Native.RECT rc;
            if (!Native.GetWindowRect(hwnd, out rc))
                return;

            Rectangle b = notchedBounds;
            int safeTop = b.Top + currentNotchHeight;
            int safeHeight = b.Height - currentNotchHeight;

            // True fullscreen window covering notched monitor bounds including notch band.
            if (NotchGeometry.ShouldClampFullscreen(b, currentNotchHeight, rc)) {
                if (!ShouldAllowFullscreenClamp(hwnd))
                    return;
                Native.SetWindowPos(
                    hwnd,
                    IntPtr.Zero,
                    b.Left,
                    safeTop,
                    b.Width,
                    safeHeight,
                    Native.SWP_NOZORDER | Native.SWP_NOACTIVATE | Native.SWP_ASYNCWINDOWPOS);
                StringBuilder sb = new StringBuilder(64);
                Native.GetClassName(hwnd, sb, sb.Capacity);
                Log("Clamped fullscreen hwnd=0x" + hwnd.ToInt64().ToString("X") + " class=" + sb.ToString() +
                    " from=(" + rc.left + "," + rc.top + "," + rc.right + "," + rc.bottom + ")" +
                    " to=(" + b.Left + "," + safeTop + "," + (b.Left + b.Width) + "," + (safeTop + safeHeight) + ")");
                return;
            }

            // Normal unmaximized window slipped into the notch band on move/resize end.
            if (allowNormalMoveClamp && !Native.IsZoomed(hwnd) &&
                NotchGeometry.ShouldClampNormalMove(b, NotchGeometry.GetAllBounds(), currentNotchHeight, rc)) {
                Native.SetWindowPos(
                    hwnd,
                    IntPtr.Zero,
                    rc.left,
                    safeTop,
                    0,
                    0,
                    Native.SWP_NOSIZE | Native.SWP_NOZORDER | Native.SWP_NOACTIVATE | Native.SWP_ASYNCWINDOWPOS);
            }
        }

        void UpdateFullscreenMask() {
            if (!hasNotchedScreen) {
                if (maskOpaque) {
                    maskOpaque = false;
                    Opacity = 0.0;
                }
                return;
            }

            Rectangle b = notchedBounds;
            bool needOpaque = false;

            IntPtr fg = Native.GetForegroundWindow();
            if (IsClampableAppWindow(fg)) {
                Native.RECT rc;
                if (Native.GetWindowRect(fg, out rc)) {
                    if (NotchGeometry.NeedsFullscreenMask(b, currentNotchHeight, rc))
                        needOpaque = true;
                }
            }

            if (needOpaque) {
                if (!maskOpaque) {
                    maskOpaque = true;
                    Opacity = 1.0;
                    Native.SetWindowPos(
                        Handle,
                        Native.HWND_TOPMOST,
                        b.Left,
                        b.Top,
                        b.Width,
                        currentNotchHeight,
                        Native.SWP_NOACTIVATE);
                }
            } else {
                if (maskOpaque) {
                    maskOpaque = false;
                    Opacity = 0.0;
                }
            }
        }

        void OnWinEvent(
            IntPtr hWinEventHook,
            uint eventType,
            IntPtr hwnd,
            int idObject,
            int idChild,
            uint dwEventThread,
            uint dwmsEventTime) {
            if (idObject != 0 || hwnd == IntPtr.Zero || hwnd == Handle)
                return;
            if (eventType == Native.EVENT_SYSTEM_MOVESIZEEND) {
                TryClampWindow(hwnd, true);
                UpdateFullscreenMask();
            } else if (eventType == Native.EVENT_SYSTEM_FOREGROUND || eventType == Native.EVENT_OBJECT_LOCATIONCHANGE) {
                TryClampWindow(hwnd, false);
                if (eventType == Native.EVENT_SYSTEM_FOREGROUND || hwnd == Native.GetForegroundWindow())
                    UpdateFullscreenMask();
            }
        }

        protected override void WndProc(ref Message m) {
            if (callbackMsg != 0 && m.Msg == callbackMsg) {
                if (m.WParam.ToInt32() == Native.ABN_POSCHANGED)
                    SetAppBarPosition();
            } else if (m.Msg == Native.WM_DISPLAYCHANGE) {
                SetAppBarPosition();
                UpdateFullscreenMask();
            }
            base.WndProc(ref m);
        }
    }

    static class Program {
        [STAThread]
        static int Main(string[] args) {
            if (args.Length > 0 && string.Equals(args[0], "--self-test", StringComparison.OrdinalIgnoreCase)) {
                return NotchGeometry.RunSelfTest();
            }
            bool createdNew;
            using (Mutex mutex = new Mutex(true, @"Local\AuroraNotchGuard", out createdNew)) {
                if (!createdNew)
                    return 0;
                try {
                    Native.SetProcessDpiAwarenessContext(Native.DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
                } catch {
                }
                int forced = 0;
                if (args.Length > 0) {
                    int parsed;
                    if (int.TryParse(args[0], out parsed) && parsed >= 16 && parsed <= 200)
                        forced = parsed;
                }
                Application.EnableVisualStyles();
                Application.SetCompatibleTextRenderingDefault(false);
                Application.Run(new NotchForm(forced));
            }
            return 0;
        }
    }
}
