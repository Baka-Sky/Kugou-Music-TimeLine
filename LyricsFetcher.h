#pragma once
#include "pch.h"

namespace KugouCore
{
    struct LyricSyllable
    {
        std::wstring text;
        int startMs = 0;
        int endMs = 0;
    };

    struct LyricLine
    {
        int startMs = 0;
        int endMs = 0;
        std::wstring text;
        std::wstring translation;
        std::vector<LyricSyllable> syllables;
    };

    struct LyricFetchResult
    {
        bool ok = false;
        std::wstring error;
        std::wstring matchedTitle;
        std::wstring matchedArtist;
        std::vector<LyricLine> lines;
    };

    /// <summary>
    /// 移植自 Lyricify Lyrics Helper 的酷狗歌词获取流程：
    /// 歌曲搜索（mobilecdn）→ 歌词候选检索（lyrics.kugou.com/search）→
    /// KRC 下载 → Base64/异或/zlib 解压 → KRC 逐字（syllable）解析。
    /// 同步阻塞函数，请在后台线程调用。
    /// </summary>
    LyricFetchResult FetchKugouLyrics(const std::wstring& title, const std::wstring& artist, double durationMs);
}
