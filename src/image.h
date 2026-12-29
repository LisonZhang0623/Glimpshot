#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <string_view>
#include <vector>

namespace glimpshot {

struct Image {
    int width{};
    int height{};
    // Top-down rows of straight BGRA pixels (0xAARRGGBB on Windows).
    std::vector<std::uint32_t> pixels;

    [[nodiscard]] bool Empty() const noexcept;
};

Image CaptureDesktop(RECT& bounds);
// Captures physical screen coordinates. Returns an empty image if the region no longer fits.
Image CaptureScreenRegion(RECT region);
Image CaptureScreenRegion(RECT region, SIZE outputSize, bool includePointer = false);
Image CropImage(const Image& image, RECT source);
void DrawImage(HDC target, const Image& image, RECT destination);
bool CopyTextToClipboard(HWND owner, std::wstring_view text);
bool CopyImageToClipboard(HWND owner, const Image& image);
Image ReadClipboardImage(HWND owner);
bool SaveImageAsPng(const Image& image, const wchar_t* path);

}  // namespace glimpshot
