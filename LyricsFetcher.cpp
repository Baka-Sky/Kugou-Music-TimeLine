#include "pch.h"
#include "LyricsFetcher.h"
#include "Util.h"
#include <algorithm>
#include <cstring>

using namespace winrt;
using namespace winrt::Windows::Data::Json;
using namespace KugouCore;

namespace
{
    std::wstring UrlEncode(const std::wstring& text)
    {
        std::string utf8 = WideToUtf8(text);
        static const wchar_t kHex[] = L"0123456789ABCDEF";
        std::wstring out;
        out.reserve(utf8.size() * 3);
        for (unsigned char c : utf8)
        {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                c == '-' || c == '_' || c == '.' || c == '~')
            {
                out.push_back(static_cast<wchar_t>(c));
            }
            else
            {
                out.push_back(L'%');
                out.push_back(kHex[(c >> 4) & 0x0F]);
                out.push_back(kHex[c & 0x0F]);
            }
        }
        return out;
    }

    std::string HttpGet(const std::wstring& host, const std::wstring& path, bool https)
    {
        const wchar_t* agent =
            L"Mozilla/5.0 (Windows NT 10.0; WOW64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/63.0.3239.132 Safari/537.36";
        HINTERNET session = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_NO_PROXY,
            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session) throw std::runtime_error("winhttp open failed");
        WinHttpSetTimeouts(session, 5000, 5000, 5000, 8000);

        HINTERNET connect = WinHttpConnect(session, host.c_str(),
            https ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT, 0);
        HINTERNET request = nullptr;
        if (connect)
        {
            request = WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
        }
        bool ok = false;
        std::string out;
        if (request)
        {
            const wchar_t* headers = L"Accept: */*\r\nAccept-Language: zh-CN,zh;q=0.9,en;q=0.8\r\n";
            if (WinHttpSendRequest(request, headers, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(request, nullptr))
            {
                DWORD status = 0;
                DWORD statusSize = sizeof(status);
                WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
                if (status >= 200 && status < 300)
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
            }
        }
        if (request) WinHttpCloseHandle(request);
        if (connect) WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        if (!ok) throw std::runtime_error("http request failed");
        return out;
    }

    std::wstring JsonString(JsonObject const& obj, wchar_t const* key)
    {
        if (!obj.HasKey(key)) return L"";
        auto value = obj.GetNamedValue(key);
        switch (value.ValueType())
        {
        case JsonValueType::String:
            return value.GetString().c_str();
        case JsonValueType::Number:
        {
            double number = value.GetNumber();
            wchar_t buf[64]{};
            if (std::floor(number) == number && std::fabs(number) < 9e15)
                swprintf_s(buf, L"%.0f", number);
            else
                swprintf_s(buf, L"%.15g", number);
            return buf;
        }
        case JsonValueType::Boolean:
            return value.GetBoolean() ? L"true" : L"false";
        default:
            return L"";
        }
    }

    int JsonInt(JsonObject const& obj, wchar_t const* key, int defaultValue = 0)
    {
        if (!obj.HasKey(key)) return defaultValue;
        auto value = obj.GetNamedValue(key);
        if (value.ValueType() == JsonValueType::Number)
            return static_cast<int>(value.GetNumber());
        if (value.ValueType() == JsonValueType::String)
        {
            try { return std::stoi(value.GetString().c_str()); } catch (...) {}
        }
        return defaultValue;
    }

    struct SongCandidate
    {
        std::wstring hash;
        std::wstring name;
        std::wstring singer;
        std::wstring filename;
        int durationSec = 0;
    };

    struct LyricCandidate
    {
        std::wstring id;
        std::wstring accessKey;
        std::wstring song;
        std::wstring singer;
        int score = 0;
        int krcType = 0;
    };

    std::vector<SongCandidate> SearchSongs(const std::wstring& keyword)
    {
        std::wstring path = L"/api/v3/search/song?format=json&keyword=" + UrlEncode(keyword) +
            L"&page=1&pagesize=20&showtype=1";
        std::string body = HttpGet(L"mobilecdn.kugou.com", path, false);
        auto root = JsonObject::Parse(Hstr(Utf8ToWide(body)));
        std::vector<SongCandidate> songs;
        if (!root.HasKey(L"data")) return songs;
        auto data = root.GetNamedObject(L"data");
        if (!data.HasKey(L"info")) return songs;
        auto info = data.GetNamedArray(L"info");
        for (uint32_t i = 0; i < info.Size(); ++i)
        {
            if (info.GetAt(i).ValueType() != JsonValueType::Object) continue;
            auto item = info.GetObjectAt(i);
            SongCandidate song;
            song.hash = JsonString(item, L"hash");
            song.name = JsonString(item, L"songname");
            song.singer = JsonString(item, L"singername");
            song.filename = JsonString(item, L"filename");
            song.durationSec = JsonInt(item, L"duration");
            if (song.hash.empty()) continue;
            songs.push_back(std::move(song));
        }
        return songs;
    }

    std::vector<LyricCandidate> SearchLyrics(const std::wstring& keyword, const SongCandidate& song)
    {
        std::wstring path = L"/search?ver=1&man=yes&client=pc&keyword=" + UrlEncode(keyword) +
            L"&duration=" + std::to_wstring(song.durationSec) + L"&hash=" + UrlEncode(song.hash);
        std::string body = HttpGet(L"lyrics.kugou.com", path, true);
        auto root = JsonObject::Parse(Hstr(Utf8ToWide(body)));
        std::vector<LyricCandidate> candidates;
        if (!root.HasKey(L"candidates")) return candidates;
        auto array = root.GetNamedArray(L"candidates");
        for (uint32_t i = 0; i < array.Size(); ++i)
        {
            if (array.GetAt(i).ValueType() != JsonValueType::Object) continue;
            auto item = array.GetObjectAt(i);
            LyricCandidate candidate;
            candidate.id = JsonString(item, L"id");
            candidate.accessKey = JsonString(item, L"accesskey");
            candidate.song = JsonString(item, L"song");
            candidate.singer = JsonString(item, L"singer");
            candidate.score = JsonInt(item, L"score");
            candidate.krcType = JsonInt(item, L"krctype");
            if (candidate.id.empty() || candidate.accessKey.empty()) continue;
            candidates.push_back(std::move(candidate));
        }
        return candidates;
    }

    std::vector<uint8_t> Base64Decode(const std::string& input)
    {
        static const std::array<int8_t, 256> table = []()
        {
            std::array<int8_t, 256> t{};
            t.fill(-1);
            const char* chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            for (int i = 0; i < 64; ++i) t[static_cast<unsigned char>(chars[i])] = static_cast<int8_t>(i);
            t[static_cast<unsigned char>('=')] = -2;
            return t;
        }();

        std::vector<uint8_t> out;
        out.reserve(input.size() * 3 / 4);
        int value = 0;
        int bits = -8;
        for (unsigned char c : input)
        {
            int8_t d = table[c];
            if (d == -2) break;
            if (d < 0) continue;
            value = (value << 6) + d;
            bits += 6;
            if (bits >= 0)
            {
                out.push_back(static_cast<uint8_t>((value >> bits) & 0xFF));
                bits -= 8;
            }
        }
        return out;
    }

    // 轻量级原始 DEFLATE（RFC 1951）解码器：KRC 数据为 zlib 流去掉 2 字节头和 4 字节 Adler32
    struct DeflateBitReader
    {
        const uint8_t* data = nullptr;
        size_t size = 0;
        size_t bitPos = 0;

        bool ReadBits(int count, uint32_t& out)
        {
            out = 0;
            if (count <= 0) return true;
            if (bitPos + static_cast<size_t>(count) > size * 8) return false;
            for (int i = 0; i < count; ++i)
            {
                size_t p = bitPos + static_cast<size_t>(i);
                uint32_t bit = (data[p >> 3] >> (p & 7)) & 1u;
                out |= bit << i;
            }
            bitPos += static_cast<size_t>(count);
            return true;
        }

        void AlignToByte()
        {
            bitPos = (bitPos + 7) & ~static_cast<size_t>(7);
        }

        bool ReadAlignedByte(uint8_t& out)
        {
            if (bitPos + 8 > size * 8) return false;
            out = data[bitPos >> 3];
            bitPos += 8;
            return true;
        }
    };

    struct DeflateHuffman
    {
        int count[16]{};
        int symbol[288]{};

        int Build(const int* lengths, int n)
        {
            for (int len = 0; len <= 15; ++len) count[len] = 0;
            for (int sym = 0; sym < n; ++sym) count[lengths[sym]]++;
            if (count[0] == n) return 0;
            int left = 1;
            for (int len = 1; len <= 15; ++len)
            {
                left <<= 1;
                left -= count[len];
                if (left < 0) return left;
            }
            int offs[16]{};
            for (int len = 1; len < 15; ++len) offs[len + 1] = offs[len] + count[len];
            for (int sym = 0; sym < n; ++sym)
            {
                if (lengths[sym] != 0) symbol[offs[lengths[sym]]++] = sym;
            }
            return left;
        }

        int Decode(DeflateBitReader& reader) const
        {
            int code = 0;
            int first = 0;
            int index = 0;
            for (int len = 1; len <= 15; ++len)
            {
                uint32_t bit = 0;
                if (!reader.ReadBits(1, bit)) return -1;
                code |= static_cast<int>(bit);
                int cnt = count[len];
                if (code - cnt < first)
                    return symbol[index + (code - first)];
                index += cnt;
                first += cnt;
                first <<= 1;
                code <<= 1;
            }
            return -1;
        }
    };

    std::string InflateRawDeflate(const std::vector<uint8_t>& payload)
    {
        static const int kLenBase[29] = {
            3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
            35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
        };
        static const int kLenExtra[29] = {
            0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
            3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
        };
        static const int kDistBase[30] = {
            1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
            257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
        };
        static const int kDistExtra[30] = {
            0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
            7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
        };
        static const int kCodeLenOrder[19] = {
            16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
        };

        constexpr size_t kMaxOutput = 4 * 1024 * 1024;
        DeflateBitReader reader{ payload.data(), payload.size(), 0 };
        std::string out;
        out.reserve(16 * 1024);

        int lengths[288 + 32]{};
        int distLengths[32]{};
        DeflateHuffman fixedLitLen;
        bool fixedBuilt = false;
        bool lastBlock = false;
        while (!lastBlock)
        {
            uint32_t header = 0;
            if (!reader.ReadBits(3, header)) return {};
            lastBlock = (header & 1u) != 0;
            int type = static_cast<int>((header >> 1) & 3u);

            if (type == 0)
            {
                reader.AlignToByte();
                uint8_t b[4]{};
                for (int i = 0; i < 4; ++i)
                {
                    if (!reader.ReadAlignedByte(b[i])) return {};
                }
                int len = b[0] | (b[1] << 8);
                int nlen = b[2] | (b[3] << 8);
                if ((len ^ 0xFFFF) != nlen) return {};
                for (int i = 0; i < len; ++i)
                {
                    uint8_t v = 0;
                    if (!reader.ReadAlignedByte(v)) return {};
                    out.push_back(static_cast<char>(v));
                    if (out.size() > kMaxOutput) return {};
                }
                continue;
            }

            DeflateHuffman litLen;
            DeflateHuffman dist;
            int litLenCount = 0;
            int distCount = 0;

            if (type == 1)
            {
                if (!fixedBuilt)
                {
                    for (int i = 0; i <= 143; ++i) lengths[i] = 8;
                    for (int i = 144; i <= 255; ++i) lengths[i] = 9;
                    for (int i = 256; i <= 279; ++i) lengths[i] = 7;
                    for (int i = 280; i <= 287; ++i) lengths[i] = 8;
                    fixedLitLen.Build(lengths, 288);
                    fixedBuilt = true;
                }
                litLen = fixedLitLen;
                for (int i = 0; i < 32; ++i) distLengths[i] = 5;
                dist.Build(distLengths, 32);
                litLenCount = 288;
                distCount = 32;
            }
            else if (type == 2)
            {
                uint32_t v = 0;
                if (!reader.ReadBits(5, v)) return {};
                litLenCount = static_cast<int>(v) + 257;
                if (!reader.ReadBits(5, v)) return {};
                distCount = static_cast<int>(v) + 1;
                if (!reader.ReadBits(4, v)) return {};
                int codeLenCount = static_cast<int>(v) + 4;
                if (litLenCount > 286 || distCount > 30) return {};

                int codeLengths[19]{};
                for (int i = 0; i < codeLenCount; ++i)
                {
                    if (!reader.ReadBits(3, v)) return {};
                    codeLengths[kCodeLenOrder[i]] = static_cast<int>(v);
                }
                DeflateHuffman codeLenHuff;
                if (codeLenHuff.Build(codeLengths, 19) < 0) return {};

                int total = litLenCount + distCount;
                int index = 0;
                while (index < total)
                {
                    int sym = codeLenHuff.Decode(reader);
                    if (sym < 0) return {};
                    if (sym < 16)
                    {
                        lengths[index++] = sym;
                    }
                    else if (sym == 16)
                    {
                        if (index == 0) return {};
                        int prev = lengths[index - 1];
                        if (!reader.ReadBits(2, v)) return {};
                        int repeat = static_cast<int>(v) + 3;
                        while (repeat-- > 0)
                        {
                            if (index >= total) return {};
                            lengths[index++] = prev;
                        }
                    }
                    else if (sym == 17)
                    {
                        if (!reader.ReadBits(3, v)) return {};
                        int repeat = static_cast<int>(v) + 3;
                        while (repeat-- > 0)
                        {
                            if (index >= total) return {};
                            lengths[index++] = 0;
                        }
                    }
                    else
                    {
                        if (!reader.ReadBits(7, v)) return {};
                        int repeat = static_cast<int>(v) + 11;
                        while (repeat-- > 0)
                        {
                            if (index >= total) return {};
                            lengths[index++] = 0;
                        }
                    }
                }
                if (lengths[256] == 0) return {};
                for (int i = 0; i < distCount; ++i) distLengths[i] = lengths[litLenCount + i];
                if (litLen.Build(lengths, litLenCount) < 0) return {};
                if (dist.Build(distLengths, distCount) < 0) return {};
            }
            else
            {
                return {};
            }

            for (;;)
            {
                int sym = litLen.Decode(reader);
                if (sym < 0) return {};
                if (sym < 256)
                {
                    out.push_back(static_cast<char>(sym));
                    if (out.size() > kMaxOutput) return {};
                }
                else if (sym == 256)
                {
                    break;
                }
                else
                {
                    int lenIndex = sym - 257;
                    if (lenIndex < 0 || lenIndex >= 29) return {};
                    uint32_t extra = 0;
                    if (!reader.ReadBits(kLenExtra[lenIndex], extra)) return {};
                    int matchLen = kLenBase[lenIndex] + static_cast<int>(extra);
                    int distSym = dist.Decode(reader);
                    if (distSym < 0 || distSym >= 30) return {};
                    if (!reader.ReadBits(kDistExtra[distSym], extra)) return {};
                    size_t distance = static_cast<size_t>(kDistBase[distSym] + static_cast<int>(extra));
                    if (distance == 0 || distance > out.size()) return {};
                    for (int i = 0; i < matchLen; ++i)
                    {
                        out.push_back(out[out.size() - distance]);
                    }
                    if (out.size() > kMaxOutput) return {};
                }
            }
        }
        return out;
    }

    bool ParseIntAt(const std::wstring& text, size_t& pos, int& value)
    {
        size_t i = pos;
        bool negative = false;
        if (i < text.size() && text[i] == L'-')
        {
            negative = true;
            ++i;
        }
        size_t digitsStart = i;
        long long number = 0;
        while (i < text.size() && text[i] >= L'0' && text[i] <= L'9')
        {
            number = number * 10 + (text[i] - L'0');
            ++i;
        }
        if (i == digitsStart) return false;
        value = static_cast<int>(negative ? -number : number);
        pos = i;
        return true;
    }

    std::vector<std::wstring> ParseKrcTranslations(const std::wstring& text)
    {
        std::vector<std::wstring> result;
        size_t start = text.find(L"[language:");
        if (start == std::wstring::npos) return result;
        size_t b64Start = start + 10;
        size_t end = text.find(L']', b64Start);
        if (end == std::wstring::npos) return result;
        std::wstring encoded = text.substr(b64Start, end - b64Start);
        std::string stripped;
        stripped.reserve(encoded.size());
        for (wchar_t c : encoded)
        {
            if (c == L'\r' || c == L'\n' || c == L' ' || c == L'\t') continue;
            stripped.push_back(static_cast<char>(c));
        }
        std::vector<uint8_t> bytes = Base64Decode(stripped);
        if (bytes.empty()) return result;
        std::string jsonUtf8(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        try
        {
            auto root = JsonObject::Parse(Hstr(Utf8ToWide(jsonUtf8)));
            if (!root.HasKey(L"content")) return result;
            auto content = root.GetNamedArray(L"content");
            JsonArray chosen{ nullptr };
            for (uint32_t i = 0; i < content.Size(); ++i)
            {
                if (content.GetAt(i).ValueType() != JsonValueType::Object) continue;
                auto item = content.GetObjectAt(i);
                if (JsonInt(item, L"type", 0) != 1) continue;
                if (!item.HasKey(L"lyricContent")) continue;
                auto lyricContent = item.GetNamedArray(L"lyricContent");
                chosen = lyricContent;
                break;
            }
            if (!chosen) return result;
            for (uint32_t i = 0; i < chosen.Size(); ++i)
            {
                std::wstring line;
                auto entry = chosen.GetAt(i);
                if (entry.ValueType() == JsonValueType::Array)
                {
                    auto arr = entry.GetArray();
                    if (arr.Size() > 0 && arr.GetAt(0).ValueType() == JsonValueType::String)
                        line = arr.GetStringAt(0).c_str();
                }
                else if (entry.ValueType() == JsonValueType::String)
                {
                    line = entry.GetString().c_str();
                }
                line = Trim(line);
                if (line == L"//") line.clear();
                result.push_back(std::move(line));
            }
        }
        catch (...)
        {
        }
        return result;
    }

    std::vector<LyricLine> ParseKrc(const std::wstring& text)
    {
        struct RawLine
        {
            int index = -1;
            int startMs = 0;
            std::vector<LyricSyllable> syllables;
        };
        std::vector<RawLine> rawLines;
        const std::vector<std::wstring> translations = ParseKrcTranslations(text);
        int offset = 0;
        int timeLineIndex = 0;

        size_t pos = 0;
        while (pos <= text.size())
        {
            size_t nl = text.find(L'\n', pos);
            std::wstring line = text.substr(pos, nl == std::wstring::npos ? std::wstring::npos : nl - pos);
            pos = (nl == std::wstring::npos) ? text.size() + 1 : nl + 1;
            if (!line.empty() && line.back() == L'\r') line.pop_back();

            if (line.size() < 2 || line[0] != L'[') continue;
            if (line.rfind(L"[offset:", 0) == 0)
            {
                size_t p = 8;
                int off = 0;
                if (ParseIntAt(line, p, off)) offset = off;
                continue;
            }
            if (line[1] < L'0' || line[1] > L'9') continue;
            const int thisLineIndex = timeLineIndex++;

            size_t close = line.find(L']');
            if (close == std::wstring::npos) continue;
            size_t timePos = 1;
            int lineStart = 0;
            if (!ParseIntAt(line, timePos, lineStart)) continue;

            std::wstring rest = line.substr(close + 1);
            RawLine raw;
            raw.index = thisLineIndex;
            raw.startMs = lineStart;
            size_t p = 0;
            while (p < rest.size())
            {
                size_t lt = rest.find(L'<', p);
                if (lt == std::wstring::npos) break;
                p = lt + 1;
                int start = 0, duration = 0, third = 0;
                if (!ParseIntAt(rest, p, start)) break;
                if (p >= rest.size() || rest[p] != L',') break;
                ++p;
                if (!ParseIntAt(rest, p, duration)) break;
                if (p >= rest.size() || rest[p] != L',') break;
                ++p;
                if (!ParseIntAt(rest, p, third)) break;
                if (p >= rest.size() || rest[p] != L'>') break;
                ++p;

                size_t next = rest.find(L'<', p);
                std::wstring syllableText = rest.substr(p, next == std::wstring::npos ? std::wstring::npos : next - p);
                p = (next == std::wstring::npos) ? rest.size() : next;
                if (syllableText.empty()) continue;

                LyricSyllable syllable;
                syllable.text = std::move(syllableText);
                syllable.startMs = lineStart + start;
                syllable.endMs = lineStart + start + duration;
                raw.syllables.push_back(std::move(syllable));
            }
            if (!raw.syllables.empty()) rawLines.push_back(std::move(raw));
        }

        std::vector<LyricLine> lines;
        lines.reserve(rawLines.size());
        for (auto& raw : rawLines)
        {
            LyricLine line;
            for (auto& syllable : raw.syllables)
            {
                syllable.startMs += offset;
                syllable.endMs += offset;
                if (syllable.startMs < 0) syllable.startMs = 0;
                if (syllable.endMs < syllable.startMs) syllable.endMs = syllable.startMs;
                line.text += syllable.text;
                line.syllables.push_back(std::move(syllable));
            }
            if (line.syllables.empty()) continue;
            if (raw.index >= 0 && raw.index < static_cast<int>(translations.size()))
                line.translation = translations[raw.index];
            line.startMs = line.syllables.front().startMs;
            line.endMs = line.syllables.back().endMs;
            lines.push_back(std::move(line));
        }

        std::stable_sort(lines.begin(), lines.end(), [](const LyricLine& a, const LyricLine& b)
        {
            return a.startMs < b.startMs;
        });
        return lines;
    }

    bool DownloadAndParseKrc(const LyricCandidate& candidate, std::vector<LyricLine>& lines, std::wstring& error)
    {
        std::wstring path = L"/download?ver=1&client=pc&id=" + UrlEncode(candidate.id) +
            L"&accesskey=" + UrlEncode(candidate.accessKey) + L"&fmt=krc&charset=utf8";
        std::string body = HttpGet(L"lyrics.kugou.com", path, true);
        auto root = JsonObject::Parse(Hstr(Utf8ToWide(body)));
        std::wstring content = JsonString(root, L"content");
        if (content.empty())
        {
            error = L"歌词下载内容为空";
            return false;
        }

        std::vector<uint8_t> raw = Base64Decode(WideToUtf8(content));
        if (raw.size() < 12)
        {
            error = L"歌词数据格式异常";
            return false;
        }

        static const uint8_t kKey[16] = {
            0x40, 0x47, 0x61, 0x77, 0x5E, 0x32, 0x74, 0x47,
            0x51, 0x36, 0x31, 0x2D, 0xCE, 0xD2, 0x6E, 0x69,
        };
        std::vector<uint8_t> data(raw.begin() + 4, raw.end());
        for (size_t i = 0; i < data.size(); ++i)
            data[i] ^= kKey[i % 16];

        // zlib 头 2 字节 + 原始 deflate 数据 + Adler32 尾 4 字节
        if (data.size() < 8)
        {
            error = L"歌词数据格式异常";
            return false;
        }
        std::vector<uint8_t> payload(data.begin() + 2, data.end() - 4);
        std::string inflated = InflateRawDeflate(payload);
        if (inflated.empty())
        {
            error = L"歌词解压失败";
            return false;
        }

        std::wstring text = Utf8ToWide(inflated);
        if (!text.empty() && text[0] == 0xFEFF) text.erase(text.begin());
        lines = ParseKrc(text);
        if (lines.empty())
        {
            error = L"歌词解析失败";
            return false;
        }
        return true;
    }

    std::wstring NormalizeName(const std::wstring& value)
    {
        std::wstring lower = ToLower(value);
        std::wstring out;
        out.reserve(lower.size());
        const std::wstring skip = L"()（）[]【】{}｛｝-_.·・,，、!！?？'\"`~;；:：/\\";
        for (wchar_t c : lower)
        {
            if (iswspace(c)) continue;
            if (skip.find(c) != std::wstring::npos) continue;
            out.push_back(c);
        }
        return out;
    }

    int LongestCommonSubstring(const std::wstring& a, const std::wstring& b)
    {
        if (a.empty() || b.empty()) return 0;
        std::vector<int> prev(b.size() + 1, 0);
        std::vector<int> cur(b.size() + 1, 0);
        int best = 0;
        for (size_t i = 1; i <= a.size(); ++i)
        {
            for (size_t j = 1; j <= b.size(); ++j)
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
            prev.swap(cur);
            std::fill(cur.begin(), cur.end(), 0);
        }
        return best;
    }

    int MatchScore(const std::wstring& title, const std::wstring& artist, double durationMs, const SongCandidate& song)
    {
        std::wstring t = NormalizeName(title);
        std::wstring n = NormalizeName(song.name);
        int nameScore = 0;
        if (!t.empty() && !n.empty())
        {
            if (t == n) nameScore = 100;
            else if (n.find(t) != std::wstring::npos || t.find(n) != std::wstring::npos) nameScore = 70;
            else
            {
                int lcs = LongestCommonSubstring(t, n);
                double ratio = 2.0 * lcs / static_cast<double>(t.size() + n.size());
                nameScore = static_cast<int>(ratio * 65.0);
            }
        }

        int artistScore = 0;
        if (!artist.empty() && !song.singer.empty())
        {
            std::wstring a = NormalizeName(artist);
            std::wstring s = NormalizeName(song.singer);
            if (!a.empty() && !s.empty())
            {
                if (s.find(a) != std::wstring::npos || a.find(s) != std::wstring::npos) artistScore = 60;
                else
                {
                    std::wstring raw = ToLower(song.singer);
                    size_t start = 0;
                    while (start < raw.size())
                    {
                        size_t next = raw.find_first_of(L"、/,&", start);
                        std::wstring part = NormalizeName(raw.substr(start, next == std::wstring::npos ? std::wstring::npos : next - start));
                        if (!part.empty() && (a.find(part) != std::wstring::npos || part.find(a) != std::wstring::npos))
                        {
                            artistScore = 50;
                            break;
                        }
                        if (next == std::wstring::npos) break;
                        start = next + 1;
                    }
                }
            }
        }

        int durationScore = 10;
        if (song.durationSec > 0 && durationMs > 0)
        {
            int diff = std::abs(song.durationSec - static_cast<int>(std::llround(durationMs / 1000.0)));
            durationScore = std::max(0, 30 - diff * 2);
        }
        return nameScore * 2 + artistScore + durationScore;
    }
}

