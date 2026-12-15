#include "pch.h"
#include "KugouMemoryReader.h"
#include <algorithm>
#include <set>

namespace
{
    template <typename T>
    T ReadVal(const std::vector<uint8_t>& buf, size_t offset)
    {
        T value{};
        memcpy(&value, buf.data() + offset, sizeof(T));
        return value;
    }

    struct ModuleInfo
    {
        bool hasKugou = false;
        uintptr_t base = 0;
        size_t size = 0;
        bool hasPlayer = false;
    };

    bool QueryModules(DWORD pid, ModuleInfo& info)
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (snap == INVALID_HANDLE_VALUE) return false;
        MODULEENTRY32W me{};
        me.dwSize = sizeof(me);
        bool any = false;
        if (Module32FirstW(snap, &me))
        {
            do
            {
                any = true;
                if (_wcsicmp(me.szModule, L"kugou.dll") == 0)
                {
                    info.hasKugou = true;
                    info.base = reinterpret_cast<uintptr_t>(me.modBaseAddr);
                    info.size = me.modBaseSize;
                }
                else if (_wcsicmp(me.szModule, L"kgplayer.dll") == 0)
                {
                    info.hasPlayer = true;
                }
            } while (Module32NextW(snap, &me));
        }
        CloseHandle(snap);
        return any;
    }

    struct WindowSearch
    {
        DWORD pid;
        HWND best;
        int bestScore;
    };

    BOOL CALLBACK EnumWindowsForPid(HWND hwnd, LPARAM lParam)
    {
        auto* ctx = reinterpret_cast<WindowSearch*>(lParam);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid != ctx->pid) return TRUE;
        if (!IsWindowVisible(hwnd)) return TRUE;
        int score = 0;
        if ((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) == 0)
        {
            wchar_t title[256]{};
            int len = GetWindowTextW(hwnd, title, 256);
            score = len > 0 ? 2 : 1;
        }
        if (score > ctx->bestScore)
        {
            ctx->bestScore = score;
            ctx->best = hwnd;
        }
        return TRUE;
    }

    HWND FindMainWindowForPid(DWORD pid)
    {
        WindowSearch ctx{ pid, nullptr, 0 };
        EnumWindows(EnumWindowsForPid, reinterpret_cast<LPARAM>(&ctx));
        return ctx.best;
    }

    void EnumKugouProcesses(std::vector<DWORD>& pids)
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return;
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe))
        {
            do
            {
                if (_wcsicmp(pe.szExeFile, L"KuGou.exe") == 0)
                    pids.push_back(pe.th32ProcessID);
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }

    const int kCtorPattern[] = {
        0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48, 0x89, 0x01,
        0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48, 0x89, 0x41, 0x08,
        0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48, 0x89, 0x41, 0x10,
        0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48, 0x89, 0x41, 0x18,
        0x44, 0x89, 0x71, 0x20, 0x4C, 0x89, 0x71, 0x28, 0x4C, 0x89, 0x71, 0x30,
        0xC7, 0x41, 0x38, 0x64, 0x00, 0x00, 0x00,
    };
    constexpr int kCtorPatternLen = static_cast<int>(sizeof(kCtorPattern) / sizeof(kCtorPattern[0]));
}

namespace KugouCore
{
    bool KugouMemoryReader::IsConnected() const
    {
        if (!hProcess_) return false;
        DWORD exitCode = 0;
        if (!GetExitCodeProcess(hProcess_, &exitCode)) return false;
        return exitCode == STILL_ACTIVE;
    }

