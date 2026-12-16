using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Text;

namespace KugouTimeline
{
    public class LyricSyllable
    {
        public string Text;
        public int StartMs;
        public int EndMs;
    }

    public class LyricLine
    {
        public int StartMs;
        public int EndMs;
        public string Text = "";
        public string Translation = "";
        public List<LyricSyllable> Syllables = new List<LyricSyllable>();
    }

    public class LyricFetchResult
    {
        public bool Ok;
        public string Error = "";
        public string MatchedTitle = "";
        public string MatchedArtist = "";
        public string MatchedHash = "";
        public string QualityText = "";
        public List<LyricLine> Lines = new List<LyricLine>();
    }

    /// <summary>
    /// 移植自 Lyricify Lyrics Helper 的酷狗歌词获取流程：
    /// 歌曲搜索（mobilecdn）→ 歌词候选检索（lyrics.kugou.com/search）→
    /// KRC 下载 → Base64/异或/zlib 解压 → KRC 逐字（syllable）解析与翻译提取。
    /// 同步阻塞，请在后台线程调用。
    /// </summary>
    public static class LyricsFetcher
    {
        private sealed class SongCandidate
        {
            public string Hash = "";
            public string Name = "";
            public string Singer = "";
            public string FileName = "";
            public int DurationSec;
            public int Bitrate;
            public bool Has320;
            public bool HasSq;
        }

        private sealed class LyricCandidate
        {
            public string Id = "";
            public string AccessKey = "";
            public string Song = "";
            public string Singer = "";
            public int Score;
            public int KrcType;
        }

        private static readonly byte[] KrcKey =
        {
            0x40, 0x47, 0x61, 0x77, 0x5E, 0x32, 0x74, 0x47,
            0x51, 0x36, 0x31, 0x2D, 0xCE, 0xD2, 0x6E, 0x69
        };

        public static LyricFetchResult Fetch(string title, string artist, double durationMs)
        {
            var result = new LyricFetchResult();
            string queryTitle = (title ?? "").Trim();
            string queryArtist = (artist ?? "").Trim();
            if (queryTitle.Length == 0)
            {
                result.Error = "没有歌曲信息";
                return result;
            }

            var keywords = new List<string>();
            if (queryArtist.Length > 0) keywords.Add(queryArtist + " " + queryTitle);
            keywords.Add(queryTitle);
            int bracket = queryTitle.IndexOf('(');
            if (bracket > 1)
            {
                string shortTitle = queryTitle.Substring(0, bracket).Trim();
                if (shortTitle.Length > 0)
                {
                    if (queryArtist.Length > 0) keywords.Add(queryArtist + " " + shortTitle);
                    keywords.Add(shortTitle);
                }
            }

            string lastError = "未找到歌词";
            foreach (string keyword in keywords)
            {
                List<SongCandidate> songs;
                try
                {
                    songs = SearchSongs(keyword);
                }
                catch (Exception)
                {
                    lastError = "歌词服务连接失败";
                    continue;
                }
                if (songs.Count == 0) continue;

                var scored = new List<KeyValuePair<int, int>>();
                for (int i = 0; i < songs.Count; i++)
                    scored.Add(new KeyValuePair<int, int>(MatchScore(queryTitle, queryArtist, durationMs, songs[i]), i));
                scored = scored.OrderByDescending(p => p.Key).ThenBy(p => p.Value).ToList();

                int triedSongs = 0;
                foreach (var entry in scored)
                {
                    if (triedSongs >= 3) break;
                    if (entry.Key < 35) break;
                    triedSongs++;
                    SongCandidate song = songs[entry.Value];

                    List<LyricCandidate> candidates;
                    try
                    {
                        candidates = SearchLyrics(keyword, song);
                    }
                    catch (Exception)
                    {
                        lastError = "歌词检索失败";
                        continue;
                    }
                    if (candidates.Count == 0) continue;

                    candidates = candidates.OrderByDescending(c => c.Score).ThenBy(c => c.KrcType).ToList();

                    int triedCandidates = 0;
                    foreach (LyricCandidate candidate in candidates)
                    {
                        if (triedCandidates >= 2) break;
                        triedCandidates++;
                        try
                        {
                            List<LyricLine> lines;
                            string error;
                            if (DownloadAndParseKrc(candidate, out lines, out error) && lines.Count > 0)
                            {
                                List<LyricLine> filtered = FilterInfoLines(lines, queryTitle, queryArtist);
                                result.Ok = true;
                                result.Lines = filtered.Count > 0 ? filtered : lines;
                                result.MatchedTitle = song.Name;
                                result.MatchedArtist = song.Singer;
                                result.MatchedHash = song.Hash;
                                result.QualityText = BuildQualityText(song);
                                return result;
                            }
                            lastError = error;
                        }
                        catch (Exception)
                        {
                            lastError = "歌词下载失败";
                        }
                    }
                }
            }

            result.Error = lastError;
            return result;
        }

