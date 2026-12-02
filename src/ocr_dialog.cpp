#include "ocr_dialog.h"

#include "dialog_layout.h"
#include "ocr.h"

#include <commctrl.h>

#include <atomic>
#include <string>
#include <utility>
#include <vector>

namespace glimpshot {
namespace {

constexpr int kOcrLanguage = 110;
constexpr int kOcrCopy = 111;
constexpr UINT_PTR kOcrPoll = 2;

struct OcrJob {
    std::shared_ptr<const Image> image;
    std::wstring language;
    bool loadLanguages{};
    std::vector<OcrLanguage> languages;
    OcrResult result{OcrStatus::Failed, {}};
    std::atomic_bool complete{};
};

struct OcrDialogContext {
    std::shared_ptr<const Image> image;
    const wchar_t* title;
    HWND* activeDialog;
    std::shared_ptr<OcrJob> job{};
    std::vector<OcrLanguage> languages{};
    std::wstring text{};
    HWND language{};
    HWND status{};
    HWND output{};
    HWND copy{};
};

DWORD WINAPI RunOcrJob(void* data) {
    const std::unique_ptr<std::shared_ptr<OcrJob>> work(static_cast<std::shared_ptr<OcrJob>*>(data));
    OcrJob& job = **work;
    try {
        if (job.loadLanguages) {
            job.languages = AvailableOcrLanguages();
        }
        job.result = RecognizeText(*job.image, job.language);
    } catch (...) {
        job.result.status = OcrStatus::Failed;
    }
    job.complete.store(true, std::memory_order_release);
    return 0;
}

void StartOcrJob(HWND dialog, OcrDialogContext& context, const std::wstring& language, bool loadLanguages) {
    if (context.job) {
        return;
    }
    context.text.clear();
    SetWindowTextW(context.output, L"");
    EnableWindow(context.copy, FALSE);
    if (SetTimer(dialog, kOcrPoll, 45, nullptr)) {
        try {
            auto job = std::make_shared<OcrJob>();
            job->image = context.image;
            job->language = language;
            job->loadLanguages = loadLanguages;
            auto* work = new std::shared_ptr<OcrJob>(job);
            if (QueueUserWorkItem(RunOcrJob, work, WT_EXECUTELONGFUNCTION)) {
                context.job = std::move(job);
                SetWindowTextW(context.status, L"正在识别…");
                EnableWindow(context.language, FALSE);
                return;
            }
            delete work;
        } catch (...) {
        }
        KillTimer(dialog, kOcrPoll);
    }
    SetWindowTextW(context.status, L"无法开始识别，请重试。");
}

void PresentOcrResult(OcrDialogContext& context, OcrJob& job) {
    if (job.loadLanguages) {
        context.languages = std::move(job.languages);
        for (std::size_t i = 0; i < context.languages.size(); ++i) {
            const auto& language = context.languages[i];
            const LRESULT item = SendMessageW(context.language, CB_ADDSTRING, 0,
                reinterpret_cast<LPARAM>(language.name.c_str()));
            if (item >= 0) {
                SendMessageW(context.language, CB_SETITEMDATA, static_cast<WPARAM>(item), static_cast<LPARAM>(i + 1));
            }
        }
    }
    EnableWindow(context.language, !context.languages.empty());
    const wchar_t* message = L"识别失败。请重试。";
    switch (job.result.status) {
    case OcrStatus::Success:
        context.text = std::move(job.result.text);
        SetWindowTextW(context.output, context.text.c_str());
        EnableWindow(context.copy, !context.text.empty());
        message = L"";
        break;
    case OcrStatus::NoText:
        message = L"图像中没有识别到文字。";
        break;
    case OcrStatus::NoLanguages:
        message = L"请在 Windows 语言设置中安装对应语言的 OCR 语言包。";
        break;
    case OcrStatus::Unavailable:
        message = L"当前系统无法启动 Windows 文字识别。";
        break;
    case OcrStatus::Failed:
        break;
    }
    SetWindowTextW(context.status, message);
}

LRESULT CALLBACK OcrOutputProc(HWND edit, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    if (message == WM_KEYDOWN && wParam == 'A' && GetKeyState(VK_CONTROL) < 0) {
        SendMessageW(edit, EM_SETSEL, 0, -1);
        return 0;
    }
    return DefSubclassProc(edit, message, wParam, lParam);
}

INT_PTR CALLBACK OcrDialogProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        auto& context = *reinterpret_cast<OcrDialogContext*>(lParam);
        if (context.activeDialog) *context.activeDialog = dialog;
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        SetWindowTextW(dialog, context.title);
        const HWND label = AddDialogControl(dialog, 0, L"STATIC", L"识别语言(&L)", 0,
                                           {8, 12, 62, 25}, -1);
        context.language = AddDialogControl(dialog, 0, L"COMBOBOX", L"",
            WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, {66, 8, 220, 108}, kOcrLanguage);
        context.status = AddDialogControl(dialog, 0, L"STATIC", L"", 0, {8, 30, 312, 44}, -1);
        context.output = AddDialogControl(dialog, WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
            {8, 46, 312, 176}, -1);
        context.copy = AddDialogControl(dialog, 0, L"BUTTON", L"复制全文(&C)", WS_TABSTOP,
                                        {181, 184, 251, 201}, kOcrCopy);
        const HWND close = AddDialogControl(dialog, 0, L"BUTTON", L"关闭", WS_TABSTOP | BS_DEFPUSHBUTTON,
                                            {259, 184, 312, 201}, IDCANCEL);
        if (!label || !context.language || !context.status || !context.output || !context.copy || !close) {
            EndDialog(dialog, -1);
            return TRUE;
        }
        const LRESULT automatic = SendMessageW(context.language, CB_ADDSTRING, 0,
                                               reinterpret_cast<LPARAM>(L"自动（按系统语言）"));
        if (automatic == CB_ERR || automatic == CB_ERRSPACE) {
            EndDialog(dialog, -1);
            return TRUE;
        }
        SendMessageW(context.language, CB_SETITEMDATA, static_cast<WPARAM>(automatic), 0);
        SendMessageW(context.language, CB_SETCURSEL, static_cast<WPARAM>(automatic), 0);
        SetWindowSubclass(context.output, OcrOutputProc, 1, 0);
        EnableWindow(context.copy, FALSE);
        SetFocus(close);
        StartOcrJob(dialog, context, {}, true);
        return FALSE;
    }
    auto* context = reinterpret_cast<OcrDialogContext*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!context) {
        return FALSE;
    }
    if (message == WM_TIMER && wParam == kOcrPoll) {
        if (context->job && context->job->complete.load(std::memory_order_acquire)) {
            KillTimer(dialog, kOcrPoll);
            const auto job = std::move(context->job);
            PresentOcrResult(*context, *job);
        }
        return TRUE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wParam) == IDCANCEL)) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (message == WM_COMMAND && LOWORD(wParam) == kOcrCopy && HIWORD(wParam) == BN_CLICKED) {
        if (!context->job && !context->text.empty()) {
            SetWindowTextW(context->status, CopyTextToClipboard(dialog, context->text)
                ? L"已复制到剪贴板。" : L"暂时无法写入剪贴板。请重试。");
        }
        return TRUE;
    }
    if (message == WM_COMMAND && LOWORD(wParam) == kOcrLanguage &&
        (HIWORD(wParam) == CBN_SELENDOK || (HIWORD(wParam) == CBN_SELCHANGE &&
         !SendMessageW(context->language, CB_GETDROPPEDSTATE, 0, 0)))) {
        const LRESULT item = SendMessageW(context->language, CB_GETCURSEL, 0, 0);
        const LRESULT data = item < 0 ? CB_ERR :
            SendMessageW(context->language, CB_GETITEMDATA, static_cast<WPARAM>(item), 0);
        if (data >= 0 && static_cast<std::size_t>(data) <= context->languages.size()) {
            if (data == 0) {
                StartOcrJob(dialog, *context, {}, false);
            } else {
                StartOcrJob(dialog, *context, context->languages[data - 1].tag, false);
            }
        }
        return TRUE;
    }
    return FALSE;
}

}  // namespace

bool ShowOcrDialog(HWND owner, std::shared_ptr<const Image> image, const wchar_t* title, HWND* activeDialog) {
    if (!image || image->Empty()) {
        return false;
    }
    OcrDialogContext context{std::move(image), title, activeDialog};
    const auto result = RunModalDialog(owner, OcrDialogProc, reinterpret_cast<LPARAM>(&context), 320, 209);
    if (activeDialog) *activeDialog = nullptr;
    return result != -1;
}

}  // namespace glimpshot
