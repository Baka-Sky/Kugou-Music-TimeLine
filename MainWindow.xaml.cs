using System;
using System.Diagnostics;
using System.IO;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Microsoft.Win32;

namespace KugouTimeline
{
    public partial class MainWindow : Window
    {
        private const int DebugPort = KugouCdpClient.DefaultPort;

        private readonly KugouCdpClient _client = new KugouCdpClient(DebugPort);
        private readonly KugouMemoryReader _memory = new KugouMemoryReader();
        private readonly SmtcMetadataReader _smtc = new SmtcMetadataReader();
        private readonly DispatcherTimer _renderTimer = new DispatcherTimer(DispatcherPriority.Render);

        private bool _closing;
        private volatile bool _restartRequested;
        private bool _busy;
        private long _restartGraceUntil;
        private bool _memoryMode;

        // 歌曲与进度状态（仅在 UI 线程访问）
        private bool _hasState;
        private bool _hasSong;
        private bool _isPlaying;
        private string _currentHash = "";
        private string _currentName = "";
        private string _lastCoverUrl = "";
        private double _durationMs;
        private double _anchorRawMs;
        private long _anchorSw;
        private long _lastRawTicks = -1;
        private double _lastShownMs;
        private bool _displayInit;
        private long _lastRenderSw;
        private double _seekTargetMs = double.NaN;
        private long _seekExpireSw;
        private bool _smtcBusy;
        private long _lastSmtcQuerySw;
        private string _lastSmtcKey = "";
        private bool? _smtcPlaying;

        public MainWindow()
        {
            InitializeComponent();
            _renderTimer.Interval = TimeSpan.FromMilliseconds(16);
            _renderTimer.Tick += RenderTimer_Tick;
            _renderTimer.Start();
        }

        private void Window_Loaded(object sender, RoutedEventArgs e)
        {
            var ignored = RunLoopAsync();
        }

        private void Window_Closed(object sender, EventArgs e)
        {
            _closing = true;
            _renderTimer.Stop();
            _client.Dispose();
            _memory.Dispose();
        }

        private async Task RunLoopAsync()
        {
            while (!_closing)
            {
                try
                {
                    if (_restartRequested && !_busy)
                    {
                        _restartRequested = false;
                        await RestartKugouAsync();
                        continue;
                    }

                    // 1. CDP 调试端口模式（可选，仅当酷狗带 --remote_debug_port 启动）
                    if (_client.IsConnected)
                    {
                        PlaybackSnapshot snapshot = await _client.GetPlaybackAsync();
                        ApplySnapshot(snapshot);
                        await Task.Delay(25);
                        continue;
                    }

                    // 2. 无参数模式：直接读取酷狗进程内存
                    if (_memoryMode)
                    {
                        if (!_memory.IsConnected)
                        {
                            _memory.Dispose();
                            _memoryMode = false;
                            ResetPlaybackUi();
                            SetModeUi(false);
                            SetConnectedUi(false, "等待酷狗启动…（自动读取，无需参数）");
                            await Task.Delay(500);
                            continue;
                        }

                        MemoryPlaybackState mem;
                        if (_memory.TryRead(out mem) && mem.Available)
                        {
                            ApplyMemorySnapshot(mem);
                            SetConnectedUi(true, "已连接 · 无参数模式" + (_memory.SignatureLocated ? "（特征定位）" : ""));
                            await TryRefreshSmtcAsync();
                            await Task.Delay(25);
                        }
                        else
                        {
                            ResetPlaybackUi();
                            SetConnectedUi(true, "已连接 · 无参数模式（等待播放…）");
                            await Task.Delay(150);
                        }
                        continue;
                    }

                    // 3. 尝试连接：优先无参数内存模式
                    if (_memory.TryConnect())
                    {
                        _memoryMode = true;
                        _hasState = false;
                        _lastSmtcKey = "";
                        _lastSmtcQuerySw = 0;
                        _smtcPlaying = null;
                        _smtc.ResetCache();
                        SetModeUi(true);
                        SetConnectedUi(true, "已连接 · 无参数模式" + (_memory.SignatureLocated ? "（特征定位）" : ""));

                        MemoryPlaybackState mem;
                        if (_memory.TryRead(out mem) && mem.Available)
                            ApplyMemorySnapshot(mem);
                        else
                            ResetPlaybackUi();

                        await Task.Delay(25);
                        continue;
                    }

                    // 4. 退回 CDP 调试模式（如果酷狗碰巧手动开了调试端口）
                    if (await _client.TryConnectAsync())
                    {
                        _hasState = false;
                        SetModeUi(false);
                        RestartButton.Visibility = Visibility.Visible;
                        HintText.Text = "在酷狗中播放或拖动进度条，此界面会同步当前时间；点击或拖动本程序时间轴可直接跳转酷狗播放进度。若提示未检测到调试端口，请点击右上角「重启酷狗并连接」。";
                        SetConnectedUi(true, "已连接 · 酷狗 v" + _client.KugouVersion);
                        PlaybackSnapshot snapshot = await _client.GetPlaybackAsync();
                        ApplySnapshot(snapshot);
                        await Task.Delay(25);
                        continue;
                    }

                    if (_hasSong)
                    {
                        _isPlaying = false;
                        _hasState = false;
                    }
                    SetModeUi(false);
                    SetConnectedUi(false, "等待酷狗启动…（自动读取，无需参数）");
                    await Task.Delay(600);
                }
                catch (Exception)
                {
                    _isPlaying = false;
                    _client.Disconnect();
                    if (_memoryMode)
                    {
                        _memory.Dispose();
                        _memoryMode = false;
                    }
                    ResetPlaybackUi();
                    SetConnectedUi(false, "连接断开，正在重连…");
                    await Task.Delay(500);
                }
            }
        }

