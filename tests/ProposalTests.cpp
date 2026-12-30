// A dump's proposal on a small made-up project: its frames are found by their originals, a frame
// with a mask stays as it is, and zones take the colors the frame has.

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

#include "Proposal.h"

namespace {

using namespace aiassist;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAIL: proposal: " << message << '\n';
        std::exit(1);
    }
}

Plane<uint8_t> plane(std::vector<uint8_t> pixels)
{
    return {4, 2, std::move(pixels)};
}

std::string hashText(const Plane<uint8_t>& original)
{
    char text[17];
    std::snprintf(text, sizeof text, "%016llx",
                  static_cast<unsigned long long>(originalHash(original)));
    return text;
}

const Plane<uint8_t> kScore = plane({3, 1, 0, 0, 0, 0, 2, 2});
const Plane<uint8_t> kOther = plane({0, 0, 0, 1, 0, 0, 2, 2});

std::string file(const std::string& mask = "0")
{
    return R"({"version": 1, "game": "test", "width": 4, "height": 2,
        "masks": [["##..", "...."]], "areas": [["##..", "...."]],
        "frames": [{"original": ")" + hashText(kScore) + R"(", "mask": )" + mask + R"(,
            "effect": 3, "frames": 9, "check": true, "open": false,
            "zones": [{"cause": "number", "area": 0}]},
           {"original": ")" + hashText(kOther) + R"(", "mask": null, "effect": null, "frames": 1,
            "zones": []}],
        "scenes": [{"effect": 3, "of": 2, "mask": ["####", "##.."],
            "originals": [")" + hashText(kOther) + R"("],
            "figures": [{"rows": ["12", "21"], "places": 4, "frames": 5}]}]})";
}

void testParse()
{
    std::string error;
    const auto proposal = parseProposal(file(), error);
    expect(proposal.has_value(), "the file is read: " + error);
    expect(proposal->masks[0] == std::vector<uint8_t>{1, 1, 0, 0, 0, 0, 0, 0}, "a mask");
    expect(proposal->frames.size() == 2 && proposal->scenes.size() == 1, "frames and scenes");
    expect(proposal->scenes[0].figures[0].places == 4, "a figure");
    expect(!parseProposal(file("7"), error) && !error.empty(), "a mask that does not exist");
    expect(!parseProposal("{}", error) && !parseProposal("no json", error), "another file");
    // The value propose.py's test has too.
    expect(hashText(kScore) == "8d1c08c584e32079", "the hash");
}

void testMatch()
{
    std::string error;
    const auto proposal = parseProposal(file(), error);
    Snapshot snapshot;
    // An unknown frame, the two of the dump, and the score with a mask of the author's.
    snapshot.originals = {plane({1, 1, 1, 1, 1, 1, 1, 1}), kOther, kScore, kScore};
    snapshot.frames.resize(4);
    for (auto& frame : snapshot.frames) {
        frame.comparisonMask = CDMDPI_NONE;
    }
    snapshot.frames[3].comparisonMask = 0;
    snapshot.comparisonMasks = {plane({1, 0, 0, 0, 0, 0, 0, 0})};
    const ProposalMatch match = matchProposal(*proposal, snapshot);
    expect(match.found == 3 && match.masked == 1 && !match.frames[0], "the frames found");
    expect(match.byMask[0] == std::vector<uint32_t>{2}, "the author's mask stays");
    expect(match.byScene[0] == std::vector<uint32_t>{1}, "the scene's frames");
}

void testColors()
{
    // Colorized twice as large; shade 1 is red in the area, shade 2 only outside it.
    Plane<uint16_t> colorized{8, 4, std::vector<uint16_t>(32, 0)};
    const auto paint = [&](uint32_t x, uint32_t y, uint16_t color) {
        for (uint32_t i = 0; i < 4; ++i) {
            colorized.pixels[(y * 2 + i / 2) * 8 + x * 2 + i % 2] = color;
        }
    };
    paint(0, 0, 0xffff);
    paint(1, 0, 0xf800);
    paint(2, 1, 0x07e0);
    paint(3, 1, 0x07e0);
    const std::vector<uint8_t> area{1, 1, 0, 0, 0, 0, 0, 0};
    const std::vector<uint16_t> colors = zoneColors(kScore, colorized, area, {1, 2, 3, 4, 5});
    expect(colors == std::vector<uint16_t>{0, 0xf800, 0x07e0, 0xffff, 5}, "the zone's colors");
}

// Version 2: shape mode per frame, and frames without a mask get their zones too.
void testScenes()
{
    std::string text = file("null");
    text.replace(text.find("\"version\": 1"), 12, "\"version\": 2");
    std::string error;
    expect(!parseProposal(text, error), "version 2 needs to say how a frame is compared");
    for (std::size_t at = 0; (at = text.find("\"mask\": null", at)) != std::string::npos; ++at) {
        text.insert(at, "\"shape\": true, ");
        at += 16;
    }
    const auto proposal = parseProposal(text, error);
    expect(proposal && proposal->byScene, "version 2 is read: " + error);
    expect(proposal->frames.at(originalHash(kOther)).shape, "shape mode");
    Snapshot snapshot;
    snapshot.originals = {kOther, kScore};
    snapshot.frames.resize(2);
    for (auto& frame : snapshot.frames) {
        frame.comparisonMask = CDMDPI_NONE;
    }
    expect(matchProposal(*proposal, snapshot).unmasked == std::vector<uint32_t>{0, 1},
           "the frames without a mask");
    const auto exact = parseProposal(file("null"), error);
    expect(matchProposal(*exact, snapshot).unmasked.empty(), "version 1 leaves them alone");
}

void testKeepsLook()
{
    const std::vector<uint16_t> colors{0, 1, 2, 3};
    Plane<uint16_t> colorized{4, 2, {3, 1, 0, 0, 0, 0, 2, 9}};
    std::vector<uint8_t> zones(8, 255);
    const std::vector<uint8_t> all(8, 1);
    expect(!keepsLook(kScore, colorized, zones, all, colors), "shade 2 has two colors");
    expect(keepsLook(kScore, colorized, zones, {1, 1, 1, 1, 1, 1, 1, 0}, colors),
           "outside the area it does not matter");
    zones[7] = 0;
    expect(keepsLook(kScore, colorized, zones, all, colors), "nor in a zone there is");
}

}  // namespace

void runProposalTests()
{
    testParse();
    testMatch();
    testColors();
    testScenes();
    testKeepsLook();
    std::cout << "proposal tests passed\n";
}
