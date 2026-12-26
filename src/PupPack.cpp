#include "PupPack.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>

#include "Identify.h"

namespace aiassist {

namespace {

// The color of the border around the part to compare.
constexpr uint8_t kBorderRed = 253;
constexpr uint8_t kBorderGreen = 0;
constexpr uint8_t kBorderBlue = 253;

uint32_t little(const std::string& bytes, std::size_t at, int count)
{
    uint32_t value = 0;
    for (int i = count - 1; i >= 0; --i) {
        value = (value << 8) | static_cast<uint8_t>(bytes[at + static_cast<std::size_t>(i)]);
    }
    return value;
}

// The shade of a captured pixel: captures are orange, so red tells it (libpupdmd's steps).
uint8_t shadeOfRed(uint8_t red, uint32_t shadeCount)
{
    static constexpr std::array<uint8_t, 3> kFour{8, 48, 128};
    static constexpr std::array<uint8_t, 15> kSixteen{8,   24,  48,  56,  72,  96,  112, 128,
                                                      144, 160, 176, 192, 208, 224, 240};
    if (red == kBorderRed) {
        return 0;
    }
    const auto steps = [red](const auto& limits) {
        return static_cast<uint8_t>(std::upper_bound(limits.begin(), limits.end(), red) -
                                    limits.begin());
    };
    return shadeCount == 4 ? steps(kFour) : steps(kSixteen);
}

// A line's fields; a field in quotes can have commas, and "" is a quote in it.
std::vector<std::string> csvFields(const std::string& line)
{
    std::vector<std::string> fields(1);
    bool quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '"') {
            if (quoted && i + 1 < line.size() && line[i + 1] == '"') {
                fields.back().push_back(c);
                ++i;
            } else {
                quoted = !quoted;
            }
        } else if (c == ',' && !quoted) {
            fields.emplace_back();
        } else if (c != '\r') {
            fields.back().push_back(c);
        }
    }
    return fields;
}

// The numbers n of the conditions D<n> in a row's trigger column.
std::vector<uint32_t> dmdTriggers(const std::string& column)
{
    std::vector<uint32_t> numbers;
    for (std::size_t i = 0; i < column.size(); ++i) {
        const bool starts = i == 0 || !std::isalnum(static_cast<unsigned char>(column[i - 1]));
        if (!starts || (column[i] != 'D' && column[i] != 'd')) {
            continue;
        }
        std::size_t end = i + 1;
        while (end < column.size() && end < i + 7 &&
               std::isdigit(static_cast<unsigned char>(column[end]))) {
            ++end;
        }
        if (end > i + 1) {
            numbers.push_back(
                static_cast<uint32_t>(std::atoi(column.substr(i + 1, end - i - 1).c_str())));
        }
    }
    return numbers;
}

// The shade 0-15 for the lightness of a color of hue 0 with these highest and lowest channels,
// with the rounding of DmdExt, whose captures the packs are made of (DmdExtLightness16 in the
// PUP plugin's ColorSpace.h).
uint8_t dmdExtShade(uint32_t high, uint32_t low)
{
    const uint32_t sum = high + low;
    uint32_t level = (sum + 17U - (sum % 68U == 17U ? 1U : 0U)) / 34U;
    static constexpr uint64_t kTie85Up[4] = {0xAABFF80000000000ULL, 0x00000000000CCCCCULL, 0, 0};
    static constexpr uint64_t kTie153Up[4] = {0, 0x0044444444CCC000ULL, 0x0000000000303030ULL, 0};
    static constexpr uint64_t kTie459Down[4] = {0, 0, 0, 0x0F0F0F0000000000ULL};
    const auto bit = [high](const uint64_t* bits) {
        return static_cast<uint32_t>(bits[(high >> 6) & 3U] >> (high & 63U)) & 1U;
    };
    if (sum == 85U) {
        level += bit(kTie85Up);
    } else if (sum == 153U) {
        level += bit(kTie153Up);
    } else if (sum == 459U) {
        level -= bit(kTie459Down);
    }
    return static_cast<uint8_t>(level);
}

// Where a comparison mask ignores something, brought to the bitmaps' size as pupView() does.
Plane<uint8_t> ignoredView(const Plane<uint8_t>& mask)
{
    Plane<uint8_t> view{kPupWidth, kPupHeight,
                        std::vector<uint8_t>(std::size_t{kPupWidth} * kPupHeight, 0)};
    const uint32_t scale = mask.height == 64 ? 2 : 1;
    const uint32_t left = (kPupWidth - mask.width / scale) / 2;
    const uint32_t top = (kPupHeight - mask.height / scale) / 2;
    for (uint32_t y = 0; y < mask.height; ++y) {
        for (uint32_t x = 0; x < mask.width; ++x) {
            if (mask.at(x, y)) {
                view.pixels[(top + y / scale) * kPupWidth + left + x / scale] = 1;
            }
        }
    }
    return view;
}

