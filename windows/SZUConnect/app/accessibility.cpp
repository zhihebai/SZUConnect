#include "accessibility.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <map>
#include <new>
#include <vector>

#include "szu/win/text.hpp"

#pragma comment(lib, "uiautomationcore.lib")
#pragma comment(lib, "oleaut32.lib")

namespace szu::app {
struct AccessHostLifetime {
    AccessHost* host;
    std::uint64_t generation = 0;
    int layer = 0;
    std::map<std::string, std::uint64_t> runtime_ids{};
    std::uint64_t next_runtime_id = 1;
};
namespace {
#ifdef SZU_VIEW_TESTING
std::size_t accessible_list_builds = 0;
#endif

bool exposed(const Widget& w, int top) {
    return w.layer == top && w.role != Role::none && w.role != Role::field &&
        (!w.name.empty() || !w.text.empty());
}

D2D1_RECT_F clipped_rect(const AccessHost& host, const Widget& w) {
    if (!host.host_interactive()) return {};
    const auto& scene = host.host_scene();
    auto r = scene.visible_rect(w);
    if (scene.menu) {
        // A flyout anchored below the pointer can be shorter than its layout.
        // Report only the portion of the translated row that is already on screen.
        RECT client{};
        if (w.look.alpha <= .004f || !GetClientRect(host.host_window(), &client)) return {};
        const auto scale = host.host_scale();
        r.left = std::max(0.f, r.left + w.look.dx);
        r.right = std::min(client.right / scale, r.right + w.look.dx);
        r.top = std::max(0.f, r.top + w.look.dy);
        r.bottom = std::min(client.bottom / scale, r.bottom + w.look.dy);
    } else if (!scene.dialog) {
        if (w.look.alpha <= .004f || (w.action && !w.look.readable(w.rect.bottom))) return {};
        r.left += w.look.dx;
        r.right += w.look.dx;
        r.bottom = std::min(r.bottom + w.look.dy, r.top - w.rect.top + w.look.clip_bottom);
        r.top += w.look.dy;
    }
    if (w.scrolls) {
        const auto view = scene.viewport(w);
        r.left = std::max(r.left, view.left);
        r.top = std::max(r.top, view.top);
        r.right = std::min(r.right, view.right);
        r.bottom = std::min(r.bottom, view.bottom);
    }
    if (r.left >= r.right || r.top >= r.bottom) return {};
    if (w.layer > 0 && w.layer == scene.top_layer()) {
        if (scene.sheet_opacity() < .8f) return {};
        return scene.sheet_bounds(r);
    }
    return r;
}

std::vector<const Widget*> accessible(const Scene& scene) {
#ifdef SZU_VIEW_TESTING
    ++accessible_list_builds;
#endif
    std::vector<const Widget*> out;
    const int top = scene.top_layer();
    for (const Widget& w : scene.widgets)
        if (exposed(w, top)) out.push_back(&w);
    return out;
}

// Anonymous labels use their index among accessible widgets in this scene.
std::string key_of(const Scene& scene, const Widget* target) {
    if (!target->id.empty()) return target->id;
    int index = 0;
    for (const Widget& w : scene.widgets) {
        if (!exposed(w, scene.top_layer())) continue;
        if (&w == target) return "auto." + std::to_string(index);
        ++index;
    }
    return {};
}

const Widget* resolve(const Scene& scene, const std::string& key) {
    if (key.rfind("auto.", 0) == 0) {
        const char* first = key.data() + 5;
        const char* last = key.data() + key.size();
        std::size_t wanted = 0;
        const auto parsed = std::from_chars(first, last, wanted);
        if (parsed.ec != std::errc{} || parsed.ptr != last || (last - first > 1 && *first == '0')) return nullptr;
        std::size_t index = 0;
        for (const Widget& w : scene.widgets) {
            if (!exposed(w, scene.top_layer())) continue;
            if (index == wanted) return w.id.empty() ? &w : nullptr;
            ++index;
        }
        return nullptr;
    }
    for (auto w = scene.widgets.rbegin(); w != scene.widgets.rend(); ++w)
        if (w->id == key && exposed(*w, scene.top_layer())) return &*w;
    return nullptr;
}

void set_bstr(VARIANT* v, const std::wstring& text) {
    v->vt = VT_BSTR;
    v->bstrVal = SysAllocString(text.c_str());
}
void set_bool(VARIANT* v, bool flag) {
    v->vt = VT_BOOL;
    v->boolVal = flag ? VARIANT_TRUE : VARIANT_FALSE;
}
void set_int(VARIANT* v, int value) {
    v->vt = VT_I4;
    v->lVal = value;
}

class RootProvider;

// 下拉框的当前项属于单选列表。普通命令只在确有勾选标志时报告勾选，
// 不能把同一菜单里的“退出”等命令误报成未选中的开关。
bool menu_choice(const Widget& w) { return w.role == Role::menu_item && w.group == "combo"; }
bool menu_check(const Widget& w) { return w.role == Role::menu_item && w.checked && w.group != "combo"; }

class NodeProvider final : public IRawElementProviderSimple,
                           public IRawElementProviderFragment,
                           public IInvokeProvider,
                           public IToggleProvider,
                           public ISelectionItemProvider {
public:
    NodeProvider(std::shared_ptr<AccessHostLifetime> state, IRawElementProviderFragmentRoot* root, std::string key) : state_(std::move(state)), root_(root), key_(std::move(key)) {
        generation_ = state_->generation;
        layer_ = state_->host ? state_->host->host_scene().top_layer() : -1;
        root_->AddRef();
    }
    ~NodeProvider() { root_->Release(); }

    // IUnknown
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs_); }
    IFACEMETHODIMP_(ULONG) Release() override {
        const ULONG r = InterlockedDecrement(&refs_);
        if (r == 0) delete this;
        return r;
    }
    IFACEMETHODIMP QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple)) *out = static_cast<IRawElementProviderSimple*>(this);
        else if (riid == __uuidof(IRawElementProviderFragment)) *out = static_cast<IRawElementProviderFragment*>(this);
        else if (riid == __uuidof(IInvokeProvider)) *out = static_cast<IInvokeProvider*>(this);
        else if (riid == __uuidof(IToggleProvider)) *out = static_cast<IToggleProvider*>(this);
        else if (riid == __uuidof(ISelectionItemProvider)) *out = static_cast<ISelectionItemProvider*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }

    // IRawElementProviderSimple
    IFACEMETHODIMP get_ProviderOptions(ProviderOptions* options) override {
        *options = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
        return S_OK;
    }
    IFACEMETHODIMP GetPatternProvider(PATTERNID pattern, IUnknown** out) override {
        *out = nullptr;
        const Widget* w = widget();
        if (!w) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
        if (pattern == UIA_InvokePatternId && (w->role == Role::button || w->role == Role::link || w->role == Role::menu_item) && w->action)
            *out = static_cast<IInvokeProvider*>(this);
        else if (pattern == UIA_TogglePatternId && (w->role == Role::toggle || menu_check(*w)))
            *out = static_cast<IToggleProvider*>(this);
        else if (pattern == UIA_SelectionItemPatternId && (w->role == Role::radio || w->role == Role::tab || menu_choice(*w)))
            *out = static_cast<ISelectionItemProvider*>(this);
        if (*out) AddRef();
        return S_OK;
    }
    IFACEMETHODIMP GetPropertyValue(PROPERTYID property, VARIANT* v) override {
        v->vt = VT_EMPTY;
        const Widget* w = widget();
        if (!w) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
        switch (property) {
            case UIA_NamePropertyId: set_bstr(v, w->name.empty() ? w->text : w->name); break;
            case UIA_AutomationIdPropertyId: set_bstr(v, win::widen(key_)); break;
            case UIA_HelpTextPropertyId:
                if (!w->detail.empty()) set_bstr(v, w->detail);
                break;
            case UIA_SelectionItemIsSelectedPropertyId:
                if (menu_choice(*w)) set_bool(v, w->checked);
                break;
            case UIA_ToggleToggleStatePropertyId:
                if (menu_check(*w)) set_int(v, ToggleState_On);
                break;
            case UIA_ControlTypePropertyId: {
                int type = UIA_TextControlTypeId;
                switch (w->role) {
                    case Role::button: type = UIA_ButtonControlTypeId; break;
                    case Role::link: type = UIA_HyperlinkControlTypeId; break;
                    case Role::toggle: type = UIA_CheckBoxControlTypeId; break;
                    case Role::radio: type = UIA_RadioButtonControlTypeId; break;
                    case Role::tab: type = UIA_TabItemControlTypeId; break;
                    case Role::menu_item: type = UIA_MenuItemControlTypeId; break;
                    default: break;
                }
                set_int(v, type);
                break;
            }
            case UIA_IsKeyboardFocusablePropertyId: set_bool(v, w->focusable && w->enabled && state_->host->host_interactive()); break;
            case UIA_HasKeyboardFocusPropertyId:
                set_bool(v, w->enabled && w->focusable && state_->host->host_interactive() &&
                    !w->id.empty() && state_->host->host_focus() == w->id);
                break;
            case UIA_IsEnabledPropertyId: set_bool(v, w->enabled && state_->host->host_interactive()); break;
            case UIA_IsOffscreenPropertyId: {
                const auto rect = clipped_rect(*state_->host, *w);
                set_bool(v, rect.left >= rect.right || rect.top >= rect.bottom);
                break;
            }
            case UIA_IsControlElementPropertyId:
            case UIA_IsContentElementPropertyId: set_bool(v, true); break;
            case UIA_LiveSettingPropertyId:
                if (w->live) set_int(v, Polite);
                break;
            case UIA_FrameworkIdPropertyId: set_bstr(v, L"SZUConnect"); break;
            default: break;
        }
        return S_OK;
    }
    IFACEMETHODIMP get_HostRawElementProvider(IRawElementProviderSimple** out) override {
        *out = nullptr;
        return S_OK;
    }

    // IRawElementProviderFragment
    IFACEMETHODIMP Navigate(NavigateDirection direction, IRawElementProviderFragment** out) override;
    IFACEMETHODIMP GetRuntimeId(SAFEARRAY** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (!widget()) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
        std::uint64_t id = 0;
        try {
            auto [item, added] = state_->runtime_ids.try_emplace(key_, state_->next_runtime_id);
            if (added) ++state_->next_runtime_id;
            id = item->second;
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        }
        LONG ids[] = {UiaAppendRuntimeId, static_cast<LONG>(id >> 32), static_cast<LONG>(id)};
        SAFEARRAY* array = SafeArrayCreateVector(VT_I4, 0, 3);
        if (!array) return E_OUTOFMEMORY;
        for (LONG i = 0; i < 3; ++i) {
            const HRESULT result = SafeArrayPutElement(array, &i, &ids[i]);
            if (FAILED(result)) { SafeArrayDestroy(array); return result; }
        }
        *out = array;
        return S_OK;
    }
    IFACEMETHODIMP get_BoundingRectangle(UiaRect* out) override {
        *out = UiaRect{};
        const Widget* w = widget();
        if (!w) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
        const auto r = clipped_rect(*state_->host, *w);
        if (r.left >= r.right || r.top >= r.bottom) return S_OK;
        const float s = state_->host->host_scale();
        POINT origin{};
        ClientToScreen(state_->host->host_window(), &origin);
        out->left = origin.x + static_cast<double>(r.left) * s;
        out->top = origin.y + static_cast<double>(r.top) * s;
        out->width = (r.right - r.left) * s;
        out->height = (r.bottom - r.top) * s;
        return S_OK;
    }
    IFACEMETHODIMP GetEmbeddedFragmentRoots(SAFEARRAY** out) override {
        *out = nullptr;
        return S_OK;
    }
    IFACEMETHODIMP SetFocus() override {
        const Widget* w = widget();
        if (!w) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
        if (!state_->host->host_interactive() || !w->enabled) return static_cast<HRESULT>(UIA_E_ELEMENTNOTENABLED);
        if (!w->focusable || w->id.empty()) return static_cast<HRESULT>(UIA_E_INVALIDOPERATION);
        state_->host->host_set_focus(key_);
        return S_OK;
    }
    IFACEMETHODIMP get_FragmentRoot(IRawElementProviderFragmentRoot** out) override {
        *out = root_;
        root_->AddRef();
        return S_OK;
    }

    // Patterns
    IFACEMETHODIMP Invoke() override { return activate(); }
    IFACEMETHODIMP Toggle() override { return activate(); }
    IFACEMETHODIMP get_ToggleState(ToggleState* state) override {
        const Widget* w = widget();
        if (!w) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
        *state = w->checked ? ToggleState_On : ToggleState_Off;
        return S_OK;
    }
    IFACEMETHODIMP Select() override { return activate(); }
    IFACEMETHODIMP AddToSelection() override { return activate(); }
    IFACEMETHODIMP RemoveFromSelection() override { return static_cast<HRESULT>(UIA_E_INVALIDOPERATION); }
    IFACEMETHODIMP get_IsSelected(BOOL* selected) override {
        const Widget* w = widget();
        if (!w) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
        *selected = w->checked ? TRUE : FALSE;
        return S_OK;
    }
    IFACEMETHODIMP get_SelectionContainer(IRawElementProviderSimple** out) override {
        *out = nullptr;
        return S_OK;
    }

