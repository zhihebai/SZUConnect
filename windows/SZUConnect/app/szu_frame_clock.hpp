// 动画时钟。跟随桌面合成时钟，每轮至多留一条消息，由界面线程推进动画。
// 比 SetTimer 稳：跟随显示器刷新率，消息不会堆积，静止时线程结束，不占 CPU。
//
//   FrameClock clock;                                       // 窗口的成员
//   clock.start(hwnd, WM_APP + 40);                         // 有动画时调用，重复调用无妨
//   case WM_APP + 40: {                                     // 界面线程
//       const double dt = clock.tick();                     // 距上一帧的秒数，限制在 1–32 毫秒
//       if (!line.step(dt)) clock.stop();                   // 全部静止就停
//       InvalidateRect(hwnd, &线所在的区域, FALSE); return 0; }
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>

#include <algorithm>
#include <atomic>
#include <thread>

namespace szu::design {

class FrameClock {
public:
    FrameClock() { LARGE_INTEGER f; QueryPerformanceFrequency(&f); period_ = 1.0 / static_cast<double>(f.QuadPart); }
    ~FrameClock() { stop(); if (interrupt_) CloseHandle(interrupt_); }
    FrameClock(const FrameClock&) = delete;
    FrameClock& operator=(const FrameClock&) = delete;

    bool running() const noexcept { return run_.load(); }
    bool start(HWND window, UINT message) noexcept {
        if (run_.exchange(true)) return true;
        if (worker_.joinable()) worker_.join();
        last_ = now(); pending_ = false;
        const WPARAM ticket = ++ticket_;
        const auto wait = compositor_clock();
        if (wait && !interrupt_) interrupt_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        const HANDLE cancel = interrupt_ && ResetEvent(interrupt_) ? interrupt_ : nullptr;
        try {
            worker_ = std::thread([this, window, message, ticket, cancel, wait] {
                bool use_clock = cancel && wait;
                while (run_.load()) {
                    if (use_clock) {
                        // Handle 0 interrupts a pending wait. The clock is index 1.
                        // A stalled display must not block the last animation frame.
                        const auto status = wait(1, &cancel, 32);
                        if (!run_.load()) break;
                        if (status != WAIT_OBJECT_0 + 1 && status != WAIT_TIMEOUT) {
                            use_clock = false;
                            continue;
                        }
                    } else if (FAILED(DwmFlush())) Sleep(16);
                    if (!run_.load()) break;
                    if (!pending_.exchange(true) && !PostMessageW(window, message, ticket, 0)) {
                        pending_ = false;
                        if (!IsWindow(window)) break;
                        Sleep(16);
                    }
                }
                run_ = false;
            });
            return true;
        } catch (...) {
            run_ = false;
            return false;
        }
    }
    bool accept(WPARAM ticket) noexcept {
        if (!running() || ticket != ticket_ || !pending_.load()) return false;
        tick();
        return true;
    }
    void stop() {
        run_ = false;
        if (!worker_.joinable()) return;
        if (interrupt_) SetEvent(interrupt_);
        if (worker_.get_id() != std::this_thread::get_id()) worker_.join();
    }
    /// 在消息处理里调用一次。返回这一帧的步长。
    double tick() { pending_ = false; const double t = now(), dt = std::min(0.032, std::max(0.001, t - last_)); last_ = t; return dt; }
    double now() const { LARGE_INTEGER t; QueryPerformanceCounter(&t); return static_cast<double>(t.QuadPart) * period_; }

private:
    using WaitForClock = DWORD (WINAPI*)(UINT, const HANDLE*, DWORD);
    static WaitForClock compositor_clock() noexcept {
        // The entry point is optional on Windows 10. Keep the system module
        // loaded while any window's worker may still be waiting on the clock.
        static const auto function = []() -> WaitForClock {
            const auto module = LoadLibraryExW(L"dcomp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!module) return nullptr;
            return reinterpret_cast<WaitForClock>(GetProcAddress(module, "DCompositionWaitForCompositorClock"));
        }();
        return function;
    }
    HANDLE interrupt_ = nullptr;
    std::atomic<bool> run_{false}, pending_{false};
    std::thread worker_;
    WPARAM ticket_ = 0;
    double period_ = 0, last_ = 0;
};

}  // namespace szu::design