        private void ApplyMemorySnapshot(MemoryPlaybackState mem)
        {
            string fileName = !string.IsNullOrEmpty(mem.FileName) ? mem.FileName : _currentName;
            bool nameChanged = !string.Equals(fileName, _currentName, StringComparison.Ordinal);
            if (nameChanged)
            {
                _smtc.ResetCache();
                _lastSmtcKey = "";
                _lastSmtcQuerySw = 0;
                ClearCoverPlaceholder();
            }

            var snap = new PlaybackSnapshot
            {
                Available = mem.Available,
                FileName = fileName,
                Hash = "mem:" + fileName,
                CoverUrl = "",
                PlayStatus = ((_smtcPlaying.HasValue ? _smtcPlaying.Value : mem.IsPlaying)) ? "playing" : "paused",
                DurationMs = mem.DurationMs,
                ProgressTicks100Ns = mem.ProgressTicks100Ns
            };
            ApplySnapshot(snap);
        }

        private async Task TryRefreshSmtcAsync()
        {
            if (_smtcBusy || !_memoryMode) return;
            long nowSw = Stopwatch.GetTimestamp();
            if (_lastSmtcQuerySw != 0 && nowSw - _lastSmtcQuerySw < Stopwatch.Frequency / 3) return;
            _lastSmtcQuerySw = nowSw;
            _smtcBusy = true;
            try
            {
                SmtcMediaInfo info = await _smtc.GetAsync();
                if (info != null && info.IsPlaying.HasValue) _smtcPlaying = info.IsPlaying;
                if (!_memoryMode || info == null || !info.Available) return;
                string key = info.Title + "|" + info.Artist;
                if (!info.Changed && key == _lastSmtcKey) return;
                _lastSmtcKey = key;
                if (info.Thumbnail != null && info.Thumbnail.Length > 0)
                    SetCoverBytes(info.Thumbnail);
                else
                    ClearCoverPlaceholder();
            }
            catch
            {
            }
            finally
            {
                _smtcBusy = false;
            }
        }

        private void SetCoverBytes(byte[] bytes)
        {
            try
            {
                var bitmap = new BitmapImage();
                bitmap.BeginInit();
                bitmap.CacheOption = BitmapCacheOption.OnLoad;
                bitmap.CreateOptions = BitmapCreateOptions.IgnoreColorProfile;
                bitmap.DecodePixelWidth = 184;
                bitmap.StreamSource = new MemoryStream(bytes);
                bitmap.EndInit();
                bitmap.Freeze();
                CoverBox.Background = new ImageBrush(bitmap) { Stretch = Stretch.UniformToFill };
            }
            catch (Exception)
            {
                ClearCoverPlaceholder();
            }
        }

        private void ClearCoverPlaceholder()
        {
            CoverBox.Background = new SolidColorBrush(Color.FromRgb(0x24, 0x2A, 0x35));
        }

        private void SetModeUi(bool memoryMode)
        {
            RestartButton.Visibility = Visibility.Collapsed;
            if (memoryMode)
                HintText.Text = "无参数模式：直接读取酷狗进程数据，无需任何启动参数；在酷狗中播放/拖动进度条会实时同步，点击或拖动本程序时间轴可跳转进度。";
            else
                HintText.Text = "等待酷狗启动…（自动识别，无需启动参数）。启动酷狗并播放任意歌曲后，此界面会自动显示实时时间。";
        }

