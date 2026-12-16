using System;
using System.Diagnostics;
using System.IO;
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

        // 无参数模式跳转进度：
        // kugou.dll + 0x2457BF0 -> G；G+0x18 -> H（kgplayer 对象）；
        // H 的虚表 +0x50 -> kgplayer.dll+0xEE50 -> 实际 seek 方法（rcx=H, rdx=目标 100ns ticks）
        private const long RvaSeekSingleton = 0x2457BF0;
        private const long OffG_H = 0x18;
        private const long OffH_SeekMethod = 0x50;

        // ---- 特征定位（更抗更新的只读定位方式）----
        // 在 kugou.dll 的 .text 中搜索播放器对象构造函数特征码，由首条 lea 推出虚表地址，
        // 再在私有可写内存中查找以该虚表开头的对象。字段偏移先用 20.1.71 的 +0x40/+0xF8，
        // 每次读取都会校验；若字段布局变化，会尝试在对象内自动寻找随 1x 时间推进的 100ns 字段。
        private static readonly int[] CtorPattern =
        {
            0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48, 0x89, 0x01,
            0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48, 0x89, 0x41, 0x08,
            0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48, 0x89, 0x41, 0x10,
            0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48, 0x89, 0x41, 0x18,
            0x44, 0x89, 0x71, 0x20, 0x4C, 0x89, 0x71, 0x28, 0x4C, 0x89, 0x71, 0x30,
            0xC7, 0x41, 0x38, 0x64, 0x00, 0x00, 0x00,
        };
        private const int SigPositionOffset = 0x40;
        private const int SigDurationOffset = 0xF8;
        private const long MaxTrackTicks = 4L * 3600 * 1000 * 10000;
        private const uint MEM_COMMIT = 0x1000;
        private const uint MEM_PRIVATE = 0x20000;
        private const uint PAGE_READWRITE = 0x04;

        private const uint PROCESS_VM_READ = 0x0010;
        private const uint PROCESS_QUERY_INFORMATION = 0x0400;
        private const uint PROCESS_VM_WRITE = 0x0020;
        private const uint PROCESS_VM_OPERATION = 0x0008;
        private const uint PROCESS_CREATE_THREAD = 0x0002;

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr OpenProcess(uint access, bool inherit, int pid);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool ReadProcessMemory(IntPtr hProcess, IntPtr baseAddress,
            byte[] buffer, int size, out IntPtr bytesRead);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool WriteProcessMemory(IntPtr hProcess, IntPtr baseAddress,
            byte[] buffer, int size, out IntPtr bytesWritten);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr VirtualAllocEx(IntPtr hProcess, IntPtr lpAddress,
            UIntPtr dwSize, uint flAllocationType, uint flProtect);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool VirtualFreeEx(IntPtr hProcess, IntPtr lpAddress,
            UIntPtr dwSize, uint dwFreeType);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr CreateRemoteThread(IntPtr hProcess, IntPtr lpThreadAttributes,
            UIntPtr dwStackSize, IntPtr lpStartAddress, IntPtr lpParameter,
            uint dwCreationFlags, out uint lpThreadId);

        [DllImport("kernel32.dll")]
        private static extern uint WaitForSingleObject(IntPtr hHandle, uint dwMilliseconds);

        [DllImport("kernel32.dll")]
        private static extern bool GetExitCodeThread(IntPtr hThread, out uint lpExitCode);

        [DllImport("kernel32.dll")]
        private static extern bool CloseHandle(IntPtr handle);

        [StructLayout(LayoutKind.Sequential)]
        private struct MEMORY_BASIC_INFORMATION
        {
            public IntPtr BaseAddress;
            public IntPtr AllocationBase;
            public uint AllocationProtect;
            public IntPtr RegionSize;
            public uint State;
            public uint Protect;
            public uint Type;
        }

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr VirtualQueryEx(IntPtr hProcess, IntPtr address,
            out MEMORY_BASIC_INFORMATION info, IntPtr length);

        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        private static extern int GetWindowText(IntPtr hWnd, System.Text.StringBuilder text, int count);

        private Process _process;
        private IntPtr _hProcess;
        private IntPtr _hwnd;
        private long _kugouBase;
        private long _kugouSize;
        private int _pid;
        private bool _canSeek;

        private long _sigVtable;
        private long _sigObject;
        private int _sigPosOffset = SigPositionOffset;
        private int _sigDurOffset = SigDurationOffset;
        private long _lastSigLocateSw;
        private long _lastSigPosTicks;
        private long _lastSigMoveSw;
        private bool _sigIsPlaying;

        // ---- 32 位（WOW64）旧版酷狗适配：20.0.x / 10.x ----
        // 20.0.x（20.0.81 实测）：播放器对象 vtable 在构造函数 0x9A3DE6 处写入；
        //   +0x98 = 时长（毫秒 dword），+0xA0 = 位置（100ns ticks），+0xA8 = mixsongid。
        // 10.x（10.1.93 实测）：播放器对象 vtable 在构造函数 0x75512 处写入；
        //   +0x90 = 时长（毫秒 dword），+0x98 = 位置（100ns ticks），+0xA0 = mixsongid。
        private static readonly int[] X86Ctor20Player =
        {
            0xC7, 0x03, -1, -1, -1, -1, 0x89, 0x43, 0x08, 0x89, 0x43, 0x0C, 0x8D, 0x4B, 0x10, 0xC6, 0x45, 0xFC, 0x02
        };
        private static readonly int[] X86Ctor10Player =
        {
            0xC7, 0x07, -1, -1, -1, -1, 0x89, 0x5F, 0x08, 0x89, 0x5F, 0x0C, 0x8D, 0x4F, 0x10, 0xC6, 0x45, 0xFC, 0x02
        };
        private const int X86LayoutUnknown = 0;
        private const int X86Layout20 = 1;
        private const int X86Layout10 = 2;

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool IsWow64Process(IntPtr hProcess, out bool isWow64);

        private bool _isWow64;
        private int _x86Layout;
        private uint _x86PosVtable;
        private long _x86PlayerObject;
        private long _lastX86LocateSw;
        private long _lastX86PosTicks = -1;
        private long _x86LastMoveSw;
        private bool _x86IsPlaying;

        public string LastError { get; private set; }
        public int ProcessId { get { return _pid; } }
        public bool CanSeek { get { return _canSeek; } }
        public bool SignatureLocated { get { return _sigObject != 0 || _x86PlayerObject != 0; } }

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
            long moduleBase = 0;
            long moduleSize = 0;
            try
            {
                var candidates = Process.GetProcessesByName("KuGou");
                // 优先选择同时加载 kgplayer.dll 与 kugou.dll 的主进程（CEF 多进程中只有主进程持有播放器对象）
                foreach (var p in candidates)
                {
                    try
                    {
                        long kb = 0, ks = 0;
                        bool hasPlayer = false;
                        foreach (ProcessModule module in p.Modules)
                        {
                            string name = module.ModuleName;
                            if (string.IsNullOrEmpty(name)) continue;
                            if (name.Equals("kugou.dll", StringComparison.OrdinalIgnoreCase))
                            {
                                kb = (long)module.BaseAddress;
                                ks = module.ModuleMemorySize;
                            }
                            else if (name.Equals("kgplayer.dll", StringComparison.OrdinalIgnoreCase))
                            {
                                hasPlayer = true;
                            }
                        }
                        if (kb != 0 && hasPlayer && p.MainWindowHandle != IntPtr.Zero)
                        {
                            main = p; moduleBase = kb; moduleSize = ks;
                            break;
                        }
                        if (kb != 0 && hasPlayer && main == null)
                        {
                            main = p; moduleBase = kb; moduleSize = ks;
                        }
                    }
                    catch
                    {
                    }
                }
                if (main == null)
                {
                    main = candidates.FirstOrDefault(p =>
                    {
                        try { return p.MainWindowHandle != IntPtr.Zero; }
                        catch { return false; }
                    });
                }
            }
            catch
            {
            }

            if (main == null)
            {
                LastError = "未找到酷狗进程";
                return false;
            }

            // 优先申请写/远程线程权限用于跳转进度；失败则退回只读权限
            IntPtr handle = OpenProcess(
                PROCESS_VM_READ | PROCESS_QUERY_INFORMATION | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_CREATE_THREAD,
                false, main.Id);
            bool canSeek = handle != IntPtr.Zero;
            if (handle == IntPtr.Zero)
            {
                handle = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, false, main.Id);
            }
            if (handle == IntPtr.Zero)
            {
                LastError = "无法打开酷狗进程（错误 " + Marshal.GetLastWin32Error() + "）";
                main.Dispose();
                return false;
            }

            if (moduleBase == 0)
            {
                try
                {
                    foreach (ProcessModule module in main.Modules)
                    {
                        string name = module.ModuleName;
                        if (!string.IsNullOrEmpty(name) && name.Equals("kugou.dll", StringComparison.OrdinalIgnoreCase))
                        {
                            moduleBase = (long)module.BaseAddress;
                            moduleSize = module.ModuleMemorySize;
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
            _kugouSize = moduleSize;
            _canSeek = canSeek;
            _isWow64 = false;
            try { IsWow64Process(handle, out _isWow64); } catch { _isWow64 = false; }
            ResetX86State();
            _sigVtable = 0;
            _sigObject = 0;
            _sigPosOffset = SigPositionOffset;
            _sigDurOffset = SigDurationOffset;
            _lastSigLocateSw = 0;
            _lastSigPosTicks = -1;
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
            if (_isWow64) return TryReadX86(out state);
            if (TryReadSignature(out state)) return true;
            return TryReadLegacy(out state);
        }

        private bool TryReadLegacy(out MemoryPlaybackState state)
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

        private void ResetSignature()
        {
            _sigVtable = 0;
            _sigObject = 0;
            _sigPosOffset = SigPositionOffset;
            _sigDurOffset = SigDurationOffset;
            _lastSigPosTicks = -1;
            _sigIsPlaying = false;
        }

        private void ResetX86Objects()
        {
            _x86PlayerObject = 0;
            _lastX86LocateSw = 0;
            _lastX86PosTicks = -1;
            _x86LastMoveSw = 0;
            _x86IsPlaying = false;
        }

        private void ResetX86State()
        {
            _x86Layout = X86LayoutUnknown;
            _x86PosVtable = 0;
            ResetX86Objects();
        }

        private bool ReadKugouTextSection(out byte[] text)
        {
            text = null;
            if (_kugouBase == 0 || _kugouSize == 0) return false;
            byte[] header;
            if (!ReadBytes(_kugouBase, 0x1000, out header)) return false;
            if (header[0] != (byte)'M' || header[1] != (byte)'Z') return false;
            int peOffset = BitConverter.ToInt32(header, 0x3C);
            if (peOffset < 0 || peOffset > header.Length - 24) return false;
            if (header[peOffset] != (byte)'P' || header[peOffset + 1] != (byte)'E') return false;
            int sectionCount = BitConverter.ToUInt16(header, peOffset + 6);
            int optSize = BitConverter.ToUInt16(header, peOffset + 20);
            int sectionTable = peOffset + 24 + optSize;
            int textRva = 0;
            int textSize = 0;
            for (int i = 0; i < sectionCount; i++)
            {
                int entry = sectionTable + i * 40;
                if (entry + 40 > header.Length) break;
                if (header[entry] == (byte)'.' && header[entry + 1] == (byte)'t' && header[entry + 2] == (byte)'e'
                    && header[entry + 3] == (byte)'x' && header[entry + 4] == (byte)'t')
                {
                    textSize = BitConverter.ToInt32(header, entry + 8);
                    textRva = BitConverter.ToInt32(header, entry + 12);
                    break;
                }
            }
            if (textSize <= 0 || textSize > 128 * 1024 * 1024 || (long)textRva + textSize > _kugouSize) return false;
            return ReadBytes(_kugouBase + textRva, textSize, out text);
        }

        private uint FindX86Vtable(byte[] text, int[] pattern, int immOffset)
        {
            var values = new System.Collections.Generic.HashSet<uint>();
            int len = pattern.Length;
            int limit = text.Length - len;
            for (int i = 0; i <= limit; i++)
            {
                if (text[i] != (byte)pattern[0]) continue;
                bool match = true;
                for (int k = 1; k < len; k++)
                {
                    int expected = pattern[k];
                    if (expected >= 0 && text[i + k] != (byte)expected) { match = false; break; }
                }
                if (!match) continue;
                uint ptr = BitConverter.ToUInt32(text, i + immOffset);
                if (ptr >= (uint)_kugouBase && (long)ptr < _kugouBase + _kugouSize)
                    values.Add(ptr);
            }
            if (values.Count == 1)
            {
                foreach (uint v in values) return v;
            }
            return 0;
        }

        private bool TryResolveX86Layout()
        {
            if (_x86Layout != X86LayoutUnknown) return true;
            byte[] text;
            if (!ReadKugouTextSection(out text)) return false;
            uint v20 = FindX86Vtable(text, X86Ctor20Player, 2);
            if (v20 != 0)
            {
                _x86PosVtable = v20;
                _x86Layout = X86Layout20;
                return true;
            }
            uint v10 = FindX86Vtable(text, X86Ctor10Player, 2);
            if (v10 != 0)
            {
                _x86PosVtable = v10;
                _x86Layout = X86Layout10;
                return true;
            }
            return false;
        }

        private int X86DurOffset { get { return _x86Layout == X86Layout20 ? 0x98 : 0x90; } }
        private int X86PosOffset { get { return _x86Layout == X86Layout20 ? 0xA0 : 0x98; } }

        private static long ReadX86Pos(byte[] b, int offset)
        {
            long q = BitConverter.ToInt64(b, offset);
            if (q >= 0 && q <= MaxTrackTicks) return q;
            return BitConverter.ToUInt32(b, offset);
        }

        private bool ValidateX86Player(long obj)
        {
            byte[] b;
            if (!ReadBytes(obj, 0xB0, out b)) return false;
            if (BitConverter.ToUInt32(b, 0) != _x86PosVtable) return false;
            long durMs = BitConverter.ToUInt32(b, X86DurOffset);
            long pos = ReadX86Pos(b, X86PosOffset);
            if (durMs < 1000 || durMs * 10000L > MaxTrackTicks) return false;
            if (pos < 0 || pos > MaxTrackTicks) return false;
            if (pos > durMs * 10000L + 5000L * 10000) return false;
            return true;
        }

        private void ScanX86Objects(uint vtable, System.Func<long, bool> validate, System.Collections.Generic.List<long> results)
        {
            long address = 0;
            MEMORY_BASIC_INFORMATION mbi;
            long mbiSize = (long)Marshal.SizeOf(typeof(MEMORY_BASIC_INFORMATION));
            byte[] vtBytes = BitConverter.GetBytes(vtable);
            const int chunkBytes = 4 * 1024 * 1024;
            while (VirtualQueryEx(_hProcess, (IntPtr)address, out mbi, (IntPtr)mbiSize) != IntPtr.Zero)
            {
                long baseAddr = (long)mbi.BaseAddress;
                long regionSize = (long)mbi.RegionSize;
                if (regionSize <= 0) break;
                long next = baseAddr + regionSize;
                if (next <= address) break;
                address = next;
                if (mbi.State != MEM_COMMIT || mbi.Type != MEM_PRIVATE) continue;
                if ((mbi.Protect & 0xFF) != PAGE_READWRITE || (mbi.Protect & 0x100) != 0) continue;
                if (regionSize > 256L * 1024 * 1024) continue;
                for (long off = 0; off < regionSize; off += chunkBytes)
                {
                    int chunk = (int)Math.Min((long)chunkBytes, regionSize - off);
                    byte[] buf;
                    if (!ReadBytes(baseAddr + off, chunk, out buf)) continue;
                    for (int j = 0; j + 4 <= chunk; j += 4)
                    {
                        if (buf[j] != vtBytes[0] || buf[j + 1] != vtBytes[1] || buf[j + 2] != vtBytes[2] || buf[j + 3] != vtBytes[3])
                            continue;
                        long obj = baseAddr + off + j;
                        if (validate(obj))
                        {
                            results.Add(obj);
                            if (results.Count >= 16) return;
                        }
                    }
                }
            }
        }

        private bool TryLocateX86Objects()
        {
            if (_x86Layout != X86Layout20 && _x86Layout != X86Layout10) return false;
            var players = new System.Collections.Generic.List<long>();
            ScanX86Objects(_x86PosVtable, ValidateX86Player, players);
            if (players.Count == 0) return false;
            _x86PlayerObject = players[0];
            _lastX86PosTicks = -1;
            _x86IsPlaying = false;
            return true;
        }

        private bool TryReadX86(out MemoryPlaybackState state)
        {
            state = new MemoryPlaybackState();
            long now = Stopwatch.GetTimestamp();
            if (_x86Layout == X86LayoutUnknown)
            {
                if (_lastX86LocateSw != 0 && now - _lastX86LocateSw < Stopwatch.Frequency * 3) return false;
                _lastX86LocateSw = now;
                if (!TryResolveX86Layout()) return false;
                _lastX86LocateSw = 0;
            }
            if (_x86PlayerObject == 0)
            {
                if (_lastX86LocateSw != 0 && now - _lastX86LocateSw < Stopwatch.Frequency * 3) return false;
                _lastX86LocateSw = now;
                if (!TryLocateX86Objects()) return false;
            }

            byte[] pbuf;
            if (!ReadBytes(_x86PlayerObject, 0xB0, out pbuf))
            {
                ResetX86Objects();
                return false;
            }
            if (BitConverter.ToUInt32(pbuf, 0) != _x86PosVtable)
            {
                ResetX86Objects();
                return false;
            }

            long durMs = BitConverter.ToUInt32(pbuf, X86DurOffset);
            long posTicks = ReadX86Pos(pbuf, X86PosOffset);
            long durTicks = durMs * 10000L;

            if (durTicks < 1000L * 10000 || durTicks > MaxTrackTicks) return false;
            if (posTicks < 0 || posTicks > MaxTrackTicks) return false;
            if (posTicks > durTicks + 5000L * 10000) return false;

            if (_lastX86PosTicks >= 0)
            {
                if (posTicks != _lastX86PosTicks)
                {
                    _x86IsPlaying = true;
                    _x86LastMoveSw = now;
                }
                else if (now - _x86LastMoveSw > Stopwatch.Frequency / 2)
                {
                    _x86IsPlaying = false;
                }
            }
            else
            {
                _x86LastMoveSw = now;
                _x86IsPlaying = false;
            }
            _lastX86PosTicks = posTicks;

            string title = ReadWindowTitle();
            state.Available = true;
            state.WindowTitle = title;
            state.FileName = ExtractSongName(title);
            state.ProgressTicks100Ns = posTicks;
            state.ProgressMs = posTicks / 10000.0;
            state.DurationMs = durTicks / 10000.0;
            state.IsPlaying = _x86IsPlaying;
            return true;
        }

        private bool ReadBytes(long address, int size, out byte[] data)
        {
            data = new byte[size];
            int offset = 0;
            IntPtr read;
            while (offset < size)
            {
                int chunk = Math.Min(4 * 1024 * 1024, size - offset);
                byte[] part = new byte[chunk];
                if (!ReadProcessMemory(_hProcess, (IntPtr)(address + offset), part, chunk, out read) || (long)read != chunk)
                {
                    data = null;
                    return false;
                }
                Buffer.BlockCopy(part, 0, data, offset, chunk);
                offset += chunk;
            }
            return true;
        }

        private bool TryReadSignature(out MemoryPlaybackState state)
        {
            state = new MemoryPlaybackState();
            long now = Stopwatch.GetTimestamp();
            if (_sigObject == 0)
            {
                if (_lastSigLocateSw != 0 && now - _lastSigLocateSw < Stopwatch.Frequency * 3) return false;
                _lastSigLocateSw = now;
                if (!TryLocateSignatureObject()) return false;
            }

            byte[] obj;
            int readSize = 0x180;
            if (_sigPosOffset + 8 > readSize) readSize = _sigPosOffset + 8;
            if (_sigDurOffset + 8 > readSize) readSize = _sigDurOffset + 8;
            if (!ReadBytes(_sigObject, readSize, out obj))
            {
                ResetSignature();
                return false;
            }
            long head = BitConverter.ToInt64(obj, 0);
            if (head != _sigVtable)
            {
                ResetSignature();
                _lastSigLocateSw = 0;
                return false;
            }

            long posTicks = BitConverter.ToInt64(obj, _sigPosOffset);
            long durTicks = BitConverter.ToInt64(obj, _sigDurOffset);
            if (posTicks < 0 || posTicks > MaxTrackTicks || durTicks < 0 || durTicks > MaxTrackTicks)
            {
                ResetSignature();
                _lastSigLocateSw = 0;
                return false;
            }
            if (durTicks < 1000L * 10000) return false; // 尚未有可播放歌曲
            if (posTicks > durTicks + 5000L * 10000) return false;

            // 内存层简易播放状态推断；MainWindow 会优先用 SMTC 官方状态覆盖
            if (_lastSigPosTicks >= 0)
            {
                if (posTicks != _lastSigPosTicks)
                {
                    _sigIsPlaying = true;
                    _lastSigMoveSw = now;
                }
                else if (now - _lastSigMoveSw > Stopwatch.Frequency / 2)
                {
                    _sigIsPlaying = false;
                }
            }
            else
            {
                _lastSigMoveSw = now;
            }
            _lastSigPosTicks = posTicks;

            string title = ReadWindowTitle();
            state.Available = true;
            state.WindowTitle = title;
            state.FileName = ExtractSongName(title);
            state.ProgressTicks100Ns = posTicks;
            state.ProgressMs = posTicks / 10000.0;
            state.DurationMs = durTicks / 10000.0;
            state.IsPlaying = _sigIsPlaying;
            return true;
        }

        private bool TryLocateSignatureObject()
        {
            _sigObject = 0;
            _sigVtable = 0;
            _sigPosOffset = SigPositionOffset;
            _sigDurOffset = SigDurationOffset;

            if (_kugouBase == 0 || _kugouSize == 0) return false;
            byte[] header;
            if (!ReadBytes(_kugouBase, 0x1000, out header)) return false;
            if (header[0] != (byte)'M' || header[1] != (byte)'Z') return false;
            int peOffset = BitConverter.ToInt32(header, 0x3C);
            if (peOffset < 0 || peOffset > header.Length - 24) return false;
            if (header[peOffset] != (byte)'P' || header[peOffset + 1] != (byte)'E') return false;
            int sectionCount = BitConverter.ToUInt16(header, peOffset + 6);
            int optSize = BitConverter.ToUInt16(header, peOffset + 20);
            int sectionTable = peOffset + 24 + optSize;
            int textRva = 0;
            int textSize = 0;
            for (int i = 0; i < sectionCount; i++)
            {
                int entry = sectionTable + i * 40;
                if (entry + 40 > header.Length) break;
                if (header[entry] == (byte)'.' && header[entry + 1] == (byte)'t' && header[entry + 2] == (byte)'e'
                    && header[entry + 3] == (byte)'x' && header[entry + 4] == (byte)'t')
                {
                    textSize = BitConverter.ToInt32(header, entry + 8);
                    textRva = BitConverter.ToInt32(header, entry + 12);
                    break;
                }
            }
            if (textSize <= 0 || textSize > 128 * 1024 * 1024 || (long)textRva + textSize > _kugouSize) return false;

            byte[] text;
            if (!ReadBytes(_kugouBase + textRva, textSize, out text)) return false;
            var vtableRvas = new System.Collections.Generic.HashSet<long>();
            int patLen = CtorPattern.Length;
            int limit = text.Length - patLen;
            for (int i = 0; i <= limit; i++)
            {
                if (text[i] != 0x48) continue;
                bool match = true;
                for (int k = 1; k < patLen; k++)
                {
                    int expected = CtorPattern[k];
                    if (expected >= 0 && text[i + k] != (byte)expected)
                    {
                        match = false;
                        break;
                    }
                }
                if (!match) continue;
                int disp = BitConverter.ToInt32(text, i + 3);
                long rva = (long)textRva + i + 7 + disp;
                if (rva > 0 && rva + 8 <= _kugouSize) vtableRvas.Add(rva);
            }
            if (vtableRvas.Count != 1) return false;
            long vtable = _kugouBase + vtableRvas.First();
            if (!IsUserPointer(vtable)) return false;
            _sigVtable = vtable;

            // 在私有可读写内存中查找以该虚表开头的对象
            long firstObj = 0;
            var candidateObjs = new System.Collections.Generic.List<long>();
            long address = 0;
            MEMORY_BASIC_INFORMATION mbi;
            long mbiSize = (long)Marshal.SizeOf(typeof(MEMORY_BASIC_INFORMATION));
            while (VirtualQueryEx(_hProcess, (IntPtr)address, out mbi, (IntPtr)mbiSize) != IntPtr.Zero)
            {
                long baseAddr = (long)mbi.BaseAddress;
                long regionSize = (long)mbi.RegionSize;
                if (regionSize <= 0) break;
                long next = baseAddr + regionSize;
                if (next <= address) break;
                address = next;

                if (mbi.State != MEM_COMMIT || mbi.Type != MEM_PRIVATE) continue;
                if ((mbi.Protect & 0xFF) != PAGE_READWRITE || (mbi.Protect & 0x100) != 0) continue;
                if (regionSize > 256L * 1024 * 1024) continue;

                const int chunkBytes = 4 * 1024 * 1024;
                byte[] vtableBytes = BitConverter.GetBytes(vtable);
                for (long off = 0; off < regionSize; off += chunkBytes)
                {
                    int chunk = (int)Math.Min((long)chunkBytes, regionSize - off);
                    byte[] buf;
                    if (!ReadBytes(baseAddr + off, chunk, out buf)) continue;
                    for (int j = 0; j + 8 <= chunk; j += 8)
                    {
                        if (!ByteArrayEquals(buf, j, vtableBytes)) continue;
                        long objAddr = baseAddr + off + j;
                        if (ValidatePlayerObject(objAddr, vtable, out _, out long durTicks))
                        {
                            if (durTicks > 0)
                            {
                                _sigObject = objAddr;
                                _sigPosOffset = SigPositionOffset;
                                _sigDurOffset = SigDurationOffset;
                                return true;
                            }
                            if (firstObj == 0) firstObj = objAddr;
                            if (candidateObjs.Count < 8) candidateObjs.Add(objAddr);
                        }
                    }
                }
            }

            if (firstObj == 0) return false;
            // 固定字段偏移失效时，尝试在对象内部动态寻找 1x 推进的 100ns 位置字段与合理的时长常量
            foreach (long objAddr in candidateObjs)
            {
                int posOff, durOff;
                if (TryDiscoverFields(objAddr, vtable, out posOff, out durOff))
                {
                    _sigObject = objAddr;
                    _sigPosOffset = posOff;
                    _sigDurOffset = durOff;
                    return true;
                }
            }
            _sigObject = firstObj;
            _sigPosOffset = SigPositionOffset;
            _sigDurOffset = SigDurationOffset;
            return true;
        }

        private static bool ByteArrayEquals(byte[] buf, int offset, byte[] pattern)
        {
            for (int i = 0; i < pattern.Length; i++)
                if (buf[offset + i] != pattern[i]) return false;
            return true;
        }

        private bool ValidatePlayerObject(long objAddr, long vtable, out long posTicks, out long durTicks)
        {
            posTicks = 0;
            durTicks = 0;
            byte[] obj;
            if (!ReadBytes(objAddr, 0x180, out obj)) return false;
            if (BitConverter.ToInt64(obj, 0) != vtable) return false;
            posTicks = BitConverter.ToInt64(obj, _sigPosOffset);
            durTicks = BitConverter.ToInt64(obj, _sigDurOffset);
            if (posTicks < 0 || posTicks > MaxTrackTicks) return false;
            if (durTicks < 0 || durTicks > MaxTrackTicks) return false;
            if (durTicks > 0 && posTicks > durTicks + 5000L * 10000) return false;
            return true;
        }

        private bool TryDiscoverFields(long objAddr, long vtable, out int posOffset, out int durOffset)
        {
            posOffset = -1;
            durOffset = -1;
            const int size = 0x800;
            byte[] b1, b2;
            if (!ReadBytes(objAddr, size, out b1)) return false;
            long t1 = Stopwatch.GetTimestamp();
            System.Threading.Thread.Sleep(150);
            if (!ReadBytes(objAddr, size, out b2)) return false;
            long t2 = Stopwatch.GetTimestamp();
            double elapsedMs = (t2 - t1) * 1000.0 / Stopwatch.Frequency;
            if (elapsedMs <= 30) return false;
            double expectedTicks = elapsedMs * 10000.0;
            for (int off = 8; off + 8 <= size; off += 8)
            {
                long v1 = BitConverter.ToInt64(b1, off);
                long v2 = BitConverter.ToInt64(b2, off);
                if (v1 < 0 || v2 <= v1 || v1 > MaxTrackTicks || v2 > MaxTrackTicks) continue;
                // 必须是真正在推进的字段（1x 播放时推进量应接近经过时间），避免把静止的 0 字段误判为进度
                double delta = v2 - v1;
                if (delta < expectedTicks * 0.3 || delta > expectedTicks * 1.8) continue;
                {
                    posOffset = off;
                    long bestDur = long.MaxValue;
                    for (int doff = 8; doff + 8 <= size; doff += 8)
                    {
                        long d1 = BitConverter.ToInt64(b1, doff);
                        long d2 = BitConverter.ToInt64(b2, doff);
                        if (d1 != d2) continue;
                        if (d1 < v2 + 1000L * 10000) continue;
                        if (d1 > MaxTrackTicks) continue;
                        if (d1 < bestDur) { bestDur = d1; durOffset = doff; }
                    }
                    if (durOffset >= 0) return true;
                    posOffset = -1;
                    durOffset = -1;
                }
            }
            return false;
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
            _kugouSize = 0;
            _pid = 0;
            _canSeek = false;
            _isWow64 = false;
            ResetX86State();
            ResetSignature();
        }

        /// <summary>
        /// 无参数模式跳转进度：调用酷狗自身 seek 方法（kgplayer，rcx=H，rdx=100ns ticks）。
        /// 成功返回 null，失败返回错误信息。该操作会在酷狗进程内临时创建远程线程，调用后立即释放。
        /// </summary>
        public string Seek(double positionMs)
        {
            if (!IsConnected || _hProcess == IntPtr.Zero) return "未连接酷狗进程";
            if (_isWow64) return "当前酷狗版本（32 位旧版）暂不支持跳转进度";
            if (!_canSeek) return "当前权限不足，无法跳转进度";

            try
            {
                long s, a, b, c, d, e, q, m, r;
                if (!ReadPointer((long)_kugouBase + RvaGlobalSingleton, out s)) return "读取播放器指针失败";
                if (!ReadPointer(s + OffS_A, out a)) return "读取播放器指针失败";
                if (!ReadPointer(a + OffA_B, out b)) return "读取播放器指针失败";
                if (!ReadPointer(b + OffB_C, out c)) return "读取播放器指针失败";
                if (!ReadPointer(c + OffC_D, out d)) return "读取播放器指针失败";
                if (!ReadPointer(d, out e)) return "读取播放器指针失败";
                if (!ReadPointer(e + OffE_Q, out q)) return "读取播放器指针失败";
                if (!ReadPointer(q + OffQ_M, out m)) return "读取播放器指针失败";
                if (!ReadPointer(m + OffM_R, out r)) return "读取播放器指针失败";

                int durationUnits;
                if (!ReadInt32(r + OffR_Duration, out durationUnits)) return "读取歌曲时长失败";
                double durationMs = durationUnits * 10.0;
                if (durationMs < 1000) return "当前没有有效播放歌曲";

                double clamped = positionMs;
                if (double.IsNaN(clamped) || clamped < 0) clamped = 0;
                if (clamped > durationMs) clamped = durationMs;
                long targetTicks = (long)Math.Round(clamped * 10000.0);

                long g, h, hVt, method;
                if (!ReadPointer((long)_kugouBase + RvaSeekSingleton, out g)) return "读取音频引擎失败";
                if (!ReadPointer(g + OffG_H, out h)) return "读取音频引擎失败";
                byte[] vtBuf = new byte[8];
                IntPtr read;
                if (!ReadProcessMemory(_hProcess, (IntPtr)h, vtBuf, 8, out read) || (long)read != 8) return "读取音频引擎失败";
                hVt = BitConverter.ToInt64(vtBuf, 0);
                if (!IsUserPointer(hVt)) return "读取音频引擎失败";
                byte[] mBuf = new byte[8];
                if (!ReadProcessMemory(_hProcess, (IntPtr)(hVt + OffH_SeekMethod), mBuf, 8, out read) || (long)read != 8)
                    return "读取跳转方法失败";
                method = BitConverter.ToInt64(mBuf, 0);
                if (!IsUserPointer(method)) return "读取跳转方法失败";

                // 组装小型 shellcode：
                // sub rsp,0x28; mov rcx,H; mov rdx,targetTicks; mov rax,method; call rax;
                // 延迟循环（让酷狗异步 seek 任务完成，期间保持线程栈有效）; add rsp,0x28; xor eax,eax; ret
                using (var ms = new MemoryStream())
                {
                    ms.Write(new byte[] { 0x48, 0x83, 0xEC, 0x28 }, 0, 4);
                    ms.Write(new byte[] { 0x48, 0xB9 }, 0, 2);
                    ms.Write(BitConverter.GetBytes(h), 0, 8);
                    ms.Write(new byte[] { 0x48, 0xBA }, 0, 2);
                    ms.Write(BitConverter.GetBytes(targetTicks), 0, 8);
                    ms.Write(new byte[] { 0x48, 0xB8 }, 0, 2);
                    ms.Write(BitConverter.GetBytes(method), 0, 8);
                    ms.Write(new byte[] { 0xFF, 0xD0 }, 0, 2); // call rax
                    // 延迟循环约 0.5s：mov rcx, 0x80000000; dec rcx; jnz -5
                    ms.Write(new byte[] { 0x48, 0xB9 }, 0, 2);
                    ms.Write(BitConverter.GetBytes((long)0x80000000), 0, 8);
                    ms.Write(new byte[] { 0x48, 0xFF, 0xC9, 0x75, 0xFB }, 0, 5);
                    ms.Write(new byte[] { 0x48, 0x83, 0xC4, 0x28, 0x31, 0xC0, 0xC3 }, 0, 7);
                    byte[] stub = ms.ToArray();

                    const uint MEM_COMMIT_RESERVE = 0x3000;
                    const uint PAGE_EXECUTE_READWRITE = 0x40;
                    const uint MEM_RELEASE = 0x8000;
                    IntPtr remote = VirtualAllocEx(_hProcess, IntPtr.Zero, (UIntPtr)stub.Length, MEM_COMMIT_RESERVE, PAGE_EXECUTE_READWRITE);
                    if (remote == IntPtr.Zero) return "分配远程内存失败（错误 " + Marshal.GetLastWin32Error() + "）";
                    try
                    {
                        IntPtr written;
                        if (!WriteProcessMemory(_hProcess, remote, stub, stub.Length, out written) || (long)written != stub.Length)
                            return "写入远程调用代码失败";

                        uint threadId;
                        IntPtr thread = CreateRemoteThread(_hProcess, IntPtr.Zero, UIntPtr.Zero, remote, IntPtr.Zero, 0, out threadId);
                        if (thread == IntPtr.Zero) return "创建远程调用线程失败（错误 " + Marshal.GetLastWin32Error() + "）";
                        try
                        {
                            uint wait = WaitForSingleObject(thread, 4000);
                            if (wait != 0) return "酷狗跳转调用超时";
                            uint code;
                            if (GetExitCodeThread(thread, out code) && code != 0)
                                return "酷狗跳转调用异常（0x" + code.ToString("X8") + "）";
                            return null;
                        }
                        finally
                        {
                            CloseHandle(thread);
                        }
                    }
                    finally
                    {
                        VirtualFreeEx(_hProcess, remote, UIntPtr.Zero, MEM_RELEASE);
                    }
                }
            }
            catch (Exception ex)
            {
                return "跳转失败: " + ex.Message;
            }
        }
    }
}
