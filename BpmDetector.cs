using System;
using System.Runtime.InteropServices;
using System.Threading;

namespace KugouTimeline
{
    /// <summary>
    /// 通过 WASAPI 回环捕获当前系统正在播放的音频，
    /// 计算能量起音包络并做自相关分析，实时估计歌曲 BPM。
    /// </summary>
    public class BpmDetector : IDisposable
    {
        public event Action<double> BpmUpdated;

        private const uint CoInitMultithreaded = 0x0;
        private const uint ClsCtxAll = 0x17;
        private const int ShareModeShared = 0;
        private const uint StreamFlagsLoopback = 0x00020000;
        private const int DefaultRenderFlow = 0; // eRender
        private const int DefaultConsoleRole = 0; // eConsole

        private static readonly Guid IidAudioClient = new Guid("1CB9AD4C-DBFA-4c32-B178-C2F568A703B2");
        private static readonly Guid IidAudioCaptureClient = new Guid("C8ADBD64-E71E-48a0-A4DE-185C395CD317");
        private static readonly Guid SubTypeIeeeFloat = new Guid("00000003-0000-0010-8000-00aa00389b71");

        [DllImport("ole32.dll")]
        private static extern int CoInitializeEx(IntPtr pvReserved, uint dwCoInit);

        [DllImport("ole32.dll")]
        private static extern void CoUninitialize();