        private void ApplySnapshot(PlaybackSnapshot snap)
        {
            if (!snap.Available)
            {
                if (_hasSong || !_hasState)
                    ResetPlaybackUi();
                return;
            }

            long nowSw = Stopwatch.GetTimestamp();
            bool songChanged = !_hasState
                || !string.Equals(snap.Hash, _currentHash, StringComparison.OrdinalIgnoreCase)
                || !string.Equals(snap.FileName, _currentName, StringComparison.Ordinal);

            if (songChanged)
            {
                _currentHash = snap.Hash ?? "";
                _currentName = snap.FileName ?? "";
                UpdateSongUi(snap);
                _hasState = true;
                _lastRawTicks = -1;
            }

            _hasSong = true;
            _durationMs = snap.DurationMs;
            Timeline.DurationMs = snap.DurationMs;
            TotalTimeText.Text = "/ " + TimeFormat.FormatMs(snap.DurationMs);

            string ps = (snap.PlayStatus ?? "").ToLowerInvariant();
            bool playing = ps == "playing";
            bool paused = ps == "paused" || ps == "pasued";
            if (playing)
                SetPlayStateText("● 播放中", "#34D399");
            else if (paused)
                SetPlayStateText("❚❚ 已暂停", "#FBBF24");
            else
                SetPlayStateText("状态: " + (string.IsNullOrEmpty(snap.PlayStatus) ? "未知" : snap.PlayStatus), "#8B93A1");

            double rawMs = snap.ProgressTicks100Ns / 10000.0;

            // 本程序刚发起的跳转：在酷狗回报接近目标前，忽略旧位置的回报，避免界面闪回
            if (!double.IsNaN(_seekTargetMs))
            {
                if (songChanged || Math.Abs(rawMs - _seekTargetMs) < 800 || nowSw > _seekExpireSw)
                {
                    _seekTargetMs = double.NaN;
                }
                else
                {
                    _isPlaying = playing;
                    _lastRawTicks = snap.ProgressTicks100Ns;
                    return;
                }
            }

            bool rawChanged = snap.ProgressTicks100Ns != _lastRawTicks;
            bool seekJump = false;
            if (_lastRawTicks >= 0 && !songChanged)
            {
                double lastRawMs = _lastRawTicks / 10000.0;
                if (Math.Abs(rawMs - lastRawMs) > 300) seekJump = true;
            }

            if (songChanged || _lastRawTicks < 0 || seekJump)
            {
                _anchorRawMs = rawMs;
                _anchorSw = nowSw;
                if (songChanged || _lastRawTicks < 0)
                {
                    // 换歌/首次同步：下一帧直接定位
                    _displayInit = false;
                    _lastRenderSw = 0;
                }
            }
            else if (rawChanged)
            {
                // 每次拿到新原始进度重新锚定，渲染阶段做平滑追平
                _anchorRawMs = rawMs;
                _anchorSw = nowSw;
            }

            _lastRawTicks = snap.ProgressTicks100Ns;
            _isPlaying = playing;
        }

        private void RenderTimer_Tick(object sender, EventArgs e)
        {
            if (!_hasSong) return;

            long nowSw = Stopwatch.GetTimestamp();
            double dtMs = _lastRenderSw == 0 ? 0 : (nowSw - _lastRenderSw) * 1000.0 / Stopwatch.Frequency;
            if (dtMs < 0) dtMs = 0;
            if (dtMs > 200) dtMs = 200;
            _lastRenderSw = nowSw;

            double ms;
            if (_isPlaying)
            {
                double desired = _anchorRawMs + (nowSw - _anchorSw) * 1000.0 / Stopwatch.Frequency;
                if (!_displayInit)
                {
                    ms = desired;
                    _displayInit = true;
                }
                else
                {
                    double predicted = _lastShownMs + dtMs;
                    double gap = desired - predicted;
                    if (Math.Abs(gap) > 500)
                    {
                        // 大幅跳变（换歌/外部跳转）直接定位
                        ms = desired;
                    }
                    else
                    {
                        // 小幅偏差平滑追平：最多以 1.5 倍速追/0.5 倍速等，避免界面瞬间跳动
                        double maxCorr = dtMs * 0.5;
                        double corr = gap;
                        if (corr > maxCorr) corr = maxCorr;
                        else if (corr < -maxCorr) corr = -maxCorr;
                        ms = predicted + corr;
                    }
                }
            }
            else
            {
                ms = _anchorRawMs;
                _displayInit = true;
            }

            if (ms < 0) ms = 0;
            if (_durationMs > 0 && ms > _durationMs) ms = _durationMs;

            _lastShownMs = ms;
            CurrentTimeText.Text = TimeFormat.FormatMs(ms);
            Timeline.PositionMs = ms;
        }

