#include "pch.h"
#include "MainWindow.xaml.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif
#include "microsoft.ui.xaml.window.h"
#include "TimeFormat.h"
#include "Util.h"

using namespace winrt;
using namespace winrt::Windows::Foundation;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Input;
using namespace winrt::Microsoft::UI::Xaml::Media;
using namespace winrt::Microsoft::UI::Xaml::Media::Imaging;
using namespace winrt::Microsoft::UI::Xaml::Shapes;
using namespace winrt::Windows::Storage::Streams;

namespace
{
    using namespace KugouCore;

    Brush MakeBrush(uint8_t r, uint8_t g, uint8_t b)
    {
        return SolidColorBrush(winrt::Windows::UI::Color{ 255, r, g, b });
    }

    double Clamp01(double v)
    {
        if (v < 0) return 0;
        if (v > 1) return 1;
        return v;
    }

    bool EqualsIgnoreCase(const std::wstring& a, const std::wstring& b)
    {
        return _wcsicmp(a.c_str(), b.c_str()) == 0;
    }

    void EnumKugouProcessIds(std::vector<DWORD>& pids)
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return;
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe))
        {
            do
            {
                if (_wcsicmp(pe.szExeFile, L"KuGou.exe") == 0)
                    pids.push_back(pe.th32ProcessID);
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    std::wstring ExtractQuotedPath(const std::wstring& command)
    {
        std::wstring trimmed = Trim(command);
        if (trimmed.empty()) return L"";
        if (trimmed.front() == L'"')
        {
            size_t end = trimmed.find(L'"', 1);
            if (end != std::wstring::npos && end > 1) return trimmed.substr(1, end - 1);
        }
        size_t space = trimmed.find(L' ');
        return space != std::wstring::npos ? trimmed.substr(0, space) : trimmed;
    }

    bool FileExists(const std::wstring& path)
    {
        if (path.empty()) return false;
        DWORD attrs = GetFileAttributesW(path.c_str());
        return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
    }

    std::wstring FindKugouExe()
    {
        std::vector<DWORD> pids;
        EnumKugouProcessIds(pids);
        for (DWORD pid : pids)
        {
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (!h) continue;
            wchar_t buf[MAX_PATH * 2]{};
            DWORD size = static_cast<DWORD>(sizeof(buf) / sizeof(buf[0]));
            bool ok = QueryFullProcessImageNameW(h, 0, buf, &size) != FALSE;
            CloseHandle(h);
            if (ok)
            {
                std::wstring path(buf, size);
                if (FileExists(path)) return path;
            }
        }

        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CLASSES_ROOT, L"kugou\\shell\\open\\command", 0, KEY_READ, &key) == ERROR_SUCCESS)
        {
            wchar_t buf[1024]{};
            DWORD size = sizeof(buf);
            DWORD type = 0;
            bool ok = RegQueryValueExW(key, nullptr, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &size) == ERROR_SUCCESS &&
                (type == REG_SZ || type == REG_EXPAND_SZ);
            RegCloseKey(key);
            if (ok)
            {
                std::wstring path = ExtractQuotedPath(std::wstring(buf));
                if (FileExists(path)) return path;
            }
        }

        std::wstring candidates[] = {
            L"D:\\KGMusic\\KuGou.exe",
        };
        for (const auto& c : candidates)
        {
            if (FileExists(c)) return c;
        }
        wchar_t envBuf[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"ProgramFiles", envBuf, MAX_PATH) > 0)
        {
            std::wstring c = std::wstring(envBuf) + L"\\KuGou\\KuGou.exe";
            if (FileExists(c)) return c;
        }
        if (GetEnvironmentVariableW(L"ProgramFiles(x86)", envBuf, MAX_PATH) > 0)
        {
            std::wstring c = std::wstring(envBuf) + L"\\KuGou\\KuGou.exe";
            if (FileExists(c)) return c;
        }
        return L"";
    }

    void KillAllKugouProcesses()
    {
        std::vector<DWORD> pids;
        EnumKugouProcessIds(pids);
        for (DWORD pid : pids)
        {
            HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            if (!h) continue;
            TerminateProcess(h, 0);
            CloseHandle(h);
        }
    }
}