private:
    bool current() const {
        return state_->host && state_->generation == generation_ && state_->host->host_scene().top_layer() == layer_;
    }
    const Widget* widget() const { return current() ? resolve(state_->host->host_scene(), key_) : nullptr; }
    HRESULT activate() {
        const Widget* w = widget();
        if (!w) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
        if (!state_->host->host_interactive() || !w->enabled || !w->action || w->id.empty())
            return static_cast<HRESULT>(UIA_E_ELEMENTNOTENABLED);
        const auto& scene = state_->host->host_scene();
        if (!scene.menu && !scene.dialog && !w->look.readable(w->rect.bottom))
            return static_cast<HRESULT>(UIA_E_ELEMENTNOTENABLED);
        state_->host->host_activate(key_);
        return S_OK;
    }
    LONG refs_ = 1;
    std::shared_ptr<AccessHostLifetime> state_;
    IRawElementProviderFragmentRoot* root_;
    std::string key_;
    std::uint64_t generation_;
    int layer_;
};

class RootProvider final : public IRawElementProviderSimple, public IRawElementProviderFragment, public IRawElementProviderFragmentRoot {
public:
    explicit RootProvider(std::shared_ptr<AccessHostLifetime> state) : state_(std::move(state)) {}

    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs_); }
    IFACEMETHODIMP_(ULONG) Release() override {
        const ULONG r = InterlockedDecrement(&refs_);
        if (r == 0) delete this;
        return r;
    }
    IFACEMETHODIMP QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple)) *out = static_cast<IRawElementProviderSimple*>(this);
        else if (riid == __uuidof(IRawElementProviderFragment)) *out = static_cast<IRawElementProviderFragment*>(this);
        else if (riid == __uuidof(IRawElementProviderFragmentRoot)) *out = static_cast<IRawElementProviderFragmentRoot*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }

    IFACEMETHODIMP get_ProviderOptions(ProviderOptions* options) override {
        *options = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
        return S_OK;
    }
    IFACEMETHODIMP GetPatternProvider(PATTERNID, IUnknown** out) override {
        *out = nullptr;
        return S_OK;
    }
    IFACEMETHODIMP GetPropertyValue(PROPERTYID property, VARIANT* v) override {
        v->vt = VT_EMPTY;
        if (!state_->host) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
        if (property == UIA_NamePropertyId) {
            wchar_t title[256]{};
            GetWindowTextW(state_->host->host_window(), title, 256);
            set_bstr(v, title);
        } else if (property == UIA_AutomationIdPropertyId) set_bstr(v, state_->host->host_automation_id());
        return S_OK;
    }
    IFACEMETHODIMP get_HostRawElementProvider(IRawElementProviderSimple** out) override {
        if (!state_->host) { *out = nullptr; return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE); }
        return UiaHostProviderFromHwnd(state_->host->host_window(), out);
    }

    IFACEMETHODIMP Navigate(NavigateDirection direction, IRawElementProviderFragment** out) override {
        *out = nullptr;
        if (direction != NavigateDirection_FirstChild && direction != NavigateDirection_LastChild) return S_OK;
        if (!state_->host) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
        // A retained HWND root survives hiding. Do not issue child providers
        // from its last scene while the host is unavailable.
        if (!state_->host->host_interactive()) return S_OK;
        const auto items = accessible(state_->host->host_scene());
        if (items.empty()) return S_OK;
        const Widget* target = direction == NavigateDirection_FirstChild ? items.front() : items.back();
        *out = new NodeProvider(state_, this, key_of(state_->host->host_scene(), target));
        return S_OK;
    }
    IFACEMETHODIMP GetRuntimeId(SAFEARRAY** out) override {
        *out = nullptr;  // the HWND host supplies the root's runtime id
        return S_OK;
    }
    IFACEMETHODIMP get_BoundingRectangle(UiaRect* out) override {
        *out = UiaRect{};  // provided by the HWND host
        return S_OK;
    }
    IFACEMETHODIMP GetEmbeddedFragmentRoots(SAFEARRAY** out) override {
        *out = nullptr;
        return S_OK;
    }
    IFACEMETHODIMP SetFocus() override {
        if (!state_->host) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
        if (!state_->host->host_interactive()) return static_cast<HRESULT>(UIA_E_ELEMENTNOTENABLED);
        ::SetFocus(state_->host->host_window());
        return S_OK;
    }
    IFACEMETHODIMP get_FragmentRoot(IRawElementProviderFragmentRoot** out) override {
        *out = this;
        AddRef();
        return S_OK;
    }

    IFACEMETHODIMP ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** out) override {
        *out = nullptr;
        if (!state_->host) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
        if (!state_->host->host_interactive()) return S_OK;
        POINT origin{};
        ClientToScreen(state_->host->host_window(), &origin);
        const float s = state_->host->host_scale();
        const float dx = static_cast<float>((x - origin.x) / s), dy = static_cast<float>((y - origin.y) / s);
        const Scene& scene = state_->host->host_scene();
        if (scene.menu) {
            RECT client{};
            if (!GetClientRect(state_->host->host_window(), &client) || dx < 0 || dy < 0 ||
                dx >= client.right / s || dy >= client.bottom / s) return S_OK;
        }
        if (const auto* hit = scene.hit(dx, dy); hit && exposed(*hit, scene.top_layer())) {
            *out = new NodeProvider(state_, this, key_of(scene, hit));
            return S_OK;
        }
        for (auto it = scene.widgets.rbegin(); it != scene.widgets.rend(); ++it) {
            if (!exposed(*it, scene.top_layer())) continue;
            const auto r = clipped_rect(*state_->host, *it);
            if (dx >= r.left && dx < r.right && dy >= r.top && dy < r.bottom) {
                *out = new NodeProvider(state_, this, key_of(scene, &*it));
                return S_OK;
            }
        }
        *out = this;
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP GetFocus(IRawElementProviderFragment** out) override {
        *out = nullptr;
        if (!state_->host) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
        if (!state_->host->host_interactive()) return S_OK;
        const std::string id = state_->host->host_focus();
        const auto* focused = id.empty() ? nullptr : resolve(state_->host->host_scene(), id);
        if (focused && focused->enabled && focused->focusable) *out = new NodeProvider(state_, this, id);
        return S_OK;
    }

private:
    LONG refs_ = 1;
    std::shared_ptr<AccessHostLifetime> state_;
};

