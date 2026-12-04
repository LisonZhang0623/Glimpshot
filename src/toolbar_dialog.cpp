#include "toolbar_dialog.h"

#include "resources.h"

#include <commctrl.h>
#include <utility>

namespace glimpshot {
namespace {

void UpdateMoveButtons(HWND dialog, HWND list) {
    const int current = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    EnableWindow(GetDlgItem(dialog, IDC_TOOLBAR_UP), current > 0);
    EnableWindow(GetDlgItem(dialog, IDC_TOOLBAR_DOWN), current >= 0 && current + 1 < ListView_GetItemCount(list));
}

bool PopulateToolbar(HWND dialog, HWND list, const ToolbarLayout& layout, int selected) {
    ListView_DeleteAllItems(list);
    for (std::size_t index = 0; index < layout.order.size(); ++index) {
        const auto action = layout.order[index];
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(index);
        item.pszText = const_cast<wchar_t*>(ToolbarActionLabel(action));
        if (ListView_InsertItem(list, &item) < 0) return false;
        ListView_SetCheckState(list, item.iItem, layout.visible[static_cast<std::size_t>(action)]);
    }
    ListView_SetItemState(list, selected, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(list, selected, FALSE);
    UpdateMoveButtons(dialog, list);
    return true;
}

void ReadVisibility(HWND list, ToolbarLayout& layout) {
    for (std::size_t index = 0; index < layout.order.size(); ++index) {
        layout.visible[static_cast<std::size_t>(layout.order[index])] =
            ListView_GetCheckState(list, static_cast<int>(index)) != FALSE;
    }
}

INT_PTR CALLBACK ToolbarDialog(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    const HWND list = GetDlgItem(dialog, IDC_TOOLBAR_ACTIONS);
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        const auto& draft = *reinterpret_cast<const ToolbarLayout*>(lParam);
        if (!list) {
            EndDialog(dialog, -1);
            return TRUE;
        }
        ListView_SetExtendedListViewStyle(list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        RECT bounds{};
        GetClientRect(list, &bounds);
        LVCOLUMNW column{};
        column.mask = LVCF_WIDTH;
        column.cx = bounds.right - GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(dialog));
        if (ListView_InsertColumn(list, 0, &column) < 0 || !PopulateToolbar(dialog, list, draft, 0)) {
            EndDialog(dialog, -1);
        }
        return TRUE;
    }
    if (message == WM_NOTIFY && wParam == IDC_TOOLBAR_ACTIONS &&
        reinterpret_cast<const NMHDR*>(lParam)->code == LVN_ITEMCHANGED) {
        UpdateMoveButtons(dialog, list);
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    auto* draft = reinterpret_cast<ToolbarLayout*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!draft) return FALSE;
    switch (LOWORD(wParam)) {
    case IDC_TOOLBAR_UP:
    case IDC_TOOLBAR_DOWN: {
        const int current = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        const int target = current + (LOWORD(wParam) == IDC_TOOLBAR_UP ? -1 : 1);
        if (current >= 0 && target >= 0 && target < ListView_GetItemCount(list)) {
            // Change the row order while leaving visibility attached to each action.
            ReadVisibility(list, *draft);
            std::swap(draft->order[current], draft->order[target]);
            if (!PopulateToolbar(dialog, list, *draft, target)) EndDialog(dialog, -1);
        }
        return TRUE;
    }
    case IDC_TOOLBAR_RESET:
        *draft = kDefaultToolbarLayout;
        if (!PopulateToolbar(dialog, list, *draft, 0)) EndDialog(dialog, -1);
        return TRUE;
    case IDOK:
        ReadVisibility(list, *draft);
        EndDialog(dialog, IDOK);
        return TRUE;
    case IDCANCEL:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

} // namespace

INT_PTR EditToolbarLayout(HWND owner, ToolbarLayout& layout) {
    auto draft = layout;
    const INT_PTR result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_TOOLBAR_LAYOUT),
                                           owner, ToolbarDialog, reinterpret_cast<LPARAM>(&draft));
    if (result == IDOK) layout = draft;
    return result;
}

} // namespace glimpshot
