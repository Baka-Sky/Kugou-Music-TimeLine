#pragma once
#include "pch.h"

namespace KugouCore
{
    struct PlaybackSnapshot
    {
        bool available = false;
        std::wstring fileName;
        std::wstring hash;
        std::wstring coverUrl;
        std::wstring playStatus;
        double durationMs = 0.0;
        int64_t progressTicks100Ns = 0;
    };

    /// <summary>
    /// 通过酷狗客户端内置 CEF 调试端口（--remote_debug_port）连接其官方页面，
    /// 调用页面里的 external.SuperCall(864) 读取当前播放状态和原始进度。
    /// </summary>
    class KugouCdpClient
    {
    public:
        static constexpr int DefaultPort = 9225;

        explicit KugouCdpClient(int port = DefaultPort);
        ~KugouCdpClient();
        KugouCdpClient(const KugouCdpClient&) = delete;
        KugouCdpClient& operator=(const KugouCdpClient&) = delete;

        bool IsConnected();
        bool TryConnect();
        PlaybackSnapshot GetPlayback();
        void Seek(double positionMs);
        void Disconnect();

        std::wstring LastError();
        std::wstring KugouVersion();
        int Port() const { return port_; }

    private:
        struct Response
        {
            bool done = false;
            bool error = false;
            std::wstring value;
        };

        std::wstring EvaluateInternal(const std::wstring& expression, int timeoutMs);
        void OnMessageReceived(const winrt::Windows::Networking::Sockets::MessageWebSocket& sender,
            const winrt::Windows::Networking::Sockets::MessageWebSocketMessageReceivedEventArgs& args);
        void OnClosed(const winrt::Windows::Networking::Sockets::IWebSocket& sender,
            const winrt::Windows::Networking::Sockets::WebSocketClosedEventArgs& args);
        void OnMessage(const std::wstring& text);
        void FailPending();
        std::string FetchTargetList();
        std::wstring PickTarget(const std::wstring& json, std::wstring& error);

        int port_;
        std::mutex stateMutex_;
        winrt::Windows::Networking::Sockets::MessageWebSocket ws_{ nullptr };
        winrt::event_token messageToken_{};
        winrt::event_token closedToken_{};
        bool connected_ = false;
        std::wstring lastError_;
        std::wstring kugouVersion_;

        std::mutex sendMutex_;
        std::mutex pendingMutex_;
        std::condition_variable pendingCv_;
        std::map<int, std::shared_ptr<Response>> pending_;
        int nextId_ = 0;
    };
}
