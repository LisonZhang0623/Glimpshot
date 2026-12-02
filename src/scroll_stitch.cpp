#include "scroll_stitch.h"

#include <algorithm>
#include <array>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace glimpshot {
namespace {

constexpr std::size_t kMaxFramePixels = 64u * 1024u * 1024u / sizeof(std::uint32_t);
constexpr std::size_t kMaxResultPixels = 128u * 1024u * 1024u / sizeof(std::uint32_t);
constexpr int kMaxResultHeight = 48'000;
constexpr int kMinimumWidth = 32;
constexpr int kMinimumHeight = 48;
constexpr int kMaxFrameHeight = 8192;
constexpr int kSampleCount = 96;
constexpr std::size_t kRareRowLimit = 8;
constexpr int kCandidateLimit = 24;

using RowSignature = std::uint64_t;

struct RowPositions {
    std::array<int, kRareRowLimit> rows{};
    std::size_t count{};

    void Add(int row) {
        if (count < rows.size()) {
            rows[count++] = row;
        } else {
            count = rows.size() + 1;
        }
    }
};

struct RowPair {
    RowPositions previous;
    RowPositions current;
};

struct Votes {
    int anchors{};
    int distinct{};
    int lastBucket{};
};

struct Match {
    ScrollStitchStatus status{ScrollStitchStatus::NoOverlap};
    int shift{};
    int footer{};
};

std::vector<RowSignature> ReadRows(const Image& image) {
    // Ignore a slim margin to keep changing scrollbar thumbs out of the match.
    const int margin = std::min(16, image.width / 10);
    const int sampleWidth = image.width - 2 * margin;
    const int samples = std::min(kSampleCount, sampleWidth);
    std::array<int, kSampleCount> offsets{};
    for (int index = 0; index < samples; ++index) {
        offsets[index] = margin + ((2 * index + 1) * sampleWidth) / (2 * samples);
    }

    std::vector<RowSignature> rows(image.height);
    for (int row = 0; row < image.height; ++row) {
        const auto* pixels = image.pixels.data() + static_cast<std::size_t>(row) * image.width;
        RowSignature hash = 14695981039346656037ull;
        for (int index = 0; index < samples; ++index) {
            hash ^= pixels[offsets[index]] & 0x00f8f8f8u;
            hash *= 1099511628211ull;
        }
        rows[row] = hash;
    }
    return rows;
}

std::vector<Votes> OffsetVotes(const std::vector<RowSignature>& previous,
                               const std::vector<RowSignature>& current,
                               int top, int bottom, int maxShift) {
    std::unordered_map<RowSignature, RowPair> positions;
    positions.reserve(static_cast<std::size_t>(bottom - top));
    for (int row = top; row < bottom; ++row) {
        positions[previous[row]].previous.Add(row);
        positions[current[row]].current.Add(row);
    }

    std::vector<Votes> votes(static_cast<std::size_t>(maxShift) + 1);
    int bucket = 0;
    for (const auto& position : positions) {
        const auto& [oldRows, newRows] = position.second;
        if (oldRows.count > kRareRowLimit || newRows.count > kRareRowLimit) {
            continue;
        }
        ++bucket;
        for (std::size_t oldIndex = 0; oldIndex < oldRows.count; ++oldIndex) {
            for (std::size_t newIndex = 0; newIndex < newRows.count; ++newIndex) {
                const int shift = oldRows.rows[oldIndex] - newRows.rows[newIndex];
                if (shift <= 0 || shift > maxShift) {
                    continue;
                }
                auto& vote = votes[shift];
                ++vote.anchors;
                if (vote.lastBucket != bucket) {
                    ++vote.distinct;
                    vote.lastBucket = bucket;
                }
            }
        }
    }
    return votes;
}

bool RowsAgree(const Image& previous, int oldRow, const Image& current, int newRow) {
    const int margin = std::min(16, previous.width / 10);
    const int sampleWidth = previous.width - 2 * margin;
    const int samples = std::min(kSampleCount, sampleWidth);
    const auto* oldPixels = previous.pixels.data() + static_cast<std::size_t>(oldRow) * previous.width;
    const auto* newPixels = current.pixels.data() + static_cast<std::size_t>(newRow) * current.width;
    int matched = 0;
    for (int sample = 0; sample < samples; ++sample) {
        const int x = margin + ((sample + 1) * sampleWidth) / (samples + 1);
        const auto a = oldPixels[x];
        const auto b = newPixels[x];
        const auto similar = [a, b](unsigned shift) {
            const int first = static_cast<int>((a >> shift) & 0xffu);
            const int second = static_cast<int>((b >> shift) & 0xffu);
            return first - second >= -4 && first - second <= 4;
        };
        matched += similar(0) && similar(8) && similar(16);
    }
    return matched * 100 >= samples * 96;
}

Match FindMatch(const Image& previous, const Image& current, std::optional<int> retainedFooter) {
    const auto oldRows = ReadRows(previous);
    const auto newRows = ReadRows(current);
    int top = 0;
    while (top < previous.height && oldRows[top] == newRows[top] && RowsAgree(previous, top, current, top)) {
        ++top;
    }
    if (top == previous.height) {
        return {ScrollStitchStatus::Unchanged};
    }

    int observedFooter = 0;
    for (int row = previous.height - 1; row > top && oldRows[row] == newRows[row] &&
         RowsAgree(previous, row, current, row); --row) {
        ++observedFooter;
    }
    const int stableFooter = retainedFooter.value_or(observedFooter);
    const int bottom = previous.height - stableFooter;
    const int movingBottom = previous.height - std::min(stableFooter, observedFooter);
    const int minOverlap = std::max(24, previous.height / 4);
    const int maxShift = bottom - top - minOverlap;
    if (maxShift <= 0) {
        return {ScrollStitchStatus::NoOverlap};
    }

    const auto votes = OffsetVotes(oldRows, newRows, top, bottom, maxShift);
    int candidates = 0;
    int bestShift = 0;
    double best = 0;
    double second = 0;
    for (int shift = 1; shift <= maxShift; ++shift) {
        if (votes[shift].anchors < 8 || votes[shift].distinct < 5) {
            continue;
        }
        if (++candidates > kCandidateLimit) {
            return {ScrollStitchStatus::Ambiguous};
        }
        const int overlap = bottom - top - shift;
        int matches = 0;
        for (int row = top; row < bottom - shift; ++row) {
            if (oldRows[row + shift] == newRows[row] && RowsAgree(previous, row + shift, current, row)) {
                ++matches;
            }
        }
        const double quality = static_cast<double>(matches) / overlap;
        if (quality < 0.92) {
            continue;
        }
        // A previous pair can share blank rows near its bottom even though they scroll.
        // Release those rows only if they now align with the old document at this offset.
        bool releasedRowsAgree = true;
        for (int row = bottom; row < movingBottom; ++row) {
            if (!RowsAgree(previous, row, current, row - shift)) {
                releasedRowsAgree = false;
                break;
            }
        }
        if (!releasedRowsAgree) {
            continue;
        }
        if (quality > best) {
            second = best;
            best = quality;
            bestShift = shift;
        } else {
            second = std::max(second, quality);
        }
    }
    if (!bestShift) {
        return {ScrollStitchStatus::NoOverlap};
    }
    if (best - second < 0.035) {
        return {ScrollStitchStatus::Ambiguous};
    }
    return {ScrollStitchStatus::Added, bestShift, std::min(stableFooter, observedFooter)};
}

}  // namespace

