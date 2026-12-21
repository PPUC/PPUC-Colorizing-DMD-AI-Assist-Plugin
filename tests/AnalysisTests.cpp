// The deterministic parts of the dedicated tools on small made-up frames: colors carried from a
// reference, varying regions, sprite candidates and mask merges.

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "Analysis.h"

namespace {

using namespace aiassist;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAIL: analysis: " << message << '\n';
        std::exit(1);
    }
}

constexpr uint32_t kWidth = 16;
constexpr uint32_t kHeight = 8;

Plane<uint8_t> original(uint8_t value = 0)
{
    Plane<uint8_t> plane;
    plane.width = kWidth;
    plane.height = kHeight;
    plane.pixels.assign(kWidth * kHeight, value);
    return plane;
}

void set(Plane<uint8_t>& plane, uint32_t x, uint32_t y, uint8_t shade)
{
    plane.pixels[y * plane.width + x] = shade;
}

// A colorized plane twice the original's size.
Plane<uint16_t> colorized(uint16_t color)
{
    Plane<uint16_t> plane;
    plane.width = kWidth * 2;
    plane.height = kHeight * 2;
    plane.pixels.assign(plane.width * plane.height, color);
    return plane;
}

void testCarry()
{
    Plane<uint8_t> reference = original(1);
    Plane<uint8_t> target = original(1);
    set(reference, 3, 3, 2);
    set(target, 10, 4, 2);    // a pixel of shade 2 where the reference has 1
    set(target, 0, 0, 3);     // a shade the reference has nowhere
    Plane<uint16_t> referenceColors = colorized(0x1111);
    // The reference's shade 2 pixel is red on its four plane pixels.
    for (uint32_t y = 6; y < 8; ++y) {
        for (uint32_t x = 6; x < 8; ++x) {
            referenceColors.pixels[y * referenceColors.width + x] = 0xf800;
        }
    }
    const Plane<uint16_t> targetColors = colorized(0x0000);

    CarryChoices nearby;
    nearby.radius = 2;
    const CarryResult result = carryColors(reference, referenceColors, target, targetColors, nearby);
    expect(!result.pixels.empty(), "the sizes fit");
    const uint32_t width = targetColors.width;
    expect(result.pixels[0] == 0x0000 && !result.write[0],
           "a shade the reference lacks keeps its own color");
    expect(result.pixels[4 * width + 2] == 0x1111 && result.write[4 * width + 2],
           "equal originals take the reference's color");
    // Shade 2 at original (10, 4) is far from the reference's at (3, 3): anywhere in it.
    expect(result.pixels[8 * width + 20] == 0xf800, "a leftover shade takes the reference's");
    expect(result.leftover == 4 * 3 && result.unresolved == 4,
           "three original pixels differ, one has no color: " +
               std::to_string(result.leftover) + " / " + std::to_string(result.unresolved));

    CarryChoices colors;
    colors.leftover = Leftover::Colors;
    colors.shadeColors[3] = 0x07e0;
    const CarryResult given = carryColors(reference, referenceColors, target, targetColors, colors);
    expect(given.pixels[0] == 0x07e0, "a color given for the shade");
    expect(given.pixels[8 * width + 20] == 0x0000, "no color given: its own");

    CarryChoices keep;
    keep.leftover = Leftover::Keep;
    const CarryResult kept = carryColors(reference, referenceColors, target, targetColors, keep);
    expect(kept.unresolved == kept.leftover, "keep leaves every leftover pixel");

    Plane<uint16_t> wrong = colorized(0);
    wrong.width = 5;
    expect(carryColors(reference, referenceColors, target, wrong, nearby).pixels.empty(),
           "planes of other sizes are refused");
}

// A score: digits as columns growing to the left, and a ball number that changes alone.
void testVarying()
{
    std::vector<Plane<uint8_t>> frames;
    for (int score = 1; score <= 3; ++score) {
        Plane<uint8_t> frame = original();
        for (int digit = 0; digit < score; ++digit) {
            set(frame, static_cast<uint32_t>(10 - digit), 2, 3);
            set(frame, static_cast<uint32_t>(10 - digit), 3, 3);
        }
        set(frame, 1, 6, static_cast<uint8_t>(score));
        frames.push_back(frame);
    }
    const std::vector<VaryingRegion> regions = varyingRegions(frames, 1);
    expect(regions.size() == 2, "the score and the ball: " + std::to_string(regions.size()));
    const VaryingRegion& score = regions[0];
    expect(score.x0 == 8 && score.x1 == 10 && score.y0 == 2 && score.y1 == 4,
           "the score's box: the columns that vary");
    expect(score.contents == 3, "three scores");
    const VaryingRegion& ball = regions[1];
    expect(ball.x0 == 1 && ball.varying == 1 && ball.contents == 3, "the ball number");
    expect(varyingRegions({frames[0]}, 1).empty(), "one frame varies nowhere");
}

