#pragma once
#include "MainWindow.g.h"
#include "pch.h"
#include "KugouCdpClient.h"
#include "KugouMemoryReader.h"
#include "SmtcMetadataReader.h"
#include "LyricsFetcher.h"
#include "BpmDetector.h"

namespace winrt::KugouTimeline::implementation
{
    struct MainWindow : MainWindowT<MainWindow>
    {
        MainWindow();

    private:
        struct UiMemoryUpdate
        {
            KugouCore::PlaybackSnapshot snap;
            bool resetCover = false;
            bool setCover = false;
            std::vector<uint8_t> cover;
        };

        struct SeekRequest
        {
            double targetMs = 0.0;
            bool useCdp = false;
        };

        // ---- 窗口/后台循环 ----
        HWND GetWindowHandle();
        void OnRootLoaded(winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& e);
        void OnWindowClosed(winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::WindowEventArgs const& e);
        void OnRestartClick(winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& e);
        void OnRenderTick(const winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer& sender,
            winrt::Windows::Foundation::IInspectable const& args);

        void WorkerMain();
        void DoRestartKugou();
        bool TakePendingSeek(SeekRequest& out);
        void PostToUi(std::function<void()> fn);
        void InterruptibleSleep(int ms);

        // ---- 界面状态更新（仅 UI 线程访问） ----
        void ApplySnapshot(const KugouCore::PlaybackSnapshot& snap);
        void ApplyMemoryUpdate(const UiMemoryUpdate& upd);
        void UpdateSongUi(const KugouCore::PlaybackSnapshot& snap);
        void ResetPlaybackUi();
        void SetModeUi(bool memoryMode);
        void SetConnectedUi(bool connected, const std::wstring& text);
        void SetPlayStateText(const std::wstring& text, uint8_t r, uint8_t g, uint8_t b);
        void ClearCoverPlaceholder();
        void SetCoverBytes(std::vector<uint8_t> bytes);
        winrt::fire_and_forget SetCoverBytesAsync(std::vector<uint8_t> bytes);
        void PostSeekFailed(const std::wstring& err);

        // ---- 时间轴交互 ----
        void OnTimelineSizeChanged(winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::SizeChangedEventArgs const& e);
        void OnTimelinePointerMoved(winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
        void OnTimelinePointerExited(winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
        void OnTimelinePointerPressed(winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
        void OnTimelinePointerReleased(winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
        void OnTimelinePointerCaptureLost(winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
        void OnTimelinePointerCanceled(winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
        void OnSeekRequested(double ms);
        void LayoutTimeline();
        double ComputeTimelineMs(double x);
        void ResetTimeline();
        void CancelClickMarker();

        // ---- 歌词 ----
        void LyricWorkerMain();
        void RequestLyrics(const std::wstring& title, const std::wstring& artist, double durationMs,
            const std::wstring& fileName);
        void BeginLyricsLoading();
        void ApplyLyricsResult(const KugouCore::LyricFetchResult& result);
        void ResetLyricsUi();
        void ShowLyricMessage(const std::wstring& message);
        void RebuildLyricLineVisual();
        void UpdateLyricsForTime(double ms);
        void OnLyricCanvasSizeChanged(winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::SizeChangedEventArgs const& e);

        // ---- BPM 检测 ----
        void UpdateBpmUi(double bpm);

        KugouCore::BpmDetector bpm_;
        bool bpmStarted_ = false;
        KugouCore::KugouCdpClient cdp_{ KugouCore::KugouCdpClient::DefaultPort };
        KugouCore::KugouMemoryReader memory_;
        KugouCore::SmtcMetadataReader smtc_;
        winrt::Microsoft::UI::Dispatching::DispatcherQueue uiQueue_{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer renderTimer_{ nullptr };
        std::thread worker_;
        std::thread lyricWorker_;
        std::mutex sleepMutex_;
        std::condition_variable sleepCv_;
        std::mutex lyricMutex_;
        std::condition_variable lyricCv_;
        struct LyricRequest
        {
            std::wstring title;
            std::wstring artist;
            std::wstring fileName;
            double durationMs = 0.0;
        };
        std::optional<LyricRequest> pendingLyric_;
        std::atomic<int> lyricGeneration_{ 0 };
        std::atomic<bool> closing_{ false };
        std::atomic<bool> restartRequested_{ false };
        std::atomic<bool> busy_{ false };
        int64_t restartGraceUntil_ = 0;
        std::mutex seekMutex_;
        std::optional<SeekRequest> pendingSeek_;
        HWND hwnd_ = nullptr;

        // 歌曲与进度状态（仅在 UI 线程访问）
        bool memoryModeUi_ = false;
        bool cdpConnectedUi_ = false;
        bool hasState_ = false;
        bool hasSong_ = false;
        bool isPlaying_ = false;
        std::wstring currentHash_;
        std::wstring currentName_;
        std::wstring lastCoverUrl_;
        double durationMs_ = 0.0;
        double anchorRawMs_ = 0.0;
        int64_t anchorQpc_ = 0;
        int64_t lastRawTicks_ = -1;
        double lastShownMs_ = 0.0;
        bool displayInit_ = false;
        int64_t lastRenderQpc_ = 0;
        double seekTargetMs_ = std::numeric_limits<double>::quiet_NaN();
        int64_t seekExpireQpc_ = 0;

        // 时间轴状态（仅在 UI 线程访问）
        double timelineDurationMs_ = 0.0;
        double timelinePositionMs_ = 0.0;
        std::optional<double> hoverMs_;
        std::optional<double> clickedMs_;
        bool dragging_ = false;

        // 歌词状态（仅在 UI 线程访问）
        std::vector<KugouCore::LyricLine> lyricLines_;
        std::wstring lyricMessage_;
        int displayedLyricLine_ = -1;
        std::vector<winrt::Microsoft::UI::Xaml::Controls::TextBlock> lyricBlocks_;
        std::vector<double> lyricSyllableCenters_;
        std::vector<int> lyricSyllableStates_;
        double lyricLayoutWidth_ = 0.0;
        double lyricArrowTop_ = 0.0;
        winrt::Microsoft::UI::Xaml::Controls::TextBlock lyricArrow_{ nullptr };
        winrt::Microsoft::UI::Xaml::Media::LinearGradientBrush lyricActiveBrush_{ nullptr };
        int lyricActiveBlockIndex_ = -1;
    };
}

namespace winrt::KugouTimeline::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow>
    {
    };
}
