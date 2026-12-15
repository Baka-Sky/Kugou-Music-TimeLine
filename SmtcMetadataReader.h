#pragma once
#include "pch.h"

namespace KugouCore
{
    struct SmtcMediaInfo
    {
        bool available = false;
        bool changed = false;
        std::wstring title;
        std::wstring artist;
        std::vector<uint8_t> thumbnail;
        std::optional<bool> isPlaying;
    };

    /// <summary>
    /// 通过 Windows 媒体控制 API（SMTC / Windows.Media.Control）读取当前媒体元数据与封面。
    /// 酷狗虽然不上报时间轴，但会上报标题/歌手/封面/播放状态。
    /// </summary>
    class SmtcMetadataReader
    {
    public:
        SmtcMediaInfo Get();
        void ResetCache();

    private:
        winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionManager manager_{ nullptr };
        std::wstring cachedKey_;
        std::vector<uint8_t> cachedThumbnail_;
    };
}
