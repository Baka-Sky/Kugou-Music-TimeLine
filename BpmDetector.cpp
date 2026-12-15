#include "pch.h"
#include "BpmDetector.h"

#include <cmath>
#include <vector>

namespace KugouCore
{
    namespace
    {
        template <typename T>
        struct ComPtrLite
        {
            T* ptr = nullptr;
            ~ComPtrLite()
            {
                if (ptr) ptr->Release();
            }
            T** Put() { return &ptr; }
            T* Get() const { return ptr; }
            explicit operator bool() const { return ptr != nullptr; }
            T* operator->() const { return ptr; }
        };

        bool IsFloatMixFormat(const WAVEFORMATEX* fmt)
        {
            if (!fmt) return false;
            if (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
            if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= 22)
            {
                const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt);
                return IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != FALSE;
            }
            return false;
        }
    }

    BpmDetector::~BpmDetector()
    {
        Stop();
    }

    void BpmDetector::Start(std::function<void(double)> onBpm)
    {
        Stop();
        onBpm_ = std::move(onBpm);
        stop_ = false;
        thread_ = std::thread([this] { Run(); });
    }

    void BpmDetector::Stop()
    {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
        onBpm_ = nullptr;
    }

    void BpmDetector::Run()
    {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);

        const int kHop = 512;       // 能量包络的采样间隔（采样点数）
        const int kRingSize = 1024; // 约 11 秒包络历史（48kHz 下）
        std::vector<float> env(kRingSize, 0.0f);
        int envWrite = 0;
        int envCount = 0;
        double prevEnergy = 0.0;
        double displayBpm = 0.0;
        double lastEmitted = 0.0;
        int stableLocks = 0;
        int silentFrames = 0;
        bool announcedUnavailable = false;
        double fps = 93.75;

        auto retryDelay = [this]()
        {
            for (int i = 0; i < 12 && !stop_; ++i) Sleep(100);
        };
        auto announceZero = [&]()
        {
            if (!announcedUnavailable && onBpm_)
            {
                announcedUnavailable = true;
                onBpm_(0.0);
            }
        };

        while (!stop_)
        {
            ComPtrLite<IMMDeviceEnumerator> enumerator;
            HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(enumerator.Put()));
            if (FAILED(hr) || !enumerator)
            {
                announceZero();
                retryDelay();
                continue;
            }

            ComPtrLite<IMMDevice> device;
            hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.Put());
            if (FAILED(hr) || !device)
            {
                announceZero();
                retryDelay();
                continue;
            }

            ComPtrLite<IAudioClient> client;
            hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                reinterpret_cast<void**>(client.Put()));
            if (FAILED(hr) || !client)
            {
                announceZero();
                retryDelay();
                continue;
            }

            WAVEFORMATEX* mixFormat = nullptr;
            hr = client->GetMixFormat(&mixFormat);
            if (FAILED(hr) || !mixFormat)
            {
                announceZero();
                retryDelay();
                continue;
            }

            const int channels = mixFormat->nChannels > 0 ? mixFormat->nChannels : 2;
            const int sampleRate = mixFormat->nSamplesPerSec > 0 ? mixFormat->nSamplesPerSec : 48000;
            const int bits = mixFormat->wBitsPerSample;
            const bool isFloat = IsFloatMixFormat(mixFormat);
            fps = static_cast<double>(sampleRate) / kHop;

            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                2'000'000, 0, mixFormat, nullptr);
            CoTaskMemFree(mixFormat);
            mixFormat = nullptr;
            if (FAILED(hr))
            {
                announceZero();
                retryDelay();
                continue;
            }

            ComPtrLite<IAudioCaptureClient> capture;
            hr = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(capture.Put()));
            if (FAILED(hr) || !capture || FAILED(client->Start()))
            {
                announceZero();
                retryDelay();
                continue;
            }

            // 拿到有效音频流后重置包络
            std::fill(env.begin(), env.end(), 0.0f);
            envWrite = 0;
            envCount = 0;
            prevEnergy = 0.0;
            silentFrames = 0;
            int hopsSinceAnalyze = 0;
            long long samplesInHop = 0;
            double sumSq = 0.0;

            auto pushHop = [&]()
            {
                double energy = std::sqrt(sumSq / static_cast<double>(std::max(1LL, samplesInHop)));
                samplesInHop = 0;
                sumSq = 0.0;
                double onset = energy - prevEnergy;
                if (onset < 0.0) onset = 0.0;
                prevEnergy = energy;
                env[envWrite] = static_cast<float>(onset);
                envWrite = (envWrite + 1) % kRingSize;
                if (envCount < kRingSize) ++envCount;
                if (energy < 0.0015) ++silentFrames;
                else silentFrames = 0;
                ++hopsSinceAnalyze;
            };

            bool captureFailed = false;
            while (!stop_ && !captureFailed)
            {
                UINT32 packetFrames = 0;
                hr = capture->GetNextPacketSize(&packetFrames);
                if (FAILED(hr))
                {
                    captureFailed = true;
                    break;
                }
                if (packetFrames == 0)
                {
                    Sleep(10);
                    continue;
                }

                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if (FAILED(hr))
                {
                    captureFailed = true;
                    break;
                }

                if (frames > 0)
                {
                    const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                    if (isFloat && bits == 32)
                    {
                        const float* samples = reinterpret_cast<const float*>(data);
                        for (UINT32 i = 0; i < frames; ++i)
                        {
                            double mono = 0.0;
                            if (!silent && samples)
                            {
                                double acc = 0.0;
                                for (int c = 0; c < channels; ++c)
                                    acc += samples[static_cast<size_t>(i) * channels + c];
                                mono = acc / channels;
                            }
                            sumSq += mono * mono;
                            if (++samplesInHop >= kHop) pushHop();
                        }
                    }
                    else if (bits == 16)
                    {
                        const int16_t* samples = reinterpret_cast<const int16_t*>(data);
                        for (UINT32 i = 0; i < frames; ++i)
                        {
                            double mono = 0.0;
                            if (!silent && samples)
                            {
                                double acc = 0.0;
                                for (int c = 0; c < channels; ++c)
                                    acc += samples[static_cast<size_t>(i) * channels + c];
                                mono = acc / channels / 32768.0;
                            }
                            sumSq += mono * mono;
                            if (++samplesInHop >= kHop) pushHop();
                        }
                    }
                    else
                    {
                        samplesInHop += frames;
                        while (samplesInHop >= kHop)
                        {
                            long long remain = samplesInHop - kHop;
                            samplesInHop = kHop;
                            pushHop();
                            samplesInHop = remain;
                        }
                    }
                }
                capture->ReleaseBuffer(frames);

                // 约每秒分析一次
                if (hopsSinceAnalyze < static_cast<int>(fps) || envCount < static_cast<int>(fps * 3))
                    continue;

                hopsSinceAnalyze = 0;

                if (silentFrames >= static_cast<int>(fps * 2))
                {
                    // 连续静音：重置包络并显示 --
                    std::fill(env.begin(), env.end(), 0.0f);
                    envWrite = 0;
                    envCount = 0;
                    prevEnergy = 0.0;
                    silentFrames = 0;
                    displayBpm = 0.0;
                    stableLocks = 0;
                    if (lastEmitted != 0.0)
                    {
                        lastEmitted = 0.0;
                        if (onBpm_) onBpm_(0.0);
                    }
                    continue;
                }
                if (silentFrames > 0) continue;

                const int lagMin = std::max(2, static_cast<int>(std::floor(fps * 60.0 / 190.0)));
                const int lagMax = static_cast<int>(std::ceil(fps * 60.0 / 60.0));
                if (lagMin >= lagMax) continue;
                const int window = std::min(envCount, kRingSize - lagMax - 1);
                if (window < lagMax * 2) continue;

                auto sampleAt = [&](int backIndex) -> double
                {
                    int idx = (envWrite - 1 - backIndex) % kRingSize;
                    if (idx < 0) idx += kRingSize;
                    return env[idx];
                };

                std::vector<double> corr(lagMax + 2, 0.0);
                double sumCorr = 0.0;
                double bestCorr = 0.0;
                int bestLag = -1;
                for (int lag = lagMin; lag <= lagMax; ++lag)
                {
                    const int n = window - lag;
                    if (n <= 0) continue;
                    double sum = 0.0;
                    for (int i = 0; i < n; ++i)
                        sum += sampleAt(i) * sampleAt(i + lag);
                    const double c = sum / n;
                    corr[lag] = c;
                    sumCorr += c;
                    if (c > bestCorr)
                    {
                        bestCorr = c;
                        bestLag = lag;
                    }
                }

                const double avgCorr = sumCorr / std::max(1, lagMax - lagMin + 1);
                if (bestLag <= 0 || bestCorr <= 1e-9 || bestCorr < avgCorr * 1.25)
                    continue;

                double refinedLag = bestLag;
                if (bestLag > lagMin && bestLag < lagMax)
                {
                    const double c0 = corr[bestLag - 1];
                    const double c1 = corr[bestLag];
                    const double c2 = corr[bestLag + 1];
                    const double denom = c0 - 2.0 * c1 + c2;
                    if (std::fabs(denom) > 1e-12)
                    {
                        const double delta = 0.5 * (c0 - c2) / denom;
                        if (delta > -0.5 && delta < 0.5) refinedLag = bestLag + delta;
                    }
                }

                double bpm = 60.0 * fps / refinedLag;
                if (bpm < 76.0 && bpm * 2.0 <= 190.0) bpm *= 2.0;
                else if (bpm > 170.0 && bpm / 2.0 >= 70.0) bpm /= 2.0;
                if (bpm < 55.0 || bpm > 200.0) continue;

                if (displayBpm <= 0.0)
                {
                    displayBpm = bpm;
                    stableLocks = 0;
                }
                else if (std::fabs(bpm - displayBpm) < 5.0)
                {
                    displayBpm = displayBpm * 0.8 + bpm * 0.2;
                    stableLocks = 0;
                }
                else
                {
                    ++stableLocks;
                    if (stableLocks >= 3)
                    {
                        displayBpm = bpm;
                        stableLocks = 0;
                    }
                }

                const double rounded = std::round(displayBpm * 10.0) / 10.0;
                if (lastEmitted == 0.0 || std::fabs(rounded - lastEmitted) >= 0.4)
                {
                    lastEmitted = rounded;
                    announcedUnavailable = false;
                    if (onBpm_) onBpm_(rounded);
                }
            }

            try { client->Stop(); } catch (...) {}
            if (captureFailed) retryDelay();
        }

        CoUninitialize();
    }
}