        private static string HttpGet(string url)
        {
            try
            {
                ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
            }
            catch (Exception)
            {
            }

            var request = (HttpWebRequest)WebRequest.Create(url);
            request.Method = "GET";
            request.UserAgent = "Mozilla/5.0 (Windows NT 10.0; WOW64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/63.0.3239.132 Safari/537.36";
            request.Accept = "*/*";
            request.Headers["Accept-Language"] = "zh-CN,zh;q=0.9,en;q=0.8";
            request.Timeout = 8000;
            request.ReadWriteTimeout = 8000;
            using (var response = (HttpWebResponse)request.GetResponse())
            using (Stream stream = response.GetResponseStream())
            using (var ms = new MemoryStream())
            {
                if (stream != null) stream.CopyTo(ms);
                return Encoding.UTF8.GetString(ms.ToArray());
            }
        }

        private static Dictionary<string, object> ParseJson(string text)
        {
            return JsonHelper.Parse(text) as Dictionary<string, object>;
        }

        private static Dictionary<string, object> AsDict(object value)
        {
            return value as Dictionary<string, object>;
        }

        private static object[] AsArray(object value)
        {
            return value as object[];
        }

        private static string JsonString(Dictionary<string, object> obj, string key)
        {
            object value;
            if (obj == null || !obj.TryGetValue(key, out value) || value == null) return "";
            if (value is string) return (string)value;
            if (value is bool) return (bool)value ? "true" : "false";
            if (value is int || value is long || value is decimal || value is double)
                return Convert.ToString(value, CultureInfo.InvariantCulture);
            return "";
        }

        private static int JsonInt(Dictionary<string, object> obj, string key, int defaultValue = 0)
        {
            object value;
            if (obj == null || !obj.TryGetValue(key, out value) || value == null) return defaultValue;
            try
            {
                if (value is string)
                {
                    int parsed;
                    if (int.TryParse((string)value, out parsed)) return parsed;
                    return defaultValue;
                }
                return Convert.ToInt32(value, CultureInfo.InvariantCulture);
            }
            catch (Exception)
            {
                return defaultValue;
            }
        }

        private static List<SongCandidate> SearchSongs(string keyword)
        {
            string url = "http://mobilecdn.kugou.com/api/v3/search/song?format=json&keyword=" +
                Uri.EscapeDataString(keyword) + "&page=1&pagesize=20&showtype=1";
            string body = HttpGet(url);
            var root = ParseJson(body);
            var songs = new List<SongCandidate>();
            if (root == null) return songs;
            object dataObj;
            if (!root.TryGetValue("data", out dataObj)) return songs;
            var data = AsDict(dataObj);
            if (data == null) return songs;
            object infoObj;
            if (!data.TryGetValue("info", out infoObj)) return songs;
            object[] info = AsArray(infoObj);
            if (info == null) return songs;
            foreach (object entry in info)
            {
                var item = AsDict(entry);
                if (item == null) continue;
                var song = new SongCandidate
                {
                    Hash = JsonString(item, "hash"),
                    Name = JsonString(item, "songname"),
                    Singer = JsonString(item, "singername"),
                    FileName = JsonString(item, "filename"),
                    DurationSec = JsonInt(item, "duration"),
                    Bitrate = JsonInt(item, "bitrate"),
                    Has320 = JsonString(item, "320hash").Length > 0,
                    HasSq = JsonString(item, "sqhash").Length > 0
                };
                if (song.Hash.Length == 0) continue;
                songs.Add(song);
            }
            return songs;
        }