namespace winrt::KugouTimeline::implementation
{
    MainWindow::MainWindow()
    {
        InitializeComponent();
        Title(L"酷狗时间轴监视器");

        hwnd_ = GetWindowHandle();
        if (hwnd_)
        {
            BOOL darkTitleBar = TRUE;
            DwmSetWindowAttribute(hwnd_, 20, &darkTitleBar, sizeof(darkTitleBar));
            const UINT dpi = GetDpiForWindow(hwnd_);
            const float scale = dpi ? static_cast<float>(dpi) / 96.0f : 1.0f;
            const int w = static_cast<int>(780 * scale);
            const int h = static_cast<int>(500 * scale);
            SetWindowPos(hwnd_, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER);

            RECT rc{};
            if (GetWindowRect(hwnd_, &rc))
            {
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (GetMonitorInfoW(MonitorFromRect(&rc, MONITOR_DEFAULTTONEAREST), &mi))
                {
                    const int width = rc.right - rc.left;
                    const int height = rc.bottom - rc.top;
                    const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - width) / 2;
                    const int y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - height) / 2;
                    SetWindowPos(hwnd_, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                }
            }
        }

        uiQueue_ = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        RootGrid().Loaded({ this, &MainWindow::OnRootLoaded });
        Closed({ this, &MainWindow::OnWindowClosed });
        RestartButton().Click({ this, &MainWindow::OnRestartClick });
        TimelineHost().SizeChanged({ this, &MainWindow::OnTimelineSizeChanged });
        TimelineHost().PointerMoved({ this, &MainWindow::OnTimelinePointerMoved });
        TimelineHost().PointerExited({ this, &MainWindow::OnTimelinePointerExited });
        TimelineHost().PointerPressed({ this, &MainWindow::OnTimelinePointerPressed });
        TimelineHost().PointerReleased({ this, &MainWindow::OnTimelinePointerReleased });
        TimelineHost().PointerCaptureLost({ this, &MainWindow::OnTimelinePointerCaptureLost });
        TimelineHost().PointerCanceled({ this, &MainWindow::OnTimelinePointerCanceled });

        renderTimer_ = uiQueue_.CreateTimer();
        renderTimer_.Interval(std::chrono::milliseconds(16));
        renderTimer_.Tick({ this, &MainWindow::OnRenderTick });
        renderTimer_.Start();