IFACEMETHODIMP NodeProvider::Navigate(NavigateDirection direction, IRawElementProviderFragment** out) {
    *out = nullptr;
    if (!current()) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
    if (!state_->host->host_interactive()) return S_OK;
    if (direction == NavigateDirection_Parent) {
        return root_->QueryInterface(__uuidof(IRawElementProviderFragment), reinterpret_cast<void**>(out));
    }
    if (direction != NavigateDirection_NextSibling && direction != NavigateDirection_PreviousSibling) return S_OK;
    const Scene& scene = state_->host->host_scene();
    const auto* item = resolve(scene, key_);
    if (!item) return static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
    const bool next = direction == NavigateDirection_NextSibling;
    const auto* end = next ? &scene.widgets.back() : &scene.widgets.front();
    while (item != end) {
        item += next ? 1 : -1;
        if (!exposed(*item, layer_)) continue;
        *out = new NodeProvider(state_, root_, key_of(scene, item));
        break;
    }
    return S_OK;
}

}  // namespace

Accessibility::Accessibility(AccessHost& host) : state_(std::make_shared<AccessHostLifetime>(AccessHostLifetime{&host})) {}

Accessibility::~Accessibility() { disconnect(); }
#ifdef SZU_VIEW_TESTING
IRawElementProviderFragment* Accessibility::root_for_testing() { return new RootProvider(state_); }
std::size_t Accessibility::runtime_ids_for_testing() const { return state_->runtime_ids.size(); }
std::size_t accessible_list_builds_for_testing() { return accessible_list_builds; }
void reset_accessible_list_builds_for_testing() { accessible_list_builds = 0; }
#endif

