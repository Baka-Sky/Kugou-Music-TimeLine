#include "pch.h"
#include "SmtcMetadataReader.h"
#include "Util.h"

using namespace winrt;
using namespace winrt::Windows::Media::Control;
using namespace winrt::Windows::Storage::Streams;

namespace KugouCore
{
    SmtcMediaInfo SmtcMetadataReader::Get()
    {
        SmtcMediaInfo info;
        try
        {
            if (!manager_)
                manager_ = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
            if (!manager_) return info;

            auto sessions = manager_.GetSessions();
            GlobalSystemMediaTransportControlsSession session{ nullptr };
            for (auto const& s : sessions)
            {
                auto id = s.SourceAppUserModelId();
                if (id.empty()) continue;
                std::wstring idLower = ToLower(std::wstring(id.c_str()));
                if (idLower.find(L"kugou") != std::wstring::npos)
                {
                    session = s;
                    break;
                }
            }
            if (!session) return info;

            try
            {
                auto playback = session.GetPlaybackInfo();
                if (playback)
                {
                    auto st = playback.PlaybackStatus();
                    if (st == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing)
                        info.isPlaying = true;
                    else if (st == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Paused)
                        info.isPlaying = false;
                }
            }
            catch (...)
            {
            }

            auto props = session.TryGetMediaPropertiesAsync().get();
            if (!props) return info;

            info.title = props.Title().c_str();
            info.artist = props.Artist().c_str();
            info.available = !info.title.empty();

            std::wstring key = info.title + L"|" + info.artist;
            if (key != cachedKey_)
            {
                cachedKey_ = key;
                cachedThumbnail_.clear();
                auto thumb = props.Thumbnail();
                if (thumb)
                {
                    try
                    {
                        auto stream = thumb.OpenReadAsync().get();
                        if (stream)
                        {
                            uint64_t size64 = stream.Size();
                            if (size64 > 0 && size64 <= 16ull * 1024 * 1024)
                            {
                                uint32_t size = static_cast<uint32_t>(size64);
                                DataReader reader(stream.GetInputStreamAt(0));
                                reader.LoadAsync(size).get();
                                cachedThumbnail_.resize(size);
                                winrt::array_view<uint8_t> view(
                                    cachedThumbnail_.data(),
                                    cachedThumbnail_.data() + cachedThumbnail_.size());
                                reader.ReadBytes(view);
                            }
                        }
                    }
                    catch (...)
                    {
                        cachedThumbnail_.clear();
                    }
                }
                info.changed = true;
            }
            info.thumbnail = cachedThumbnail_;
        }
        catch (...)
        {
            info.available = false;
        }
        return info;
    }

    void SmtcMetadataReader::ResetCache()
    {
        cachedKey_.clear();
        cachedThumbnail_.clear();
    }
}
