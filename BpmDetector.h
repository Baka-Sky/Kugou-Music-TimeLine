#pragma once
#include <atomic>
#include <functional>
#include <thread>

namespace KugouCore
{
    /// <summary>
    /// 通过 WASAPI 回环捕获当前系统正在播放的音频，
    /// 计算能量起音包络并做自相关分析，实时估计歌曲 BPM。
    /// </summary>
    class BpmDetector
    {
    public:
        BpmDetector() = default;
        ~BpmDetector();
        BpmDetector(const BpmDetector&) = delete;
        BpmDetector& operator=(const BpmDetector&) = delete;

        /// <summary>onBpm 在采集线程回调；bpm<=0 表示静音未检测到。</summary>
        void Start(std::function<void(double)> onBpm);
        void Stop();

    private:
        void Run();

        std::function<void(double)> onBpm_;
        std::atomic<bool> stop_{ false };
        std::thread thread_;
    };
}