        LayoutTimeline();
    }

    HWND MainWindow::GetWindowHandle()
    {
        if (!hwnd_)
        {
            Window window = *this;
            window.as<IWindowNative>()->get_WindowHandle(&hwnd_);
        }
        return hwnd_;
    }

    void MainWindow::OnRootLoaded(IInspectable const&, RoutedEventArgs const&)
    {
        if (!worker_.joinable())
            worker_ = std::thread([this] { WorkerMain(); });
    }

    void MainWindow::OnWindowClosed(IInspectable const&, WindowEventArgs const&)
    {
        {
            std::lock_guard<std::mutex> lock(sleepMutex_);
            closing_ = true;
        }
        sleepCv_.notify_all();
        if (renderTimer_)
        {
            try { renderTimer_.Stop(); } catch (...) {}
        }
        if (worker_.joinable()) worker_.join();
        memory_.Dispose();
        cdp_.Disconnect();
    }

    void MainWindow::OnRestartClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (busy_) return;
        restartRequested_ = true;
        RestartButton().IsEnabled(false);
        SetConnectedUi(false, L"正在重启酷狗…");
    }

    void MainWindow::PostToUi(std::function<void()> fn)
    {
        if (closing_) return;
        if (!uiQueue_) return;
        uiQueue_.TryEnqueue([this, fn = std::move(fn)]()
        {
            if (closing_) return;
            try { fn(); } catch (...) {}
        });
    }

    void MainWindow::InterruptibleSleep(int ms)
    {
        std::unique_lock<std::mutex> lock(sleepMutex_);
        sleepCv_.wait_for(lock, std::chrono::milliseconds(ms), [this]() { return closing_.load(); });
    }

    bool MainWindow::TakePendingSeek(SeekRequest& out)
    {
        std::lock_guard<std::mutex> lock(seekMutex_);
        if (!pendingSeek_.has_value()) return false;
        out = *pendingSeek_;
        pendingSeek_.reset();
        return true;
    }

    void MainWindow::WorkerMain()
    {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);

        std::wstring workerCurrentName;
        int64_t lastSmtcQueryQpc = 0;
        std::wstring lastSmtcKey;
        std::optional<bool> smtcPlaying;
        bool smtcBusy = false;
        bool memoryMode = false;

        auto resetSmtcState = [&]()
        {
            smtc_.ResetCache();
            lastSmtcQueryQpc = 0;
            lastSmtcKey.clear();
            smtcPlaying.reset();
        };

        auto buildMemoryUpdate = [&](const MemoryPlaybackState& mem) -> UiMemoryUpdate
        {
            UiMemoryUpdate upd;
            std::wstring fileName = !mem.fileName.empty() ? mem.fileName : workerCurrentName;
            bool nameChanged = fileName != workerCurrentName;
            if (nameChanged)
            {
                resetSmtcState();
                upd.resetCover = true;
            }

            if (!smtcBusy)
            {
                int64_t now = NowQpc();
                if (lastSmtcQueryQpc == 0 || now - lastSmtcQueryQpc >= QpcFrequency() / 3)
                {
                    lastSmtcQueryQpc = now;
                    smtcBusy = true;
                    SmtcMediaInfo info = smtc_.Get();
                    smtcBusy = false;
                    if (info.isPlaying.has_value()) smtcPlaying = info.isPlaying;
                    if (info.available)
                    {
                        std::wstring key = info.title + L"|" + info.artist;
                        if (info.changed || key != lastSmtcKey)
                        {
                            lastSmtcKey = key;
                            if (!info.thumbnail.empty())
                            {
                                upd.setCover = true;
                                upd.cover = info.thumbnail;
                            }
                            else
                            {
                                upd.resetCover = true;
                            }
                        }
                    }
                }
            }

            workerCurrentName = fileName;
            PlaybackSnapshot& snap = upd.snap;
            snap.available = mem.available;
            snap.fileName = fileName;
            snap.hash = L"mem:" + fileName;
            snap.coverUrl.clear();
            bool playing = smtcPlaying.has_value() ? *smtcPlaying : mem.isPlaying;
            snap.playStatus = playing ? L"playing" : L"paused";
            snap.durationMs = mem.durationMs;
            snap.progressTicks100Ns = mem.progressTicks100Ns;
            return upd;
        };

        while (!closing_)
        {
            try
            {
                if (restartRequested_.exchange(false))
                {
                    busy_ = true;
                    DoRestartKugou();
                    busy_ = false;
                    continue;
                }

                SeekRequest seek;
                if (TakePendingSeek(seek))
                {
                    if (seek.useCdp)
                    {
                        try
                        {
                            cdp_.Seek(seek.targetMs);
                        }
                        catch (std::exception const& ex)
                        {
                            PostSeekFailed(Utf8ToWide(ex.what()));
                        }
                        catch (...)
                        {
                            PostSeekFailed(L"未知错误");
                        }
                    }
                    else
                    {
                        std::wstring err = memory_.Seek(seek.targetMs);
                        if (!err.empty()) PostSeekFailed(err);
                    }
                    continue;
                }

                // 1. CDP 调试端口模式（可选，仅当酷狗带 --remote_debug_port 启动）
                if (cdp_.IsConnected())
                {
                    PlaybackSnapshot snap = cdp_.GetPlayback();
                    PostToUi([this, snap]()
                    {
                        cdpConnectedUi_ = true;
                        memoryModeUi_ = false;
                        ApplySnapshot(snap);
                    });
                    InterruptibleSleep(25);
                    continue;
                }

                // 2. 无参数模式：直接读取酷狗进程内存
                if (memoryMode)
                {
                    if (!memory_.IsConnected())
                    {
                        memory_.Dispose();
                        memoryMode = false;
                        PostToUi([this]()
                        {
                            ResetPlaybackUi();
                            cdpConnectedUi_ = false;
                            memoryModeUi_ = false;
                            SetModeUi(false);
                            SetConnectedUi(false, L"等待酷狗启动…（自动读取，无需参数）");
                        });
                        InterruptibleSleep(500);
                        continue;
                    }

                    MemoryPlaybackState mem;
                    if (memory_.TryRead(mem) && mem.available)
                    {
                        UiMemoryUpdate upd = buildMemoryUpdate(mem);
                        std::wstring status = std::wstring(L"已连接 · 无参数模式") +
                            (memory_.SignatureLocated() ? L"（特征定位）" : L"");
                        PostToUi([this, upd, status]()
                        {
                            cdpConnectedUi_ = false;
                            memoryModeUi_ = true;
                            ApplyMemoryUpdate(upd);
                            SetConnectedUi(true, status);
                        });
                        InterruptibleSleep(25);
                    }
                    else
                    {
                        std::wstring status = L"已连接 · 无参数模式（等待播放…）";
                        PostToUi([this, status]()
                        {
                            ResetPlaybackUi();
                            cdpConnectedUi_ = false;
                            memoryModeUi_ = true;
                            SetConnectedUi(true, status);
                        });
                        InterruptibleSleep(150);
                    }
                    continue;
                }

                // 3. 尝试连接：优先无参数内存模式
                if (memory_.TryConnect())
                {
                    memoryMode = true;
                    resetSmtcState();
                    workerCurrentName.clear();

                    MemoryPlaybackState firstMem;
                    bool hasFirst = memory_.TryRead(firstMem) && firstMem.available;
                    std::wstring status = std::wstring(L"已连接 · 无参数模式") +
                        (memory_.SignatureLocated() ? L"（特征定位）" : L"");
                    if (hasFirst)
                    {
                        UiMemoryUpdate upd = buildMemoryUpdate(firstMem);
                        PostToUi([this, upd, status]()
                        {
                            memoryModeUi_ = true;
                            cdpConnectedUi_ = false;
                            RestartButton().Visibility(Visibility::Collapsed);
                            SetModeUi(true);
                            SetConnectedUi(true, status);
                            ApplyMemoryUpdate(upd);
                        });
                    }
                    else
                    {
                        PostToUi([this, status]()
                        {
                            memoryModeUi_ = true;
                            cdpConnectedUi_ = false;
                            SetModeUi(true);
                            SetConnectedUi(true, status);
                            ResetPlaybackUi();
                        });
                    }
                    InterruptibleSleep(25);
                    continue;
                }

                // 4. 退回 CDP 调试模式（如果酷狗碰巧手动开了调试端口）
                if (cdp_.TryConnect())
                {
                    std::wstring version = cdp_.KugouVersion();
                    PostToUi([this, version]()
                    {
                        hasState_ = false;
                        memoryModeUi_ = false;
                        cdpConnectedUi_ = true;
                        SetModeUi(false);
                        RestartButton().Visibility(Visibility::Visible);
                        HintText().Text(L"在酷狗中播放或拖动进度条，此界面会同步当前时间；点击或拖动本程序时间轴可直接跳转酷狗播放进度。若提示未检测到调试端口，请点击右上角「重启酷狗并连接」。");
                        SetConnectedUi(true, L"已连接 · 酷狗 v" + version);
                    });
                    PlaybackSnapshot snap = cdp_.GetPlayback();
                    PostToUi([this, snap]()
                    {
                        ApplySnapshot(snap);
                    });
                    InterruptibleSleep(25);
                    continue;
                }

                PostToUi([this]()
                {
                    if (hasSong_) isPlaying_ = false;
                    hasState_ = false;
                    cdpConnectedUi_ = false;
                    memoryModeUi_ = false;
                    SetModeUi(false);
                    SetConnectedUi(false, L"等待酷狗启动…（自动读取，无需参数）");
                });
                InterruptibleSleep(600);
            }
            catch (...)
            {
                cdp_.Disconnect();
                if (memoryMode)
                {
                    memory_.Dispose();
                    memoryMode = false;
                }
                PostToUi([this]()
                {
                    isPlaying_ = false;
                    cdpConnectedUi_ = false;
                    memoryModeUi_ = false;
                    ResetPlaybackUi();
                    SetConnectedUi(false, L"连接断开，正在重连…");
                });
                InterruptibleSleep(500);
            }
        }

        winrt::uninit_apartment();
    }

    void MainWindow::DoRestartKugou()
    {
        cdp_.Disconnect();
        PostToUi([this]()
        {
            isPlaying_ = false;
            SetConnectedUi(false, L"正在重启酷狗…");
        });

        std::wstring exe = FindKugouExe();
        if (exe.empty() || !FileExists(exe))
        {
            PostToUi([this]()
            {
                SetConnectedUi(false, L"未找到 KuGou.exe，请先手动启动酷狗");
                RestartButton().IsEnabled(true);
            });
            return;
        }

        KillAllKugouProcesses();
        InterruptibleSleep(1500);

        std::wstring args = L"--remote_debug_port=" + std::to_wstring(KugouCdpClient::DefaultPort) +
            L" --remote-debugging-address=127.0.0.1";
        std::wstring dir = exe;
        size_t pos = dir.find_last_of(L"\\/");
        dir = pos != std::wstring::npos ? dir.substr(0, pos) : L"";

        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_NOCLOSEPROCESS;
        sei.lpVerb = L"open";
        sei.lpFile = exe.c_str();
        sei.lpParameters = args.c_str();
        sei.lpDirectory = dir.empty() ? nullptr : dir.c_str();
        sei.nShow = SW_SHOWNORMAL;
        if (ShellExecuteExW(&sei) && sei.hProcess)
            CloseHandle(sei.hProcess);

        restartGraceUntil_ = NowQpc() + QpcFrequency() * 15;
        PostToUi([this]()
        {
            SetConnectedUi(false, L"正在等待酷狗就绪…");
            RestartButton().IsEnabled(true);
        });
    }

    void MainWindow::OnRenderTick(const winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer&, IInspectable const&)
    {
        if (!hasSong_) return;

        int64_t now = NowQpc();
        double dtMs = lastRenderQpc_ == 0 ? 0.0 : (now - lastRenderQpc_) * 1000.0 / static_cast<double>(QpcFrequency());
        if (dtMs < 0) dtMs = 0;
        if (dtMs > 200) dtMs = 200;
        lastRenderQpc_ = now;

        double ms;
        if (isPlaying_)
        {
            double desired = anchorRawMs_ + (now - anchorQpc_) * 1000.0 / static_cast<double>(QpcFrequency());
            if (!displayInit_)
            {
                ms = desired;
                displayInit_ = true;
            }
            else
            {
                double predicted = lastShownMs_ + dtMs;
                double gap = desired - predicted;
                if (std::fabs(gap) > 500)
                {
                    ms = desired;
                }
                else
                {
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
            ms = anchorRawMs_;
            displayInit_ = true;
        }

        if (ms < 0) ms = 0;
        if (durationMs_ > 0 && ms > durationMs_) ms = durationMs_;

        lastShownMs_ = ms;
        CurrentTimeText().Text(Hstr(FormatMs(ms)));
        timelinePositionMs_ = ms;
        LayoutTimeline();
    }

    void MainWindow::ApplySnapshot(const PlaybackSnapshot& snap)
    {
        if (!snap.available)
        {
            if (hasSong_ || !hasState_) ResetPlaybackUi();
            return;
        }

        int64_t now = NowQpc();
        bool songChanged = !hasState_ || !EqualsIgnoreCase(snap.hash, currentHash_) || snap.fileName != currentName_;
        if (songChanged)
        {
            currentHash_ = snap.hash;
            currentName_ = snap.fileName;
            UpdateSongUi(snap);
            hasState_ = true;
            lastRawTicks_ = -1;
        }

        hasSong_ = true;
        durationMs_ = snap.durationMs;
        timelineDurationMs_ = snap.durationMs;
        LayoutTimeline();
        TotalTimeText().Text(Hstr(L"/ " + FormatMs(snap.durationMs)));

        std::wstring ps = ToLower(snap.playStatus);
        bool playing = ps == L"playing";
        bool paused = ps == L"paused" || ps == L"pasued";
        if (playing)
            SetPlayStateText(L"● 播放中", 0x34, 0xD3, 0x99);
        else if (paused)
            SetPlayStateText(L"❚❚ 已暂停", 0xFB, 0xBF, 0x24);
        else
            SetPlayStateText(std::wstring(L"状态: ") + (snap.playStatus.empty() ? L"未知" : snap.playStatus),
                0x8B, 0x93, 0xA1);

        double rawMs = snap.progressTicks100Ns / 10000.0;

        if (!std::isnan(seekTargetMs_))
        {
            if (songChanged || std::fabs(rawMs - seekTargetMs_) < 800 || now > seekExpireQpc_)
            {
                seekTargetMs_ = std::numeric_limits<double>::quiet_NaN();
            }
            else
            {
                isPlaying_ = playing;
                lastRawTicks_ = snap.progressTicks100Ns;
                return;
            }
        }

        bool rawChanged = snap.progressTicks100Ns != lastRawTicks_;
        bool seekJump = false;
        if (lastRawTicks_ >= 0 && !songChanged)
        {
            double lastRawMs = lastRawTicks_ / 10000.0;
            if (std::fabs(rawMs - lastRawMs) > 300) seekJump = true;
        }

        if (songChanged || lastRawTicks_ < 0 || seekJump)
        {
            anchorRawMs_ = rawMs;
            anchorQpc_ = now;
            if (songChanged || lastRawTicks_ < 0)
            {
                displayInit_ = false;
                lastRenderQpc_ = 0;
            }
        }
        else if (rawChanged)
        {
            anchorRawMs_ = rawMs;
            anchorQpc_ = now;
        }

        lastRawTicks_ = snap.progressTicks100Ns;
        isPlaying_ = playing;
    }

    void MainWindow::ApplyMemoryUpdate(const UiMemoryUpdate& upd)
    {
        if (closing_) return;
        if (upd.resetCover) ClearCoverPlaceholder();
        if (upd.setCover && !upd.cover.empty()) SetCoverBytes(upd.cover);
        ApplySnapshot(upd.snap);
    }

    void MainWindow::UpdateSongUi(const PlaybackSnapshot& snap)
    {
        std::wstring rawName = snap.fileName;
        std::wstring title = rawName;
        std::wstring artist;
        size_t sep = rawName.find(L" - ");
        if (sep != std::wstring::npos && sep > 0)
        {
            artist = Trim(rawName.substr(0, sep));
            title = Trim(rawName.substr(sep + 3));
        }

        TitleText().Text(title.empty() ? L"未知歌曲" : title);
        ArtistText().Text(artist.empty() ? L"酷狗音乐" : artist);

        std::wstring cover = snap.coverUrl;
        if (cover != lastCoverUrl_)
        {
            lastCoverUrl_ = cover;
            if (cover.empty())
            {
                ClearCoverPlaceholder();
            }
            else
            {
                try
                {
                    BitmapImage bitmap;
                    bitmap.UriSource(winrt::Windows::Foundation::Uri{ Hstr(cover) });
                    CoverImage().Source(bitmap);
                    CoverImage().Visibility(Visibility::Visible);
                    CoverBox().Background(MakeBrush(0x24, 0x2A, 0x35));
                }
                catch (...)
                {
                    ClearCoverPlaceholder();
                }
            }
        }
    }

    void MainWindow::ResetPlaybackUi()
    {
        hasSong_ = false;
        hasState_ = false;
        isPlaying_ = false;
        currentHash_.clear();
        currentName_.clear();
        lastRawTicks_ = -1;
        durationMs_ = 0;
        lastShownMs_ = 0;
        anchorRawMs_ = 0;
        displayInit_ = false;
        lastRenderQpc_ = 0;
        seekTargetMs_ = std::numeric_limits<double>::quiet_NaN();

        TitleText().Text(L"等待酷狗播放…");
        ArtistText().Text(L"—");
        SetPlayStateText(L"未在播放", 0x8B, 0x93, 0xA1);
        CurrentTimeText().Text(Hstr(FormatMs(0)));
        TotalTimeText().Text(L"/ 00:00.000");
        ResetTimeline();
        if (!lastCoverUrl_.empty())
        {
            lastCoverUrl_.clear();
            ClearCoverPlaceholder();
        }
    }

    void MainWindow::SetModeUi(bool memoryMode)
    {
        RestartButton().Visibility(Visibility::Collapsed);
        if (memoryMode)
            HintText().Text(L"无参数模式：直接读取酷狗进程数据，无需任何启动参数；在酷狗中播放/拖动进度条会实时同步，点击或拖动本程序时间轴可跳转进度。");
        else
            HintText().Text(L"等待酷狗启动…（自动识别，无需启动参数）。启动酷狗并播放任意歌曲后，此界面会自动显示实时时间。");
    }

    void MainWindow::SetConnectedUi(bool connected, const std::wstring& text)
    {
        StatusText().Text(Hstr(text));
        ToolTipService::SetToolTip(StatusText(), winrt::box_value(Hstr(text)));
        if (connected)
            StatusDot().Fill(MakeBrush(0x34, 0xD3, 0x99));
        else
            StatusDot().Fill(MakeBrush(0xF5, 0x9E, 0x0B));
        ToolTipService::SetToolTip(StatusDot(), winrt::box_value(Hstr(text)));
    }

    void MainWindow::SetPlayStateText(const std::wstring& text, uint8_t r, uint8_t g, uint8_t b)
    {
        PlayStateText().Text(Hstr(text));
        PlayStateText().Foreground(MakeBrush(r, g, b));
    }

    void MainWindow::ClearCoverPlaceholder()
    {
        CoverImage().Source(nullptr);
        CoverImage().Visibility(Visibility::Collapsed);
        CoverBox().Background(MakeBrush(0x24, 0x2A, 0x35));
    }

    void MainWindow::SetCoverBytes(std::vector<uint8_t> bytes)
    {
        if (bytes.empty())
        {
            ClearCoverPlaceholder();
            return;
        }
        SetCoverBytesAsync(std::move(bytes));
    }

    winrt::fire_and_forget MainWindow::SetCoverBytesAsync(std::vector<uint8_t> bytes)
    {
        try
        {
            InMemoryRandomAccessStream stream;
            DataWriter writer(stream.GetOutputStreamAt(0));
            winrt::array_view<const uint8_t> view(bytes.data(), bytes.data() + bytes.size());
            writer.WriteBytes(view);
            co_await writer.StoreAsync();
            writer.DetachStream();
            stream.Seek(0);
            BitmapImage bitmap;
            co_await bitmap.SetSourceAsync(stream);
            CoverImage().Source(bitmap);
            CoverImage().Visibility(Visibility::Visible);
            CoverBox().Background(MakeBrush(0x24, 0x2A, 0x35));
        }
        catch (...)
        {
            ClearCoverPlaceholder();
        }
    }

    void MainWindow::PostSeekFailed(const std::wstring& err)
    {
        PostToUi([this, err]()
        {
            seekTargetMs_ = std::numeric_limits<double>::quiet_NaN();
            ClickedText().Text(Hstr(std::wstring(L"跳转失败: ") + err));
        });
    }

    // ---- 时间轴交互 ----

    void MainWindow::OnTimelineSizeChanged(IInspectable const&, SizeChangedEventArgs const&)
    {
        LayoutTimeline();
    }

    double MainWindow::ComputeTimelineMs(double x)
    {
        double width = TimelineHost().ActualWidth();
        double trackWidth = std::max(1.0, width - 4.0);
        double ratio = Clamp01((x - 2.0) / trackWidth);
        return ratio * timelineDurationMs_;
    }

    void MainWindow::LayoutTimeline()
    {
        double width = TimelineHost().ActualWidth();
        if (width <= 0) return;

        const double padX = 2.0;
        const double trackTop = 36.0;
        const double trackHeight = 8.0;
        const double thumbRadius = 6.5;
        const double trackWidth = std::max(1.0, width - padX * 2.0);

        Canvas::SetLeft(TrackBar(), padX);
        Canvas::SetTop(TrackBar(), trackTop);
        TrackBar().Width(trackWidth);
        TrackBar().Height(trackHeight);

        double shownPosition = (dragging_ && hoverMs_.has_value()) ? *hoverMs_ : timelinePositionMs_;
        double ratio = timelineDurationMs_ > 0 ? shownPosition / timelineDurationMs_ : 0;
        ratio = Clamp01(ratio);

        if (ratio > 0)
        {
            double w = trackWidth * ratio;
            Canvas::SetLeft(ProgressBar(), padX);
            Canvas::SetTop(ProgressBar(), trackTop);
            ProgressBar().Width(w);
            ProgressBar().Height(trackHeight);
            ProgressBar().Visibility(Visibility::Visible);
        }
        else
        {
            ProgressBar().Visibility(Visibility::Collapsed);
        }

        if (clickedMs_.has_value() && timelineDurationMs_ > 0)
        {
            double cx = padX + trackWidth * Clamp01(*clickedMs_ / timelineDurationMs_);
            Canvas::SetLeft(ClickMarker(), cx - 0.75);
            Canvas::SetTop(ClickMarker(), trackTop - 7);
            ClickMarker().Visibility(Visibility::Visible);
        }
        else
        {
            ClickMarker().Visibility(Visibility::Collapsed);
        }

        if (timelineDurationMs_ > 0)
        {
            double tx = padX + trackWidth * ratio;
            double ty = trackTop + trackHeight / 2.0;
            Canvas::SetLeft(ThumbDot(), tx - thumbRadius);
            Canvas::SetTop(ThumbDot(), ty - thumbRadius);
            ThumbDot().Visibility(Visibility::Visible);
        }
        else
        {
            ThumbDot().Visibility(Visibility::Collapsed);
        }

        if (hoverMs_.has_value() && timelineDurationMs_ > 0)
        {
            double hx = padX + trackWidth * Clamp01(*hoverMs_ / timelineDurationMs_);
            Canvas::SetLeft(HoverLine(), hx - 0.5);
            Canvas::SetTop(HoverLine(), trackTop - 8);
            HoverLine().Visibility(Visibility::Visible);

            HoverBubbleText().Text(Hstr(FormatMs(*hoverMs_)));
            HoverBubbleText().Measure(winrt::Windows::Foundation::Size(1e6f, 1e6f));
            double bubbleW = std::max(56.0, static_cast<double>(HoverBubbleText().DesiredSize().Width) + 16.0);
            const double bubbleH = 24.0;
            double bx = hx - bubbleW / 2.0;
            if (bx < 0) bx = 0;
            if (bx + bubbleW > width) bx = width - bubbleW;
            Canvas::SetLeft(HoverBubble(), bx);
            Canvas::SetTop(HoverBubble(), 4);
            HoverBubble().Width(bubbleW);
            HoverBubble().Height(bubbleH);
            HoverBubble().Visibility(Visibility::Visible);
        }
        else
        {
            HoverLine().Visibility(Visibility::Collapsed);
            HoverBubble().Visibility(Visibility::Collapsed);
        }

        RangeStartText().Text(L"00:00.000");
        RangeEndText().Text(Hstr(timelineDurationMs_ > 0 ? FormatMs(timelineDurationMs_) : L"00:00.000"));
    }

    void MainWindow::ResetTimeline()
    {
        timelineDurationMs_ = 0;
        timelinePositionMs_ = 0;
        hoverMs_.reset();
        clickedMs_.reset();
        dragging_ = false;
        LayoutTimeline();
    }

    void MainWindow::CancelClickMarker()
    {
        clickedMs_.reset();
        LayoutTimeline();
    }

    void MainWindow::OnTimelinePointerMoved(IInspectable const&, PointerRoutedEventArgs const& e)
    {
        if (timelineDurationMs_ <= 0)
        {
            if (hoverMs_.has_value())
            {
                hoverMs_.reset();
                LayoutTimeline();
            }
            return;
        }
        auto pt = e.GetCurrentPoint(TimelineHost());
        hoverMs_ = ComputeTimelineMs(pt.Position().X);
        LayoutTimeline();
    }

    void MainWindow::OnTimelinePointerExited(IInspectable const&, PointerRoutedEventArgs const&)
    {
        if (dragging_) return;
        if (hoverMs_.has_value())
        {
            hoverMs_.reset();
            LayoutTimeline();
        }
    }

    void MainWindow::OnTimelinePointerPressed(IInspectable const&, PointerRoutedEventArgs const& e)
    {
        if (timelineDurationMs_ <= 0) return;
        auto pt = e.GetCurrentPoint(TimelineHost());
        if (!pt.Properties().IsLeftButtonPressed()) return;
        dragging_ = true;
        hoverMs_ = ComputeTimelineMs(pt.Position().X);
        LayoutTimeline();
        TimelineHost().CapturePointer(e.Pointer());
        e.Handled(true);
    }

    void MainWindow::OnTimelinePointerReleased(IInspectable const&, PointerRoutedEventArgs const& e)
    {
        if (!dragging_) return;
        if (timelineDurationMs_ <= 0)
        {
            dragging_ = false;
            TimelineHost().ReleasePointerCapture(e.Pointer());
            return;
        }
        double ms = ComputeTimelineMs(e.GetCurrentPoint(TimelineHost()).Position().X);
        dragging_ = false;
        timelinePositionMs_ = ms;
        hoverMs_ = ms;
        clickedMs_ = ms;
        LayoutTimeline();
        TimelineHost().ReleasePointerCapture(e.Pointer());
        e.Handled(true);
        OnSeekRequested(ms);
    }

    void MainWindow::OnTimelinePointerCaptureLost(IInspectable const&, PointerRoutedEventArgs const&)
    {
        if (dragging_)
        {
            dragging_ = false;
            LayoutTimeline();
        }
    }

    void MainWindow::OnTimelinePointerCanceled(IInspectable const&, PointerRoutedEventArgs const&)
    {
        if (dragging_)
        {
            dragging_ = false;
            LayoutTimeline();
        }
    }

    void MainWindow::OnSeekRequested(double ms)
    {
        if (durationMs_ <= 0) return;
        bool cdpOk = cdpConnectedUi_;
        if (!cdpOk && !memoryModeUi_)
        {
            ClickedText().Text(L"尚未连接酷狗，暂不支持跳转");
            CancelClickMarker();
            timelinePositionMs_ = lastShownMs_;
            LayoutTimeline();
            return;
        }

        double target = ms;
        if (target < 0) target = 0;
        if (target > durationMs_) target = durationMs_;

        if (std::fabs(target - lastShownMs_) < 150)
        {
            timelinePositionMs_ = lastShownMs_;
            LayoutTimeline();
            return;
        }

        int64_t now = NowQpc();
        anchorRawMs_ = target;
        anchorQpc_ = now;
        lastShownMs_ = target;
        displayInit_ = true;
        lastRenderQpc_ = now;
        seekTargetMs_ = target;
        seekExpireQpc_ = now + QpcFrequency() * 2;
        CurrentTimeText().Text(Hstr(FormatMs(target)));
        timelinePositionMs_ = target;
        LayoutTimeline();
        ClickedText().Text(Hstr(std::wstring(L"已跳转到 ") + FormatMs(target)));

        SeekRequest req{ target, cdpOk };
        {
            std::lock_guard<std::mutex> lock(seekMutex_);
            pendingSeek_ = req;
        }
    }
}
