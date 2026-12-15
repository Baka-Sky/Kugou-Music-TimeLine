using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Net;
using System.Net.WebSockets;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;

namespace KugouTimeline
{
    public class PlaybackSnapshot
    {
        public bool Available;
        public string FileName = "";
        public string Hash = "";
        public string CoverUrl = "";
        public string PlayStatus = "";
        public double DurationMs;
        /// <summary>酷狗返回的原始进度，单位 100ns（1ms = 10000）。</summary>
        public long ProgressTicks100Ns;
    }

    /// <summary>
    /// 通过酷狗客户端内置 CEF 调试端口（--remote_debug_port）连接其官方页面，
    /// 调用页面里的 external.SuperCall(864) 读取当前播放状态和原始进度。
    /// </summary>
    public class KugouCdpClient : IDisposable
    {
        public const int DefaultPort = 9225;

        // 读取当前播放信息；progress 为 100ns 单位的原始进度
        private const string StatusScript =
            "(async()=>{const call=(cmd)=>new Promise((resolve,reject)=>{"
            + "const name='__kgtl_'+Math.random().toString(36).slice(2);"
            + "const timer=setTimeout(()=>{try{delete window[name];}catch(e){}reject(new Error('timeout'));},2500);"
            + "window[name]=v=>{clearTimeout(timer);try{delete window[name];}catch(e){}resolve(v);};"
            + "try{external.SuperCall(cmd,JSON.stringify({callback:name}));}"
            + "catch(e){clearTimeout(timer);try{delete window[name];}catch(_){}reject(e);}});"
            + "return await call(864);})()";

        private readonly int _port;
        private readonly JavaScriptSerializer _json = new JavaScriptSerializer { MaxJsonLength = int.MaxValue };
        private readonly SemaphoreSlim _sendLock = new SemaphoreSlim(1, 1);
        private readonly object _pendingLock = new object();
        private readonly Dictionary<int, TaskCompletionSource<string>> _pending =
            new Dictionary<int, TaskCompletionSource<string>>();

        private ClientWebSocket _ws;
        private CancellationTokenSource _receiveCts;
        private int _nextId;

        public bool IsConnected
        {
            get
            {
                var ws = _ws;
                return ws != null && ws.State == WebSocketState.Open;
            }
        }

        public string LastError { get; private set; }
        public string KugouVersion { get; private set; }
        public int Port { get { return _port; } }

        public KugouCdpClient(int port)
        {
            _port = port;
        }

        public async Task<bool> TryConnectAsync()
        {
            Disconnect();
            LastError = null;
            KugouVersion = null;

            string listJson;
            try
            {
                listJson = await Task.Run(() => FetchTargetList(_port)).ConfigureAwait(false);
            }
            catch (Exception)
            {
                LastError = "未检测到酷狗调试端口 (" + _port + ")";
                return false;
            }

            string pickError;
            string wsUrl = PickTarget(listJson, out pickError);
            if (string.IsNullOrEmpty(wsUrl))
            {
                LastError = pickError;
                return false;
            }

            ClientWebSocket ws = null;
            try
            {
                ws = new ClientWebSocket();
                ws.Options.SetRequestHeader("Origin", "http://127.0.0.1:" + _port);
                using (var cts = new CancellationTokenSource(3000))
                {
                    await ws.ConnectAsync(new Uri(wsUrl), cts.Token).ConfigureAwait(false);
                }

                _ws = ws;
                _receiveCts = new CancellationTokenSource();
                var token = _receiveCts.Token;
                var receiveTask = Task.Run(() => ReceiveLoopAsync(ws, token));

                string version = await EvaluateInternalAsync(
                    "typeof external !== 'undefined' && typeof external.SuperCall === 'function' ? String(external.GetVersion()) : ''",
                    2500).ConfigureAwait(false);
                if (string.IsNullOrEmpty(version))
                {
                    LastError = "已连接酷狗页面，但未找到原生桥接";
                    Disconnect();
                    return false;
                }
                KugouVersion = version;
                return true;
            }
            catch (Exception ex)
            {
                LastError = "连接酷狗调试通道失败: " + ex.Message;
                try { if (ws != null) ws.Dispose(); } catch { }
                if (_ws == ws) _ws = null;
                return false;
            }
        }