namespace KugouCore
{
    LyricFetchResult FetchKugouLyrics(const std::wstring& title, const std::wstring& artist, double durationMs)
    {
        LyricFetchResult result;
        std::wstring queryTitle = Trim(title);
        std::wstring queryArtist = Trim(artist);
        if (queryTitle.empty())
        {
            result.error = L"没有歌曲信息";
            return result;
        }

        std::vector<std::wstring> keywords;
        if (!queryArtist.empty())
            keywords.push_back(queryArtist + L" " + queryTitle);
        keywords.push_back(queryTitle);
        size_t bracket = queryTitle.find(L'(');
        if (bracket != std::wstring::npos && bracket > 1)
        {
            std::wstring shortTitle = Trim(queryTitle.substr(0, bracket));
            if (!shortTitle.empty())
            {
                if (!queryArtist.empty()) keywords.push_back(queryArtist + L" " + shortTitle);
                keywords.push_back(shortTitle);
            }
        }

        std::wstring lastError = L"未找到歌词";
        for (auto const& keyword : keywords)
        {
            std::vector<SongCandidate> songs;
            try
            {
                songs = SearchSongs(keyword);
            }
            catch (...)
            {
                lastError = L"歌词服务连接失败";
                continue;
            }
            if (songs.empty()) continue;

            std::vector<std::pair<int, size_t>> scored;
            scored.reserve(songs.size());
            for (size_t i = 0; i < songs.size(); ++i)
                scored.emplace_back(MatchScore(queryTitle, queryArtist, durationMs, songs[i]), i);
            std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b)
            {
                return a.first > b.first;
            });

