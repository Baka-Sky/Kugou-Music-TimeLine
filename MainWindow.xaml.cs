using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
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
        private string _lastSmtcTitle = "";
        private string _lastSmtcArtist = "";

        // BPM 检测
        private BpmDetector _bpm;
        private static readonly FontFamily LyricFont = new FontFamily("pack://application:,,,/Fonts/#HarmonyOS Sans SC");

        // 诊断与收藏状态（收藏通过酷狗页面桥接同步到酷狗「我喜欢」）
        private KugouCdpClient _favBridge;
        private bool _favoriteCollected;
        private bool _favoriteKnown;
        private bool _favoriteBusy;
        private bool _favoriteQueryBusy;
        private string _favoriteError = "";
        private int _favoriteGeneration;
        private long _favConnectAttemptSw;
        private long _favoritePollSw;
        private double _memoryReadMs = -1;
        private long _lastSampleSw;
        private double _lastRawSampleMs;
        private double _playbackRate;
        private double _rateLastRawMs;
        private long _rateLastSw;
        private double _stabilizerCorrectionMs;
        private long _diagLastSw;
        private string _timelineSource = "—";
        private string _smtcStatus = "未获取";
        private string _songId = "";
        private bool _songIdVerified;
        private string _qualityText = "—";

        // 歌词状态（仅在 UI 线程访问）
        private string _lastLyricKey = "";
        private int _lyricGeneration;
        private List<LyricLine> _lyricLines = new List<LyricLine>();
        private int _displayedLyricLine = -1;
        private readonly List<TextBlock> _lyricBlocks = new List<TextBlock>();
        private readonly List<double> _lyricSyllableCenters = new List<double>();
        private readonly List<int> _lyricSyllableStates = new List<int>();
        private double _lyricLayoutWidth = -1;
        private TextBlock _lyricArrow;
        private LinearGradientBrush _lyricActiveBrush;
        private int _lyricActiveBlockIndex = -1;
        private double _lyricArrowTop;

        public MainWindow()
        {
            InitializeComponent();
            _renderTimer.Interval = TimeSpan.FromMilliseconds(16);
            _renderTimer.Tick += RenderTimer_Tick;
            _renderTimer.Start();
            LyricCanvas.SizeChanged += (s, e) => { _lyricLayoutWidth = -1; };
            ShowLyricMessage("等待播放…");
            UpdateFavoriteUi();
            UpdateDiagnosticsUi();
        }

        private void Window_Loaded(object sender, RoutedEventArgs e)
        {
            StartBpm();
            var ignored = RunLoopAsync();
        }

        private void Window_Closed(object sender, EventArgs e)
        {
            _closing = true;
            _lyricGeneration++;
            _renderTimer.Stop();
            if (_bpm != null)
            {
                _bpm.Dispose();
                _bpm = null;
            }
            _client.Dispose();
            if (_favBridge != null)
            {
                _favBridge.Dispose();
                _favBridge = null;
            }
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
                        _timelineSource = "CDP 调试端口";
                        _smtcStatus = "未启用（CDP 模式）";
                        PlaybackSnapshot snapshot = await _client.GetPlaybackAsync();
                        if (snapshot.Available)
                        {
                            string lyricTitle, lyricArtist;
                            SplitSongName(snapshot.FileName, out lyricTitle, out lyricArtist);
                            RequestLyricsIfNeeded(lyricTitle, lyricArtist, snapshot.DurationMs);
                        }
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
                            _lastLyricKey = "";
                            _lastSmtcTitle = "";
                            _lastSmtcArtist = "";
                            _timelineSource = "—";
                            _smtcStatus = "未获取";
                            ResetPlaybackUi();
                            SetModeUi(false);
                            SetConnectedUi(false, "等待酷狗启动…（自动读取，无需参数）");
                            await Task.Delay(500);
                            continue;
                        }

                        MemoryPlaybackState mem;
                        Stopwatch readWatch = Stopwatch.StartNew();
                        bool readOk = _memory.TryRead(out mem);
                        readWatch.Stop();
                        _memoryReadMs = readWatch.Elapsed.TotalMilliseconds;
                        if (readOk)
                            _lastSampleSw = Stopwatch.GetTimestamp();
                        if (readOk && mem.Available)
                        {
                            _timelineSource = _memory.SignatureLocated ? "内存 · 特征定位" : "内存 · 指针链";
                            await TryRefreshSmtcAsync();
                            ApplyMemorySnapshot(mem);
                            SetConnectedUi(true, "已连接 · 无参数模式" + (_memory.SignatureLocated ? "（特征定位）" : ""));
                            RequestLyricsForCurrent(mem.DurationMs);
                            await Task.Delay(25);
                        }
                        else
                        {
                            _timelineSource = _memory.SignatureLocated ? "内存 · 特征定位（等待播放）" : "内存 · 指针链（等待播放）";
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
                        _lastSmtcTitle = "";
                        _lastSmtcArtist = "";
                        _lastLyricKey = "";
                        _smtcStatus = "获取中…";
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
                    _lastLyricKey = "";
                    _lastSmtcTitle = "";
                    _lastSmtcArtist = "";
                    _timelineSource = "—";
                    _smtcStatus = "未获取";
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
                    _lastLyricKey = "";
                    _lastSmtcTitle = "";
                    _lastSmtcArtist = "";
                    _timelineSource = "—";
                    _smtcStatus = "未获取";
                    ResetPlaybackUi();
                    SetConnectedUi(false, "连接断开，正在重连…");
                    await Task.Delay(500);
                }
            }
        }

        private void ApplyMemorySnapshot(MemoryPlaybackState mem)
        {
            // 酷狗窗口标题可能是滚动字幕，优先使用 SMTC 的稳定歌曲信息
            string fileName;
            if (!string.IsNullOrEmpty(_lastSmtcTitle))
            {
                string smtcTitle = _lastSmtcTitle.Trim();
                string smtcArtist = (_lastSmtcArtist ?? "").Trim();
                fileName = smtcArtist.Length > 0 ? smtcArtist + " - " + smtcTitle : smtcTitle;
            }
            else
            {
                fileName = !string.IsNullOrEmpty(mem.FileName) ? mem.FileName : _currentName;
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
                if (!_memoryMode)
                {
                    _smtcStatus = "未启用";
                    return;
                }
                if (info == null)
                {
                    _smtcStatus = "获取失败";
                    return;
                }
                if (!info.Available)
                {
                    _smtcStatus = "不可用";
                    return;
                }
                _lastSmtcTitle = info.Title ?? "";
                _lastSmtcArtist = info.Artist ?? "";
                _smtcStatus = info.Changed ? "成功 · 已更新" : "成功 · 缓存";
                RequestLyricsIfNeeded(_lastSmtcTitle, _lastSmtcArtist, _durationMs);
                string key = info.Title + "|" + info.Artist;
                if (!info.Changed && key == _lastSmtcKey) return;
                _lastSmtcKey = key;
                if (info.Thumbnail != null && info.Thumbnail.Length > 0)
                {
                    SetCoverBytes(info.Thumbnail);
                    _smtcStatus = "成功 · 含封面";
                }
                else
                    ClearCoverPlaceholder();
            }
            catch
            {
                _smtcStatus = "获取失败";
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
            _lastRawSampleMs = rawMs;

            if (!string.IsNullOrEmpty(snap.Hash) &&
                !snap.Hash.StartsWith("mem:", StringComparison.Ordinal))
            {
                _songId = snap.Hash;
                _songIdVerified = true;
            }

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
                _rateLastRawMs = rawMs;
                _rateLastSw = nowSw;
                _playbackRate = playing ? 1.0 : 0.0;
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

                double rateDtMs = (nowSw - _rateLastSw) * 1000.0 / Stopwatch.Frequency;
                double rawDelta = rawMs - _rateLastRawMs;
                if (rateDtMs >= 500.0 && rawDelta >= 0.0)
                {
                    double instant = rawDelta / rateDtMs;
                    if (instant >= 0.0 && instant <= 4.0)
                    {
                        double target = playing ? instant : 0.0;
                        if (_playbackRate <= 0.0 || _playbackRate > 4.0)
                            _playbackRate = target;
                        else
                            _playbackRate = _playbackRate * 0.7 + target * 0.3;
                    }
                    _rateLastRawMs = rawMs;
                    _rateLastSw = nowSw;
                }
            }

            _lastRawTicks = snap.ProgressTicks100Ns;
            _isPlaying = playing;
        }

        private void RenderTimer_Tick(object sender, EventArgs e)
        {
            if (!_hasSong)
            {
                _stabilizerCorrectionMs = 0.0;
                UpdateDiagnosticsUi();
                return;
            }

            long nowSw = Stopwatch.GetTimestamp();
            double dtMs = _lastRenderSw == 0 ? 0 : (nowSw - _lastRenderSw) * 1000.0 / Stopwatch.Frequency;
            if (dtMs < 0) dtMs = 0;
            if (dtMs > 200) dtMs = 200;
            _lastRenderSw = nowSw;

            double ms;
            double desired = _anchorRawMs;
            if (_isPlaying)
            {
                desired = _anchorRawMs + (nowSw - _anchorSw) * 1000.0 / Stopwatch.Frequency;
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
            _stabilizerCorrectionMs = ms - desired;

            _lastShownMs = ms;
            CurrentTimeText.Text = TimeFormat.FormatMs(ms);
            Timeline.PositionMs = ms;
            UpdateLyricsForTime(ms);
            UpdateDiagnosticsUi();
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
            RefreshFavoriteStatusAsync();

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
            ResetLyricsUi();
            _lastLyricKey = "";
            _lastSmtcTitle = "";
            _lastSmtcArtist = "";
            _songId = "";
            _songIdVerified = false;
            _qualityText = "—";
            _lastRawSampleMs = 0;
            _playbackRate = 0;
            _stabilizerCorrectionMs = 0;
            _smtcStatus = "未获取";
            _favoriteGeneration++;
            _favoriteKnown = false;
            _favoriteCollected = false;
            _favoriteError = "";
            _favoritePollSw = 0;
            UpdateFavoriteUi();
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
            UpdateLyricsForTime(target);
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
                if (_favBridge != null) _favBridge.Disconnect();
                _favConnectAttemptSw = 0;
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

        // ---- 诊断信息与收藏（接入酷狗「我喜欢」） ----

        private string CurrentFavoriteKey()
        {
            if (string.IsNullOrEmpty(_currentName)) return "";
            return _currentName.Trim().ToLowerInvariant();
        }

        private static readonly Brush DiagNormalBrush = new SolidColorBrush(Color.FromRgb(0xDD, 0xE2, 0xEA));
        private static readonly Brush DiagMutedBrush = new SolidColorBrush(Color.FromRgb(0x7C, 0x85, 0x95));
        private static readonly Brush DiagGreenBrush = new SolidColorBrush(Color.FromRgb(0x34, 0xD3, 0x99));
        private static readonly Brush DiagAmberBrush = new SolidColorBrush(Color.FromRgb(0xFB, 0xBF, 0x24));
        private static readonly Brush DiagCyanBrush = new SolidColorBrush(Color.FromRgb(0x22, 0xD3, 0xEE));

        private static void SetDiagValue(TextBlock target, string text, Brush brush)
        {
            target.Text = text ?? "—";
            target.Foreground = brush ?? DiagNormalBrush;
        }

        private async Task<KugouCdpClient> EnsureFavoriteBridgeAsync(bool forceRetry)
        {
            if (_client.IsConnected) return _client;
            if (_favBridge == null) _favBridge = new KugouCdpClient(DebugPort);
            if (_favBridge.IsConnected) return _favBridge;
            long now = Stopwatch.GetTimestamp();
            if (!forceRetry && _favConnectAttemptSw != 0 &&
                now - _favConnectAttemptSw < Stopwatch.Frequency * 8)
                return null;
            _favConnectAttemptSw = now;
            bool connected = await _favBridge.TryConnectAsync();
            if (_closing) return null;
            if (connected)
            {
                _favConnectAttemptSw = 0;
                return _favBridge;
            }
            return null;
        }

        private async void RefreshFavoriteStatusAsync()
        {
            string key = CurrentFavoriteKey();
            int generation = ++_favoriteGeneration;
            _favoriteKnown = false;
            _favoriteCollected = false;
            _favoriteError = "";
            _favoritePollSw = 0;
            UpdateFavoriteUi();
            if (key.Length == 0) return;
            await QueryFavoriteStatusAsync(generation, true);
        }

        // 定时轮询酷狗收藏状态，使在酷狗客户端内直接收藏/取消收藏时本程序也能跟随更新
        private async void PollFavoriteStatusAsync()
        {
            if (_closing || _favoriteBusy || _favoriteQueryBusy) return;
            if (string.IsNullOrEmpty(CurrentFavoriteKey())) return;
            long now = Stopwatch.GetTimestamp();
            if (_favoritePollSw != 0 && now - _favoritePollSw < Stopwatch.Frequency * 3 / 2) return;
            _favoritePollSw = now;
            await QueryFavoriteStatusAsync(_favoriteGeneration, false);
        }

        private async Task QueryFavoriteStatusAsync(int generation, bool initial)
        {
            _favoriteQueryBusy = true;
            try
            {
                KugouCdpClient bridge = await EnsureFavoriteBridgeAsync(false);
                if (_closing || generation != _favoriteGeneration) return;
                if (bridge == null)
                {
                    if (initial)
                    {
                        _favoriteError = "未连接（需调试端口）";
                        UpdateFavoriteUi();
                    }
                    return;
                }
                FavoriteResult result = await bridge.GetFavoriteStatusAsync();
                if (_closing || generation != _favoriteGeneration) return;
                if (result.Ok)
                {
                    bool changed = !_favoriteKnown || _favoriteCollected != result.Collected || _favoriteError.Length > 0;
                    _favoriteKnown = true;
                    _favoriteCollected = result.Collected;
                    _favoriteError = "";
                    if (initial || changed) UpdateFavoriteUi();
                }
                else if (initial)
                {
                    _favoriteError = string.IsNullOrEmpty(result.Error) ? "查询失败" : result.Error;
                    UpdateFavoriteUi();
                }
            }
            catch (Exception)
            {
                if (_closing || generation != _favoriteGeneration) return;
                if (initial)
                {
                    _favoriteError = "查询失败";
                    UpdateFavoriteUi();
                }
            }
            finally
            {
                _favoriteQueryBusy = false;
            }
        }

        private void UpdateFavoriteUi()
        {
            string key = CurrentFavoriteKey();
            bool hasSong = key.Length > 0;
            bool fav = hasSong && _favoriteKnown && _favoriteCollected;
            FavoriteButton.IsEnabled = hasSong && !_favoriteBusy;
            FavoriteButton.IsChecked = fav;
            FavoriteButton.Content = _favoriteBusy ? "同步中…" : (fav ? "♥ 已收藏" : "♡ 收藏");
            FavoriteButton.ToolTip = !hasSong
                ? "当前没有正在播放的歌曲"
                : (_favoriteBusy
                    ? "正在与酷狗同步收藏状态…"
                    : (fav ? "点击取消收藏（酷狗「我喜欢」）" : "点击收藏到酷狗「我喜欢」"));

            string text;
            Brush brush;
            if (!hasSong)
            {
                text = "—";
                brush = DiagMutedBrush;
            }
            else if (_favoriteBusy)
            {
                text = "同步中…";
                brush = DiagCyanBrush;
            }
            else if (_favoriteKnown)
            {
                text = fav ? "已收藏" : "未收藏";
                brush = fav ? DiagAmberBrush : DiagNormalBrush;
            }
            else if (!string.IsNullOrEmpty(_favoriteError))
            {
                text = _favoriteError;
                brush = DiagAmberBrush;
            }
            else
            {
                text = "查询中…";
                brush = DiagMutedBrush;
            }
            SetDiagValue(DiagFavoriteText, text, brush);
            DiagFavoriteText.ToolTip = text;
        }

        private async void FavoriteButton_Click(object sender, RoutedEventArgs e)
        {
            if (_favoriteBusy) return;
            string key = CurrentFavoriteKey();
            if (key.Length == 0)
            {
                UpdateFavoriteUi();
                return;
            }

            _favoriteBusy = true;
            _favoriteError = "";
            UpdateFavoriteUi();
            int generation = ++_favoriteGeneration;
            try
            {
                KugouCdpClient bridge = await EnsureFavoriteBridgeAsync(true);
                if (_closing || generation != _favoriteGeneration) return;
                if (bridge == null)
                {
                    _favoriteError = "需开启酷狗调试端口";
                    RestartButton.Visibility = Visibility.Visible;
                    HintText.Text = "收藏会同步到酷狗「我喜欢」，需要酷狗调试端口：点击右上角「重启酷狗并连接」后重试（会重启酷狗并中断当前播放）。";
                    return;
                }

                bool target = !(_favoriteKnown && _favoriteCollected);
                FavoriteResult result = await bridge.SetFavoriteAsync(target);
                if (_closing || generation != _favoriteGeneration) return;
                if (!result.Ok)
                {
                    _favoriteError = string.IsNullOrEmpty(result.Error) ? "操作失败" : result.Error;
                }
                else
                {
                    _favoriteKnown = true;
                    _favoriteCollected = result.Collected;
                    _favoriteError = result.Collected == target ? "" : "操作未生效";
                }
            }
            catch (Exception)
            {
                if (!_closing && generation == _favoriteGeneration) _favoriteError = "与酷狗同步失败";
            }
            finally
            {
                if (!_closing)
                {
                    _favoriteBusy = false;
                    UpdateFavoriteUi();
                    UpdateDiagnosticsUi();
                }
            }
        }

        private void UpdateDiagnosticsUi()
        {
            long now = Stopwatch.GetTimestamp();
            if (_diagLastSw != 0 && now - _diagLastSw < Stopwatch.Frequency / 20) return;
            _diagLastSw = now;

            bool hasId = !string.IsNullOrEmpty(_songId);
            SetDiagValue(DiagSongIdText, hasId ? _songId : "—", hasId ? DiagNormalBrush : DiagMutedBrush);
            DiagSongIdText.ToolTip = hasId ? _songId : null;
            SetDiagValue(DiagTimelineSourceText, _timelineSource, string.IsNullOrEmpty(_timelineSource) || _timelineSource == "—" ? DiagMutedBrush : DiagNormalBrush);
            string playState = !_hasSong ? "未播放" : (_isPlaying ? "播放中" : "已暂停");
            SetDiagValue(DiagPlayStateText, playState,
                !_hasSong ? DiagMutedBrush : (_isPlaying ? DiagGreenBrush : DiagAmberBrush));
            SetDiagValue(DiagIdCheckText, hasId ? (_songIdVerified ? "通过" : "未通过") : "未校验",
                hasId ? (_songIdVerified ? DiagGreenBrush : DiagAmberBrush) : DiagMutedBrush);
            SetDiagValue(DiagSampleProgressText, _hasSong ? TimeFormat.FormatMs(_lastRawSampleMs) : "—",
                _hasSong ? DiagCyanBrush : DiagMutedBrush);
            double rate = _hasSong ? (_isPlaying ? _playbackRate : 0.0) : 0.0;
            SetDiagValue(DiagRateText,
                _hasSong ? string.Format(CultureInfo.InvariantCulture, "{0:0.00}x", rate) : "—",
                _hasSong ? DiagNormalBrush : DiagMutedBrush);
            SetDiagValue(DiagSmtcText, _smtcStatus,
                _smtcStatus.Contains("成功") ? DiagGreenBrush : DiagNormalBrush);
            SetDiagValue(DiagQualityText, _qualityText, string.IsNullOrEmpty(_qualityText) || _qualityText == "—" ? DiagMutedBrush : DiagNormalBrush);
            DiagQualityText.ToolTip = _qualityText == "—" ? null : _qualityText;
            SetDiagValue(DiagMemReadText,
                _memoryReadMs >= 0 ? string.Format(CultureInfo.InvariantCulture, "{0:0.00} ms", _memoryReadMs) : "—",
                _memoryReadMs >= 0 ? DiagNormalBrush : DiagMutedBrush);
            if (_lastSampleSw > 0)
            {
                double since = (now - _lastSampleSw) * 1000.0 / Stopwatch.Frequency;
                SetDiagValue(DiagSinceSampleText, string.Format(CultureInfo.InvariantCulture, "{0:0} ms", since), DiagNormalBrush);
            }
            else
            {
                SetDiagValue(DiagSinceSampleText, "—", DiagMutedBrush);
            }
            SetDiagValue(DiagStabilizerText,
                _hasSong ? string.Format(CultureInfo.InvariantCulture, "{0:+0.0;-0.0;0.0} ms", _stabilizerCorrectionMs) : "—",
                _hasSong ? DiagNormalBrush : DiagMutedBrush);
            PollFavoriteStatusAsync();
        }

        // ---- BPM 检测 ----

        private void StartBpm()
        {
            if (_bpm != null) return;
            _bpm = new BpmDetector();
            _bpm.BpmUpdated += bpm =>
            {
                if (_closing) return;
                try
                {
                    Dispatcher.BeginInvoke(new Action(() => UpdateBpmUi(bpm)));
                }
                catch (Exception)
                {
                }
            };
            _bpm.Start();
        }

        private void UpdateBpmUi(double bpm)
        {
            if (_closing) return;
            BpmText.Text = bpm > 0.0
                ? string.Format(CultureInfo.InvariantCulture, "BPM {0:0.0}", bpm)
                : "BPM --";
        }

        // ---- 歌词获取与渲染 ----

        private static void SplitSongName(string fileName, out string title, out string artist)
        {
            artist = "";
            title = (fileName ?? "").Trim();
            string raw = fileName ?? "";
            int sep = raw.IndexOf(" - ", StringComparison.Ordinal);
            if (sep > 0)
            {
                artist = raw.Substring(0, sep).Trim();
                title = raw.Substring(sep + 3).Trim();
            }
        }

        private void RequestLyricsForCurrent(double durationMs)
        {
            string title = _lastSmtcTitle;
            string artist = _lastSmtcArtist;
            if (string.IsNullOrEmpty(title)) SplitSongName(_currentName, out title, out artist);
            RequestLyricsIfNeeded(title, artist, durationMs > 0 ? durationMs : _durationMs);
        }

        private void RequestLyricsIfNeeded(string title, string artist, double durationMs)
        {
            if (string.IsNullOrEmpty(title)) return;
            title = title.Trim();
            artist = (artist ?? "").Trim();
            string key = (title + "|" + artist).ToLowerInvariant();
            if (key == _lastLyricKey) return;
            _lastLyricKey = key;
            RequestLyrics(title, artist, durationMs);
        }

        private async void RequestLyrics(string title, string artist, double durationMs)
        {
            int generation = ++_lyricGeneration;
            BeginLyricsLoading();
            LyricFetchResult result;
            try
            {
                result = await Task.Run(() => LyricsFetcher.Fetch(title, artist, durationMs));
            }
            catch (Exception)
            {
                result = new LyricFetchResult { Ok = false, Error = "歌词获取失败" };
            }
            if (_closing || generation != _lyricGeneration) return;
            ApplyLyricsResult(result);
        }

        private void BeginLyricsLoading()
        {
            _lyricLines = new List<LyricLine>();
            _displayedLyricLine = -1;
            _songId = "";
            _songIdVerified = false;
            _qualityText = "—";
            ShowLyricMessage("正在获取歌词…");
        }

        private void ApplyLyricsResult(LyricFetchResult result)
        {
            if (result == null || !result.Ok || result.Lines == null || result.Lines.Count == 0)
            {
                _lyricLines = new List<LyricLine>();
                _displayedLyricLine = -1;
                ShowLyricMessage(result == null || string.IsNullOrEmpty(result.Error) ? "未找到歌词" : result.Error);
                return;
            }
            _lyricLines = result.Lines;
            _displayedLyricLine = -1;
            _songId = result.MatchedHash ?? "";
            _songIdVerified = !string.IsNullOrEmpty(_songId);
            _qualityText = string.IsNullOrEmpty(result.QualityText) ? "—" : result.QualityText;
            LyricMessageText.Visibility = Visibility.Collapsed;
            UpdateLyricsForTime(_lastShownMs);
        }

        private void ResetLyricsUi()
        {
            _lyricLines = new List<LyricLine>();
            _displayedLyricLine = -1;
            ShowLyricMessage("等待播放…");
        }

        private void ShowLyricMessage(string message)
        {
            _lyricBlocks.Clear();
            _lyricSyllableCenters.Clear();
            _lyricSyllableStates.Clear();
            _lyricLayoutWidth = 0;
            _lyricArrow = null;
            _lyricActiveBrush = null;
            _lyricActiveBlockIndex = -1;
            LyricCanvas.Children.Clear();
            LyricPrevText.Text = "";
            LyricTransText.Text = "";
            LyricNextText.Text = "";
            LyricMessageText.Text = message ?? "";
            LyricMessageText.Visibility = string.IsNullOrEmpty(message) ? Visibility.Collapsed : Visibility.Visible;
        }

        private void RebuildLyricLineVisual()
        {
            _lyricBlocks.Clear();
            _lyricSyllableCenters.Clear();
            _lyricSyllableStates.Clear();
            _lyricArrow = null;
            _lyricArrowTop = 0;
            _lyricActiveBrush = null;
            _lyricActiveBlockIndex = -1;
            LyricCanvas.Children.Clear();

            double width = LyricCanvas.ActualWidth;
            _lyricLayoutWidth = width;
            if (_displayedLyricLine < 0 || _displayedLyricLine >= _lyricLines.Count) return;

            LyricLine line = _lyricLines[_displayedLyricLine];
            if (line.Syllables == null || line.Syllables.Count == 0) return;

            LyricPrevText.Text = _displayedLyricLine > 0
                ? (_lyricLines[_displayedLyricLine - 1].Text ?? "").Trim()
                : "";
            LyricNextText.Text = _displayedLyricLine + 1 < _lyricLines.Count
                ? (_lyricLines[_displayedLyricLine + 1].Text ?? "").Trim()
                : "";
            LyricTransText.Text = (line.Translation ?? "").Trim();

            var piecesText = new List<string>();
            var piecesTrailing = new List<int>();
            foreach (LyricSyllable syllable in line.Syllables)
            {
                string text = syllable.Text ?? "";
                int trailing = 0;
                while (text.Length > 0 && (text[text.Length - 1] == ' ' || text[text.Length - 1] == '\t'))
                {
                    text = text.Substring(0, text.Length - 1);
                    trailing++;
                }
                piecesText.Add(text);
                piecesTrailing.Add(trailing);
            }

            int count = piecesText.Count;
            _lyricBlocks.Capacity = count;
            for (int i = 0; i < count; i++) _lyricBlocks.Add(null);
            for (int i = 0; i < count; i++) _lyricSyllableCenters.Add(0.0);
            for (int i = 0; i < count; i++) _lyricSyllableStates.Add(0);

            var blockWidths = new double[count];
            var blockHeights = new double[count];
            var gaps = new double[count];

            const double baseFont = 26.0;
            const double minFont = 12.0;
            double fontSize = baseFont;

            for (int i = 0; i < count; i++)
            {
                if (piecesText[i].Length == 0) continue;
                var tb = new TextBlock
                {
                    Text = piecesText[i],
                    FontFamily = LyricFont,
                    FontSize = fontSize,
                    FontWeight = FontWeights.SemiBold,
                    Foreground = new SolidColorBrush(Color.FromRgb(0x7C, 0x85, 0x95)),
                    TextWrapping = TextWrapping.NoWrap
                };
                LyricCanvas.Children.Add(tb);
                _lyricBlocks[i] = tb;
            }

            Action measureAll = () =>
            {
                for (int i = 0; i < count; i++)
                {
                    gaps[i] = piecesTrailing[i] * fontSize * 0.32;
                    TextBlock tb = _lyricBlocks[i];
                    if (tb != null)
                    {
                        tb.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
                        blockWidths[i] = tb.DesiredSize.Width;
                        blockHeights[i] = tb.DesiredSize.Height;
                    }
                    else
                    {
                        blockWidths[i] = 0;
                        blockHeights[i] = 0;
                    }
                }
            };

            measureAll();
            double totalWidth = 0;
            for (int i = 0; i < count; i++) totalWidth += blockWidths[i] + gaps[i];

            double available = width - 8.0;
            if (available < 60.0) available = 60.0;
            if (width <= 0.0) available = Math.Max(60.0, Width - 90.0);
            if (totalWidth > available && totalWidth > 0.0)
            {
                fontSize = Math.Max(minFont, baseFont * available / totalWidth);
                for (int i = 0; i < count; i++)
                {
                    if (_lyricBlocks[i] != null) _lyricBlocks[i].FontSize = fontSize;
                }
                measureAll();
                totalWidth = 0;
                for (int i = 0; i < count; i++) totalWidth += blockWidths[i] + gaps[i];
            }

            double maxHeight = 0;
            for (int i = 0; i < count; i++)
            {
                if (blockHeights[i] > maxHeight) maxHeight = blockHeights[i];
            }
            if (maxHeight <= 0.0) maxHeight = fontSize * 1.3;

            double canvasHeight = LyricCanvas.ActualHeight > 0 ? LyricCanvas.ActualHeight : 68.0;
            const double arrowFont = 20.0;
            const double arrowHeight = 24.0;
            const double gapAfterLine = 2.0;
            double totalHeight = maxHeight + gapAfterLine + arrowHeight;
            double lineTop = (canvasHeight - totalHeight) / 2.0 - 4.0;
            if (lineTop < 0.0) lineTop = 0.0;
            _lyricArrowTop = lineTop + maxHeight + gapAfterLine;

            double drawWidth = width > 0 ? width : available;
            double offsetX = totalWidth < drawWidth ? (drawWidth - totalWidth) / 2.0 : 4.0;
            double x = offsetX;
            for (int i = 0; i < count; i++)
            {
                if (_lyricBlocks[i] != null)
                {
                    Canvas.SetLeft(_lyricBlocks[i], x);
                    Canvas.SetTop(_lyricBlocks[i], lineTop);
                }
                _lyricSyllableCenters[i] = x + blockWidths[i] / 2.0;
                x += blockWidths[i] + gaps[i];
            }

            var arrow = new TextBlock
            {
                Text = "↑",
                FontFamily = LyricFont,
                FontSize = arrowFont,
                FontWeight = FontWeights.Bold,
                Foreground = new SolidColorBrush(Color.FromRgb(0x34, 0xD3, 0x99)),
                Visibility = Visibility.Collapsed
            };
            arrow.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
            LyricCanvas.Children.Add(arrow);
            _lyricArrow = arrow;
        }

        private void UpdateLyricsForTime(double ms)
        {
            if (_lyricLines.Count == 0) return;

            int found = -1;
            for (int i = 0; i < _lyricLines.Count; i++)
            {
                if (_lyricLines[i].StartMs <= ms) found = i;
                else break;
            }
            if (found < 0) found = 0;

            if (found != _displayedLyricLine ||
                Math.Abs(LyricCanvas.ActualWidth - _lyricLayoutWidth) > 0.5)
            {
                _displayedLyricLine = found;
                RebuildLyricLineVisual();
            }

            if (_displayedLyricLine < 0 || _displayedLyricLine >= _lyricLines.Count) return;
            LyricLine line = _lyricLines[_displayedLyricLine];
            int count = Math.Min(line.Syllables.Count, _lyricBlocks.Count);

            int activeIndex = -1;
            for (int i = 0; i < count; i++)
            {
                LyricSyllable syllable = line.Syllables[i];
                int state = 0;
                if (ms >= syllable.EndMs)
                {
                    state = 1;
                }
                else if (ms >= syllable.StartMs)
                {
                    state = 2;
                    activeIndex = i;
                }

                if (i < _lyricSyllableStates.Count && _lyricSyllableStates[i] != state)
                {
                    _lyricSyllableStates[i] = state;
                    TextBlock block = _lyricBlocks[i];
                    if (block != null)
                    {
                        if (state == 1)
                            block.Foreground = new SolidColorBrush(Color.FromRgb(0x34, 0xD3, 0x99));
                        else if (state == 2)
                            block.Foreground = new SolidColorBrush(Color.FromRgb(0x22, 0xD3, 0xEE));
                        else
                            block.Foreground = new SolidColorBrush(Color.FromRgb(0x7C, 0x85, 0x95));
                    }
                }
            }

            // 当前字/词渲染进度：文字从左到右按时间比例填充
            double activeProgress = 0.0;
            if (activeIndex >= 0 && activeIndex < line.Syllables.Count)
            {
                LyricSyllable activeSyllable = line.Syllables[activeIndex];
                double span = activeSyllable.EndMs - activeSyllable.StartMs;
                activeProgress = span > 0.0 ? (ms - activeSyllable.StartMs) / span : 1.0;
                if (activeProgress < 0.0) activeProgress = 0.0;
                if (activeProgress > 1.0) activeProgress = 1.0;

                TextBlock block = activeIndex < _lyricBlocks.Count ? _lyricBlocks[activeIndex] : null;
                if (block != null)
                {
                    if (_lyricActiveBlockIndex != activeIndex || _lyricActiveBrush == null)
                    {
                        var brush = new LinearGradientBrush
                        {
                            StartPoint = new Point(0.0, 0.5),
                            EndPoint = new Point(1.0, 0.5)
                        };
                        Color activeColor = Color.FromRgb(0x22, 0xD3, 0xEE);
                        Color pendingColor = Color.FromRgb(0x7C, 0x85, 0x95);
                        brush.GradientStops.Add(new GradientStop(activeColor, 0.0));
                        brush.GradientStops.Add(new GradientStop(activeColor, 0.0));
                        brush.GradientStops.Add(new GradientStop(pendingColor, 0.0));
                        _lyricActiveBrush = brush;
                        _lyricActiveBlockIndex = activeIndex;
                        block.Foreground = brush;
                    }
                    if (_lyricActiveBrush.GradientStops.Count >= 3)
                    {
                        _lyricActiveBrush.GradientStops[1].Offset = activeProgress;
                        _lyricActiveBrush.GradientStops[2].Offset = activeProgress;
                    }
                }
                else
                {
                    _lyricActiveBrush = null;
                    _lyricActiveBlockIndex = -1;
                }
            }
            else
            {
                _lyricActiveBrush = null;
                _lyricActiveBlockIndex = -1;
            }

            if (_lyricArrow != null)
            {
                if (activeIndex >= 0 && activeIndex < _lyricSyllableCenters.Count)
                {
                    double center = _lyricSyllableCenters[activeIndex];
                    _lyricArrow.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
                    double arrowWidth = _lyricArrow.DesiredSize.Width;
                    Canvas.SetLeft(_lyricArrow, center - arrowWidth / 2.0);
                    Canvas.SetTop(_lyricArrow, _lyricArrowTop);
                    _lyricArrow.Visibility = Visibility.Visible;
                }
                else
                {
                    _lyricArrow.Visibility = Visibility.Collapsed;
                }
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