bool ScrollStitcher::CanStart(const Image& frame) noexcept {
    return !frame.Empty() && frame.width >= kMinimumWidth && frame.height >= kMinimumHeight &&
           frame.height <= kMaxFrameHeight && frame.pixels.size() <= kMaxFramePixels;
}

ScrollStitcher::ScrollStitcher(Image firstFrame) : previous_(std::move(firstFrame)) {}

const Image& ScrollStitcher::Result() const noexcept {
    return HasScrolled() ? stitched_ : previous_;
}

bool ScrollStitcher::HasScrolled() const noexcept {
    return !stitched_.pixels.empty();
}

ScrollStitchStatus ScrollStitcher::AddFrame(Image frame) {
    if (!CanStart(previous_) || frame.Empty() ||
        frame.width != previous_.width || frame.height != previous_.height) {
        return ScrollStitchStatus::InvalidFrame;
    }
    const auto match = FindMatch(previous_, frame, footerHeight_);
    if (match.status != ScrollStitchStatus::Added) {
        return match.status;
    }

    const std::size_t width = static_cast<std::size_t>(frame.width);
    const std::size_t height = static_cast<std::size_t>(Result().height) + match.shift;
    const std::size_t limit = std::min(kMaxResultPixels, width * kMaxResultHeight);
    const std::size_t newPixels = width * height;
    if (newPixels > limit) {
        return ScrollStitchStatus::Limit;
    }
    const std::size_t footerPixels = width * match.footer;
    const std::size_t patchStart = (static_cast<std::size_t>(frame.height) - match.shift - match.footer) * width;
    const auto patch = frame.pixels.begin() + static_cast<std::ptrdiff_t>(patchStart);
    const std::size_t oldCapacity = stitched_.pixels.capacity();
    if (oldCapacity < newPixels) {
        // Reserve before editing the old image, so allocation failure preserves everything already captured.
        stitched_.pixels.reserve(std::min(limit, std::max(newPixels, oldCapacity + oldCapacity / 2)));
    }
    if (HasScrolled()) {
        stitched_.pixels.resize(stitched_.pixels.size() - footerPixels);
    } else {
        const auto prefixEnd = previous_.pixels.end() - static_cast<std::ptrdiff_t>(footerPixels);
        stitched_.pixels.insert(stitched_.pixels.end(), previous_.pixels.begin(), prefixEnd);
    }
    stitched_.pixels.insert(stitched_.pixels.end(), patch, frame.pixels.end());
    stitched_.width = frame.width;
    stitched_.height = static_cast<int>(height);
    footerHeight_ = match.footer;
    previous_ = std::move(frame);
    return ScrollStitchStatus::Added;
}

}  // namespace glimpshot
