#pragma once
#include "pch.h"
#include "Util.h"

namespace KugouCore
{
    struct MemoryPlaybackState
    {
        bool available = false;
        std::wstring windowTitle;
        std::wstring fileName;
        int64_t progressTicks100Ns = 0;
        double progressMs = 0.0;
        double durationMs = 0.0;
        bool isPlaying = false;
    };

    /// <summary>
    /// 无参数模式：直接读取酷狗主进程内存获取播放进度/时长/状态。
    /// 支持构造函数特征码定位播放器对象，旧固定指针链作为兼容回退。
    /// </summary>
    class KugouMemoryReader
    {
    public:
        KugouMemoryReader() = default;
        ~KugouMemoryReader() { Dispose(); }
        KugouMemoryReader(const KugouMemoryReader&) = delete;
        KugouMemoryReader& operator=(const KugouMemoryReader&) = delete;

        bool IsConnected() const;
        bool TryConnect();
        bool TryRead(MemoryPlaybackState& state);
        std::wstring Seek(double positionMs);
        std::wstring ReadWindowTitle();
        void Dispose();

        bool SignatureLocated() const { return sigObject_ != 0; }
        bool CanSeek() const { return canSeek_; }
        DWORD ProcessId() const { return pid_; }
        std::wstring LastError() const { return lastError_; }

    private:
        static constexpr uintptr_t RvaGlobalSingleton = 0x2457C18;
        static constexpr uintptr_t OffS_A = 0x20;
        static constexpr uintptr_t OffA_B = 0x70;
        static constexpr uintptr_t OffB_C = 0x38;
        static constexpr uintptr_t OffC_D = 0x18;
        static constexpr uintptr_t OffE_P = 0x1F8;
        static constexpr uintptr_t OffE_Q = 0x198;
        static constexpr uintptr_t OffQ_M = 0x30;
        static constexpr uintptr_t OffM_R = 0x798;
        static constexpr uintptr_t OffP_Progress = 0x18;
        static constexpr uintptr_t OffR_Duration = 0x778;
        static constexpr uintptr_t OffR_PlayState = 0x870;

        static constexpr uintptr_t RvaSeekSingleton = 0x2457BF0;
        static constexpr uintptr_t OffG_H = 0x18;
        static constexpr uintptr_t OffH_SeekMethod = 0x50;

        static constexpr int SigPositionOffset = 0x40;
        static constexpr int SigDurationOffset = 0xF8;
        static constexpr int64_t MaxTrackTicks = 4LL * 3600 * 1000 * 10000;

        bool TryReadLegacy(MemoryPlaybackState& state);
        bool TryReadSignature(MemoryPlaybackState& state);
        void ResetSignature();
        bool ReadBytes(uintptr_t address, size_t size, std::vector<uint8_t>& data);
        bool TryLocateSignatureObject();
        bool ValidatePlayerObject(uintptr_t objAddr, uintptr_t vtable, int64_t& posTicks, int64_t& durTicks);
        bool TryDiscoverFields(uintptr_t objAddr, uintptr_t vtable, int& posOffset, int& durOffset);
        bool ReadPointer(uintptr_t address, uintptr_t& value);
        bool ReadInt32(uintptr_t address, int32_t& value);
        bool ReadInt64(uintptr_t address, int64_t& value);

        static bool IsUserPointer(uintptr_t value)
        {
            return value > 0x10000 && value < 0x7FFFFFFF0000ULL;
        }

        static std::wstring ExtractSongName(const std::wstring& windowTitle);

        HANDLE hProcess_ = nullptr;
        HWND hwnd_ = nullptr;
        uintptr_t kugouBase_ = 0;
        size_t kugouSize_ = 0;
        DWORD pid_ = 0;
        bool canSeek_ = false;
        std::wstring lastError_;

        uintptr_t sigVtable_ = 0;
        uintptr_t sigObject_ = 0;
        int sigPosOffset_ = SigPositionOffset;
        int sigDurOffset_ = SigDurationOffset;
        int64_t lastSigLocateQpc_ = 0;
        int64_t lastSigPosTicks_ = -1;
        int64_t lastSigMoveQpc_ = 0;
        bool sigIsPlaying_ = false;
    };
}
