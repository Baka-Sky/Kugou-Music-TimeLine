using System;

namespace KugouTimeline
{
    public static class TimeFormat
    {
        /// <summary>格式化到毫秒（.000），用于实时进度与点击位置。</summary>
        public static string FormatMs(double ms)
        {
            if (double.IsNaN(ms) || double.IsInfinity(ms) || ms < 0) ms = 0;
            long totalMs = (long)Math.Floor(ms + 1e-6);
            long h = totalMs / 3600000;
            long m = (totalMs % 3600000) / 60000;
            long s = (totalMs % 60000) / 1000;
            long f = totalMs % 1000;
            return h > 0
                ? string.Format("{0}:{1:00}:{2:00}.{3:000}", h, m, s, f)
                : string.Format("{0:00}:{1:00}.{2:000}", m, s, f);
        }

        /// <summary>格式化到秒，用于歌曲总时长。</summary>
        public static string FormatDuration(double ms)
        {
            if (double.IsNaN(ms) || double.IsInfinity(ms) || ms < 0) ms = 0;
            long totalSeconds = (long)Math.Floor(ms / 1000.0 + 1e-6);
            long h = totalSeconds / 3600;
            long m = (totalSeconds % 3600) / 60;
            long s = totalSeconds % 60;
            return h > 0
                ? string.Format("{0}:{1:00}:{2:00}", h, m, s)
                : string.Format("{0:00}:{1:00}", m, s);
        }
    }
}
