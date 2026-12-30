#pragma once

// The masks and dynamic zones proposed for a project made of a recorded dump, as wpc-re's
// tools/dmd/propose.py writes them (<rom>-project.json beside the dump <rom>-project.txt). It
// has every frame the ROM showed and knows why each part changes, which the project's frames
// alone do not tell; here its frames are found in the project, wherever the author moved them.
//
// Pure functions over the file and the project's data, without the editor, so they can be
// tested.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "Editor.h"

namespace aiassist {

// Of a frame: what becomes a dynamic zone, as it changes (version 1), or a layer of color: the
// numbers, the texts, the picture (version 2).
struct ProposedZone {
    std::string cause;
    // Index into DumpProposal::areas.
    uint32_t area = 0;
};

struct ProposedFrame {
    std::optional<uint32_t> mask;
    std::vector<ProposedZone> zones;
    // The display effect of the ROM, and how many recorded frames this one stands for.
    std::optional<uint32_t> effect;
    uint32_t recorded = 0;
    // Pictures that differ in more than numbers became this frame: the author should look.
    bool check = false;
    // Something changes in it, but no mask was found that hides it and is safe.
    bool open = false;
    // Version 2: compared by what is lit, not by its shades.
    bool shape = false;
};

// A figure that moves across other lit things.
struct ProposedFigure {
    std::vector<std::string> rows;
    uint32_t places = 0;
    uint32_t frames = 0;
};

// An effect in which things move by chance or by the player's hand (a video mode).
struct ProposedScene {
    uint32_t effect = 0;
    // Its frames in the dump.
    uint32_t of = 0;
    // Those that one frame can stand for with this mask (originalHash()); empty: none.
    std::vector<uint64_t> originals;
    std::vector<uint8_t> mask;
    std::vector<ProposedFigure> figures;
};

struct DumpProposal {
    std::string game;
    // Version 2, propose.py's way since 2026-12-29: masks leave a strip open that tells the
    // scene, and the zones of each frame, also of those without a mask, cover the whole
    // display, so that the ROM's frame is shown whatever the project's frame looks like.
    bool byScene = false;
    uint32_t width = 0;
    uint32_t height = 0;
    // Planes of width x height: 1 where the comparison ignores, or the area is.
    std::vector<std::vector<uint8_t>> masks;
    std::vector<std::vector<uint8_t>> areas;
    std::map<uint64_t, ProposedFrame> frames;
    std::vector<ProposedScene> scenes;
};

// FNV-1a over the original's shades, row by row.
[[nodiscard]] uint64_t originalHash(const Plane<uint8_t>& original);

// Reads the file's text; nothing and an error if it is no proposal this version reads.
[[nodiscard]] std::optional<DumpProposal> parseProposal(const std::string& text,
                                                        std::string& error);

// A proposal's frames in the project.
struct ProposalMatch {
    // Per project frame the proposal for it, or null.
    std::vector<const ProposedFrame*> frames;
    // Per mask of the proposal the project frames for it, without those that have a mask.
    std::vector<std::vector<uint32_t>> byMask;
    // The frames without a mask that get a shape mode or zones (version 2 only), also without
    // those that have a mask.
    std::vector<uint32_t> unmasked;
    // Per scene the project frames it is about.
    std::vector<std::vector<uint32_t>> byScene;
    uint32_t found = 0;
    // Found, but with a comparison mask already: the author's stays.
    uint32_t masked = 0;
};

[[nodiscard]] ProposalMatch matchProposal(const DumpProposal& proposal, const Snapshot& snapshot);

// The color per shade that a frame's pixels in an area have most often, for the dynamic set
// that takes the area over: it then looks as before. A shade the area lacks takes the one of
// the whole frame, else the fallback's.
[[nodiscard]] std::vector<uint16_t> zoneColors(const Plane<uint8_t>& original,
                                               const Plane<uint16_t>& colorized,
                                               const std::vector<uint8_t>& area,
                                               const std::vector<uint16_t>& fallback);

// Whether an area can become a zone in these colors without changing how the frame looks: each
// of its pixels that is in no zone yet (255 in zones, of the colorized plane's size) has the
// color of its shade. A frame the author painted has not, and a zone would cover the painting.
[[nodiscard]] bool keepsLook(const Plane<uint8_t>& original, const Plane<uint16_t>& colorized,
                             const std::vector<uint8_t>& zones, const std::vector<uint8_t>& area,
                             const std::vector<uint16_t>& colors);

}  // namespace aiassist
