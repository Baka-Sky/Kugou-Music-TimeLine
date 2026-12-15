using System;
using System.Diagnostics;
using System.Linq;
using System.Runtime.InteropServices;

namespace KugouTimeline
{
    public class MemoryPlaybackState
    {
        public bool Available;
        public string WindowTitle = "";
        public string FileName = "";
        public long ProgressTicks100Ns;
        public double ProgressMs;
        public double DurationMs;
        public bool IsPlaying;
    }

    /// <summary>
    /// 无参数模式：直接读取酷狗主进程内存获取播放进度/时长/状态。
    /// 通过 kugou.dll 全局单例指针链定位播放器对象（在酷狗 20.1.71.28046 上逆向验证）。
    /// </summary>
    public class KugouMemoryReader : IDisposable
    {
        // ---- 酷狗 20.1.71.28046 kugou.dll RVA 偏移 ----
        private const long RvaGlobalSingleton = 0x2457C18; // [base+0x2457C18] -> 全局服务对象 S
        // 指针链：S+0x20 -> A；A+0x70 -> B；B+0x38 -> C；C+0x18 -> D；[D] -> E
        // E+0x1F8 -> P（进度对象）：P+0x18 为 100ns 精度的当前进度 ticks
        // E+0x198 -> Q；Q+0x30 -> M；M+0x798 -> R（播放状态对象）：
        //   R+0x778 = 时长（单位 10ms）；R+0x870 = 播放状态（1 播放 / 0 暂停）
        private const long OffS_A = 0x20;
        private const long OffA_B = 0x70;
        private const long OffB_C = 0x38;
        private const long OffC_D = 0x18;
        private const long OffE_P = 0x1F8;
        private const long OffE_Q = 0x198;
        private const long OffQ_M = 0x30;
        private const long OffM_R = 0x798;
        private const long OffP_Progress = 0x18;
        private const long OffR_Duration = 0x778;
        private const long OffR_PlayState = 0x870;

        private const uint PROCESS_VM_READ = 0x0010;
        private const uint PROCESS_QUERY_INFORMATION = 0x0400;

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr OpenProcess(uint access, bool inherit, int pid);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool ReadProcessMemory(IntPtr hProcess, IntPtr baseAddress,
            byte[] buffer, int size, out IntPtr bytesRead);

        [DllImport("kernel32.dll")]
        private static extern bool CloseHandle(IntPtr handle);

        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern int GetWindowText(IntPtr hWnd, System.Text.StringBuilder text, int count);

        private Process _process;
        private IntPtr _hProcess;
        private IntPtr _hwnd;
        private long _kugouBase;
        private int _pid;

        public string LastError { get; private set; }
        public int ProcessId { get { return _pid; } }

        public bool IsConnected
        {
            get
            {
                if (_hProcess == IntPtr.Zero || _process == null) return false;
                try { return !_process.HasExited; }
                catch { return false; }
            }
        }

        public bool TryConnect()
        {
            Dispose();
            LastError = null;

            Process main = null;
            try
            {
                main = Process.GetProcessesByName("KuGou")
                    .FirstOrDefault(p =>
                    {
                        try { return p.MainWindowHandle != IntPtr.Zero; }
                        catch { return false; }
                    });
            }
            catch
            {
            }

            if (main == null)
            {
                LastError = "未找到酷狗进程";
                return false;
            }

            IntPtr handle = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, false, main.Id);
            if (handle == IntPtr.Zero)
            {
                LastError = "无法打开酷狗进程（错误 " + Marshal.GetLastWin32Error() + "）";
                main.Dispose();
                return false;
            }

            long moduleBase = 0;
            try
            {
                foreach (ProcessModule module in main.Modules)
                {
                    string name = module.ModuleName;
                    if (!string.IsNullOrEmpty(name) && name.Equals("kugou.dll", StringComparison.OrdinalIgnoreCase))
                    {
                        moduleBase = (long)module.BaseAddress;
                        break;
                    }
                }
            }
            catch (Exception ex)
            {
                LastError = "读取酷狗模块失败: " + ex.Message;
                CloseHandle(handle);
                main.Dispose();
                return false;
            }

            if (moduleBase == 0)
            {
                LastError = "未找到 kugou.dll 模块";
                CloseHandle(handle);
                main.Dispose();
                return false;
            }

            _process = main;
            _hProcess = handle;
            _pid = main.Id;
            _kugouBase = moduleBase;
            try
            {
                main.Refresh();
                _hwnd = main.MainWindowHandle;
            }
            catch
            {
                _hwnd = IntPtr.Zero;
            }
            return true;
        }