// How a frame's picture compares with a bitmap's part.
struct Comparison {
    bool equal = true;
    bool equalShape = true;
    // Equal on what the frame's comparison looks at.
    bool equalCompared = true;
    // The bitmap's lit pixels, and those of them the comparison looks at.
    uint32_t lit = 0;
    uint32_t litCompared = 0;
};

Comparison compare(const PupBitmap& bitmap, const Plane<uint8_t>& view,
                   const Plane<uint8_t>* ignored, bool shape)
{
    Comparison result;
    for (uint32_t y = bitmap.y; y < bitmap.y + bitmap.height; ++y) {
        for (uint32_t x = bitmap.x; x < bitmap.x + bitmap.width; ++x) {
            const uint8_t wanted = bitmap.shades.at(x, y);
            const uint8_t shown = view.at(x, y);
            const bool sameShape = (wanted != 0) == (shown != 0);
            const bool hidden = ignored && ignored->at(x, y);
            result.equal = result.equal && wanted == shown;
            result.equalShape = result.equalShape && sameShape;
            result.equalCompared =
                result.equalCompared && (hidden || (shape ? sameShape : wanted == shown));
            if (!result.equalShape && !result.equalCompared) {
                return result;
            }
            result.lit += wanted ? 1 : 0;
            result.litCompared += wanted && !hidden ? 1 : 0;
        }
    }
    return result;
}

// Whether the runtime can identify a captured ROM frame as the project's frame, as far as the
// capture shows it.
bool identifiedAs(const PupBitmap& bitmap, const Snapshot& snapshot, uint32_t frame)
{
    const Plane<uint8_t>& original = snapshot.originals[frame];
    if (original.width != kPupWidth || original.height != kPupHeight) {
        return false;
    }
    // What the border hides counts as equal.
    Plane<uint8_t> shown = bitmap.shades;
    for (std::size_t i = 0; i < shown.pixels.size(); ++i) {
        if (bitmap.border[i]) {
            shown.pixels[i] = original.pixels[i];
        }
    }
    return matchesFrame(snapshot, frame, shown);
}

}  // namespace

std::optional<PupBitmap> parsePupBitmap(const std::string& file, uint32_t trigger,
                                        uint32_t shadeCount, std::string& error)
{
    constexpr std::size_t kHeader = 54;
    if (file.size() < kHeader || file[0] != 'B' || file[1] != 'M') {
        error = "no BMP file";
        return std::nullopt;
    }
    const uint32_t width = little(file, 18, 4);
    const uint32_t height = little(file, 22, 4);
    if (width != kPupWidth || height != kPupHeight) {
        error = "not 128x32 pixels";
        return std::nullopt;
    }
    if (little(file, 28, 2) != 24 || little(file, 30, 4) != 0) {
        error = "not 24 bits per pixel without compression";
        return std::nullopt;
    }
    const std::size_t data = little(file, 10, 4);
    if (data > file.size() || file.size() - data < std::size_t{width} * height * 3) {
        error = "too short";
        return std::nullopt;
    }
    PupBitmap bitmap;
    bitmap.trigger = trigger;
    bitmap.shades = {width, height, {}};
    bitmap.shades.pixels.reserve(std::size_t{width} * height);
    // The border's extent along its first row and column, from its top left corner.
    bool bordered = false;
    uint32_t borderX = 0;
    uint32_t borderY = 0;
    uint32_t across = 0;
    uint32_t down = 0;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            // The rows are stored from the bottom up, the channels as blue, green, red.
            const std::size_t at = data + ((height - 1 - y) * std::size_t{width} + x) * 3;
            const uint8_t blue = static_cast<uint8_t>(file[at]);
            const uint8_t green = static_cast<uint8_t>(file[at + 1]);
            const uint8_t red = static_cast<uint8_t>(file[at + 2]);
            const bool border =
                red == kBorderRed && green == kBorderGreen && blue == kBorderBlue;
            bitmap.shades.pixels.push_back(shadeOfRed(red, shadeCount));
            bitmap.border.push_back(border ? 1 : 0);
            if (!border) {
                continue;
            }
            if (!bordered) {
                bordered = true;
                borderX = x;
                borderY = y;
            } else if (y == borderY) {
                ++across;
            } else if (x == borderX) {
                ++down;
            }
        }
    }
    if (bordered) {
        if (across < 2 || down < 2 || borderX + across >= width || borderY + down >= height) {
            error = "its magenta border encloses nothing";
            return std::nullopt;
        }
        bitmap.x = borderX + 1;
        bitmap.y = borderY + 1;
        bitmap.width = across - 1;
        bitmap.height = down - 1;
    }
    return bitmap;
}

std::map<uint32_t, std::vector<std::string>> parsePupTriggers(const std::string& text)
{
    // ID,Active,Descript,Trigger,ScreenNum,PlayList,PlayFile,...,Loop,Defaults
    std::map<uint32_t, std::vector<std::string>> triggers;
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());
        const std::vector<std::string> fields = csvFields(text.substr(start, end - start));
        start = end + 1;
        if (fields.size() < 13 || std::atoi(fields[1].c_str()) != 1) {
            continue;
        }
        std::string action = fields[12];
        std::transform(action.begin(), action.end(), action.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (fields[5].empty() && action != "playssf") {
            continue;
        }
        for (uint32_t number : dmdTriggers(fields[3])) {
            if (number != 0) {
                triggers[number].push_back(fields[2]);
            }
        }
    }
    return triggers;
}