bool Accessibility::verify_retained_provider_disconnect() {
    auto state = std::make_shared<AccessHostLifetime>(AccessHostLifetime{state_->host});
    auto* root = new RootProvider(state);
    auto* node = new NodeProvider(state, root, "status.headline");
    state->host = nullptr;
    VARIANT value{};
    const bool ok = root->GetPropertyValue(UIA_NamePropertyId, &value) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE) &&
        node->GetPropertyValue(UIA_NamePropertyId, &value) == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE) &&
        node->Invoke() == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
    node->Release(); root->Release();
    return ok;
}

IRawElementProviderFragment* Accessibility::retained_node_for_smoke(const std::string& id) {
    if (!state_->host || !state_->host->host_interactive() || !resolve(state_->host->host_scene(), id)) return nullptr;
    auto* root = new RootProvider(state_);
    auto* node = new NodeProvider(state_, root, id);
    root->Release();
    return node;
}

void Accessibility::disconnect() {
    state_->host = nullptr; // retained root/node COM references can no longer reach a destroyed window
    state_->runtime_ids.clear();
    if (root_) {
        UiaDisconnectProvider(root_);
        root_->Release();
        root_ = nullptr;
    }
}

LRESULT Accessibility::on_get_object(WPARAM wparam, LPARAM lparam) {
    if (!state_->host) return 0;
    if (static_cast<long>(lparam) != static_cast<long>(UiaRootObjectId)) return 0;
    if (!root_) root_ = new RootProvider(state_);
    return UiaReturnRawElementProvider(state_->host->host_window(), wparam, lparam, root_);
}