        private static List<LyricCandidate> SearchLyrics(string keyword, SongCandidate song)
        {
            string url = "https://lyrics.kugou.com/search?ver=1&man=yes&client=pc&keyword=" +
                Uri.EscapeDataString(keyword) + "&duration=" + song.DurationSec.ToString(CultureInfo.InvariantCulture) +
                "&hash=" + Uri.EscapeDataString(song.Hash);
            string body = HttpGet(url);
            var root = ParseJson(body);
            var candidates = new List<LyricCandidate>();
            if (root == null) return candidates;
            object candidatesObj;
            if (!root.TryGetValue("candidates", out candidatesObj)) return candidates;
            object[] array = AsArray(candidatesObj);
            if (array == null) return candidates;
            foreach (object entry in array)
            {
                var item = AsDict(entry);
                if (item == null) continue;
                var candidate = new LyricCandidate
                {
                    Id = JsonString(item, "id"),
                    AccessKey = JsonString(item, "accesskey"),
                    Song = JsonString(item, "song"),
                    Singer = JsonString(item, "singer"),
                    Score = JsonInt(item, "score"),
                    KrcType = JsonInt(item, "krctype")
                };
                if (candidate.Id.Length == 0 || candidate.AccessKey.Length == 0) continue;
                candidates.Add(candidate);
            }
            return candidates;
        }

        private static string InflateRawDeflate(byte[] payload)
        {
            try
            {
                using (var input = new MemoryStream(payload))
                using (var deflate = new DeflateStream(input, CompressionMode.Decompress))
                using (var output = new MemoryStream())
                {
                    deflate.CopyTo(output);
                    return Encoding.UTF8.GetString(output.ToArray());
                }
            }
            catch (Exception)
            {
                return "";
            }
        }

        private static bool ParseIntAt(string text, ref int pos, out int value)
        {
            value = 0;
            int i = pos;
            bool negative = false;
            if (i < text.Length && text[i] == '-')
            {
                negative = true;
                i++;
            }
            int digitsStart = i;
            long number = 0;
            while (i < text.Length && text[i] >= '0' && text[i] <= '9')
            {
                number = number * 10 + (text[i] - '0');
                i++;
            }
            if (i == digitsStart) return false;
            value = (int)(negative ? -number : number);
            pos = i;
            return true;
        }

        private static List<string> ParseKrcTranslations(string text)
        {
            var result = new List<string>();
            int start = text.IndexOf("[language:", StringComparison.Ordinal);
            if (start < 0) return result;
            int b64Start = start + 10;
            int end = text.IndexOf(']', b64Start);
            if (end < 0) return result;
            string encoded = text.Substring(b64Start, end - b64Start);
            var sb = new StringBuilder(encoded.Length);
            foreach (char c in encoded)
            {
                if (c == '\r' || c == '\n' || c == ' ' || c == '\t') continue;
                sb.Append(c);
            }
            try
            {
                byte[] bytes = Convert.FromBase64String(sb.ToString());
                string json = Encoding.UTF8.GetString(bytes);
                var root = ParseJson(json);
                if (root == null) return result;
                object contentObj;
                if (!root.TryGetValue("content", out contentObj)) return result;
                object[] content = AsArray(contentObj);
                if (content == null) return result;
                object[] chosen = null;
                foreach (object entry in content)
                {
                    var item = AsDict(entry);
                    if (item == null) continue;
                    if (JsonInt(item, "type", 0) != 1) continue;
                    object lyricObj;
                    if (!item.TryGetValue("lyricContent", out lyricObj)) continue;
                    chosen = AsArray(lyricObj);
                    if (chosen != null) break;
                }
                if (chosen == null) return result;
                foreach (object entry in chosen)
                {
                    string line = "";
                    var arr = AsArray(entry);
                    if (arr != null)
                    {
                        if (arr.Length > 0 && arr[0] is string) line = (string)arr[0];
                    }
                    else if (entry is string)
                    {
                        line = (string)entry;
                    }
                    line = line.Trim();
                    if (line == "//") line = "";
                    result.Add(line);
                }
            }
            catch (Exception)
            {
            }
            return result;
        }