        public bool TryRead(out MemoryPlaybackState state)
        {
            state = new MemoryPlaybackState();
            if (!IsConnected) return false;

            try
            {
                long s, a, b, c, d, e, p, q, m, r;
                if (!ReadPointer((long)_kugouBase + RvaGlobalSingleton, out s)) return false;
                if (!ReadPointer(s + OffS_A, out a)) return false;
                if (!ReadPointer(a + OffA_B, out b)) return false;
                if (!ReadPointer(b + OffB_C, out c)) return false;
                if (!ReadPointer(c + OffC_D, out d)) return false;
                if (!ReadPointer(d, out e)) return false;
                if (!ReadPointer(e + OffE_P, out p)) return false;
                if (!ReadPointer(e + OffE_Q, out q)) return false;
                if (!ReadPointer(q + OffQ_M, out m)) return false;
                if (!ReadPointer(m + OffM_R, out r)) return false;

                long ticks;
                int durationUnits;
                int playState;
                if (!ReadInt64(p + OffP_Progress, out ticks)) return false;
                if (!ReadInt32(r + OffR_Duration, out durationUnits)) return false;
                if (!ReadInt32(r + OffR_PlayState, out playState)) return false;

                double durationMs = durationUnits * 10.0; // 单位 10ms
                double progressMs = ticks / 10000.0;     // 100ns ticks -> ms
                if (durationMs < 1000 || durationMs > 24 * 3600 * 1000.0) return false;
                if (ticks < 0 || progressMs > durationMs + 5000) return false;

                string title = ReadWindowTitle();
                string fileName = ExtractSongName(title);

                state.Available = true;
                state.WindowTitle = title;
                state.FileName = fileName;
                state.ProgressTicks100Ns = ticks;
                state.ProgressMs = progressMs;
                state.DurationMs = durationMs;
                state.IsPlaying = playState != 0;
                return true;
            }
            catch
            {
                return false;
            }
        }

        public string ReadWindowTitle()
        {
            if (!IsConnected) return "";
            try
            {
                if (_hwnd == IntPtr.Zero)
                {
                    _process.Refresh();
                    _hwnd = _process.MainWindowHandle;
                    if (_hwnd == IntPtr.Zero) return "";
                }
                var sb = new System.Text.StringBuilder(512);
                int len = GetWindowText(_hwnd, sb, sb.Capacity);
                if (len <= 0)
                {
                    _process.Refresh();
                    _hwnd = _process.MainWindowHandle;
                    if (_hwnd == IntPtr.Zero) return "";
                    len = GetWindowText(_hwnd, sb, sb.Capacity);
                }
                return len > 0 ? sb.ToString() : "";
            }
            catch
            {
                return "";
            }
        }

        private static string ExtractSongName(string windowTitle)
        {
            string title = (windowTitle ?? "").Trim();
            const string suffix = " - 酷狗音乐";
            if (title.EndsWith(suffix, StringComparison.Ordinal))
                title = title.Substring(0, title.Length - suffix.Length).Trim();
            if (title == "酷狗音乐") return "";
            return title;
        }

        private static bool IsUserPointer(long value)
        {
            return value > 0x10000 && value < 0x7FFFFFFF0000L;
        }

        private bool ReadPointer(long address, out long value)
        {
            value = 0;
            byte[] buffer = new byte[8];
            IntPtr read;
            if (!ReadProcessMemory(_hProcess, (IntPtr)address, buffer, 8, out read) || (long)read != 8)
                return false;
            value = BitConverter.ToInt64(buffer, 0);
            return IsUserPointer(value);
        }

        private bool ReadInt32(long address, out int value)
        {
            value = 0;
            byte[] buffer = new byte[4];
            IntPtr read;
            if (!ReadProcessMemory(_hProcess, (IntPtr)address, buffer, 4, out read) || (long)read != 4)
                return false;
            value = BitConverter.ToInt32(buffer, 0);
            return true;
        }

        private bool ReadInt64(long address, out long value)
        {
            value = 0;
            byte[] buffer = new byte[8];
            IntPtr read;
            if (!ReadProcessMemory(_hProcess, (IntPtr)address, buffer, 8, out read) || (long)read != 8)
                return false;
            value = BitConverter.ToInt64(buffer, 0);
            return true;
        }

        public void Dispose()
        {
            if (_hProcess != IntPtr.Zero)
            {
                try { CloseHandle(_hProcess); } catch { }
                _hProcess = IntPtr.Zero;
            }
            if (_process != null)
            {
                try { _process.Dispose(); } catch { }
                _process = null;
            }
            _hwnd = IntPtr.Zero;
            _kugouBase = 0;
            _pid = 0;
        }
    }
}
