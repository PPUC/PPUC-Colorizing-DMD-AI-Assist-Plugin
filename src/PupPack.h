#pragma once

// The DMD triggers of a PUP pack: the row D<n> of triggers.pup fires when the DMD shows
// PupCapture/<n>.bmp, a captured frame in which a magenta border may mark the part to compare.
// Here the project frames that show a bitmap are found, so that Serum fires the trigger instead
// (a frame's PUP trigger). The bitmaps are read and compared as the PUP plugin does it for ROM
// frames (libpupdmd's MatchIndexed and PUPManager::ProcessDmdFrame).
//
// Pure functions over the files' contents and the project's data, without the editor, so they
// can be tested.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "Editor.h"

namespace aiassist {

// The size of a pack's bitmaps, to which frames of another size are brought.
constexpr uint32_t kPupWidth = 128;
constexpr uint32_t kPupHeight = 32;

struct PupBitmap {
    uint32_t trigger = 0;
    // The part compared: inside the magenta border, else the whole picture.
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = kPupWidth;
    uint32_t height = kPupHeight;
    // The picture in the project's shades.
    Plane<uint8_t> shades;
    // 1 where the border hides what the DMD showed.
    std::vector<uint8_t> border;
};

// Reads a .bmp file for a project of 4 or 16 shades; nothing and an error if it is none a pack
// can have (128x32, 24 bits, not compressed).
[[nodiscard]] std::optional<PupBitmap> parsePupBitmap(const std::string& file, uint32_t trigger,
                                                      uint32_t shadeCount, std::string& error);

// The DMD triggers of triggers.pup that play something: number and the rows' descriptions.
// Inactive rows and comments (rows without a playlist) are left out, D0 (the pack's start) too.
[[nodiscard]] std::map<uint32_t, std::vector<std::string>>
parsePupTriggers(const std::string& text);

// An original as the PUP plugin compares it: 128x16 centered, 192x64 and 256x64 halved. Empty
// for a size it does not compare.
[[nodiscard]] Plane<uint8_t> pupView(const Plane<uint8_t>& original, uint32_t shadeCount);

// Where a bitmap is found in the project.
struct PupBitmapMatch {
    // The frames that show it.
    std::vector<uint32_t> frames;
    // The frames that show it in other shades (lit or not is the same), as PinUP compares when a
    // pack has no ExactColorMatch.txt.
    std::vector<uint32_t> otherShades;
    // The frames that show something else there, but whose comparison (mask, shape mode) ignores
    // the difference: the runtime can show them for a ROM frame with this picture.
    std::vector<uint32_t> hidden;
    // Of frames: those whose mask ignores lit pixels of the picture, so that they can fire the
    // trigger for another picture too, and the most lit pixels it ignores, in percent.
    std::vector<uint32_t> loose;
    uint32_t looseShare = 0;
    // When no frame shows it: those the runtime identifies the captured ROM frame as, by the
    // whole picture (in projects of the bitmaps' size). They play in its place, with their
    // trigger.
    std::vector<uint32_t> shownAs;
};

struct PupMatch {
    // Per bitmap, as given.
    std::vector<PupBitmapMatch> bitmaps;
    // The trigger per frame. A frame has one: the lowest number wins, as in the PUP plugin.
    std::map<uint32_t, uint32_t> triggers;
    // The frames several bitmaps are found in, with the triggers, ascending.
    std::map<uint32_t, std::vector<uint32_t>> conflicts;
    // The frames with a trigger whose ROM frame the runtime may identify as another frame that
    // does not have it: those others.
    std::map<uint32_t, std::vector<uint32_t>> caught;
};

// anyShade: a bitmap no frame shows takes the frames that show it in other shades.
[[nodiscard]] PupMatch matchPupBitmaps(const std::vector<PupBitmap>& bitmaps,
                                       const Snapshot& snapshot, bool anyShade);

}  // namespace aiassist
