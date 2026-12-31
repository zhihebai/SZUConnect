#pragma once

#include "../app/accessibility.hpp"
#include <initializer_list>
#include <wrl/client.h>

namespace szu::app {

inline bool hidden_access_locked(IRawElementProviderFragment* old_node, Accessibility& access,
                                 const std::string& visible_id) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IRawElementProviderFragmentRoot> tree;
    ComPtr<IRawElementProviderFragment> root, found;
    if (!old_node || FAILED(old_node->get_FragmentRoot(tree.GetAddressOf())) || !tree ||
        FAILED(tree.As(&root)) || !root) return false;

    constexpr auto stale = static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE);
    if (old_node->SetFocus() != stale ||
        old_node->Navigate(NavigateDirection_NextSibling, found.GetAddressOf()) != stale || found ||
        root->SetFocus() != static_cast<HRESULT>(UIA_E_ELEMENTNOTENABLED)) return false;
    for (const auto direction : {NavigateDirection_FirstChild, NavigateDirection_LastChild}) {
        if (FAILED(root->Navigate(direction, found.GetAddressOf())) || found) return false;
    }
    if (FAILED(tree->GetFocus(found.GetAddressOf())) || found ||
        FAILED(tree->ElementProviderFromPoint(0, 0, found.GetAddressOf())) || found) return false;
    found.Attach(access.retained_node_for_smoke(visible_id));
    return !found;
}

inline bool restored_access_renewed(IRawElementProviderFragment* old_node) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IRawElementProviderFragmentRoot> tree;
    ComPtr<IRawElementProviderFragment> root, first;
    if (!old_node || FAILED(old_node->get_FragmentRoot(tree.GetAddressOf())) || !tree ||
        FAILED(tree.As(&root)) || !root) return false;
    return old_node->SetFocus() == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE) &&
           SUCCEEDED(root->Navigate(NavigateDirection_FirstChild, first.GetAddressOf())) && first;
}

}  // namespace szu::app