        /// <summary>
        /// 通过 SuperCall(841) 的 seek 动作跳转酷狗播放进度。
        /// position 为毫秒整数；该命令没有回调确认，调用后由后续 864 轮询验证。
        /// </summary>
        public async Task SeekAsync(double positionMs)
        {
            if (double.IsNaN(positionMs) || positionMs < 0) positionMs = 0;
            long ms = (long)Math.Round(positionMs);
            string expression = "(()=>{external.SuperCall(841,JSON.stringify({status:\"seek\",position:"
                + ms.ToString(CultureInfo.InvariantCulture) + "}));return true;})()";
            await EvaluateInternalAsync(expression, 1500).ConfigureAwait(false);
        }

        public async Task<PlaybackSnapshot> GetPlaybackAsync()
        {
            string raw = await EvaluateInternalAsync(StatusScript, 3000).ConfigureAwait(false);
            if (string.IsNullOrEmpty(raw))
                throw new InvalidOperationException("酷狗返回空数据");

            var data = _json.DeserializeObject(raw) as Dictionary<string, object>;
            if (data == null)
                throw new InvalidOperationException("酷狗返回数据解析失败");

            var snap = new PlaybackSnapshot();
            snap.FileName = GetString(data, "filename");
            snap.Hash = GetString(data, "hash");
            snap.CoverUrl = GetString(data, "cover");
            snap.PlayStatus = GetString(data, "play_status");
            snap.Available = GetString(data, "status") == "1" && !string.IsNullOrEmpty(snap.FileName);

            double duration;
            if (!double.TryParse(GetString(data, "duration"), NumberStyles.Float, CultureInfo.InvariantCulture, out duration))
                duration = 0;
            snap.DurationMs = duration;

            long ticks;
            if (!long.TryParse(GetString(data, "progress"), NumberStyles.Integer, CultureInfo.InvariantCulture, out ticks))
                ticks = 0;
            snap.ProgressTicks100Ns = ticks;
            return snap;
        }

        public void Disconnect()
        {
            var ws = _ws;
            _ws = null;
            var cts = _receiveCts;
            _receiveCts = null;
            if (cts != null)
            {
                try { cts.Cancel(); } catch { }
                try { cts.Dispose(); } catch { }
            }
            if (ws != null)
            {
                try
                {
                    if (ws.State == WebSocketState.Open)
                        ws.CloseOutputAsync(WebSocketCloseStatus.NormalClosure, "bye", CancellationToken.None).Wait(300);
                }
                catch { }
                try { ws.Dispose(); } catch { }
            }
            FailPending();
        }

        public void Dispose()
        {
            Disconnect();
        }

        private async Task<string> EvaluateInternalAsync(string expression, int timeoutMs)
        {
            var ws = _ws;
            if (ws == null || ws.State != WebSocketState.Open)
                throw new InvalidOperationException("未连接");

            int id = Interlocked.Increment(ref _nextId);
            var tcs = new TaskCompletionSource<string>(TaskCreationOptions.RunContinuationsAsynchronously);
            lock (_pendingLock) _pending[id] = tcs;

            try
            {
                string request = "{\"id\":" + id
                    + ",\"method\":\"Runtime.evaluate\",\"params\":{\"expression\":" + _json.Serialize(expression)
                    + ",\"returnByValue\":true,\"awaitPromise\":true}}";
                byte[] payload = Encoding.UTF8.GetBytes(request);

                await _sendLock.WaitAsync().ConfigureAwait(false);
                try
                {
                    await ws.SendAsync(new ArraySegment<byte>(payload), WebSocketMessageType.Text, true, CancellationToken.None)
                        .ConfigureAwait(false);
                }
                finally
                {
                    _sendLock.Release();
                }

                var finished = await Task.WhenAny(tcs.Task, Task.Delay(timeoutMs)).ConfigureAwait(false);
                if (finished != tcs.Task)
                    throw new TimeoutException("酷狗桥接响应超时");
                return await tcs.Task.ConfigureAwait(false);
            }
            finally
            {
                lock (_pendingLock) _pending.Remove(id);
            }
        }