        private static List<LyricLine> ParseKrc(string text)
        {
            var rawLines = new List<Tuple<int, int, List<LyricSyllable>>>();
            List<string> translations = ParseKrcTranslations(text);
            int offset = 0;
            int timeLineIndex = 0;

            string[] lines = text.Replace("\r\n", "\n").Replace("\r", "").Split('\n');
            foreach (string rawLine in lines)
            {
                string line = rawLine;
                if (line.Length < 2 || line[0] != '[') continue;
                if (line.StartsWith("[offset:", StringComparison.Ordinal))
                {
                    int p = 8;
                    int off;
                    if (ParseIntAt(line, ref p, out off)) offset = off;
                    continue;
                }
                if (line[1] < '0' || line[1] > '9') continue;
                int thisLineIndex = timeLineIndex++;

                int close = line.IndexOf(']');
                if (close < 0) continue;
                int timePos = 1;
                int lineStart;
                if (!ParseIntAt(line, ref timePos, out lineStart)) continue;

                string rest = line.Substring(close + 1);
                var syllables = new List<LyricSyllable>();
                int pos = 0;
                while (pos < rest.Length)
                {
                    int lt = rest.IndexOf('<', pos);
                    if (lt < 0) break;
                    pos = lt + 1;
                    int sylStart, duration, third;
                    if (!ParseIntAt(rest, ref pos, out sylStart)) break;
                    if (pos >= rest.Length || rest[pos] != ',') break;
                    pos++;
                    if (!ParseIntAt(rest, ref pos, out duration)) break;
                    if (pos >= rest.Length || rest[pos] != ',') break;
                    pos++;
                    if (!ParseIntAt(rest, ref pos, out third)) break;
                    if (pos >= rest.Length || rest[pos] != '>') break;
                    pos++;

                    int next = rest.IndexOf('<', pos);
                    string sylText = next < 0 ? rest.Substring(pos) : rest.Substring(pos, next - pos);
                    pos = next < 0 ? rest.Length : next;
                    if (sylText.Length == 0) continue;

                    syllables.Add(new LyricSyllable
                    {
                        Text = sylText,
                        StartMs = lineStart + sylStart,
                        EndMs = lineStart + sylStart + duration
                    });
                }
                if (syllables.Count > 0)
                    rawLines.Add(Tuple.Create(thisLineIndex, lineStart, syllables));
            }

            var result = new List<LyricLine>();
            foreach (var raw in rawLines)
            {
                var line = new LyricLine();
                foreach (LyricSyllable syllable in raw.Item3)
                {
                    syllable.StartMs += offset;
                    syllable.EndMs += offset;
                    if (syllable.StartMs < 0) syllable.StartMs = 0;
                    if (syllable.EndMs < syllable.StartMs) syllable.EndMs = syllable.StartMs;
                    line.Text += syllable.Text;
                    line.Syllables.Add(syllable);
                }
                if (line.Syllables.Count == 0) continue;
                if (raw.Item1 >= 0 && raw.Item1 < translations.Count)
                    line.Translation = translations[raw.Item1];
                line.StartMs = line.Syllables[0].StartMs;
                line.EndMs = line.Syllables[line.Syllables.Count - 1].EndMs;
                result.Add(line);
            }

            return result.OrderBy(l => l.StartMs).ToList();
        }

        private static string BuildQualityText(SongCandidate song)
        {
            int bitrate = song.Bitrate > 0 ? song.Bitrate : 128;
            string quality = "标准 " + bitrate.ToString(CultureInfo.InvariantCulture) + "k";
            if (song.Has320) quality += " · 320k可用";
            if (song.HasSq) quality += " · 无损可用";
            return quality;
        }