    bool KugouMemoryReader::TryConnect()
    {
        Dispose();
        lastError_.clear();

        struct Candidate
        {
            DWORD pid = 0;
            ModuleInfo modules;
            HWND hwnd = nullptr;
            int score = 0;
        };

        std::vector<DWORD> pids;
        EnumKugouProcesses(pids);
        if (pids.empty())
        {
            lastError_ = L"未找到酷狗进程";
            return false;
        }

        std::vector<Candidate> candidates;
        for (DWORD pid : pids)
        {
            Candidate c;
            c.pid = pid;
            QueryModules(pid, c.modules);
            c.hwnd = FindMainWindowForPid(pid);
            if (c.modules.hasKugou && c.modules.hasPlayer && c.hwnd) c.score = 4;
            else if (c.modules.hasKugou && c.modules.hasPlayer) c.score = 3;
            else if (c.hwnd) c.score = 2;
            else if (c.modules.hasKugou) c.score = 1;
            candidates.push_back(c);
        }

        const Candidate* best = nullptr;
        for (const auto& c : candidates)
        {
            if (c.score == 0) continue;
            if (!best || c.score > best->score) best = &c;
        }
        if (!best || best->score < 2)
        {
            lastError_ = L"未找到酷狗进程";
            return false;
        }

        const DWORD accessAll = PROCESS_VM_READ | PROCESS_QUERY_INFORMATION | PROCESS_VM_WRITE |
            PROCESS_VM_OPERATION | PROCESS_CREATE_THREAD;
        HANDLE handle = OpenProcess(accessAll, FALSE, best->pid);
        bool canSeek = handle != nullptr;
        if (!handle)
            handle = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, best->pid);
        if (!handle)
        {
            lastError_ = L"无法打开酷狗进程（错误 " + std::to_wstring(GetLastError()) + L"）";
            return false;
        }

        uintptr_t moduleBase = best->modules.base;
        size_t moduleSize = best->modules.size;
        if (moduleBase == 0)
        {
            ModuleInfo info;
            if (QueryModules(best->pid, info))
            {
                moduleBase = info.base;
                moduleSize = info.size;
            }
        }
        if (moduleBase == 0)
        {
            CloseHandle(handle);
            lastError_ = L"未找到 kugou.dll 模块";
            return false;
        }

