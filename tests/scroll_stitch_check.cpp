#include "scroll_stitch.h"

#include <cstdlib>
#include <iostream>
#include <utility>
#include <vector>

namespace {

using glimpshot::Image;
using glimpshot::ScrollStitcher;
using glimpshot::ScrollStitchStatus;

void Require(bool condition, const char* failure) {
    if (!condition) {
        std::cerr << failure << '\n';
        std::exit(EXIT_FAILURE);
    }
}

std::uint32_t Pixel(int x, int y) {
    auto value = static_cast<std::uint32_t>(x) * 0x9e3779b9u + static_cast<std::uint32_t>(y) * 0x85ebca6bu;
    value = (value ^ (value >> 16u)) * 0x7feb352du;
    value = (value ^ (value >> 15u)) * 0x846ca68bu;
    return 0xff000000u | ((value ^ (value >> 16u)) & 0x00ffffffu);
}

template <class DocumentPixel>
Image Frame(int width, int height, int offset, int header, int footer, DocumentPixel document) {
    Image image{width, height, {}};
    image.pixels.reserve(static_cast<std::size_t>(width) * height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            if (y < header) {
                image.pixels.push_back(Pixel(x, -32 + y));
            } else if (y >= height - footer) {
                image.pixels.push_back(Pixel(x, -64 + (y - (height - footer))));
            } else {
                image.pixels.push_back(document(x, y - header + offset));
            }
        }
    }
    return image;
}

bool SameImage(const Image& a, const Image& b) {
    return a.width == b.width && a.height == b.height && a.pixels == b.pixels;
}

}  // namespace

int main() {
    constexpr int width = 97;
    constexpr int height = 156;
    constexpr int header = 18;
    constexpr int footer = 13;
    ScrollStitcher fixedBars(Frame(width, height, 0, header, footer, Pixel));
    Require(fixedBars.AddFrame(Frame(width, height, 0, header, footer, Pixel)) == ScrollStitchStatus::Unchanged,
            "stationary frame appended");
    Require(fixedBars.AddFrame(Frame(width, height, 32, header, footer, Pixel)) == ScrollStitchStatus::Added,
            "fixed header/footer frame did not append");
    Require(fixedBars.AddFrame(Frame(width, height, 61, header, footer, Pixel)) == ScrollStitchStatus::Added,
            "second valid frame did not append");
    const auto expected = Frame(width, height + 61, 0, header, footer, Pixel);
    Require(SameImage(fixedBars.Result(), expected), "output duplicated the fixed header/footer or body");
    Require(fixedBars.AddFrame(Frame(width, height, 29, header, footer, Pixel)) != ScrollStitchStatus::Added,
            "upward frame appended");
    Require(fixedBars.AddFrame(Frame(width, height, 220, header, footer, Pixel)) != ScrollStitchStatus::Added,
            "frame with no overlap appended");
    auto changedFooter = Frame(width, height, 78, header, footer, Pixel);
    for (int x = 0; x < width; ++x) {
        changedFooter.pixels[static_cast<std::size_t>(height - 1) * width + x] = Pixel(x, -123);
    }
    Require(fixedBars.AddFrame(std::move(changedFooter)) != ScrollStitchStatus::Added &&
            SameImage(fixedBars.Result(), expected), "changing an actual footer modified the accepted image");

    constexpr int whiteHeight = 100;
    const auto whiteTail = [](int x, int y) {
        return (y >= 94 && y < 100) || (y >= 120 && y < 126) ? 0xffffffffu : Pixel(x, y);
    };
    ScrollStitcher blankEnd(Frame(width, whiteHeight, 0, 0, 0, whiteTail));
    Require(blankEnd.AddFrame(Frame(width, whiteHeight, 26, 0, 0, whiteTail)) == ScrollStitchStatus::Added,
            "first pair of frames ending in blank rows did not append");
    Require(blankEnd.AddFrame(Frame(width, whiteHeight, 47, 0, 0, whiteTail)) == ScrollStitchStatus::Added,
            "blank rows were incorrectly treated as a permanent footer");
    Require(SameImage(blankEnd.Result(), Frame(width, whiteHeight + 47, 0, 0, 0, whiteTail)),
            "stitching after a blank bottom corrupted the document");

    const auto repeated = [](int x, int y) { return Pixel(x, y % 20); };
    ScrollStitcher ambiguous(Frame(width, 120, 0, 0, 0, repeated));
    Require(ambiguous.AddFrame(Frame(width, 120, 7, 0, 0, repeated)) == ScrollStitchStatus::Ambiguous &&
            !ambiguous.HasScrolled(), "repeated rows were incorrectly accepted");
    Require(ambiguous.AddFrame(Frame(width + 1, 120, 7, 0, 0, repeated)) == ScrollStitchStatus::InvalidFrame,
            "different frame dimensions were not rejected");

    ScrollStitcher bounded(Frame(32, 128, 0, 0, 0, Pixel));
    for (int offset = 80; offset <= 48'000; offset += 80) {
        const auto result = bounded.AddFrame(Frame(32, 128, offset, 0, 0, Pixel));
        if (offset + 128 > 48'000) {
            Require(result == ScrollStitchStatus::Limit && bounded.Result().height == offset - 80 + 128,
                    "height limit discarded or extended the accepted image");
            break;
        }
        Require(result == ScrollStitchStatus::Added, "height limit triggered before the bound");
    }
    std::cout << "Passed: directional stitching, fixed bars, transient white bottom, ambiguity and length limit.\n";
}