        private static readonly string[] CreditRoleKeywords =
        {
            "词", "曲", "编曲", "制作", "监制", "混音", "录音", "母带", "吉他", "贝斯", "鼓",
            "弦乐", "钢琴", "键盘", "和声", "和音", "演唱", "原唱", "主唱", "配唱", "伴唱",
            "出品", "发行", "策划", "企划", "统筹", "宣传", "推广", "设计", "视觉", "美术",
            "文案", "编辑", "校对", "翻译", "版权", "声明", "鸣谢", "感谢", "演奏", "念白",
            "旁白", "合唱", "指挥", "乐队", "导演", "摄影", "剪辑", "后期", "调校", "调教",
            "曲绘", "题字", "海报", "图绘", "影像", "造型", "妆发", "执行", "拍摄", "服装",
            "制片", "灯光", "道具", "调色", "合成", "承制", "公司", "厂牌", "工作室", "艺人",
            "经纪", "团队", "顾问", "协力", "支持", "平台", "单位", "营销", "行销", "媒介",
            "运营", "管理", "商务", "合作", "小号", "长号", "管乐", "管弦", "工程", "伴奏",
            "lyrics", "lyric", "composed", "composition", "composer", "written", "writer",
            "arranged", "arrangement", "producer", "produced", "production", "mixed", "mixer",
            "mixing", "mastered", "mastering", "recorded", "recording", "engineer", "vocal",
            "vocals", "guitar", "guitars", "bass", "drum", "drums", "piano", "keys", "keyboard",
            "strings", "synth", "programming", "director", "artwork", "design", "stylist",
            "label", "copyright", "published", "publisher", "isrc"
        };

        private static bool IsCreditLine(string text)
        {
            string t = (text ?? "").Trim();
            if (t.Length == 0) return false;
            int colon = t.IndexOfAny(new[] { ':', '：' });
            if (colon <= 0) return false;
            string left = t.Substring(0, colon).Trim();
            if (left.Length == 0 || left.Length > 16) return false;
            foreach (string keyword in CreditRoleKeywords)
            {
                if (left.IndexOf(keyword, StringComparison.OrdinalIgnoreCase) >= 0) return true;
            }
            return false;
        }

        private static List<LyricLine> FilterInfoLines(List<LyricLine> lines, string title, string artist)
        {
            var result = new List<LyricLine>();
            string normTitle = NormalizeName(title);
            string normArtist = NormalizeName(artist);
            bool heading = true;
            foreach (LyricLine line in lines)
            {
                string text = (line.Text ?? "").Trim();
                bool info = IsCreditLine(text);
                if (heading && !info && normTitle.Length > 0)
                {
                    string norm = NormalizeName(text);
                    if (norm == normTitle || norm == normTitle + normArtist || norm == normArtist + normTitle)
                    {
                        info = true;
                    }
                    else if (normArtist.Length > 0 &&
                        norm.IndexOf(normTitle, StringComparison.Ordinal) >= 0 &&
                        norm.IndexOf(normArtist, StringComparison.Ordinal) >= 0)
                    {
                        info = true;
                    }
                }
                if (info) continue;
                heading = false;
                result.Add(line);
            }
            return result;
        }

        private static bool DownloadAndParseKrc(LyricCandidate candidate, out List<LyricLine> lines, out string error)
        {
            lines = null;
            error = "";
            string url = "https://lyrics.kugou.com/download?ver=1&client=pc&id=" +
                Uri.EscapeDataString(candidate.Id) + "&accesskey=" + Uri.EscapeDataString(candidate.AccessKey) +
                "&fmt=krc&charset=utf8";
            string body = HttpGet(url);
            var root = ParseJson(body);
            string content = JsonString(root, "content");
            if (content.Length == 0)
            {
                error = "歌词下载内容为空";
                return false;
            }

            byte[] raw = Convert.FromBase64String(content);
            if (raw.Length < 12)
            {
                error = "歌词数据格式异常";
                return false;
            }
            byte[] data = new byte[raw.Length - 4];
            Array.Copy(raw, 4, data, 0, data.Length);
            for (int i = 0; i < data.Length; i++)
                data[i] ^= KrcKey[i % 16];

            // zlib 头 2 字节 + 原始 deflate 数据 + Adler32 尾 4 字节
            if (data.Length < 8)
            {
                error = "歌词数据格式异常";
                return false;
            }
            byte[] payload = new byte[data.Length - 6];
            Array.Copy(data, 2, payload, 0, payload.Length);
            string inflated = InflateRawDeflate(payload);
            if (inflated.Length == 0)
            {
                error = "歌词解压失败";
                return false;
            }
            if (inflated.Length > 0 && inflated[0] == '\uFEFF') inflated = inflated.Substring(1);
            lines = ParseKrc(inflated);
            if (lines.Count == 0)
            {
                error = "歌词解析失败";
                return false;
            }
            return true;
        }