void testSprites()
{
    // A 3x3 ball at three places in three frames, a single pixel (too small) and a full row
    // (as wide as the frame).
    std::vector<Plane<uint8_t>> frames;
    for (uint32_t frame = 0; frame < 3; ++frame) {
        Plane<uint8_t> plane = original();
        const uint32_t x0 = 2 + frame * 4;
        for (uint32_t y = 1; y < 4; ++y) {
            for (uint32_t x = x0; x < x0 + 3; ++x) {
                set(plane, x, y, (x == x0 + 1 && y == 2) ? 3 : 2);
            }
        }
        set(plane, 14, 6, 1);
        for (uint32_t x = 0; x < kWidth; ++x) {
            set(plane, x, 7, 1);
        }
        frames.push_back(plane);
    }
    std::vector<SpriteCandidate> candidates = spriteCandidates(frames, 6, 3, 2);
    expect(candidates.size() == 1, "only the ball: " + std::to_string(candidates.size()));
    expect(candidates[0].width == 3 && candidates[0].height == 3 && candidates[0].frames == 3 &&
               candidates[0].positions == 3,
           "the ball in three frames at three places");
    expect(candidates[0].shades[4] == 3, "with its shades");
    expect(spriteCandidates(frames, 6, 4, 2).empty(), "fewer frames than asked");
}

void testMerges()
{
    Snapshot snapshot;
    snapshot.project.originalWidth = kWidth;
    snapshot.project.originalHeight = kHeight;
    // Frames 0, 1: a score at the right (columns 12-15) with mask 0 (ignores columns 12-15) and
    // mask 1 (ignores 13-15). Frame 2: other content at the left, mask 2 ignoring columns 0-11:
    // merging it with mask 0 would ignore everything.
    const auto mask = [](uint32_t from, uint32_t to) {
        Plane<uint8_t> plane = original();
        for (uint32_t y = 0; y < kHeight; ++y) {
            for (uint32_t x = from; x < to; ++x) {
                set(plane, x, y, 1);
            }
        }
        return plane;
    };
    snapshot.comparisonMasks = {mask(12, 16), mask(13, 16), mask(0, 12)};
    Plane<uint8_t> a = original();
    set(a, 2, 2, 3);
    set(a, 14, 2, 3);
    Plane<uint8_t> b = a;
    set(b, 15, 2, 3);
    Plane<uint8_t> c = original();
    set(c, 13, 5, 3);
    snapshot.originals = {a, b, c};
    snapshot.frames.resize(3);
    snapshot.frames[0].comparisonMask = 0;
    snapshot.frames[1].comparisonMask = 1;
    snapshot.frames[2].comparisonMask = 2;

    expect(equalUnder(a, b, snapshot.comparisonMasks[0].pixels, false), "a and b under mask 0");
    expect(!equalUnder(a, c, snapshot.comparisonMasks[0].pixels, false), "a and c differ");

    const std::vector<MaskMerge> merges = maskMerges(snapshot, 0.5, 200);
    expect(merges.size() == 1, "masks 0 and 1 are alike, 2 is not: " +
                                   std::to_string(merges.size()));
    expect(merges[0].keep == 0 && merges[0].drop == 1, "the mask ignoring more is kept");
    expect(merges[0].conflicts.empty(), "merging 0 and 1 is safe");

    // Mask 1 becomes one that tells frame 2 apart only by column 13: merged with mask 0, frame
    // 1 would catch frame 2.
    snapshot.comparisonMasks[1] = mask(14, 16);
    set(snapshot.originals[1], 13, 5, 0);
    Plane<uint8_t> d = snapshot.originals[1];
    snapshot.originals[2] = d;
    set(snapshot.originals[2], 13, 2, 3);
    snapshot.frames[2].comparisonMask = CDMDPI_NONE;
    const std::vector<MaskMerge> risky = maskMerges(snapshot, 0.5, 200);
    expect(risky.size() == 1 && !risky[0].conflicts.empty(), "a merge that makes a new catch");
}

}  // namespace

void runAnalysisTests()
{
    testCarry();
    testVarying();
    testSprites();
    testMerges();
    std::cout << "analysis tests passed\n";
}