            int triedSongs = 0;
            for (auto const& entry : scored)
            {
                if (triedSongs >= 3) break;
                if (entry.first < 35) break;
                ++triedSongs;
                const SongCandidate& song = songs[entry.second];

                std::vector<LyricCandidate> candidates;
                try
                {
                    candidates = SearchLyrics(keyword, song);
                }
                catch (...)
                {
                    lastError = L"歌词检索失败";
                    continue;
                }
                if (candidates.empty()) continue;

                std::stable_sort(candidates.begin(), candidates.end(),
                    [](const LyricCandidate& a, const LyricCandidate& b)
                {
                    if (a.score != b.score) return a.score > b.score;
                    return a.krcType < b.krcType;
                });

                int triedCandidates = 0;
                for (auto const& candidate : candidates)
                {
                    if (triedCandidates >= 2) break;
                    ++triedCandidates;
                    try
                    {
                        std::vector<LyricLine> lines;
                        std::wstring error;
                        if (DownloadAndParseKrc(candidate, lines, error) && !lines.empty())
                        {
                            result.ok = true;
                            result.lines = std::move(lines);
                            result.matchedTitle = song.name;
                            result.matchedArtist = song.singer;
                            return result;
                        }
                        lastError = error;
                    }
                    catch (...)
                    {
                        lastError = L"歌词下载失败";
                    }
                }
            }
        }

        result.error = lastError;
        return result;
    }
}