        private static string NormalizeName(string value)
        {
            string lower = (value ?? "").ToLowerInvariant();
            var sb = new StringBuilder(lower.Length);
            const string skip = "()（）[]【】{}｛｝-_.·・,，、!！?？'\"`~;；:：/\\";
            foreach (char c in lower)
            {
                if (char.IsWhiteSpace(c)) continue;
                if (skip.IndexOf(c) >= 0) continue;
                sb.Append(c);
            }
            return sb.ToString();
        }

        private static int LongestCommonSubstring(string a, string b)
        {
            if (a.Length == 0 || b.Length == 0) return 0;
            var prev = new int[b.Length + 1];
            var cur = new int[b.Length + 1];
            int best = 0;
            for (int i = 1; i <= a.Length; i++)
            {
                for (int j = 1; j <= b.Length; j++)
                {
                    if (a[i - 1] == b[j - 1])
                    {
                        cur[j] = prev[j - 1] + 1;
                        if (cur[j] > best) best = cur[j];
                    }
                    else
                    {
                        cur[j] = 0;
                    }
                }
                var temp = prev;
                prev = cur;
                cur = temp;
                Array.Clear(cur, 0, cur.Length);
            }
            return best;
        }

        private static int MatchScore(string title, string artist, double durationMs, SongCandidate song)
        {
            string t = NormalizeName(title);
            string n = NormalizeName(song.Name);
            int nameScore = 0;
            if (t.Length > 0 && n.Length > 0)
            {
                if (t == n) nameScore = 100;
                else if (n.IndexOf(t, StringComparison.Ordinal) >= 0 || t.IndexOf(n, StringComparison.Ordinal) >= 0) nameScore = 70;
                else
                {
                    int lcs = LongestCommonSubstring(t, n);
                    double ratio = 2.0 * lcs / (t.Length + n.Length);
                    nameScore = (int)(ratio * 65.0);
                }
            }

            int artistScore = 0;
            if (!string.IsNullOrEmpty(artist) && !string.IsNullOrEmpty(song.Singer))
            {
                string a = NormalizeName(artist);
                string s = NormalizeName(song.Singer);
                if (a.Length > 0 && s.Length > 0)
                {
                    if (s.IndexOf(a, StringComparison.Ordinal) >= 0 || a.IndexOf(s, StringComparison.Ordinal) >= 0)
                    {
                        artistScore = 60;
                    }
                    else
                    {
                        string raw = song.Singer.ToLowerInvariant();
                        int start = 0;
                        while (start < raw.Length)
                        {
                            int next = raw.IndexOfAny(new[] { '、', '/', ',', '&' }, start);
                            string part = NormalizeName(next < 0 ? raw.Substring(start) : raw.Substring(start, next - start));
                            if (part.Length > 0 && (a.IndexOf(part, StringComparison.Ordinal) >= 0 || part.IndexOf(a, StringComparison.Ordinal) >= 0))
                            {
                                artistScore = 50;
                                break;
                            }
                            if (next < 0) break;
                            start = next + 1;
                        }
                    }
                }
            }

            int durationScore = 10;
            if (song.DurationSec > 0 && durationMs > 0)
            {
                int diff = Math.Abs(song.DurationSec - (int)Math.Round(durationMs / 1000.0));
                durationScore = Math.Max(0, 30 - diff * 2);
            }
            return nameScore * 2 + artistScore + durationScore;
        }
    }
}
