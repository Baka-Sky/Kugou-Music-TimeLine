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
            const int h = static_cast<int>(720 * scale);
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
        LyricCanvas().SizeChanged({ this, &MainWindow::OnLyricCanvasSizeChanged });

        renderTimer_ = uiQueue_.CreateTimer();
        renderTimer_.Interval(std::chrono::milliseconds(16));
        renderTimer_.Tick({ this, &MainWindow::OnRenderTick });
        renderTimer_.Start();

        ShowLyricMessage(L"等待播放…");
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
        if (!lyricWorker_.joinable())
            lyricWorker_ = std::thread([this] { LyricWorkerMain(); });
        if (!bpmStarted_)
        {
            bpmStarted_ = true;
            bpm_.Start([this](double bpm)
            {
                PostToUi([this, bpm]() { UpdateBpmUi(bpm); });
            });
        }
    }

    void MainWindow::OnWindowClosed(IInspectable const&, WindowEventArgs const&)
    {
        {
            std::lock_guard<std::mutex> lock(sleepMutex_);
            closing_ = true;
        }
        sleepCv_.notify_all();
        lyricCv_.notify_all();
        if (renderTimer_)
        {
            try { renderTimer_.Stop(); } catch (...) {}
        }
        bpm_.Stop();
        if (worker_.joinable()) worker_.join();
        if (lyricWorker_.joinable()) lyricWorker_.join();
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
        std::wstring lastSmtcTitle;
        std::wstring lastSmtcArtist;
        std::wstring lastLyricKey;

        auto splitSongName = [](const std::wstring& fileName, std::wstring& title, std::wstring& artist)
        {
            artist.clear();
            title = Trim(fileName);
            size_t sep = fileName.find(L" - ");
            if (sep != std::wstring::npos && sep > 0)
            {
                artist = Trim(fileName.substr(0, sep));
                title = Trim(fileName.substr(sep + 3));
            }
        };

        auto maybeRequestLyrics = [&](const std::wstring& title, const std::wstring& artist,
            double durationMs, const std::wstring& fileName)
        {
            if (title.empty()) return;
            std::wstring key = ToLower(title) + L"|" + ToLower(artist);
            if (key == lastLyricKey) return;
            lastLyricKey = key;
            RequestLyrics(title, artist, durationMs, fileName);
        };

        auto resetSmtcState = [&]()
        {
            smtc_.ResetCache();
            lastSmtcQueryQpc = 0;
            lastSmtcKey.clear();
            lastSmtcTitle.clear();
            lastSmtcArtist.clear();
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
                        lastSmtcTitle = info.title;
                        lastSmtcArtist = info.artist;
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

            if (mem.available)
            {
                std::wstring fileTitle, fileArtist;
                splitSongName(fileName, fileTitle, fileArtist);
                std::wstring lyricTitle = !lastSmtcTitle.empty() ? lastSmtcTitle : fileTitle;
                std::wstring lyricArtist = !lastSmtcArtist.empty() ? lastSmtcArtist : fileArtist;
                maybeRequestLyrics(lyricTitle, lyricArtist, mem.durationMs, fileName);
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
                    if (snap.available)
                    {
                        std::wstring lyricTitle, lyricArtist;
                        splitSongName(snap.fileName, lyricTitle, lyricArtist);
                        maybeRequestLyrics(lyricTitle, lyricArtist, snap.durationMs, snap.fileName);
                    }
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
                        lastLyricKey.clear();
                        lastSmtcTitle.clear();
                        lastSmtcArtist.clear();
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
                    lastLyricKey.clear();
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

                lastLyricKey.clear();
                lastSmtcTitle.clear();
                lastSmtcArtist.clear();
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
                lastLyricKey.clear();
                lastSmtcTitle.clear();
                lastSmtcArtist.clear();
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
        UpdateLyricsForTime(ms);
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
        ResetLyricsUi();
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
        UpdateLyricsForTime(target);
        LayoutTimeline();
        ClickedText().Text(Hstr(std::wstring(L"已跳转到 ") + FormatMs(target)));

        SeekRequest req{ target, cdpOk };
        {
            std::lock_guard<std::mutex> lock(seekMutex_);
            pendingSeek_ = req;
        }
    }

    // ---- 歌词获取与渲染 ----

    void MainWindow::RequestLyrics(const std::wstring& title, const std::wstring& artist, double durationMs,
        const std::wstring& fileName)
    {
        int gen = ++lyricGeneration_;
        {
            std::lock_guard<std::mutex> lock(lyricMutex_);
            pendingLyric_ = LyricRequest{ title, artist, fileName, durationMs };
        }
        lyricCv_.notify_all();
        PostToUi([this, gen]()
        {
            if (gen != lyricGeneration_.load(std::memory_order_relaxed)) return;
            BeginLyricsLoading();
        });
    }

    void MainWindow::LyricWorkerMain()
    {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);

        for (;;)
        {
            LyricRequest req;
            int gen = 0;
            {
                std::unique_lock<std::mutex> lock(lyricMutex_);
                lyricCv_.wait(lock, [this]() { return closing_.load() || pendingLyric_.has_value(); });
                if (closing_.load()) break;
                req = std::move(*pendingLyric_);
                pendingLyric_.reset();
                gen = lyricGeneration_.load(std::memory_order_relaxed);
            }

            KugouCore::LyricFetchResult result;
            try
            {
                result = KugouCore::FetchKugouLyrics(req.title, req.artist, req.durationMs);
            }
            catch (...)
            {
                result.ok = false;
                result.error = L"歌词获取失败";
            }

            {
                std::lock_guard<std::mutex> lock(lyricMutex_);
                if (closing_.load()) break;
                if (pendingLyric_.has_value()) continue; // 有更新的请求，丢弃旧结果
            }
            if (gen != lyricGeneration_.load(std::memory_order_relaxed)) continue;

            PostToUi([this, gen, result]()
            {
                if (gen != lyricGeneration_.load(std::memory_order_relaxed)) return;
                ApplyLyricsResult(result);
            });
        }

        winrt::uninit_apartment();
    }

    void MainWindow::BeginLyricsLoading()
    {
        lyricLines_.clear();
        displayedLyricLine_ = -1;
        ShowLyricMessage(L"正在获取歌词…");
    }

    void MainWindow::ApplyLyricsResult(const KugouCore::LyricFetchResult& result)
    {
        if (!result.ok || result.lines.empty())
        {
            lyricLines_.clear();
            displayedLyricLine_ = -1;
            ShowLyricMessage(result.error.empty() ? L"未找到歌词" : result.error);
            return;
        }

        lyricLines_ = result.lines;
        displayedLyricLine_ = -1;
        lyricMessage_.clear();
        LyricMessageText().Visibility(Visibility::Collapsed);
        UpdateLyricsForTime(lastShownMs_);
    }

    void MainWindow::ResetLyricsUi()
    {
        lyricLines_.clear();
        displayedLyricLine_ = -1;
        ShowLyricMessage(L"等待播放…");
    }

    void MainWindow::ShowLyricMessage(const std::wstring& message)
    {
        lyricMessage_ = message;
        lyricBlocks_.clear();
        lyricSyllableCenters_.clear();
        lyricSyllableStates_.clear();
        lyricLayoutWidth_ = 0.0;
        lyricArrow_ = nullptr;
        lyricActiveBrush_ = nullptr;
        lyricActiveBlockIndex_ = -1;
        try
        {
            LyricCanvas().Children().Clear();
            LyricPrevText().Text(L"");
            LyricTransText().Text(L"");
            LyricNextText().Text(L"");
            LyricMessageText().Text(Hstr(message));
            LyricMessageText().Visibility(message.empty() ? Visibility::Collapsed : Visibility::Visible);
        }
        catch (...) {}
    }

    void MainWindow::OnLyricCanvasSizeChanged(IInspectable const&, SizeChangedEventArgs const&)
    {
        lyricLayoutWidth_ = -1.0;
    }

    void MainWindow::RebuildLyricLineVisual()
    {
        lyricBlocks_.clear();
        lyricSyllableCenters_.clear();
        lyricSyllableStates_.clear();
        lyricArrow_ = nullptr;
        lyricArrowTop_ = 0.0;
        lyricActiveBrush_ = nullptr;
        lyricActiveBlockIndex_ = -1;
        try
        {
            LyricCanvas().Children().Clear();
        }
        catch (...)
        {
            return;
        }

        double width = static_cast<double>(LyricCanvas().ActualWidth());
        lyricLayoutWidth_ = width;

        if (displayedLyricLine_ < 0 || displayedLyricLine_ >= static_cast<int>(lyricLines_.size()))
            return;

        const auto& line = lyricLines_[displayedLyricLine_];
        if (line.syllables.empty())
            return;

        if (displayedLyricLine_ > 0)
            LyricPrevText().Text(Hstr(Trim(lyricLines_[displayedLyricLine_ - 1].text)));
        else
            LyricPrevText().Text(L"");
        if (displayedLyricLine_ + 1 < static_cast<int>(lyricLines_.size()))
            LyricNextText().Text(Hstr(Trim(lyricLines_[displayedLyricLine_ + 1].text)));
        else
            LyricNextText().Text(L"");
        LyricTransText().Text(Hstr(Trim(line.translation)));

        // 去掉音节尾部空白（保留其宽度用于排版）
        struct Piece
        {
            std::wstring text;
            int trailingSpaces = 0;
        };
        std::vector<Piece> pieces;
        pieces.reserve(line.syllables.size());
        for (const auto& syl : line.syllables)
        {
            Piece piece;
            piece.text = syl.text;
            while (!piece.text.empty() && (piece.text.back() == L' ' || piece.text.back() == L'\t'))
            {
                piece.text.pop_back();
                ++piece.trailingSpaces;
            }
            pieces.push_back(std::move(piece));
        }

        const size_t count = pieces.size();
        lyricBlocks_.resize(count, TextBlock{ nullptr });
        lyricSyllableCenters_.resize(count, 0.0);
        lyricSyllableStates_.assign(count, 0);
        std::vector<double> blockWidths(count, 0.0);
        std::vector<double> blockHeights(count, 0.0);
        std::vector<double> gaps(count, 0.0);

        const double baseFont = 26.0;
        const double minFont = 12.0;
        double fontSize = baseFont;

        auto appendBlock = [&](size_t i, double size) -> TextBlock
        {
            if (pieces[i].text.empty()) return TextBlock{ nullptr };
            TextBlock tb;
            tb.Text(Hstr(pieces[i].text));
            tb.FontFamily(FontFamily{ hstring(L"ms-appx:///Fonts/HarmonyOS_Sans_SC_Bold.ttf#HarmonyOS Sans SC") });
            tb.FontSize(size);
            tb.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
            tb.Foreground(MakeBrush(0x7C, 0x85, 0x95));
            tb.TextWrapping(TextWrapping::NoWrap);
            LyricCanvas().Children().Append(tb);
            return tb;
        };

        auto measureAll = [&]() -> double
        {
            double total = 0.0;
            for (size_t i = 0; i < count; ++i)
            {
                gaps[i] = pieces[i].trailingSpaces * fontSize * 0.32;
                if (lyricBlocks_[i])
                {
                    lyricBlocks_[i].Measure(winrt::Windows::Foundation::Size(1e6f, 1e6f));
                    blockWidths[i] = static_cast<double>(lyricBlocks_[i].DesiredSize().Width);
                    blockHeights[i] = static_cast<double>(lyricBlocks_[i].DesiredSize().Height);
                }
                else
                {
                    blockWidths[i] = 0.0;
                    blockHeights[i] = 0.0;
                }
                total += blockWidths[i] + gaps[i];
            }
            return total;
        };

        for (size_t i = 0; i < count; ++i)
            lyricBlocks_[i] = appendBlock(i, fontSize);

        double totalWidth = measureAll();
        double available = width - 8.0;
        if (available < 60.0) available = 60.0;
        if (totalWidth > available && totalWidth > 0.0)
        {
            fontSize = std::max(minFont, baseFont * available / totalWidth);
            for (size_t i = 0; i < count; ++i)
            {
                if (lyricBlocks_[i]) lyricBlocks_[i].FontSize(fontSize);
            }
            totalWidth = measureAll();
        }

        double maxHeight = 0.0;
        for (size_t i = 0; i < count; ++i)
        {
            if (blockHeights[i] > maxHeight) maxHeight = blockHeights[i];
        }
        if (maxHeight <= 0.0) maxHeight = fontSize * 1.3;

        double canvasHeight = static_cast<double>(LyricCanvas().ActualHeight());
        if (canvasHeight <= 0.0) canvasHeight = 68.0;
        const double arrowFont = 20.0;
        const double arrowHeight = 24.0;
        const double gapAfterLine = 2.0;
        const double totalHeight = maxHeight + gapAfterLine + arrowHeight;
        double lineTop = (canvasHeight - totalHeight) / 2.0 - 4.0;
        if (lineTop < 0.0) lineTop = 0.0;
        lyricArrowTop_ = lineTop + maxHeight + gapAfterLine;

        double offsetX = totalWidth < width ? (width - totalWidth) / 2.0 : 4.0;
        double x = offsetX;
        for (size_t i = 0; i < count; ++i)
        {
            if (lyricBlocks_[i])
            {
                Canvas::SetLeft(lyricBlocks_[i], x);
                Canvas::SetTop(lyricBlocks_[i], lineTop);
            }
            lyricSyllableCenters_[i] = x + blockWidths[i] / 2.0;
            x += blockWidths[i] + gaps[i];
        }

        TextBlock arrow;
        arrow.Text(L"↑");
        arrow.FontFamily(FontFamily{ hstring(L"ms-appx:///Fonts/HarmonyOS_Sans_SC_Bold.ttf#HarmonyOS Sans SC") });
        arrow.FontSize(arrowFont);
        arrow.FontWeight(winrt::Windows::UI::Text::FontWeights::Bold());
        arrow.Foreground(MakeBrush(0x34, 0xD3, 0x99));
        arrow.Visibility(Visibility::Collapsed);
        arrow.Measure(winrt::Windows::Foundation::Size(1e6f, 1e6f));
        LyricCanvas().Children().Append(arrow);
        lyricArrow_ = arrow;
    }

    void MainWindow::UpdateLyricsForTime(double ms)
    {
        if (lyricLines_.empty()) return;

        int found = -1;
        for (int i = 0; i < static_cast<int>(lyricLines_.size()); ++i)
        {
            if (lyricLines_[i].startMs <= ms) found = i;
            else break;
        }
        if (found < 0) found = 0;

        if (found != displayedLyricLine_ ||
            std::fabs(static_cast<double>(LyricCanvas().ActualWidth()) - lyricLayoutWidth_) > 0.5)
        {
            displayedLyricLine_ = found;
            RebuildLyricLineVisual();
        }

        if (displayedLyricLine_ < 0 || displayedLyricLine_ >= static_cast<int>(lyricLines_.size()))
            return;
        const auto& line = lyricLines_[displayedLyricLine_];
        const size_t count = std::min(line.syllables.size(), lyricBlocks_.size());

        int activeIndex = -1;
        for (size_t i = 0; i < count; ++i)
        {
            const auto& syl = line.syllables[i];
            int state = 0;
            if (ms >= syl.endMs)
            {
                state = 1;
            }
            else if (ms >= syl.startMs)
            {
                state = 2;
                activeIndex = static_cast<int>(i);
            }

            if (i < lyricSyllableStates_.size() && lyricSyllableStates_[i] != state)
            {
                lyricSyllableStates_[i] = state;
                if (lyricBlocks_[i])
                {
                    if (state == 1)
                        lyricBlocks_[i].Foreground(MakeBrush(0x34, 0xD3, 0x99));
                    else if (state == 2)
                        lyricBlocks_[i].Foreground(MakeBrush(0x22, 0xD3, 0xEE));
                    else
                        lyricBlocks_[i].Foreground(MakeBrush(0x7C, 0x85, 0x95));
                }
            }
        }

        // 当前字/词渲染进度：文字从左到右按时间比例填充，箭头同步扫过该词
        double activeProgress = 0.0;
        if (activeIndex >= 0 && activeIndex < static_cast<int>(count))
        {
            const auto& activeSyl = line.syllables[activeIndex];
            double span = static_cast<double>(activeSyl.endMs - activeSyl.startMs);
            activeProgress = span > 0.0 ? (ms - activeSyl.startMs) / span : 1.0;
            if (activeProgress < 0.0) activeProgress = 0.0;
            if (activeProgress > 1.0) activeProgress = 1.0;

            auto block = lyricBlocks_[activeIndex];
            if (block)
            {
                if (lyricActiveBlockIndex_ != activeIndex || !lyricActiveBrush_)
                {
                    LinearGradientBrush brush;
                    brush.StartPoint(winrt::Windows::Foundation::Point{ 0.0f, 0.5f });
                    brush.EndPoint(winrt::Windows::Foundation::Point{ 1.0f, 0.5f });
                    winrt::Windows::UI::Color activeColor{ 255, 0x22, 0xD3, 0xEE };
                    winrt::Windows::UI::Color pendingColor{ 255, 0x7C, 0x85, 0x95 };
                    GradientStop s0;
                    s0.Color(activeColor);
                    s0.Offset(0.0f);
                    GradientStop s1;
                    s1.Color(activeColor);
                    s1.Offset(0.0f);
                    GradientStop s2;
                    s2.Color(pendingColor);
                    s2.Offset(0.0f);
                    brush.GradientStops().Append(s0);
                    brush.GradientStops().Append(s1);
                    brush.GradientStops().Append(s2);
                    lyricActiveBrush_ = brush;
                    lyricActiveBlockIndex_ = activeIndex;
                    block.Foreground(brush);
                }
                auto stops = lyricActiveBrush_.GradientStops();
                if (stops.Size() >= 3)
                {
                    float p = static_cast<float>(activeProgress);
                    stops.GetAt(1).Offset(p);
                    stops.GetAt(2).Offset(p);
                }
            }
            else
            {
                lyricActiveBrush_ = nullptr;
                lyricActiveBlockIndex_ = -1;
            }
        }
        else
        {
            lyricActiveBrush_ = nullptr;
            lyricActiveBlockIndex_ = -1;
        }

        if (lyricArrow_)
        {
            if (activeIndex >= 0 && activeIndex < static_cast<int>(lyricSyllableCenters_.size()))
            {
                double arrowX = lyricSyllableCenters_[activeIndex];
                lyricArrow_.Measure(winrt::Windows::Foundation::Size(1e6f, 1e6f));
                double arrowWidth = static_cast<double>(lyricArrow_.DesiredSize().Width);
                Canvas::SetLeft(lyricArrow_, arrowX - arrowWidth / 2.0);
                Canvas::SetTop(lyricArrow_, lyricArrowTop_);
                lyricArrow_.Visibility(Visibility::Visible);
            }
            else
            {
                lyricArrow_.Visibility(Visibility::Collapsed);
            }
        }
    }

    // ---- BPM 检测 ----

    void MainWindow::UpdateBpmUi(double bpm)
    {
        if (bpm > 0.0)
        {
            wchar_t buf[64]{};
            swprintf_s(buf, L"BPM %.1f", bpm);
            BpmText().Text(buf);
        }
        else
        {
            BpmText().Text(L"BPM --");
        }
    }
}
