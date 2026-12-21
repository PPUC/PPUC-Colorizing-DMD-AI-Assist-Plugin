#pragma once

// The deterministic parts of the dedicated tools of docs/plan.md: colors carried from a
// reference frame to frames that show the same picture with small differences, the regions
// where frames vary (scores, ball, player), patterns that recur at different places (sprite
// candidates), and comparison masks that can be merged without frames starting to catch each
// other. The assistant judges the results; the author decides.
//
// Pure functions over the project's data, without the editor, so they can be tested.

#include <cstdint>
#include <map>
#include <vector>

#include "Editor.h"

namespace aiassist {

// ---- Colorize a set of static frames ---------------------------------------------------------

// What a pixel whose original differs from the reference's gets.
enum class Leftover {
    // The color the reference gives the same shade nearby (within radius original pixels),
    // else anywhere in the reference; else it keeps its own.
    Nearby,
    // The color given for its shade; else it keeps its own.
    Colors,
    // Its own color.
    Keep,
};

struct CarryChoices {
    Leftover leftover = Leftover::Nearby;
    int radius = 4;
    std::map<uint8_t, uint16_t> shadeColors;
};

// A target's new colorized picture (the plane's size) and where it changes.
struct CarryResult {
    std::vector<uint16_t> pixels;
    // 1 where the pixel gets a new color.
    std::vector<uint8_t> write;
    // Plane pixels whose original equals the reference's, those that differ, and of those the
    // ones that kept their own color (no color for their shade).
    uint32_t same = 0;
    uint32_t leftover = 0;
    uint32_t unresolved = 0;
    // 1 for the plane pixels whose original differs from the reference's.
    std::vector<uint8_t> leftoverMask;
};

// The reference's colors on the target where their originals are equal, the leftover pixels
// as the choices say. The colorized planes are of one size, a multiple of the originals'.
// Returns an empty result when the sizes do not fit.
[[nodiscard]] CarryResult carryColors(const Plane<uint8_t>& referenceOriginal,
                                      const Plane<uint16_t>& referenceColorized,
                                      const Plane<uint8_t>& targetOriginal,
                                      const Plane<uint16_t>& targetColorized,
                                      const CarryChoices& choices);

// ---- Identify dynamic parts ------------------------------------------------------------------

// A region of original pixels that differ between the frames: a score, a ball number, a player
// number, an animation.
struct VaryingRegion {
    // The box (x1, y1 exclusive).
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
    // Pixels in it that vary.
    uint32_t varying = 0;
    // How many different contents the box shows across the frames.
    uint32_t contents = 0;
    // Whether its content grows to the left (the leftmost lit column moves while the rightmost
    // stays): digits of a score.
    bool growsLeft = false;
};

// The regions where the originals differ (pixels within gap of each other are one region),
// the largest first.
[[nodiscard]] std::vector<VaryingRegion> varyingRegions(const std::vector<Plane<uint8_t>>& originals,
                                                        int gap = 1);

// ---- Identify possible sprites ---------------------------------------------------------------

// A pattern of lit original pixels that recurs: where it lies in which frames.
struct SpriteCandidate {
    uint32_t width = 0;
    uint32_t height = 0;
    // The pattern's shades, width x height, 0 outside it.
    std::vector<uint8_t> shades;
    struct Place {
        uint32_t frame = 0;
        int x = 0;
        int y = 0;
    };
    std::vector<Place> places;
    // Distinct positions and frames among the places.
    uint32_t positions = 0;
    uint32_t frames = 0;
};

// Connected patterns of lit pixels (8-neighbours) with at least minPixels lit pixels, found
// alone in at least minFrames frames at at least minPositions positions; the most frames first.
[[nodiscard]] std::vector<SpriteCandidate> spriteCandidates(
    const std::vector<Plane<uint8_t>>& originals, uint32_t minPixels = 6, uint32_t minFrames = 3,
    uint32_t minPositions = 2);

// ---- Optimize masks for reuse ----------------------------------------------------------------

// Two comparison masks that can be one: the union of what they ignore, for the frames of both.
struct MaskMerge {
    uint32_t keep = 0;
    uint32_t drop = 0;
    // The frames using either mask.
    std::vector<uint32_t> frames;
    // Pairs (a frame of the two masks, a frame its new comparison would catch although its
    // old one did not): empty when the merge is safe.
    std::vector<std::pair<uint32_t, uint32_t>> conflicts;
    // How much of the union both masks share (intersection over union of what they ignore).
    double similarity = 0;
};

// Whether the frames' original equals the other original on the pixels the mask does not
// ignore (shape: lit or not).
[[nodiscard]] bool equalUnder(const Plane<uint8_t>& a, const Plane<uint8_t>& b,
                              const std::vector<uint8_t>& ignored, bool shape);

// The pairs of masks that ignore much the same (similarity at least minSimilarity, or one
// inside the other), checked against every frame of the project: the safe ones first, the most
// similar first. At most limit pairs are checked.
[[nodiscard]] std::vector<MaskMerge> maskMerges(const Snapshot& snapshot,
                                                double minSimilarity = 0.5, uint32_t limit = 200);

}  // namespace aiassist