        private async Task ReceiveLoopAsync(ClientWebSocket ws, CancellationToken token)
        {
            var buffer = new byte[64 * 1024];
            try
            {
                while (ws.State == WebSocketState.Open && !token.IsCancellationRequested)
                {
                    using (var ms = new MemoryStream())
                    {
                        WebSocketReceiveResult result;
                        do
                        {
                            result = await ws.ReceiveAsync(new ArraySegment<byte>(buffer), token).ConfigureAwait(false);
                            if (result.MessageType == WebSocketMessageType.Close)
                            {
                                try { await ws.CloseOutputAsync(WebSocketCloseStatus.NormalClosure, "", CancellationToken.None).ConfigureAwait(false); }
                                catch { }
                                return;
                            }
                            ms.Write(buffer, 0, result.Count);
                        }
                        while (!result.EndOfMessage);

                        string text = Encoding.UTF8.GetString(ms.ToArray());
                        DispatchMessage(text);
                    }
                }
            }
            catch
            {
            }
            finally
            {
                FailPending();
            }
        }

        private void DispatchMessage(string text)
        {
            try
            {
                var root = _json.DeserializeObject(text) as Dictionary<string, object>;
                if (root == null) return;
                object idValue;
                if (!root.TryGetValue("id", out idValue) || idValue == null) return;
                int id = Convert.ToInt32(idValue, CultureInfo.InvariantCulture);

                TaskCompletionSource<string> tcs;
                lock (_pendingLock)
                {
                    if (!_pending.TryGetValue(id, out tcs)) return;
                }

                if (root.ContainsKey("error"))
                {
                    tcs.TrySetException(new Exception("CDP 错误: " + _json.Serialize(root["error"])));
                    return;
                }

                var result = root.ContainsKey("result") ? root["result"] as Dictionary<string, object> : null;
                if (result == null)
                {
                    tcs.TrySetResult("");
                    return;
                }
                if (result.ContainsKey("exceptionDetails"))
                {
                    tcs.TrySetException(new Exception("酷狗页面脚本执行失败"));
                    return;
                }

                string value = "";
                var inner = result.ContainsKey("result") ? result["result"] as Dictionary<string, object> : null;
                if (inner != null && inner.ContainsKey("value"))
                {
                    var v = inner["value"];
                    if (v != null) value = v as string ?? _json.Serialize(v);
                }
                tcs.TrySetResult(value);
            }
            catch
            {
            }
        }

        private void FailPending()
        {
            List<TaskCompletionSource<string>> list;
            lock (_pendingLock)
            {
                list = new List<TaskCompletionSource<string>>(_pending.Values);
                _pending.Clear();
            }
            foreach (var tcs in list)
                tcs.TrySetException(new InvalidOperationException("与酷狗的连接已断开"));
        }

        private static string FetchTargetList(int port)
        {
            var request = (HttpWebRequest)WebRequest.Create("http://127.0.0.1:" + port + "/json/list");
            request.Proxy = null;
            request.Method = "GET";
            request.Timeout = 1000;
            request.ReadWriteTimeout = 1000;
            using (var response = (HttpWebResponse)request.GetResponse())
            using (var reader = new StreamReader(response.GetResponseStream(), Encoding.UTF8))
                return reader.ReadToEnd();
        }

        private string PickTarget(string json, out string error)
        {
            error = null;
            try
            {
                var array = _json.DeserializeObject(json) as object[];
                if (array == null)
                {
                    error = "酷狗调试端口返回格式异常";
                    return null;
                }

                string fallback = null;
                foreach (var item in array)
                {
                    var d = item as Dictionary<string, object>;
                    if (d == null) continue;
                    if (GetString(d, "type") != "page") continue;

                    string url = GetString(d, "url");
                    string ws = GetString(d, "webSocketDebuggerUrl");
                    if (string.IsNullOrEmpty(ws)) continue;

                    Uri uri;
                    if (!Uri.TryCreate(url, UriKind.Absolute, out uri)) continue;
                    if (!string.Equals(uri.Host, "pc.service.kugou.com", StringComparison.OrdinalIgnoreCase)) continue;

                    if (uri.AbsolutePath.StartsWith("/yueku/", StringComparison.OrdinalIgnoreCase)
                        || uri.AbsolutePath.StartsWith("/search/2024/", StringComparison.OrdinalIgnoreCase))
                        return ws;

                    if (fallback == null) fallback = ws;
                }

                if (fallback != null) return fallback;
                error = "没有找到酷狗官方页面，请在酷狗中打开「推荐」页";
                return null;
            }
            catch (Exception)
            {
                error = "解析酷狗调试页面列表失败";
                return null;
            }
        }

        private static string GetString(Dictionary<string, object> dict, string key)
        {
            object value;
            if (!dict.TryGetValue(key, out value) || value == null) return "";
            return Convert.ToString(value, CultureInfo.InvariantCulture) ?? "";
        }
    }
}
