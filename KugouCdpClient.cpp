#include "pch.h"
#include "KugouCdpClient.h"
#include "Util.h"
#include <chrono>

using namespace winrt;
using namespace winrt::Windows::Data::Json;
using namespace winrt::Windows::Networking::Sockets;
using namespace winrt::Windows::Storage::Streams;

namespace
{
    const wchar_t* kStatusScript =
        LR"((async()=>{const call=(cmd)=>new Promise((resolve,reject)=>{const name='__kgtl_'+Math.random().toString(36).slice(2);const timer=setTimeout(()=>{try{delete window[name];}catch(e){}reject(new Error('timeout'));},2500);window[name]=v=>{clearTimeout(timer);try{delete window[name];}catch(e){}resolve(v);};try{external.SuperCall(cmd,JSON.stringify({callback:name}));}catch(e){clearTimeout(timer);try{delete window[name];}catch(_){}reject(e);}});return await call(864);})())";

    const wchar_t* kVersionScript =
        LR"(typeof external !== 'undefined' && typeof external.SuperCall === 'function' ? String(external.GetVersion()) : '')";

    std::wstring GetJsonStringLike(JsonObject const& obj, wchar_t const* key)
    {
        if (!obj.HasKey(key)) return L"";
        auto v = obj.GetNamedValue(key);
        switch (v.ValueType())
        {
        case JsonValueType::String:
            return v.GetString().c_str();
        case JsonValueType::Number:
        {
            double d = v.GetNumber();
            wchar_t buf[64]{};
            if (std::floor(d) == d && std::fabs(d) < 9e15)
                swprintf_s(buf, L"%.0f", d);
            else
                swprintf_s(buf, L"%.15g", d);
            return buf;
        }
        case JsonValueType::Boolean:
            return v.GetBoolean() ? L"true" : L"false";
        default:
            return L"";
        }
    }

    std::wstring GetJsonString(JsonObject const& obj, wchar_t const* key)
    {
        if (!obj.HasKey(key)) return L"";
        auto v = obj.GetNamedValue(key);
        if (v.ValueType() == JsonValueType::String) return v.GetString().c_str();
        return L"";
    }
}

namespace KugouCore
{
    KugouCdpClient::KugouCdpClient(int port) : port_(port)
    {
    }

    KugouCdpClient::~KugouCdpClient()
    {
        Disconnect();
    }

