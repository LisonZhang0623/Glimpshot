#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <optional>
#include <string>
#include <vector>

namespace glimpshot {

struct Image;

enum class Tool { Select, Rectangle, Arrow, Pen, Highlight, Text, Mosaic, Redact, Step };

struct Annotation {
    Tool tool{};
    POINT from{};
    POINT to{};
    std::vector<POINT> points;
    std::wstring text;
    std::optional<COLORREF> color{};
    unsigned step{};
};

std::optional<COLORREF> DefaultAnnotationColor(Tool tool) noexcept;

// Translate canvas coordinates by offset and respect the caller's clip region.
// Text is top-left anchored at from. Pen and Highlight use points as the stroke.
bool DrawAnnotation(HDC target, const Annotation& annotation, POINT offset);
bool RenderAnnotations(Image& image, const std::vector<Annotation>& marks);

}  // namespace glimpshot
