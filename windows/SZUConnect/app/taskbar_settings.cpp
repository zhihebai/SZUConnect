#include "taskbar_settings.hpp"
#include "tray_snapshot.hpp"

#include <windows.h>
#include <objbase.h>
#include <UIAutomation.h>
#include <wrl/client.h>

#include <atomic>
#include <string>
#include <string_view>

namespace szu::app {
namespace {
using Microsoft::WRL::ComPtr;
using Element = ComPtr<IUIAutomationElement>;
std::atomic_flag navigating = ATOMIC_FLAG_INIT;

constexpr wchar_t tray_path[] = L"Control Panel\\NotifyIconSettings";

std::wstring icon_key(bool refresh = false) {
    wchar_t path[1024]{};
    const auto n = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (!n || n >= ARRAYSIZE(path)) return {};
    tray_snapshot::Key list;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, tray_path, 0,
                      KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE, &list.handle) != ERROR_SUCCESS) return {};
    auto match = tray_snapshot::find(list.handle, path);
    if (refresh && !match.empty())
        tray_snapshot::refresh(list.handle, match.c_str(), path, GetModuleHandleW(nullptr));
    return match;
}

bool is_settings(HWND window) {
    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t path[MAX_PATH]{}, windows[MAX_PATH]{};
    DWORD length = ARRAYSIZE(path);
    const BOOL found = QueryFullProcessImageNameW(process, 0, path, &length);
    CloseHandle(process);
    const auto n = GetWindowsDirectoryW(windows, ARRAYSIZE(windows));
    return found && n && n < ARRAYSIZE(windows) &&
        _wcsicmp(path, (std::wstring(windows) + L"\\ImmersiveControlPanel\\SystemSettings.exe").c_str()) == 0;
}

Element find(IUIAutomation* automation, IUIAutomationElement* parent, PROPERTYID property,
             const wchar_t* text, TreeScope scope = TreeScope_Descendants) {
    VARIANT value{};
    value.vt = VT_BSTR;
    value.bstrVal = SysAllocString(text);
    ComPtr<IUIAutomationCondition> condition;
    const auto hr = automation->CreatePropertyCondition(property, value, &condition);
    VariantClear(&value);
    Element item;
    if (SUCCEEDED(hr) && condition) parent->FindFirst(scope, condition.Get(), &item);
    return item;
}

bool reveal(IUIAutomation* automation, HWND frame, HWND settings, const std::wstring& target) {
    Element page;
    if (FAILED(automation->ElementFromHandle(settings, &page)) || !page) return false;
    const auto active = [&] { return frame == GetForegroundWindow() && IsWindowVisible(settings); };
    if (!find(automation, page.Get(), UIA_AutomationIdPropertyId, L"SystemSettings_DesktopTaskbar_Search_EntityItem")) return false;
    Element group;
    for (auto title : {L"其他系统托盘图标", L"Other system tray icons", L"其他系統匣圖示", L"Taskbar corner overflow", L"任务栏角溢出"}) {
        group = find(automation, page.Get(), UIA_NamePropertyId, title);
        if (group) break;
    }
    if (!group || !active()) return false;
    auto header = find(automation, group.Get(), UIA_ClassNamePropertyId, L"ExpanderToggleButton", TreeScope_Children);
    ComPtr<IUIAutomationExpandCollapsePattern> panel;
    ExpandCollapseState state{};
    if (!header || FAILED(header->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, IID_PPV_ARGS(&panel))) ||
        !panel || FAILED(panel->get_CurrentExpandCollapseState(&state)) || !active()) return false;
    if (state == ExpandCollapseState_Collapsed && FAILED(panel->Expand())) return false;
    // Only expand and scroll. Never invoke the system toggle, even when the row is already visible.
    for (int tick = 0; active() && tick < 18; ++tick) {
        auto item = target.empty() ? header : find(automation, group.Get(), UIA_AutomationIdPropertyId, target.c_str());
        if (item && active()) {
            ComPtr<IUIAutomationScrollItemPattern> scroll;
            if (SUCCEEDED(item->GetCurrentPatternAs(UIA_ScrollItemPatternId, IID_PPV_ARGS(&scroll))) && scroll && active()) {
                scroll->ScrollIntoView();
                Sleep(120);
                BOOL hidden = TRUE;
                if (!active()) return true;
                if (SUCCEEDED(item->get_CurrentIsOffscreen(&hidden)) && !hidden) {
                    if (!target.empty() && active()) item->SetFocus();
                    return true;
                }
            }
        }
        Sleep(80);
    }
    return true;
}

void navigate() {
    ComPtr<IUIAutomation> automation;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation8, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation)))) return;
    ComPtr<IUIAutomation2> options;
    if (SUCCEEDED(automation.As(&options))) {
        options->put_ConnectionTimeout(700);
        options->put_TransactionTimeout(700);
    }
    const auto key = icon_key();
    const auto target = key.empty() ? std::wstring{} : L"SystemSettings_DesktopTaskbar_SystemTrayAppListItem" + key + L"_ToggleSwitch";
    HWND seen{};
    const auto until = GetTickCount64() + 4200;
    while (GetTickCount64() < until) {
        Sleep(100);
        const auto frame = GetForegroundWindow();
        if (seen && frame != seen) return;
        if (!frame) continue;
        HWND pane = FindWindowExW(frame, nullptr, L"Windows.UI.Core.CoreWindow", nullptr);
        if (!pane) pane = frame;
        if (!IsWindowVisible(pane) || !is_settings(pane)) continue;
        seen = frame;
        if (reveal(automation.Get(), frame, pane, target)) return;
    }
}

void CALLBACK follow_settings(PTP_CALLBACK_INSTANCE, void*) noexcept {
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        try { navigate(); } catch (...) { /* The taskbar settings page remains available. */ }
        CoUninitialize();
    }
    navigating.clear();
}
} // namespace

void refresh_taskbar_icon() noexcept {
    try { icon_key(true); } catch (...) { /* A shell cache miss must not interrupt startup. */ }
}

void reveal_taskbar_icon() {
    if (!navigating.test_and_set() && !TrySubmitThreadpoolCallback(follow_settings, nullptr, nullptr))
        navigating.clear();
}
} // namespace szu::app