    bool KugouCdpClient::IsConnected()
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        return connected_ && ws_ != nullptr;
    }

    std::wstring KugouCdpClient::LastError()
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        return lastError_;
    }

    std::wstring KugouCdpClient::KugouVersion()
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        return kugouVersion_;
    }

    std::string KugouCdpClient::FetchTargetList()
    {
        HINTERNET session = WinHttpOpen(L"KugouTimeline/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session) throw std::runtime_error("winhttp open failed");
        WinHttpSetTimeouts(session, 1000, 1000, 1000, 1000);

        std::string out;
        HINTERNET connect = WinHttpConnect(session, L"127.0.0.1", static_cast<INTERNET_PORT>(port_), 0);
        HINTERNET request = nullptr;
        if (connect)
        {
            request = WinHttpOpenRequest(connect, L"GET", L"/json/list", nullptr, WINHTTP_NO_REFERER,
                WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
        }
        bool ok = false;
        if (request &&
            WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(request, nullptr))
        {
            ok = true;
            for (;;)
            {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request, &available) || available == 0) break;
                std::string chunk(available, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(request, chunk.data(), available, &read)) break;
                chunk.resize(read);
                out += chunk;
            }
        }
        if (request) WinHttpCloseHandle(request);
        if (connect) WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        if (!ok) throw std::runtime_error("fetch target list failed");
        return out;
    }

    std::wstring KugouCdpClient::PickTarget(const std::wstring& json, std::wstring& error)
    {
        error.clear();
        try
        {
            auto array = JsonArray::Parse(hstring(json));
            std::wstring fallback;
            for (auto const& item : array)
            {
                if (item.ValueType() != JsonValueType::Object) continue;
                auto obj = item.GetObject();
                if (GetJsonString(obj, L"type") != L"page") continue;
                std::wstring url = GetJsonString(obj, L"url");
                std::wstring ws = GetJsonString(obj, L"webSocketDebuggerUrl");
                if (ws.empty()) continue;
                try
                {
                    winrt::Windows::Foundation::Uri uri{ hstring(url) };
                    if (_wcsicmp(uri.Host().c_str(), L"pc.service.kugou.com") != 0) continue;
                    std::wstring path = uri.Path().c_str();
                    if (path.rfind(L"/yueku/", 0) == 0 || path.rfind(L"/search/2024/", 0) == 0)
                        return ws;
                    if (fallback.empty()) fallback = ws;
                }
                catch (...)
                {
                    continue;
                }
            }
            if (!fallback.empty()) return fallback;
            error = L"没有找到酷狗官方页面，请在酷狗中打开「推荐」页";
            return L"";
        }
        catch (...)
        {
            error = L"解析酷狗调试页面列表失败";
            return L"";
        }
    }

    bool KugouCdpClient::TryConnect()
    {
        Disconnect();
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            lastError_.clear();
            kugouVersion_.clear();
        }

        std::string listJson;
        try
        {
            listJson = FetchTargetList();
        }
        catch (...)
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            lastError_ = L"未检测到酷狗调试端口 (" + std::to_wstring(port_) + L")";
            return false;
        }

        std::wstring pickError;
        std::wstring wsUrl = PickTarget(Utf8ToWide(listJson), pickError);
        if (wsUrl.empty())
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            lastError_ = pickError;
            return false;
        }

        try
        {
            MessageWebSocket ws;
            ws.Control().MessageType(SocketMessageType::Utf8);
            ws.Control().MaxMessageSize(8 * 1024 * 1024);
            try
            {
                ws.SetRequestHeader(L"Origin", L"http://127.0.0.1:" + std::to_wstring(port_));
            }
            catch (...)
            {
            }
            auto mt = ws.MessageReceived({ this, &KugouCdpClient::OnMessageReceived });
            auto ct = ws.Closed({ this, &KugouCdpClient::OnClosed });
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                ws_ = ws;
                messageToken_ = mt;
                closedToken_ = ct;
            }
            ws.ConnectAsync(winrt::Windows::Foundation::Uri{ hstring(wsUrl) }).get();
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                connected_ = true;
            }

            std::wstring version = EvaluateInternal(kVersionScript, 2500);
            if (version.empty())
            {
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    lastError_ = L"已连接酷狗页面，但未找到原生桥接";
                }
                Disconnect();
                return false;
            }
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                kugouVersion_ = version;
            }
            return true;
        }
        catch (winrt::hresult_error const& ex)
        {
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                lastError_ = L"连接酷狗调试通道失败: " + std::wstring(ex.message().c_str());
            }
            Disconnect();
            return false;
        }
        catch (std::exception const& ex)
        {
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                lastError_ = L"连接酷狗调试通道失败: " + Utf8ToWide(ex.what());
            }
            Disconnect();
            return false;
        }
    }

    void KugouCdpClient::Disconnect()
    {
        MessageWebSocket ws{ nullptr };
        winrt::event_token mt{};
        winrt::event_token ct{};
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            connected_ = false;
            ws = ws_;
            mt = messageToken_;
            ct = closedToken_;
            ws_ = nullptr;
            messageToken_ = {};
            closedToken_ = {};
        }
        if (ws)
        {
            try { ws.MessageReceived(mt); } catch (...) {}
            try { ws.Closed(ct); } catch (...) {}
            try { ws.Close(); } catch (...) {}
        }
        FailPending();
    }

    PlaybackSnapshot KugouCdpClient::GetPlayback()
    {
        std::wstring raw = EvaluateInternal(kStatusScript, 3000);
        if (raw.empty()) throw std::runtime_error("酷狗返回空数据");

        auto data = JsonObject::Parse(hstring(raw));
        PlaybackSnapshot snap;
        snap.fileName = GetJsonStringLike(data, L"filename");
        snap.hash = GetJsonStringLike(data, L"hash");
        snap.coverUrl = GetJsonStringLike(data, L"cover");
        snap.playStatus = GetJsonStringLike(data, L"play_status");
        snap.available = GetJsonStringLike(data, L"status") == L"1" && !snap.fileName.empty();

        double duration = 0;
        try { duration = std::stod(GetJsonStringLike(data, L"duration")); } catch (...) { duration = 0; }
        snap.durationMs = duration;

        int64_t ticks = 0;
        try { ticks = std::stoll(GetJsonStringLike(data, L"progress")); } catch (...) { ticks = 0; }
        snap.progressTicks100Ns = ticks;
        return snap;
    }

    void KugouCdpClient::Seek(double positionMs)
    {
        if (std::isnan(positionMs) || positionMs < 0) positionMs = 0;
        long long ms = static_cast<long long>(std::llround(positionMs));
        std::wstring expression = L"(()=>{external.SuperCall(841,JSON.stringify({status:\"seek\",position:"
            + std::to_wstring(ms) + L"}));return true;})()";
        EvaluateInternal(expression, 1500);
    }

    std::wstring KugouCdpClient::EvaluateInternal(const std::wstring& expression, int timeoutMs)
    {
        if (!IsConnected()) throw std::runtime_error("未连接");

        int id = ++nextId_;
        auto response = std::make_shared<Response>();
        {
            std::lock_guard<std::mutex> lock(pendingMutex_);
            pending_[id] = response;
        }

        std::wstring request = L"{\"id\":" + std::to_wstring(id) +
            L",\"method\":\"Runtime.evaluate\",\"params\":{\"expression\":\"" + JsonEscape(expression) +
            L"\",\"returnByValue\":true,\"awaitPromise\":true}}";

        try
        {
            MessageWebSocket ws{ nullptr };
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                if (!connected_ || !ws_) throw std::runtime_error("未连接");
                ws = ws_;
            }
            std::lock_guard<std::mutex> lock(sendMutex_);
            DataWriter writer(ws.OutputStream());
            writer.UnicodeEncoding(UnicodeEncoding::Utf8);
            writer.WriteString(hstring(request));
            writer.StoreAsync().get();
            writer.DetachStream();
        }
        catch (...)
        {
            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                pending_.erase(id);
            }
            throw;
        }

        std::unique_lock<std::mutex> lock(pendingMutex_);
        bool finished = pendingCv_.wait_for(lock, std::chrono::milliseconds(timeoutMs),
            [&response]() { return response->done; });
        pending_.erase(id);
        lock.unlock();
        if (!finished) throw std::runtime_error("酷狗桥接响应超时");
        if (response->error) throw std::runtime_error(WideToUtf8(response->value));
        return response->value;
    }

    void KugouCdpClient::OnMessageReceived(const MessageWebSocket&, const MessageWebSocketMessageReceivedEventArgs& args)
    {
        try
        {
            auto reader = args.GetDataReader();
            reader.UnicodeEncoding(UnicodeEncoding::Utf8);
            uint32_t len = reader.UnconsumedBufferLength();
            if (len == 0) return;
            hstring text = reader.ReadString(len);
            OnMessage(std::wstring(text.c_str()));
        }
        catch (...)
        {
        }
    }

    void KugouCdpClient::OnClosed(const IWebSocket&, const WebSocketClosedEventArgs&)
    {
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            connected_ = false;
        }
        FailPending();
    }

    void KugouCdpClient::OnMessage(const std::wstring& text)
    {
        try
        {
            auto root = JsonObject::Parse(hstring(text));
            if (!root.HasKey(L"id")) return;
            int id = static_cast<int>(root.GetNamedValue(L"id").GetNumber());

            bool hasError = false;
            std::wstring value;
            if (root.HasKey(L"error"))
            {
                hasError = true;
                value = L"CDP 错误: " + std::wstring(root.GetNamedValue(L"error").Stringify().c_str());
            }
            else if (root.HasKey(L"result"))
            {
                auto result = root.GetNamedObject(L"result");
                if (result.HasKey(L"exceptionDetails"))
                {
                    hasError = true;
                    value = L"酷狗页面脚本执行失败";
                }
                else if (result.HasKey(L"result"))
                {
                    auto inner = result.GetNamedObject(L"result");
                    if (inner.HasKey(L"value"))
                    {
                        auto v = inner.GetNamedValue(L"value");
                        if (v.ValueType() == JsonValueType::String)
                            value = v.GetString().c_str();
                        else if (v.ValueType() != JsonValueType::Null)
                            value = v.Stringify().c_str();
                    }
                }
            }

            {
                std::lock_guard<std::mutex> lock(pendingMutex_);
                auto it = pending_.find(id);
                if (it == pending_.end()) return;
                it->second->error = hasError;
                it->second->value = value;
                it->second->done = true;
            }
            pendingCv_.notify_all();
        }
        catch (...)
        {
        }
    }

    void KugouCdpClient::FailPending()
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        for (auto& kv : pending_)
        {
            if (!kv.second->done)
            {
                kv.second->error = true;
                kv.second->value = L"与酷狗的连接已断开";
                kv.second->done = true;
            }
        }
        pendingCv_.notify_all();
    }
}