        private void UpdateSongUi(PlaybackSnapshot snap)
        {
            string rawName = snap.FileName ?? "";
            string title = rawName;
            string artist = "";
            int sep = rawName.IndexOf(" - ", StringComparison.Ordinal);
            if (sep > 0)
            {
                artist = rawName.Substring(0, sep).Trim();
                title = rawName.Substring(sep + 3).Trim();
            }

            TitleText.Text = string.IsNullOrEmpty(title) ? "未知歌曲" : title;
            ArtistText.Text = string.IsNullOrEmpty(artist) ? "酷狗音乐" : artist;

            string cover = snap.CoverUrl ?? "";
            if (!string.Equals(cover, _lastCoverUrl, StringComparison.Ordinal))
            {
                _lastCoverUrl = cover;
                if (string.IsNullOrEmpty(cover))
                {
                    CoverBox.Background = new SolidColorBrush(Color.FromRgb(0x24, 0x2A, 0x35));
                }
                else
                {
                    try
                    {
                        var bitmap = new BitmapImage();
                        bitmap.BeginInit();
                        bitmap.UriSource = new Uri(cover, UriKind.Absolute);
                        bitmap.DecodePixelWidth = 184;
                        bitmap.CreateOptions = BitmapCreateOptions.IgnoreColorProfile;
                        bitmap.EndInit();
                        CoverBox.Background = new ImageBrush(bitmap) { Stretch = Stretch.UniformToFill };
                    }
                    catch (Exception)
                    {
                        CoverBox.Background = new SolidColorBrush(Color.FromRgb(0x24, 0x2A, 0x35));
                    }
                }
            }
        }

        private void ResetPlaybackUi()
        {
            _hasSong = false;
            _hasState = false;
            _isPlaying = false;
            _currentHash = "";
            _currentName = "";
            _lastRawTicks = -1;
            _durationMs = 0;
            _lastShownMs = 0;
            _anchorRawMs = 0;
            _displayInit = false;
            _lastRenderSw = 0;
            _seekTargetMs = double.NaN;

            TitleText.Text = "等待酷狗播放…";
            ArtistText.Text = "—";
            SetPlayStateText("未在播放", "#8B93A1");
            CurrentTimeText.Text = TimeFormat.FormatMs(0);
            TotalTimeText.Text = "/ 00:00.000";
            Timeline.Reset();
            if (!string.IsNullOrEmpty(_lastCoverUrl))
            {
                _lastCoverUrl = "";
                CoverBox.Background = new SolidColorBrush(Color.FromRgb(0x24, 0x2A, 0x35));
            }
        }

        private void SetConnectedUi(bool connected, string text)
        {
            StatusText.Text = text ?? "";
            StatusText.ToolTip = text;
            StatusDot.Fill = connected
                ? new SolidColorBrush(Color.FromRgb(0x34, 0xD3, 0x99))
                : new SolidColorBrush(Color.FromRgb(0xF5, 0x9E, 0x0B));
            StatusDot.ToolTip = text;
        }

        private void SetPlayStateText(string text, string colorHex)
        {
            PlayStateText.Text = text;
            try
            {
                PlayStateText.Foreground = (Brush)new BrushConverter().ConvertFromString(colorHex);
            }
            catch (Exception)
            {
            }
        }

