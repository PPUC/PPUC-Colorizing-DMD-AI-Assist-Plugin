// The DMD triggers of a PUP pack on a small made-up project: bitmaps and triggers.pup are read
// as the PUP plugin reads them, and the frames that show a bitmap get its trigger.

#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>

#include "PupPack.h"

namespace {

using namespace aiassist;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAIL: PUP pack: " << message << '\n';
        std::exit(1);
    }
}

using Paint = std::function<uint32_t(uint32_t x, uint32_t y)>;

// A 24 bit BMP file of the colors 0xrrggbb.
std::string bmp(const Paint& paint, uint32_t width = 128, uint32_t height = 32)
{
    std::string file(54, '\0');
    file[0] = 'B';
    file[1] = 'M';
    file[10] = 54;
    file[18] = static_cast<char>(width);
    file[22] = static_cast<char>(height);
    file[28] = 24;
    for (uint32_t row = 0; row < height; ++row) {
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t color = paint(x, height - 1 - row);
            file.push_back(static_cast<char>(color & 0xff));
            file.push_back(static_cast<char>((color >> 8) & 0xff));
            file.push_back(static_cast<char>((color >> 16) & 0xff));
        }
    }
    return file;
}

// The picture of the tests in 16 shades: a block of shade 15 and 5 at 11,6, 4x2 pixels.
uint8_t block(uint32_t x, uint32_t y)
{
    return x >= 11 && x < 15 && y >= 6 && y < 8 ? (x < 13 ? 15 : 5) : 0;
}

// The same as a capture with a border around 11,6 to 15,9 and anything outside.
uint32_t capture(uint32_t x, uint32_t y)
{
    if (x >= 10 && x <= 15 && y >= 5 && y <= 9) {
        if (x == 10 || x == 15 || y == 5 || y == 9) {
            return 0xfd00fd;
        }
        const uint32_t red = block(x, y) * 17U;
        return red << 16 | (red / 4) << 8;
    }
    return 0xff4500;
}

Plane<uint8_t> frameOf(const std::function<uint8_t(uint32_t, uint32_t)>& paint,
                       uint32_t width = 128, uint32_t height = 32)
{
    Plane<uint8_t> plane{width, height, {}};
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            plane.pixels.push_back(paint(x, y));
        }
    }
    return plane;
}

PupBitmap bitmapOf(const Paint& paint, uint32_t trigger = 7, uint32_t shades = 16)
{
    std::string error;
    const auto bitmap = parsePupBitmap(bmp(paint), trigger, shades, error);
    expect(bitmap.has_value(), "the bitmap is read: " + error);
    return *bitmap;
}

void testBitmap()
{
    const PupBitmap bitmap = bitmapOf(capture);
    expect(bitmap.x == 11 && bitmap.y == 6 && bitmap.width == 4 && bitmap.height == 3,
           "the part inside the border");
    expect(bitmap.shades.at(11, 6) == 15 && bitmap.shades.at(14, 7) == 5 &&
               bitmap.shades.at(11, 8) == 0,
           "the shades, the right way up");
    const PupBitmap whole = bitmapOf([](uint32_t x, uint32_t) { return (x * 2) << 16; });
    expect(whole.x == 0 && whole.y == 0 && whole.width == 128 && whole.height == 32,
           "without a border the whole picture");
    // Every shade as DmdExt captures it (17 apart) is read back.
    const PupBitmap ramp = bitmapOf([](uint32_t x, uint32_t) { return (x % 16) * 17U << 16; });
    for (uint32_t x = 0; x < 16; ++x) {
        expect(ramp.shades.at(x, 0) == x, "shade " + std::to_string(x));
    }
    const PupBitmap four =
        bitmapOf([](uint32_t x, uint32_t) { return (x % 4) * 85U << 16; }, 7, 4);
    expect(four.shades.at(1, 0) == 2 && four.shades.at(3, 0) == 3, "four shades");

    std::string error;
    expect(!parsePupBitmap("BM", 1, 16, error) && !error.empty(), "a cut file");
    expect(!parsePupBitmap(bmp(capture).substr(0, 9000), 1, 16, error), "a file cut later");
    expect(!parsePupBitmap(bmp(capture, 64, 32), 1, 16, error), "another size");
    expect(!parsePupBitmap(bmp([](uint32_t x, uint32_t y) {
                               return x == 3 && y == 3 ? 0xfd00fdU : 0U;
                           }),
                           1, 16, error),
           "a border around nothing");
}

void testTriggers()
{
    const auto triggers = parsePupTriggers(
        "ID,Active,Descript,Trigger,ScreenNum,PlayList,PlayFile,Volume,Priority,Length,Counter,"
        "RestSeconds,Loop,Defaults\r\n"
        "1,1,start,D0,2,main,a.mp4,,5,,,3,SkipSamePrty,0\r\n"
        "2,1,\"jackpot, big\",D12,2,main,\"b c.mp4\",,5,,,3,SkipSamePrty,0\r\n"
        "3,1,also,\"S5=1,D12\",3,main,,,5,,,3,,0\r\n"
        "4,0,off,D13,2,main,a.mp4,,5,,,3,,0\r\n"
        "5,1,comment,D14,2,,,,,,,,,0\r\n"
        "6,1,sound,d15,2,,x.wav,,,,\"0,0,0\",,PlaySSF,0\r\n"
        "7,1,solenoid,S16,2,main,a.mp4,,5,,,3,,0");
    expect(triggers.size() == 2, "what plays something");
    expect(triggers.at(12) == std::vector<std::string>{"jackpot, big", "also"}, "both rows");
    expect(triggers.count(15) == 1, "a sound without a playlist");
}

