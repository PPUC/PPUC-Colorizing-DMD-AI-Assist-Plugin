#include "Analysis.h"

#include <algorithm>
#include <set>
#include <string>

namespace aiassist {

namespace {

// The most frequent color of a histogram; false when it is empty.
bool mostFrequent(const std::map<uint16_t, uint32_t>& counts, uint16_t& color)
{
    uint32_t best = 0;
    for (const auto& [value, count] : counts) {
        if (count > best) {
            best = count;
            color = value;
        }
    }
    return best > 0;
}

}  // namespace

// ---- Colorize a set of static frames ---------------------------------------------------------

CarryResult carryColors(const Plane<uint8_t>& referenceOriginal,
                        const Plane<uint16_t>& referenceColorized,
                        const Plane<uint8_t>& targetOriginal,
                        const Plane<uint16_t>& targetColorized, const CarryChoices& choices)
{
    CarryResult result;
    const uint32_t width = referenceColorized.width;
    const uint32_t height = referenceColorized.height;
    if (referenceOriginal.empty() || referenceOriginal.width != targetOriginal.width ||
        referenceOriginal.height != targetOriginal.height || targetColorized.width != width ||
        targetColorized.height != height || width % referenceOriginal.width ||
        height % referenceOriginal.height || referenceColorized.empty()) {
        return result;
    }
    const uint32_t sx = width / referenceOriginal.width;
    const uint32_t sy = height / referenceOriginal.height;
    const auto shadeOf = [&](const Plane<uint8_t>& original, uint32_t x, uint32_t y) {
        return original.at(x / sx, y / sy);
    };

    // The reference's colors per shade, over all of it, for Leftover::Nearby.
    std::map<uint8_t, std::map<uint16_t, uint32_t>> anywhere;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            ++anywhere[shadeOf(referenceOriginal, x, y)][referenceColorized.at(x, y)];
        }
    }

    result.pixels = targetColorized.pixels;
    result.write.assign(result.pixels.size(), 0);
    result.leftoverMask.assign(result.pixels.size(), 0);
    const int radiusX = choices.radius * static_cast<int>(sx);
    const int radiusY = choices.radius * static_cast<int>(sy);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * width + x;
            const uint8_t shade = shadeOf(targetOriginal, x, y);
            uint16_t color = targetColorized.pixels[index];
            bool resolved = true;
            if (shadeOf(referenceOriginal, x, y) == shade) {
                color = referenceColorized.at(x, y);
                ++result.same;
            } else {
                ++result.leftover;
                result.leftoverMask[index] = 1;
                resolved = false;
                if (choices.leftover == Leftover::Colors) {
                    const auto found = choices.shadeColors.find(shade);
                    if (found != choices.shadeColors.end()) {
                        color = found->second;
                        resolved = true;
                    }
                } else if (choices.leftover == Leftover::Nearby) {
                    std::map<uint16_t, uint32_t> near;
                    const int x0 = std::max(0, static_cast<int>(x) - radiusX);
                    const int x1 = std::min(static_cast<int>(width) - 1, static_cast<int>(x) + radiusX);
                    const int y0 = std::max(0, static_cast<int>(y) - radiusY);
                    const int y1 = std::min(static_cast<int>(height) - 1, static_cast<int>(y) + radiusY);
                    for (int ny = y0; ny <= y1; ++ny) {
                        for (int nx = x0; nx <= x1; ++nx) {
                            if (shadeOf(referenceOriginal, static_cast<uint32_t>(nx),
                                        static_cast<uint32_t>(ny)) == shade) {
                                ++near[referenceColorized.at(static_cast<uint32_t>(nx),
                                                             static_cast<uint32_t>(ny))];
                            }
                        }
                    }
                    resolved = mostFrequent(near, color);
                    if (!resolved) {
                        const auto found = anywhere.find(shade);
                        resolved = found != anywhere.end() && mostFrequent(found->second, color);
                    }
                }
                if (!resolved) {
                    color = targetColorized.pixels[index];
                    ++result.unresolved;
                }
            }
            if (color != targetColorized.pixels[index]) {
                result.pixels[index] = color;
                result.write[index] = 1;
            }
        }
    }
    return result;
}

