#pragma once
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cwctype>
#include <string>
#include <string_view>

namespace KugouCore
{
    inline int64_t QpcFrequency()
    {
        static const int64_t freq = []
        {
            LARGE_INTEGER li{};
            QueryPerformanceFrequency(&li);
            return static_cast<int64_t>(li.QuadPart);
        }();
        return freq;
    }

    inline int64_t NowQpc()
    {
        LARGE_INTEGER li{};
        QueryPerformanceCounter(&li);
        return static_cast<int64_t>(li.QuadPart);
    }

    inline std::wstring Trim(std::wstring s)
    {
        size_t b = 0;
        size_t e = s.size();
        while (b < e && iswspace(s[b])) ++b;
        while (e > b && iswspace(s[e - 1])) --e;
        return s.substr(b, e - b);
    }

    inline std::wstring ToLower(std::wstring s)
    {
        for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
        return s;
    }

    inline std::string WideToUtf8(std::wstring_view s)
    {
        if (s.empty()) return {};
        int len = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
        if (len <= 0) return {};
        std::string out(static_cast<size_t>(len), '\0');
        WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len, nullptr, nullptr);
        return out;
    }

    inline std::wstring Utf8ToWide(std::string_view s)
    {
        if (s.empty()) return {};
        int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (len <= 0) return {};
        std::wstring out(static_cast<size_t>(len), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
        return out;
    }

    inline std::wstring JsonEscape(const std::wstring& s)
    {
        std::wstring out;
        out.reserve(s.size() + 16);
        for (wchar_t c : s)
        {
            switch (c)
            {
            case L'"': out += L"\\\""; break;
            case L'\\': out += L"\\\\"; break;
            case L'\n': out += L"\\n"; break;
            case L'\r': out += L"\\r"; break;
            case L'\t': out += L"\\t"; break;
            default:
                if (c < 0x20)
                {
                    wchar_t buf[8]{};
                    swprintf_s(buf, L"\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                }
                else
                {
                    out += c;
                }
                break;
            }
        }
        return out;
    }
}
