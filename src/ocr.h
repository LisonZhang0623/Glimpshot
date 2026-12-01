#pragma once

#include <string>
#include <vector>

namespace glimpshot {

struct Image;

struct OcrLanguage {
    std::wstring tag;
    std::wstring name;
};

enum class OcrStatus { Success, NoText, NoLanguages, Unavailable, Failed };

struct OcrResult {
    OcrStatus status{OcrStatus::Failed};
    std::wstring text;
};

[[nodiscard]] std::vector<OcrLanguage> AvailableOcrLanguages();

// Run on a background thread. An empty tag uses a supported user-profile language.
[[nodiscard]] OcrResult RecognizeText(const Image& image, const std::wstring& languageTag);

}  // namespace glimpshot