// ---- Identify dynamic parts ------------------------------------------------------------------

std::vector<VaryingRegion> varyingRegions(const std::vector<Plane<uint8_t>>& originals, int gap)
{
    std::vector<VaryingRegion> regions;
    if (originals.size() < 2) {
        return regions;
    }
    const uint32_t width = originals.front().width;
    const uint32_t height = originals.front().height;
    const std::size_t size = static_cast<std::size_t>(width) * height;
    std::vector<uint8_t> varies(size, 0);
    for (const Plane<uint8_t>& original : originals) {
        if (original.pixels.size() != size) {
            return regions;
        }
        for (std::size_t index = 0; index < size; ++index) {
            varies[index] |= original.pixels[index] != originals.front().pixels[index] ? 1 : 0;
        }
    }

    // Varying pixels within gap of each other are one region.
    std::vector<int> label(size, -1);
    int next = 0;
    for (std::size_t start = 0; start < size; ++start) {
        if (!varies[start] || label[start] >= 0) {
            continue;
        }
        VaryingRegion region;
        region.x0 = static_cast<int>(width);
        region.y0 = static_cast<int>(height);
        std::vector<std::size_t> stack{start};
        label[start] = next;
        while (!stack.empty()) {
            const std::size_t index = stack.back();
            stack.pop_back();
            const int x = static_cast<int>(index % width);
            const int y = static_cast<int>(index / width);
            region.x0 = std::min(region.x0, x);
            region.y0 = std::min(region.y0, y);
            region.x1 = std::max(region.x1, x + 1);
            region.y1 = std::max(region.y1, y + 1);
            ++region.varying;
            for (int ny = std::max(0, y - gap - 1); ny <= std::min<int>(height - 1, y + gap + 1);
                 ++ny) {
                for (int nx = std::max(0, x - gap - 1); nx <= std::min<int>(width - 1, x + gap + 1);
                     ++nx) {
                    const std::size_t other = static_cast<std::size_t>(ny) * width + nx;
                    if (varies[other] && label[other] < 0) {
                        label[other] = next;
                        stack.push_back(other);
                    }
                }
            }
        }
        ++next;

        // Its contents across the frames, and whether they grow to the left.
        // Strings, not vectors, as keys: GCC 13 warns falsely about comparing vectors of bytes.
        std::set<std::string> contents;
        std::set<int> leftmost;
        std::set<int> rightmost;
        for (const Plane<uint8_t>& original : originals) {
            std::string content;
            int left = region.x1;
            int right = -1;
            for (int y = region.y0; y < region.y1; ++y) {
                for (int x = region.x0; x < region.x1; ++x) {
                    const uint8_t shade = original.at(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                    content.push_back(static_cast<char>(shade));
                    if (shade) {
                        left = std::min(left, x);
                        right = std::max(right, x);
                    }
                }
            }
            contents.insert(std::move(content));
            if (right >= 0) {
                leftmost.insert(left);
                rightmost.insert(right);
            }
        }
        region.contents = static_cast<uint32_t>(contents.size());
        region.growsLeft = leftmost.size() > 1 && rightmost.size() == 1;
        regions.push_back(region);
    }
    std::sort(regions.begin(), regions.end(), [](const VaryingRegion& a, const VaryingRegion& b) {
        return (a.x1 - a.x0) * (a.y1 - a.y0) > (b.x1 - b.x0) * (b.y1 - b.y0);
    });
    return regions;
}

// ---- Identify possible sprites ---------------------------------------------------------------

std::vector<SpriteCandidate> spriteCandidates(const std::vector<Plane<uint8_t>>& originals,
                                              uint32_t minPixels, uint32_t minFrames,
                                              uint32_t minPositions)
{
    // Each pattern (its size and shades) with where it was found.
    // Keyed by the pattern's size and shades as a string (see varyingRegions).
    std::map<std::string, SpriteCandidate> found;
    for (uint32_t frame = 0; frame < originals.size(); ++frame) {
        const Plane<uint8_t>& original = originals[frame];
        const uint32_t width = original.width;
        const uint32_t height = original.height;
        std::vector<uint8_t> seen(original.pixels.size(), 0);
        for (std::size_t start = 0; start < original.pixels.size(); ++start) {
            if (!original.pixels[start] || seen[start]) {
                continue;
            }
            std::vector<std::size_t> pixels;
            std::vector<std::size_t> stack{start};
            seen[start] = 1;
            int x0 = static_cast<int>(width);
            int y0 = static_cast<int>(height);
            int x1 = 0;
            int y1 = 0;
            while (!stack.empty()) {
                const std::size_t index = stack.back();
                stack.pop_back();
                pixels.push_back(index);
                const int x = static_cast<int>(index % width);
                const int y = static_cast<int>(index / width);
                x0 = std::min(x0, x);
                y0 = std::min(y0, y);
                x1 = std::max(x1, x + 1);
                y1 = std::max(y1, y + 1);
                for (int ny = std::max(0, y - 1); ny <= std::min<int>(height - 1, y + 1); ++ny) {
                    for (int nx = std::max(0, x - 1); nx <= std::min<int>(width - 1, x + 1); ++nx) {
                        const std::size_t other = static_cast<std::size_t>(ny) * width + nx;
                        if (original.pixels[other] && !seen[other]) {
                            seen[other] = 1;
                            stack.push_back(other);
                        }
                    }
                }
            }
            if (pixels.size() < minPixels) {
                continue;
            }
            const uint32_t w = static_cast<uint32_t>(x1 - x0);
            const uint32_t h = static_cast<uint32_t>(y1 - y0);
            // A pattern as wide or high as the frame is the frame's picture, no sprite.
            if (w >= width || h >= height) {
                continue;
            }
            std::vector<uint8_t> shades(static_cast<std::size_t>(w) * h, 0);
            for (std::size_t index : pixels) {
                const uint32_t x = static_cast<uint32_t>(index % width) - static_cast<uint32_t>(x0);
                const uint32_t y = static_cast<uint32_t>(index / width) - static_cast<uint32_t>(y0);
                shades[static_cast<std::size_t>(y) * w + x] = original.pixels[index];
            }
            std::string key{static_cast<char>(w), static_cast<char>(w >> 8), static_cast<char>(h)};
            key.append(shades.begin(), shades.end());
            SpriteCandidate& candidate = found[key];
            candidate.width = w;
            candidate.height = h;
            candidate.shades = std::move(shades);
            candidate.places.push_back({frame, x0, y0});
        }
    }

    std::vector<SpriteCandidate> candidates;
    for (auto& [key, candidate] : found) {
        std::set<std::pair<int, int>> positions;
        std::set<uint32_t> frames;
        for (const SpriteCandidate::Place& place : candidate.places) {
            positions.insert({place.x, place.y});
            frames.insert(place.frame);
        }
        candidate.positions = static_cast<uint32_t>(positions.size());
        candidate.frames = static_cast<uint32_t>(frames.size());
        if (candidate.frames >= minFrames && candidate.positions >= minPositions) {
            candidates.push_back(std::move(candidate));
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const SpriteCandidate& a, const SpriteCandidate& b) {
                  if (a.frames != b.frames) {
                      return a.frames > b.frames;
                  }
                  return a.width * a.height > b.width * b.height;
              });
    return candidates;
}

// ---- Optimize masks for reuse ----------------------------------------------------------------

bool equalUnder(const Plane<uint8_t>& a, const Plane<uint8_t>& b,
                const std::vector<uint8_t>& ignored, bool shape)
{
    if (a.pixels.size() != b.pixels.size()) {
        return false;
    }
    for (std::size_t index = 0; index < a.pixels.size(); ++index) {
        if (index < ignored.size() && ignored[index]) {
            continue;
        }
        const bool same = shape ? (a.pixels[index] != 0) == (b.pixels[index] != 0)
                                : a.pixels[index] == b.pixels[index];
        if (!same) {
            return false;
        }
    }
    return true;
}

std::vector<MaskMerge> maskMerges(const Snapshot& snapshot, double minSimilarity, uint32_t limit)
{
    const std::size_t masks = snapshot.comparisonMasks.size();
    std::vector<std::vector<uint32_t>> users(masks);
    for (uint32_t frame = 0; frame < snapshot.frames.size(); ++frame) {
        const uint32_t mask = snapshot.frames[frame].comparisonMask;
        if (mask < masks) {
            users[mask].push_back(frame);
        }
    }

    // The pairs worth checking: used masks that ignore much the same.
    std::vector<MaskMerge> pairs;
    for (uint32_t a = 0; a < masks; ++a) {
        for (uint32_t b = a + 1; b < masks; ++b) {
            const auto& ma = snapshot.comparisonMasks[a].pixels;
            const auto& mb = snapshot.comparisonMasks[b].pixels;
            if (users[a].empty() || users[b].empty() || ma.size() != mb.size()) {
                continue;
            }
            uint32_t both = 0;
            uint32_t either = 0;
            uint32_t onlyA = 0;
            uint32_t onlyB = 0;
            for (std::size_t index = 0; index < ma.size(); ++index) {
                both += ma[index] && mb[index] ? 1 : 0;
                either += ma[index] || mb[index] ? 1 : 0;
                onlyA += ma[index] && !mb[index] ? 1 : 0;
                onlyB += mb[index] && !ma[index] ? 1 : 0;
            }
            const double similarity = either ? static_cast<double>(both) / either : 1.0;
            if (similarity < minSimilarity && onlyA && onlyB) {
                continue;
            }
            MaskMerge merge;
            // The mask that already ignores more is kept, so the fewest frames change.
            const bool keepA = onlyA >= onlyB;
            merge.keep = keepA ? a : b;
            merge.drop = keepA ? b : a;
            merge.similarity = similarity;
            merge.frames = users[a];
            merge.frames.insert(merge.frames.end(), users[b].begin(), users[b].end());
            std::sort(merge.frames.begin(), merge.frames.end());
            pairs.push_back(std::move(merge));
        }
    }
    std::sort(pairs.begin(), pairs.end(), [](const MaskMerge& x, const MaskMerge& y) {
        return x.similarity > y.similarity;
    });
    if (pairs.size() > limit) {
        pairs.resize(limit);
    }

    // A merge is safe when no frame of the two masks catches, under the union, a frame with
    // another original that its own comparison told apart.
    for (MaskMerge& merge : pairs) {
        const auto& keep = snapshot.comparisonMasks[merge.keep].pixels;
        const auto& drop = snapshot.comparisonMasks[merge.drop].pixels;
        std::vector<uint8_t> merged(keep.size());
        for (std::size_t index = 0; index < keep.size(); ++index) {
            merged[index] = keep[index] || drop[index] ? 1 : 0;
        }
        for (uint32_t frame : merge.frames) {
            const ColorizingDMDFrameInfo& info = snapshot.frames[frame];
            const auto& own = snapshot.comparisonMasks[info.comparisonMask].pixels;
            const Plane<uint8_t>& original = snapshot.originals[frame];
            for (uint32_t other = 0; other < snapshot.originals.size(); ++other) {
                const Plane<uint8_t>& theirs = snapshot.originals[other];
                if (other == frame || theirs.pixels == original.pixels) {
                    continue;
                }
                if (equalUnder(original, theirs, merged, info.shapeMode != 0) &&
                    !equalUnder(original, theirs, own, info.shapeMode != 0)) {
                    merge.conflicts.emplace_back(frame, other);
                }
            }
        }
    }
    std::stable_sort(pairs.begin(), pairs.end(), [](const MaskMerge& x, const MaskMerge& y) {
        return x.conflicts.empty() && !y.conflicts.empty();
    });
    return pairs;
}

}  // namespace aiassist