void testView()
{
    const auto low = pupView(frameOf(block, 128, 16), 16);
    expect(low.height == 32 && low.at(11, 14) == 15 && low.at(11, 6) == 0, "128x16 is centered");
    const auto lit = [](uint32_t, uint32_t) { return uint8_t{15}; };
    const auto large = pupView(frameOf(lit, 256, 64), 16);
    expect(large.width == 128 && large.at(0, 0) == 15 && large.at(127, 31) == 15, "256x64");
    const auto narrow = pupView(frameOf([](uint32_t, uint32_t) { return uint8_t{3}; }, 192, 64), 4);
    expect(narrow.at(15, 0) == 0 && narrow.at(16, 0) == 3 && narrow.at(111, 31) == 3 &&
               narrow.at(112, 0) == 0,
           "192x64 lies in the middle");
    expect(pupView(frameOf(lit, 100, 20), 16).empty(), "no other size");
}

void testMatch()
{
    Snapshot snapshot;
    snapshot.project.colorCount = 16;
    const auto beside = [](uint32_t x, uint32_t y) {
        return x > 60 && y > 20 ? uint8_t{3} : block(x, y);
    };
    const auto dim = [](uint32_t x, uint32_t y) { return static_cast<uint8_t>(block(x, y) / 5); };
    const auto other = [](uint32_t x, uint32_t y) {
        return x == 14 && y == 7 ? uint8_t{0} : block(x, y);
    };
    snapshot.originals = {frameOf(block), frameOf(beside), frameOf(dim), frameOf(other),
                          frameOf([](uint32_t, uint32_t) { return uint8_t{0}; })};
    snapshot.frames.resize(5);
    for (auto& frame : snapshot.frames) {
        frame.comparisonMask = CDMDPI_NONE;
    }
    // Hides the pixel in which frame 3 differs, and what frame 1 has beside the block.
    snapshot.comparisonMasks = {frameOf([](uint32_t x, uint32_t y) {
        return static_cast<uint8_t>((x == 14 && y == 7) || (x > 60 && y > 20));
    })};
    snapshot.frames[1].comparisonMask = 0;
    snapshot.frames[3].comparisonMask = 0;

    const PupMatch match = matchPupBitmaps({bitmapOf(capture)}, snapshot, false);
    const PupBitmapMatch& found = match.bitmaps.front();
    expect(found.frames == std::vector<uint32_t>{0, 1}, "the frames that show it");
    expect(found.otherShades == std::vector<uint32_t>{2}, "the one in other shades");
    expect(found.hidden == std::vector<uint32_t>{3}, "the one whose mask hides the difference");
    expect(found.loose == std::vector<uint32_t>{1} && found.looseShare == 12,
           "the one whose mask ignores one of its 8 lit pixels");
    expect(match.triggers == std::map<uint32_t, uint32_t>{{0, 7}, {1, 7}}, "their trigger");
    expect(match.conflicts.empty() && match.caught.size() == 2 &&
               match.caught.at(0) == std::vector<uint32_t>{3},
           "frame 3 can be shown for frame 0 and has no trigger");

    // Another bitmap on the same frames, with a lower number.
    const PupBitmap low = bitmapOf(
        [](uint32_t x, uint32_t y) { return static_cast<uint32_t>(block(x, y)) * 17U << 16; }, 4);
    const PupMatch both = matchPupBitmaps({bitmapOf(capture), low}, snapshot, false);
    expect(both.triggers == std::map<uint32_t, uint32_t>{{0, 4}, {1, 7}}, "the lowest wins");
    expect(both.conflicts.at(0) == std::vector<uint32_t>{4, 7}, "and is named");

    // The capture of a frame the project lacks, which frame 3 stands for by its mask.
    const auto lacking = [](uint32_t x, uint32_t y) {
        if (x >= 13 && x <= 16 && y >= 6 && y <= 9 && (x == 13 || x == 16 || y == 6 || y == 9)) {
            return 0xfd00fdU;
        }
        return (x == 14 && y == 7 ? 9U : block(x, y) * 1U) * 17U << 16;
    };
    const PupMatch missing = matchPupBitmaps({bitmapOf(lacking)}, snapshot, false);
    expect(missing.bitmaps[0].frames.empty() &&
               missing.bitmaps[0].shownAs == std::vector<uint32_t>{1, 3},
           "what the runtime shows for it");

    // In a project that has it only dimmed, other shades are taken when asked for.
    snapshot.originals.erase(snapshot.originals.begin(), snapshot.originals.begin() + 2);
    snapshot.frames.erase(snapshot.frames.begin(), snapshot.frames.begin() + 2);
    expect(matchPupBitmaps({bitmapOf(capture)}, snapshot, false).triggers.empty(), "not unasked");
    expect(matchPupBitmaps({bitmapOf(capture)}, snapshot, true).triggers ==
               std::map<uint32_t, uint32_t>{{0, 7}},
           "but when asked");
}

}  // namespace

void runPupPackTests()
{
    testBitmap();
    testTriggers();
    testView();
    testMatch();
    std::cout << "PUP pack tests passed\n";
}