        [ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")]
        private class MmDeviceEnumeratorComObject
        {
        }

        [ComImport, InterfaceType(ComInterfaceType.InterfaceIsIUnknown), Guid("A95664D2-9614-4F35-A746-DE8DB63617E6")]
        private interface IMMDeviceEnumerator
        {
            [PreserveSig] int EnumAudioEndpoints(int dataFlow, int dwStateMask, out IntPtr ppDevices);
            [PreserveSig] int GetDefaultAudioEndpoint(int dataFlow, int role, out IMMDevice ppEndpoint);
            [PreserveSig] int GetDevice([MarshalAs(UnmanagedType.LPWStr)] string pwstrId, out IMMDevice ppDevice);
            [PreserveSig] int RegisterEndpointNotificationCallback(IntPtr pClient);
            [PreserveSig] int UnregisterEndpointNotificationCallback(IntPtr pClient);
        }

        [ComImport, InterfaceType(ComInterfaceType.InterfaceIsIUnknown), Guid("D666063F-1587-4E43-81F1-B948E807363F")]
        private interface IMMDevice
        {
            [PreserveSig] int Activate(ref Guid iid, uint dwClsCtx, IntPtr pActivationParams,
                [MarshalAs(UnmanagedType.IUnknown)] out object ppInterface);
            [PreserveSig] int OpenPropertyStore(uint dwAccess, out IntPtr ppProperties);
            [PreserveSig] int GetId([MarshalAs(UnmanagedType.LPWStr)] out string ppstrId);
            [PreserveSig] int GetState(out uint pdwState);
        }

        [ComImport, InterfaceType(ComInterfaceType.InterfaceIsIUnknown), Guid("1CB9AD4C-DBFA-4c32-B178-C2F568A703B2")]
        private interface IAudioClient
        {
            [PreserveSig] int Initialize(int shareMode, uint streamFlags, long hnsBufferDuration, long hnsPeriodicity,
                IntPtr pFormat, IntPtr audioSessionGuid);
            [PreserveSig] int GetBufferSize(out uint pNumBufferFrames);
            [PreserveSig] int GetStreamLatency(out long phnsLatency);
            [PreserveSig] int GetCurrentPadding(out uint pNumPaddingFrames);
            [PreserveSig] int IsFormatSupported(int shareMode, IntPtr pFormat, out IntPtr ppClosestMatch);
            [PreserveSig] int GetMixFormat(out IntPtr ppDeviceFormat);
            [PreserveSig] int GetDevicePeriod(out long phnsDefaultDevicePeriod, out long phnsMinimumDevicePeriod);
            [PreserveSig] int Start();
            [PreserveSig] int Stop();
            [PreserveSig] int Reset();
            [PreserveSig] int SetEventHandle(IntPtr eventHandle);
            [PreserveSig] int GetService(ref Guid riid, [MarshalAs(UnmanagedType.IUnknown)] out object ppv);
        }

        [ComImport, InterfaceType(ComInterfaceType.InterfaceIsIUnknown), Guid("C8ADBD64-E71E-48a0-A4DE-185C395CD317")]
        private interface IAudioCaptureClient
        {
            [PreserveSig] int GetBuffer(out IntPtr ppData, out uint pNumFramesToRead, out uint pdwFlags,
                out ulong pu64DevicePosition, out ulong pu64QPCPosition);
            [PreserveSig] int ReleaseBuffer(uint numFramesRead);
            [PreserveSig] int GetNextPacketSize(out uint pNumFramesInNextPacket);
        }

        private volatile bool _stop;
        private Thread _thread;

        public void Start()
        {
            Stop();
            _stop = false;
            _thread = new Thread(Run) { IsBackground = true, Name = "BpmDetector" };
            _thread.Start();
        }

        public void Stop()
        {
            _stop = true;
            Thread thread = _thread;
            if (thread != null && thread.IsAlive && thread != Thread.CurrentThread)
            {
                try { thread.Join(2000); } catch (Exception) { }
            }
            _thread = null;
        }

        public void Dispose()
        {
            Stop();
        }

        private void Emit(double bpm)
        {
            Action<double> handler = BpmUpdated;
            if (handler == null) return;
            try { handler(bpm); } catch (Exception) { }
        }

        private bool WaitStop(int ms)
        {
            int elapsed = 0;
            while (elapsed < ms && !_stop)
            {
                int step = Math.Min(50, ms - elapsed);
                Thread.Sleep(step);
                elapsed += step;
            }
            return _stop;
        }

        private void Run()
        {
            CoInitializeEx(IntPtr.Zero, CoInitMultithreaded);
            try
            {
                const int hop = 512;
                const int ringSize = 1024;
                var env = new float[ringSize];
                int envWrite = 0;
                int envCount = 0;
                double prevEnergy = 0.0;
                double displayBpm = 0.0;
                double lastEmitted = 0.0;
                int stableLocks = 0;
                int silentFrames = 0;
                bool announcedUnavailable = false;
                double fps = 93.75;

                while (!_stop)
                {
                    IMMDeviceEnumerator enumerator = null;
                    IMMDevice device = null;
                    IAudioClient client = null;
                    IAudioCaptureClient capture = null;
                    IntPtr mixFormat = IntPtr.Zero;
                    try
                    {
                        enumerator = (IMMDeviceEnumerator)new MmDeviceEnumeratorComObject();
                        IMMDevice dev;
                        if (enumerator.GetDefaultAudioEndpoint(DefaultRenderFlow, DefaultConsoleRole, out dev) < 0 || dev == null)
                        {
                            AnnounceZero(ref announcedUnavailable);
                            WaitStop(1000);
                            continue;
                        }
                        device = dev;

                        Guid iidClient = IidAudioClient;
                        object clientObj;
                        if (device.Activate(ref iidClient, ClsCtxAll, IntPtr.Zero, out clientObj) < 0 || clientObj == null)
                        {
                            AnnounceZero(ref announcedUnavailable);
                            WaitStop(1000);
                            continue;
                        }
                        client = (IAudioClient)clientObj;

                        if (client.GetMixFormat(out mixFormat) < 0 || mixFormat == IntPtr.Zero)
                        {
                            AnnounceZero(ref announcedUnavailable);
                            WaitStop(1000);
                            continue;
                        }

                        ushort formatTag = (ushort)Marshal.ReadInt16(mixFormat, 0);
                        int channels = Marshal.ReadInt16(mixFormat, 2);
                        int sampleRate = Marshal.ReadInt32(mixFormat, 4);
                        int bits = Marshal.ReadInt16(mixFormat, 14);
                        ushort cbSize = (ushort)Marshal.ReadInt16(mixFormat, 16);
                        if (channels <= 0) channels = 2;
                        if (sampleRate <= 0) sampleRate = 48000;
                        bool isFloat = formatTag == 3;
                        if (formatTag == 0xFFFE && cbSize >= 22)
                        {
                            var guidBytes = new byte[16];
                            Marshal.Copy(new IntPtr(mixFormat.ToInt64() + 24), guidBytes, 0, 16);
                            isFloat = new Guid(guidBytes) == SubTypeIeeeFloat;
                        }
                        fps = (double)sampleRate / hop;

                        int hr = client.Initialize(ShareModeShared, StreamFlagsLoopback, 2000000, 0, mixFormat, IntPtr.Zero);
                        if (hr < 0)
                        {
                            AnnounceZero(ref announcedUnavailable);
                            WaitStop(1000);
                            continue;
                        }

                        Guid iidCapture = IidAudioCaptureClient;
                        object captureObj;
                        if (client.GetService(ref iidCapture, out captureObj) < 0 || captureObj == null || client.Start() < 0)
                        {
                            AnnounceZero(ref announcedUnavailable);
                            WaitStop(1000);
                            continue;
                        }
                        capture = (IAudioCaptureClient)captureObj;

                        Array.Clear(env, 0, env.Length);
                        envWrite = 0;
                        envCount = 0;
                        prevEnergy = 0.0;
                        silentFrames = 0;
                        int hopsSinceAnalyze = 0;
                        long samplesInHop = 0;
                        double sumSq = 0.0;
                        float[] floatBuf = null;
                        short[] shortBuf = null;

                        Action pushHop = () =>
                        {
                            double energy = Math.Sqrt(sumSq / Math.Max(1L, samplesInHop));
                            samplesInHop = 0;
                            sumSq = 0.0;
                            double onset = energy - prevEnergy;
                            if (onset < 0.0) onset = 0.0;
                            prevEnergy = energy;
                            env[envWrite] = (float)onset;
                            envWrite = (envWrite + 1) % ringSize;
                            if (envCount < ringSize) envCount++;
                            if (energy < 0.0015) silentFrames++;
                            else silentFrames = 0;
                            hopsSinceAnalyze++;
                        };

                        bool captureFailed = false;
                        while (!_stop && !captureFailed)
                        {
                            uint packetFrames;
                            if (capture.GetNextPacketSize(out packetFrames) < 0)
                            {
                                captureFailed = true;
                                break;
                            }
                            if (packetFrames == 0)
                            {
                                Thread.Sleep(10);
                                continue;
                            }

                            IntPtr data;
                            uint frames;
                            uint flags;
                            ulong devicePos, qpcPos;
                            if (capture.GetBuffer(out data, out frames, out flags, out devicePos, out qpcPos) < 0)
                            {
                                captureFailed = true;
                                break;
                            }

                            if (frames > 0)
                            {
                                bool silent = (flags & 0x2) != 0 || data == IntPtr.Zero;
                                if (isFloat && bits == 32)
                                {
                                    int total = (int)(frames * channels);
                                    if (floatBuf == null || floatBuf.Length < total) floatBuf = new float[total];
                                    if (!silent) Marshal.Copy(data, floatBuf, 0, total);
                                    for (int i = 0; i < frames; i++)
                                    {
                                        double mono = 0.0;
                                        if (!silent)
                                        {
                                            double acc = 0.0;
                                            for (int c = 0; c < channels; c++) acc += floatBuf[i * channels + c];
                                            mono = acc / channels;
                                        }
                                        sumSq += mono * mono;
                                        samplesInHop++;
                                        if (samplesInHop >= hop) pushHop();
                                    }
                                }
                                else if (bits == 16)
                                {
                                    int total = (int)(frames * channels);
                                    if (shortBuf == null || shortBuf.Length < total) shortBuf = new short[total];
                                    if (!silent) Marshal.Copy(data, shortBuf, 0, total);
                                    for (int i = 0; i < frames; i++)
                                    {
                                        double mono = 0.0;
                                        if (!silent)
                                        {
                                            double acc = 0.0;
                                            for (int c = 0; c < channels; c++) acc += shortBuf[i * channels + c];
                                            mono = acc / channels / 32768.0;
                                        }
                                        sumSq += mono * mono;
                                        samplesInHop++;
                                        if (samplesInHop >= hop) pushHop();
                                    }
                                }
                                else
                                {
                                    samplesInHop += frames;
                                    while (samplesInHop >= hop)
                                    {
                                        long remain = samplesInHop - hop;
                                        samplesInHop = hop;
                                        pushHop();
                                        samplesInHop = remain;
                                    }
                                }
                            }
                            capture.ReleaseBuffer(frames);

                            // 约每秒分析一次
                            if (hopsSinceAnalyze < (int)fps || envCount < (int)(fps * 3))
                                continue;

                            hopsSinceAnalyze = 0;

                            if (silentFrames >= (int)(fps * 2))
                            {
                                Array.Clear(env, 0, env.Length);
                                envWrite = 0;
                                envCount = 0;
                                prevEnergy = 0.0;
                                silentFrames = 0;
                                displayBpm = 0.0;
                                stableLocks = 0;
                                if (lastEmitted != 0.0)
                                {
                                    lastEmitted = 0.0;
                                    Emit(0.0);
                                }
                                continue;
                            }
                            if (silentFrames > 0) continue;

                            int lagMin = Math.Max(2, (int)Math.Floor(fps * 60.0 / 190.0));
                            int lagMax = (int)Math.Ceiling(fps * 60.0 / 60.0);
                            if (lagMin >= lagMax) continue;
                            int window = Math.Min(envCount, ringSize - lagMax - 1);
                            if (window < lagMax * 2) continue;

                            Func<int, double> sampleAt = backIndex =>
                            {
                                int idx = (envWrite - 1 - backIndex) % ringSize;
                                if (idx < 0) idx += ringSize;
                                return env[idx];
                            };

                            var corr = new double[lagMax + 2];
                            double sumCorr = 0.0;
                            double bestCorr = 0.0;
                            int bestLag = -1;
                            for (int lag = lagMin; lag <= lagMax; lag++)
                            {
                                int n = window - lag;
                                if (n <= 0) continue;
                                double sum = 0.0;
                                for (int i = 0; i < n; i++)
                                    sum += sampleAt(i) * sampleAt(i + lag);
                                double c = sum / n;
                                corr[lag] = c;
                                sumCorr += c;
                                if (c > bestCorr)
                                {
                                    bestCorr = c;
                                    bestLag = lag;
                                }
                            }

                            double avgCorr = sumCorr / Math.Max(1, lagMax - lagMin + 1);
                            if (bestLag <= 0 || bestCorr <= 1e-9 || bestCorr < avgCorr * 1.25)
                                continue;

                            double refinedLag = bestLag;
                            if (bestLag > lagMin && bestLag < lagMax)
                            {
                                double c0 = corr[bestLag - 1];
                                double c1 = corr[bestLag];
                                double c2 = corr[bestLag + 1];
                                double denom = c0 - 2.0 * c1 + c2;
                                if (Math.Abs(denom) > 1e-12)
                                {
                                    double delta = 0.5 * (c0 - c2) / denom;
                                    if (delta > -0.5 && delta < 0.5) refinedLag = bestLag + delta;
                                }
                            }

                            double bpm = 60.0 * fps / refinedLag;
                            if (bpm < 76.0 && bpm * 2.0 <= 190.0) bpm *= 2.0;
                            else if (bpm > 170.0 && bpm / 2.0 >= 70.0) bpm /= 2.0;
                            if (bpm < 55.0 || bpm > 200.0) continue;

                            if (displayBpm <= 0.0)
                            {
                                displayBpm = bpm;
                                stableLocks = 0;
                            }
                            else if (Math.Abs(bpm - displayBpm) < 5.0)
                            {
                                displayBpm = displayBpm * 0.8 + bpm * 0.2;
                                stableLocks = 0;
                            }
                            else
                            {
                                stableLocks++;
                                if (stableLocks >= 3)
                                {
                                    displayBpm = bpm;
                                    stableLocks = 0;
                                }
                            }

                            double rounded = Math.Round(displayBpm * 10.0) / 10.0;
                            if (lastEmitted == 0.0 || Math.Abs(rounded - lastEmitted) >= 0.4)
                            {
                                lastEmitted = rounded;
                                announcedUnavailable = false;
                                Emit(rounded);
                            }
                        }

                        if (captureFailed) WaitStop(200);
                    }
                    catch (Exception)
                    {
                        AnnounceZero(ref announcedUnavailable);
                        WaitStop(500);
                    }
                    finally
                    {
                        if (client != null)
                        {
                            try { client.Stop(); } catch (Exception) { }
                        }
                        if (mixFormat != IntPtr.Zero)
                        {
                            try { Marshal.FreeCoTaskMem(mixFormat); } catch (Exception) { }
                        }
                        ReleaseCom(capture);
                        ReleaseCom(client);
                        ReleaseCom(device);
                        ReleaseCom(enumerator);
                    }
                }
            }
            finally
            {
                CoUninitialize();
            }
        }

        private void AnnounceZero(ref bool announced)
        {
            if (!announced && BpmUpdated != null)
            {
                announced = true;
                Emit(0.0);
            }
        }

        private static void ReleaseCom(object obj)
        {
            if (obj == null) return;
            try
            {
                if (Marshal.IsComObject(obj)) Marshal.ReleaseComObject(obj);
            }
            catch (Exception)
            {
            }
        }
    }
}