        private async void Timeline_SeekRequested(object sender, double ms)
        {
            if (_durationMs <= 0) return;
            bool cdpOk = _client.IsConnected;
            if (!cdpOk && !_memoryMode)
            {
                ClickedText.Text = "尚未连接酷狗，暂不支持跳转";
                Timeline.CancelClickMarker();
                Timeline.PositionMs = _lastShownMs;
                return;
            }

            double target = ms;
            if (target < 0) target = 0;
            if (target > _durationMs) target = _durationMs;

            // 目标与当前位置几乎一致时不再发送 seek，避免酷狗无谓地重新缓冲
            if (Math.Abs(target - _lastShownMs) < 150)
            {
                Timeline.PositionMs = _lastShownMs;
                return;
            }

            long nowSw = Stopwatch.GetTimestamp();
            // 乐观更新界面位置，随后由 864 轮询确认
            _anchorRawMs = target;
            _anchorSw = nowSw;
            _lastShownMs = target;
            _displayInit = true;
            _lastRenderSw = nowSw;
            _seekTargetMs = target;
            _seekExpireSw = nowSw + Stopwatch.Frequency * 2;
            CurrentTimeText.Text = TimeFormat.FormatMs(target);
            Timeline.PositionMs = target;
            ClickedText.Text = "已跳转到 " + TimeFormat.FormatMs(target);

            if (!cdpOk)
            {
                // 无参数模式：调用酷狗自身 seek 方法（后台线程执行，避免阻塞界面）
                string err = null;
                bool ok = await Task.Run(() =>
                {
                    err = _memory.Seek(target);
                    return err == null;
                });
                if (!ok)
                {
                    _seekTargetMs = double.NaN;
                    ClickedText.Text = "跳转失败: " + (err ?? "未知错误");
                }
                return;
            }

            try
            {
                await _client.SeekAsync(target);
            }
            catch (Exception ex)
            {
                _seekTargetMs = double.NaN;
                ClickedText.Text = "跳转失败: " + ex.Message;
            }
        }

        private void RestartButton_Click(object sender, RoutedEventArgs e)
        {
            if (_busy) return;
            _restartRequested = true;
            RestartButton.IsEnabled = false;
            SetConnectedUi(false, "正在重启酷狗…");
        }

        private async Task RestartKugouAsync()
        {
            _busy = true;
            try
            {
                _client.Disconnect();
                _isPlaying = false;
                SetConnectedUi(false, "正在重启酷狗…");

                string exe = FindKugouExe();
                if (string.IsNullOrEmpty(exe) || !File.Exists(exe))
                {
                    SetConnectedUi(false, "未找到 KuGou.exe，请先手动启动酷狗");
                    return;
                }

                foreach (var process in Process.GetProcessesByName("KuGou"))
                {
                    try { process.Kill(); } catch (Exception) { }
                    finally { process.Dispose(); }
                }

                await Task.Delay(1500);

                var startInfo = new ProcessStartInfo
                {
                    FileName = exe,
                    Arguments = "--remote_debug_port=" + DebugPort + " --remote-debugging-address=127.0.0.1",
                    WorkingDirectory = Path.GetDirectoryName(exe),
                    UseShellExecute = true
                };
                Process.Start(startInfo);

                _restartGraceUntil = Stopwatch.GetTimestamp() + Stopwatch.Frequency * 15;
                SetConnectedUi(false, "正在等待酷狗就绪…");
            }
            catch (Exception ex)
            {
                SetConnectedUi(false, "重启酷狗失败: " + ex.Message);
            }
            finally
            {
                _busy = false;
                RestartButton.IsEnabled = true;
            }
        }

        private static string FindKugouExe()
        {
            foreach (var process in Process.GetProcessesByName("KuGou"))
            {
                try
                {
                    string file = process.MainModule.FileName;
                    if (!string.IsNullOrEmpty(file) && File.Exists(file)) return file;
                }
                catch (Exception)
                {
                }
                finally
                {
                    process.Dispose();
                }
            }

            try
            {
                using (var key = Registry.ClassesRoot.OpenSubKey(@"kugou\shell\open\command"))
                {
                    string command = key != null ? key.GetValue("") as string : null;
                    string path = ExtractQuotedPath(command);
                    if (path != null && File.Exists(path)) return path;
                }
            }
            catch (Exception)
            {
            }

            string[] candidates =
            {
                @"D:\KGMusic\KuGou.exe",
                Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), @"KuGou\KuGou.exe"),
                Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86), @"KuGou\KuGou.exe")
            };
            foreach (var candidate in candidates)
            {
                if (File.Exists(candidate)) return candidate;
            }
            return null;
        }

        private static string ExtractQuotedPath(string command)
        {
            if (string.IsNullOrEmpty(command)) return null;
            string trimmed = command.Trim();
            if (trimmed.StartsWith("\"", StringComparison.Ordinal))
            {
                int end = trimmed.IndexOf('"', 1);
                if (end > 1) return trimmed.Substring(1, end - 1);
            }
            int space = trimmed.IndexOf(' ');
            return space > 0 ? trimmed.Substring(0, space) : trimmed;
        }
    }
}