void Accessibility::focus_changed(const std::string& id) {
    if (!root_ || id.empty() || !UiaClientsAreListening() || !state_->host || !state_->host->host_interactive()) return;
    const auto* w = resolve(state_->host->host_scene(), id);
    if (!w || !w->enabled || !w->focusable) return;
    IRawElementProviderFragmentRoot* fragment_root = nullptr;
    if (FAILED(root_->QueryInterface(__uuidof(IRawElementProviderFragmentRoot), reinterpret_cast<void**>(&fragment_root)))) return;
    auto* node = new NodeProvider(state_, fragment_root, id);
    UiaRaiseAutomationEvent(node, UIA_AutomationFocusChangedEventId);
    node->Release();
    fragment_root->Release();
}

void Accessibility::raise(EVENTID event) {
    if (root_ && UiaClientsAreListening()) UiaRaiseAutomationEvent(root_, event);
}

void Accessibility::invalidate_nodes() {
    ++state_->generation;
    state_->runtime_ids.clear();
}

void Accessibility::structure_changed() {
    if (!state_->host) return;
    const int layer = state_->host->host_scene().top_layer();
    if (state_->layer != layer) {
        state_->layer = layer;
        invalidate_nodes();
    }
    if (!root_ || !UiaClientsAreListening()) return;
    UiaRaiseStructureChangedEvent(root_, StructureChangeType_ChildrenInvalidated, nullptr, 0);
}

void Accessibility::live_region(const std::string& id) {
    if (!root_ || id.empty() || !UiaClientsAreListening() || !state_->host ||
        !state_->host->host_interactive() || !resolve(state_->host->host_scene(), id)) return;
    IRawElementProviderFragmentRoot* fragment_root = nullptr;
    if (FAILED(root_->QueryInterface(__uuidof(IRawElementProviderFragmentRoot), reinterpret_cast<void**>(&fragment_root)))) return;
    auto* node = new NodeProvider(state_, fragment_root, id);
    UiaRaiseAutomationEvent(node, UIA_LiveRegionChangedEventId);
    node->Release();
    fragment_root->Release();
}

}  // namespace szu::app