        hProcess_ = handle;
        pid_ = best->pid;
        hwnd_ = best->hwnd;
        kugouBase_ = moduleBase;
        kugouSize_ = moduleSize;
        canSeek_ = canSeek;
        sigVtable_ = 0;
        sigObject_ = 0;
        sigPosOffset_ = SigPositionOffset;
        sigDurOffset_ = SigDurationOffset;
        lastSigLocateQpc_ = 0;
        lastSigPosTicks_ = -1;
        lastSigMoveQpc_ = 0;
        sigIsPlaying_ = false;
        return true;
    }

    bool KugouMemoryReader::TryRead(MemoryPlaybackState& state)
    {
        state = MemoryPlaybackState{};
        if (!IsConnected()) return false;
        if (TryReadSignature(state)) return true;
        return TryReadLegacy(state);
    }

    bool KugouMemoryReader::TryReadLegacy(MemoryPlaybackState& state)
    {
        state = MemoryPlaybackState{};
        if (!IsConnected()) return false;

        uintptr_t s = 0, a = 0, b = 0, c = 0, d = 0, e = 0, p = 0, q = 0, m = 0, r = 0;
        if (!ReadPointer(kugouBase_ + RvaGlobalSingleton, s)) return false;
        if (!ReadPointer(s + OffS_A, a)) return false;
        if (!ReadPointer(a + OffA_B, b)) return false;
        if (!ReadPointer(b + OffB_C, c)) return false;
        if (!ReadPointer(c + OffC_D, d)) return false;
        if (!ReadPointer(d, e)) return false;
        if (!ReadPointer(e + OffE_P, p)) return false;
        if (!ReadPointer(e + OffE_Q, q)) return false;
        if (!ReadPointer(q + OffQ_M, m)) return false;
        if (!ReadPointer(m + OffM_R, r)) return false;

        int64_t ticks = 0;
        int32_t durationUnits = 0;
        int32_t playState = 0;
        if (!ReadInt64(p + OffP_Progress, ticks)) return false;
        if (!ReadInt32(r + OffR_Duration, durationUnits)) return false;
        if (!ReadInt32(r + OffR_PlayState, playState)) return false;

        double durationMs = durationUnits * 10.0;
        double progressMs = ticks / 10000.0;
        if (durationMs < 1000 || durationMs > 24 * 3600 * 1000.0) return false;
        if (ticks < 0 || progressMs > durationMs + 5000) return false;

        std::wstring title = ReadWindowTitle();
        state.available = true;
        state.windowTitle = title;
        state.fileName = ExtractSongName(title);
        state.progressTicks100Ns = ticks;
        state.progressMs = progressMs;
        state.durationMs = durationMs;
        state.isPlaying = playState != 0;
        return true;
    }

    void KugouMemoryReader::ResetSignature()
    {
        sigVtable_ = 0;
        sigObject_ = 0;
        sigPosOffset_ = SigPositionOffset;
        sigDurOffset_ = SigDurationOffset;
        lastSigPosTicks_ = -1;
        sigIsPlaying_ = false;
    }

    bool KugouMemoryReader::ReadBytes(uintptr_t address, size_t size, std::vector<uint8_t>& data)
    {
        data.resize(size);
        size_t offset = 0;
        while (offset < size)
        {
            SIZE_T chunk = static_cast<SIZE_T>(std::min<size_t>(4u * 1024 * 1024, size - offset));
            SIZE_T read = 0;
            if (!ReadProcessMemory(hProcess_, reinterpret_cast<LPCVOID>(address + offset),
                data.data() + offset, chunk, &read) || read != chunk)
            {
                data.clear();
                return false;
            }
            offset += read;
        }
        return true;
    }

    bool KugouMemoryReader::TryReadSignature(MemoryPlaybackState& state)
    {
        state = MemoryPlaybackState{};
        int64_t now = NowQpc();
        if (sigObject_ == 0)
        {
            if (lastSigLocateQpc_ != 0 && now - lastSigLocateQpc_ < QpcFrequency() * 3) return false;
            lastSigLocateQpc_ = now;
            if (!TryLocateSignatureObject()) return false;
        }

        std::vector<uint8_t> obj;
        if (!ReadBytes(sigObject_, 0x180, obj))
        {
            ResetSignature();
            return false;
        }
        if (ReadVal<uint64_t>(obj, 0) != static_cast<uint64_t>(sigVtable_))
        {
            ResetSignature();
            lastSigLocateQpc_ = 0;
            return false;
        }

        int64_t posTicks = ReadVal<int64_t>(obj, static_cast<size_t>(sigPosOffset_));
        int64_t durTicks = ReadVal<int64_t>(obj, static_cast<size_t>(sigDurOffset_));
        if (posTicks < 0 || posTicks > MaxTrackTicks || durTicks < 0 || durTicks > MaxTrackTicks)
        {
            ResetSignature();
            lastSigLocateQpc_ = 0;
            return false;
        }
        if (durTicks < 1000LL * 10000) return false;
        if (posTicks > durTicks + 5000LL * 10000) return false;

        if (lastSigPosTicks_ >= 0)
        {
            if (posTicks != lastSigPosTicks_)
            {
                sigIsPlaying_ = true;
                lastSigMoveQpc_ = now;
            }
            else if (now - lastSigMoveQpc_ > QpcFrequency() / 2)
            {
                sigIsPlaying_ = false;
            }
        }
        else
        {
            lastSigMoveQpc_ = now;
        }
        lastSigPosTicks_ = posTicks;

        std::wstring title = ReadWindowTitle();
        state.available = true;
        state.windowTitle = title;
        state.fileName = ExtractSongName(title);
        state.progressTicks100Ns = posTicks;
        state.progressMs = posTicks / 10000.0;
        state.durationMs = durTicks / 10000.0;
        state.isPlaying = sigIsPlaying_;
        return true;
    }

    bool KugouMemoryReader::TryLocateSignatureObject()
    {
        sigObject_ = 0;
        sigVtable_ = 0;
        sigPosOffset_ = SigPositionOffset;
        sigDurOffset_ = SigDurationOffset;

        if (kugouBase_ == 0 || kugouSize_ == 0) return false;
        std::vector<uint8_t> header;
        if (!ReadBytes(kugouBase_, 0x1000, header)) return false;
        if (header.size() < 0x40 || header[0] != 'M' || header[1] != 'Z') return false;
        int32_t peOffset = ReadVal<int32_t>(header, 0x3C);
        if (peOffset < 0 || peOffset > static_cast<int32_t>(header.size()) - 24) return false;
        if (header[peOffset] != 'P' || header[peOffset + 1] != 'E') return false;
        int sectionCount = ReadVal<uint16_t>(header, static_cast<size_t>(peOffset) + 6);
        int optSize = ReadVal<uint16_t>(header, static_cast<size_t>(peOffset) + 20);
        int sectionTable = peOffset + 24 + optSize;
        int32_t textRva = 0;
        int32_t textSize = 0;
        for (int i = 0; i < sectionCount; ++i)
        {
            int entry = sectionTable + i * 40;
            if (entry + 40 > static_cast<int>(header.size())) break;
            if (header[entry] == '.' && header[entry + 1] == 't' && header[entry + 2] == 'e' &&
                header[entry + 3] == 'x' && header[entry + 4] == 't')
            {
                textSize = ReadVal<int32_t>(header, static_cast<size_t>(entry) + 8);
                textRva = ReadVal<int32_t>(header, static_cast<size_t>(entry) + 12);
                break;
            }
        }
        if (textSize <= 0 || textSize > 128 * 1024 * 1024 ||
            static_cast<uint64_t>(textRva) + static_cast<uint64_t>(textSize) > kugouSize_)
            return false;

        std::vector<uint8_t> text;
        if (!ReadBytes(kugouBase_ + static_cast<uintptr_t>(textRva), static_cast<size_t>(textSize), text))
            return false;

        std::set<int64_t> vtableRvas;
        int limit = static_cast<int>(text.size()) - kCtorPatternLen;
        for (int i = 0; i <= limit; ++i)
        {
            if (text[i] != 0x48) continue;
            bool match = true;
            for (int k = 1; k < kCtorPatternLen; ++k)
            {
                int expected = kCtorPattern[k];
                if (expected >= 0 && text[i + k] != static_cast<uint8_t>(expected))
                {
                    match = false;
                    break;
                }
            }
            if (!match) continue;
            int32_t disp = ReadVal<int32_t>(text, static_cast<size_t>(i) + 3);
            int64_t rva = static_cast<int64_t>(textRva) + i + 7 + disp;
            if (rva > 0 && rva + 8 <= static_cast<int64_t>(kugouSize_)) vtableRvas.insert(rva);
        }
        if (vtableRvas.size() != 1) return false;
        uintptr_t vtable = kugouBase_ + static_cast<uintptr_t>(*vtableRvas.begin());
        if (!IsUserPointer(vtable)) return false;
        sigVtable_ = vtable;

        uintptr_t firstObj = 0;
        std::vector<uintptr_t> candidateObjs;
        uintptr_t address = 0;
        MEMORY_BASIC_INFORMATION mbi{};
        while (VirtualQueryEx(hProcess_, reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) != 0)
        {
            uintptr_t baseAddr = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
            size_t regionSize = static_cast<size_t>(mbi.RegionSize);
            if (regionSize == 0) break;
            uintptr_t next = baseAddr + regionSize;
            if (next <= address) break;
            address = next;

            if (mbi.State != MEM_COMMIT || mbi.Type != MEM_PRIVATE) continue;
            if ((mbi.Protect & 0xFF) != PAGE_READWRITE || (mbi.Protect & 0x100) != 0) continue;
            if (regionSize > 256ull * 1024 * 1024) continue;

            const size_t chunkBytes = 4 * 1024 * 1024;
            for (size_t off = 0; off < regionSize; off += chunkBytes)
            {
                size_t chunk = std::min(chunkBytes, regionSize - off);
                std::vector<uint8_t> buf;
                if (!ReadBytes(baseAddr + off, chunk, buf)) continue;
                for (size_t j = 0; j + 8 <= chunk; j += 8)
                {
                    if (ReadVal<uint64_t>(buf, j) != static_cast<uint64_t>(vtable)) continue;
                    uintptr_t objAddr = baseAddr + off + j;
                    int64_t posTicks = 0, durTicks = 0;
                    if (ValidatePlayerObject(objAddr, vtable, posTicks, durTicks))
                    {
                        if (durTicks > 0)
                        {
                            sigObject_ = objAddr;
                            sigPosOffset_ = SigPositionOffset;
                            sigDurOffset_ = SigDurationOffset;
                            return true;
                        }
                        if (firstObj == 0) firstObj = objAddr;
                        if (candidateObjs.size() < 8) candidateObjs.push_back(objAddr);
                    }
                }
            }
        }

        if (firstObj == 0) return false;
        for (uintptr_t objAddr : candidateObjs)
        {
            int posOff = -1, durOff = -1;
            if (TryDiscoverFields(objAddr, vtable, posOff, durOff))
            {
                sigObject_ = objAddr;
                sigPosOffset_ = posOff;
                sigDurOffset_ = durOff;
                return true;
            }
        }
        sigObject_ = firstObj;
        sigPosOffset_ = SigPositionOffset;
        sigDurOffset_ = SigDurationOffset;
        return true;
    }

    bool KugouMemoryReader::ValidatePlayerObject(uintptr_t objAddr, uintptr_t vtable,
        int64_t& posTicks, int64_t& durTicks)
    {
        posTicks = 0;
        durTicks = 0;
        std::vector<uint8_t> obj;
        if (!ReadBytes(objAddr, 0x180, obj)) return false;
        if (ReadVal<uint64_t>(obj, 0) != static_cast<uint64_t>(vtable)) return false;
        posTicks = ReadVal<int64_t>(obj, static_cast<size_t>(sigPosOffset_));
        durTicks = ReadVal<int64_t>(obj, static_cast<size_t>(sigDurOffset_));
        if (posTicks < 0 || posTicks > MaxTrackTicks) return false;
        if (durTicks < 0 || durTicks > MaxTrackTicks) return false;
        if (durTicks > 0 && posTicks > durTicks + 5000LL * 10000) return false;
        return true;
    }

    bool KugouMemoryReader::TryDiscoverFields(uintptr_t objAddr, uintptr_t vtable,
        int& posOffset, int& durOffset)
    {
        (void)vtable;
        posOffset = -1;
        durOffset = -1;
        const int size = 0x800;
        std::vector<uint8_t> b1, b2;
        if (!ReadBytes(objAddr, size, b1)) return false;
        int64_t t1 = NowQpc();
        Sleep(150);
        if (!ReadBytes(objAddr, size, b2)) return false;
        int64_t t2 = NowQpc();
        double elapsedMs = (t2 - t1) * 1000.0 / static_cast<double>(QpcFrequency());
        if (elapsedMs <= 30) return false;
        double expectedTicks = elapsedMs * 10000.0;
        double tolerance = std::max(2000.0 * 10000.0, expectedTicks * 0.5);
        for (int off = 8; off + 8 <= size; off += 8)
        {
            int64_t v1 = ReadVal<int64_t>(b1, static_cast<size_t>(off));
            int64_t v2 = ReadVal<int64_t>(b2, static_cast<size_t>(off));
            if (v1 < 0 || v2 < 0 || v1 > MaxTrackTicks || v2 > MaxTrackTicks) continue;
            if (std::fabs(static_cast<double>(v2 - v1) - expectedTicks) < tolerance)
            {
                int64_t bestDur = INT64_MAX;
                for (int doff = 8; doff + 8 <= size; doff += 8)
                {
                    int64_t d1 = ReadVal<int64_t>(b1, static_cast<size_t>(doff));
                    int64_t d2 = ReadVal<int64_t>(b2, static_cast<size_t>(doff));
                    if (d1 != d2) continue;
                    if (d1 < v2 + 1000LL * 10000) continue;
                    if (d1 > MaxTrackTicks) continue;
                    if (d1 < bestDur)
                    {
                        bestDur = d1;
                        durOffset = doff;
                    }
                }
                if (durOffset >= 0)
                {
                    posOffset = off;
                    return true;
                }
                posOffset = -1;
                durOffset = -1;
            }
        }
        return false;
    }

    std::wstring KugouMemoryReader::ReadWindowTitle()
    {
        if (!IsConnected()) return L"";
        if (!hwnd_) hwnd_ = FindMainWindowForPid(pid_);
        if (!hwnd_) return L"";
        wchar_t buf[512]{};
        int len = GetWindowTextW(hwnd_, buf, 512);
        if (len <= 0)
        {
            hwnd_ = FindMainWindowForPid(pid_);
            if (!hwnd_) return L"";
            len = GetWindowTextW(hwnd_, buf, 512);
        }
        return len > 0 ? std::wstring(buf, static_cast<size_t>(len)) : L"";
    }

    std::wstring KugouMemoryReader::ExtractSongName(const std::wstring& windowTitle)
    {
        std::wstring title = Trim(windowTitle);
        const std::wstring suffix = L" - 酷狗音乐";
        if (title.size() >= suffix.size() &&
            title.compare(title.size() - suffix.size(), suffix.size(), suffix) == 0)
        {
            title = Trim(title.substr(0, title.size() - suffix.size()));
        }
        if (title == L"酷狗音乐") return L"";
        return title;
    }

    bool KugouMemoryReader::ReadPointer(uintptr_t address, uintptr_t& value)
    {
        value = 0;
        uintptr_t v = 0;
        SIZE_T read = 0;
        if (!ReadProcessMemory(hProcess_, reinterpret_cast<LPCVOID>(address), &v, sizeof(v), &read) ||
            read != sizeof(v))
            return false;
        if (!IsUserPointer(v)) return false;
        value = v;
        return true;
    }

    bool KugouMemoryReader::ReadInt32(uintptr_t address, int32_t& value)
    {
        value = 0;
        SIZE_T read = 0;
        return ReadProcessMemory(hProcess_, reinterpret_cast<LPCVOID>(address), &value, sizeof(value), &read) &&
            read == sizeof(value);
    }

    bool KugouMemoryReader::ReadInt64(uintptr_t address, int64_t& value)
    {
        value = 0;
        SIZE_T read = 0;
        return ReadProcessMemory(hProcess_, reinterpret_cast<LPCVOID>(address), &value, sizeof(value), &read) &&
            read == sizeof(value);
    }

    void KugouMemoryReader::Dispose()
    {
        if (hProcess_)
        {
            CloseHandle(hProcess_);
            hProcess_ = nullptr;
        }
        hwnd_ = nullptr;
        kugouBase_ = 0;
        kugouSize_ = 0;
        pid_ = 0;
        canSeek_ = false;
        ResetSignature();
    }

    std::wstring KugouMemoryReader::Seek(double positionMs)
    {
        if (!IsConnected()) return L"未连接酷狗进程";
        if (!canSeek_) return L"当前权限不足，无法跳转进度";

        uintptr_t s = 0, a = 0, b = 0, c = 0, d = 0, e = 0, q = 0, m = 0, r = 0;
        if (!ReadPointer(kugouBase_ + RvaGlobalSingleton, s)) return L"读取播放器指针失败";
        if (!ReadPointer(s + OffS_A, a)) return L"读取播放器指针失败";
        if (!ReadPointer(a + OffA_B, b)) return L"读取播放器指针失败";
        if (!ReadPointer(b + OffB_C, c)) return L"读取播放器指针失败";
        if (!ReadPointer(c + OffC_D, d)) return L"读取播放器指针失败";
        if (!ReadPointer(d, e)) return L"读取播放器指针失败";
        if (!ReadPointer(e + OffE_Q, q)) return L"读取播放器指针失败";
        if (!ReadPointer(q + OffQ_M, m)) return L"读取播放器指针失败";
        if (!ReadPointer(m + OffM_R, r)) return L"读取播放器指针失败";

        int32_t durationUnits = 0;
        if (!ReadInt32(r + OffR_Duration, durationUnits)) return L"读取歌曲时长失败";
        double durationMs = durationUnits * 10.0;
        if (durationMs < 1000) return L"当前没有有效播放歌曲";

        double clamped = positionMs;
        if (std::isnan(clamped) || clamped < 0) clamped = 0;
        if (clamped > durationMs) clamped = durationMs;
        int64_t targetTicks = static_cast<int64_t>(std::llround(clamped * 10000.0));

        uintptr_t g = 0, h = 0, hVt = 0, method = 0;
        if (!ReadPointer(kugouBase_ + RvaSeekSingleton, g)) return L"读取音频引擎失败";
        if (!ReadPointer(g + OffG_H, h)) return L"读取音频引擎失败";
        SIZE_T read = 0;
        if (!ReadProcessMemory(hProcess_, reinterpret_cast<LPCVOID>(h), &hVt, sizeof(hVt), &read) ||
            read != sizeof(hVt) || !IsUserPointer(hVt))
            return L"读取音频引擎失败";
        if (!ReadProcessMemory(hProcess_, reinterpret_cast<LPCVOID>(hVt + OffH_SeekMethod), &method,
            sizeof(method), &read) || read != sizeof(method) || !IsUserPointer(method))
            return L"读取跳转方法失败";

        std::vector<uint8_t> stub;
        stub.reserve(64);
        auto pushBytes = [&stub](std::initializer_list<uint8_t> bs)
        {
            stub.insert(stub.end(), bs.begin(), bs.end());
        };
        auto push64 = [&stub](int64_t v)
        {
            uint8_t b[8];
            memcpy(b, &v, 8);
            stub.insert(stub.end(), b, b + 8);
        };
        pushBytes({ 0x48, 0x83, 0xEC, 0x28 });
        pushBytes({ 0x48, 0xB9 });
        push64(static_cast<int64_t>(h));
        pushBytes({ 0x48, 0xBA });
        push64(targetTicks);
        pushBytes({ 0x48, 0xB8 });
        push64(static_cast<int64_t>(method));
        pushBytes({ 0xFF, 0xD0 });
        pushBytes({ 0x48, 0xB9 });
        push64(0x80000000LL);
        pushBytes({ 0x48, 0xFF, 0xC9, 0x75, 0xFB });
        pushBytes({ 0x48, 0x83, 0xC4, 0x28, 0x31, 0xC0, 0xC3 });

        void* remote = VirtualAllocEx(hProcess_, nullptr, stub.size(), MEM_COMMIT | MEM_RESERVE,
            PAGE_EXECUTE_READWRITE);
        if (!remote)
            return L"分配远程内存失败（错误 " + std::to_wstring(GetLastError()) + L"）";
        std::wstring result;
        SIZE_T written = 0;
        if (!WriteProcessMemory(hProcess_, remote, stub.data(), stub.size(), &written) ||
            written != stub.size())
        {
            result = L"写入远程调用代码失败";
        }
        else
        {
            DWORD threadId = 0;
            HANDLE thread = CreateRemoteThread(hProcess_, nullptr, 0,
                reinterpret_cast<LPTHREAD_START_ROUTINE>(remote), nullptr, 0, &threadId);
            if (!thread)
            {
                result = L"创建远程调用线程失败（错误 " + std::to_wstring(GetLastError()) + L"）";
            }
            else
            {
                DWORD wait = WaitForSingleObject(thread, 4000);
                if (wait != WAIT_OBJECT_0)
                {
                    result = L"酷狗跳转调用超时";
                }
                else
                {
                    DWORD code = 0;
                    if (GetExitCodeThread(thread, &code) && code != 0)
                    {
                        wchar_t buf[64]{};
                        swprintf_s(buf, L"酷狗跳转调用异常（0x%08X）", code);
                        result = buf;
                    }
                }
                CloseHandle(thread);
            }
        }
        VirtualFreeEx(hProcess_, remote, 0, MEM_RELEASE);
        return result;
    }
}
