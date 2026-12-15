#include "pch.h"
#include "TimeFormat.h"
#include <cmath>
#include <cstdio>

namespace KugouCore
{
    std::wstring FormatMs(double ms)
    {
        if (std::isnan(ms) || std::isinf(ms) || ms < 0) ms = 0;
        long long totalMs = static_cast<long long>(std::floor(ms + 1e-6));
        long long h = totalMs / 3600000;
        long long m = (totalMs % 3600000) / 60000;
        long long s = (totalMs % 60000) / 1000;
        long long f = totalMs % 1000;
        wchar_t buf[64]{};
        if (h > 0)
            swprintf_s(buf, L"%lld:%02lld:%02lld.%03lld", h, m, s, f);
        else
            swprintf_s(buf, L"%02lld:%02lld.%03lld", m, s, f);
        return buf;
    }

    std::wstring FormatDuration(double ms)
    {
        if (std::isnan(ms) || std::isinf(ms) || ms < 0) ms = 0;
        long long totalSeconds = static_cast<long long>(std::floor(ms / 1000.0 + 1e-6));
        long long h = totalSeconds / 3600;
        long long m = (totalSeconds % 3600) / 60;
        long long s = totalSeconds % 60;
        wchar_t buf[64]{};
        if (h > 0)
            swprintf_s(buf, L"%lld:%02lld:%02lld", h, m, s);
        else
            swprintf_s(buf, L"%02lld:%02lld", m, s);
        return buf;
    }
}