Plane<uint8_t> pupView(const Plane<uint8_t>& original, uint32_t shadeCount)
{
    const bool plain = original.width == kPupWidth && original.height == kPupHeight;
    const bool low = original.width == kPupWidth && original.height == 16;
    const bool large = (original.width == 192 || original.width == 256) && original.height == 64;
    if (plain) {
        return original;
    }
    if (!low && !large) {
        return {};
    }
    Plane<uint8_t> view{kPupWidth, kPupHeight,
                        std::vector<uint8_t>(std::size_t{kPupWidth} * kPupHeight, 0)};
    if (low) {
        std::copy(original.pixels.begin(), original.pixels.end(),
                  view.pixels.begin() + std::ptrdiff_t{kPupWidth} * 8);
        return view;
    }
    const uint32_t left = (kPupWidth - original.width / 2) / 2;
    for (uint32_t y = 0; y < kPupHeight; ++y) {
        for (uint32_t x = 0; x < original.width / 2; ++x) {
            uint32_t sum = 2;
            uint32_t red = 2;
            uint32_t green = 2;
            for (uint32_t part = 0; part < 4; ++part) {
                const uint32_t shade = original.at(2 * x + part % 2, 2 * y + part / 2);
                sum += shade;
                red += std::min(34U * shade, 255U);
                green += 34U * shade > 255U ? 34U * shade - 255U : 0U;
            }
            view.pixels[y * kPupWidth + left + x] =
                shadeCount == 4 ? static_cast<uint8_t>(sum / 4) : dmdExtShade(red / 4, green / 4);
        }
    }
    return view;
}

PupMatch matchPupBitmaps(const std::vector<PupBitmap>& bitmaps, const Snapshot& snapshot,
                         bool anyShade)
{
    PupMatch match;
    match.bitmaps.resize(bitmaps.size());
    std::vector<Plane<uint8_t>> ignored;
    ignored.reserve(snapshot.comparisonMasks.size());
    for (const Plane<uint8_t>& mask : snapshot.comparisonMasks) {
        ignored.push_back(ignoredView(mask));
    }
    for (uint32_t frame = 0; frame < snapshot.frames.size(); ++frame) {
        const Plane<uint8_t> view =
            pupView(snapshot.originals[frame], snapshot.project.colorCount);
        if (view.empty()) {
            continue;
        }
        const ColorizingDMDFrameInfo& info = snapshot.frames[frame];
        const Plane<uint8_t>* mask =
            info.comparisonMask < ignored.size() ? &ignored[info.comparisonMask] : nullptr;
        for (std::size_t index = 0; index < bitmaps.size(); ++index) {
            const Comparison one = compare(bitmaps[index], view, mask, info.shapeMode != 0);
            PupBitmapMatch& found = match.bitmaps[index];
            if (one.equal) {
                found.frames.push_back(frame);
                if (one.litCompared < one.lit) {
                    found.loose.push_back(frame);
                    found.looseShare = std::max(
                        found.looseShare,
                        std::max(1U, (one.lit - one.litCompared) * 100 / one.lit));
                }
            } else if (one.equalShape && one.lit) {
                found.otherShades.push_back(frame);
            } else if (one.equalCompared && one.lit && one.litCompared * 2 >= one.lit) {
                // A mask that ignores most of the picture says nothing about it.
                found.hidden.push_back(frame);
            }
        }
    }
    for (std::size_t index = 0; index < bitmaps.size(); ++index) {
        PupBitmapMatch& found = match.bitmaps[index];
        for (uint32_t frame = 0; found.frames.empty() && frame < snapshot.frames.size(); ++frame) {
            if (identifiedAs(bitmaps[index], snapshot, frame)) {
                found.shownAs.push_back(frame);
            }
        }
    }
    std::map<uint32_t, std::vector<uint32_t>> wanted;
    for (std::size_t index = 0; index < bitmaps.size(); ++index) {
        const PupBitmapMatch& found = match.bitmaps[index];
        const std::vector<uint32_t>& frames =
            found.frames.empty() && anyShade ? found.otherShades : found.frames;
        for (uint32_t frame : frames) {
            wanted[frame].push_back(bitmaps[index].trigger);
        }
    }
    for (auto& [frame, triggers] : wanted) {
        std::sort(triggers.begin(), triggers.end());
        match.triggers[frame] = triggers.front();
        if (triggers.size() > 1) {
            match.conflicts[frame] = triggers;
        }
    }
    for (const auto& [frame, trigger] : match.triggers) {
        for (uint32_t other : matchingFrames(snapshot, snapshot.originals[frame])) {
            const auto found = match.triggers.find(other);
            if (other != frame && (found == match.triggers.end() || found->second != trigger)) {
                match.caught[frame].push_back(other);
            }
        }
    }
    return match;
}

}  // namespace aiassist
