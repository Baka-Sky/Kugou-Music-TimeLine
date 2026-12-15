using System;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Windows.Media.Control;
using Windows.Storage.Streams;

namespace KugouTimeline
{
    public class SmtcMediaInfo
    {
        public bool Available;
        public bool Changed;
        public string Title = "";
        public string Artist = "";
        public byte[] Thumbnail;
        public bool? IsPlaying;
    }

    /// <summary>
    /// 通过 Windows 媒体控制 API（SMTC / Windows.Media.Control）读取当前媒体元数据与封面。
    /// 酷狗虽然不上报时间轴，但会上报标题/歌手/封面/播放状态。
    /// </summary>
    public class SmtcMetadataReader
    {
        private GlobalSystemMediaTransportControlsSessionManager _manager;
        private string _cachedKey = "";
        private byte[] _cachedThumbnail;

        public async Task<SmtcMediaInfo> GetAsync()
        {
            var info = new SmtcMediaInfo();
            try
            {
                if (_manager == null)
                    _manager = await GlobalSystemMediaTransportControlsSessionManager.RequestAsync();
                if (_manager == null) return info;

                var sessions = _manager.GetSessions();
                var session = sessions.FirstOrDefault(s =>
                    s.SourceAppUserModelId != null &&
                    s.SourceAppUserModelId.IndexOf("kugou", StringComparison.OrdinalIgnoreCase) >= 0);
                if (session == null) return info;

                try
                {
                    var playback = session.GetPlaybackInfo();
                    if (playback != null)
                    {
                        if (playback.PlaybackStatus == GlobalSystemMediaTransportControlsSessionPlaybackStatus.Playing)
                            info.IsPlaying = true;
                        else if (playback.PlaybackStatus == GlobalSystemMediaTransportControlsSessionPlaybackStatus.Paused)
                            info.IsPlaying = false;
                    }
                }
                catch
                {
                }

                var props = await session.TryGetMediaPropertiesAsync();
                if (props == null) return info;

                info.Title = props.Title ?? "";
                info.Artist = props.Artist ?? "";
                info.Available = !string.IsNullOrEmpty(info.Title);
                string key = info.Title + "|" + info.Artist;

                if (key != _cachedKey)
                {
                    _cachedKey = key;
                    _cachedThumbnail = null;
                    if (props.Thumbnail != null)
                    {
                        try
                        {
                            using (IRandomAccessStreamWithContentType stream = await props.Thumbnail.OpenReadAsync())
                            using (Stream s = stream.AsStreamForRead())
                            using (var ms = new MemoryStream())
                            {
                                await s.CopyToAsync(ms);
                                if (ms.Length > 0) _cachedThumbnail = ms.ToArray();
                            }
                        }
                        catch
                        {
                            _cachedThumbnail = null;
                        }
                    }
                    info.Changed = true;
                }
                info.Thumbnail = _cachedThumbnail;
            }
            catch
            {
                info.Available = false;
            }
            return info;
        }

        public void ResetCache()
        {
            _cachedKey = "";
            _cachedThumbnail = null;
        }
    }
}
