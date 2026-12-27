// propose_pictures: what the assistant sends becomes one proposal per picture, with exactly the
// colors it named. The editor's API is made up here: it keeps the proposals it is given.

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

#include "Editor.h"
#include "Tools.h"

namespace {

using namespace aiassist;
using nlohmann::json;

void expect(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAIL: pictures: " << message << '\n';
        std::exit(1);
    }
}

constexpr uint16_t kNow = 0x1234;

int MSGPIAPI projectInfo(ColorizingDMDProjectInfo* info)
{
    info->hasProject = 1;
    info->frameCount = 4;
    info->backgroundCount = 1;
    return 1;
}
uint32_t MSGPIAPI terms()
{
    return CDMDPI_RELEASE_CAN_SIGN;
}
int MSGPIAPI request(uint32_t, int)
{
    return CDMDPI_TERMS_FIXED;
}
uint32_t MSGPIAPI picture(uint32_t, int hd, uint16_t* pixels, uint32_t capacity, uint32_t* width,
                          uint32_t* height)
{
    const uint32_t columns = hd ? 256 : 128;
    const uint32_t rows = hd ? 64 : 32;
    if (width) {
        *width = columns;
    }
    if (height) {
        *height = rows;
    }
    for (uint32_t index = 0; pixels && index < columns * rows && index < capacity; ++index) {
        pixels[index] = kNow;
    }
    return columns * rows;
}

std::vector<ProposedPicture> g_proposed;
int g_reviews = 0;

int MSGPIAPI reviewPictures(uint32_t, const char*, const char*,
                            const ColorizingDMDPicture* pictures, uint32_t count,
                            cdmdpi_review_callback, void*)
{
    ++g_reviews;
    g_proposed.clear();
    for (uint32_t index = 0; index < count; ++index) {
        const ColorizingDMDPicture& item = pictures[index];
        g_proposed.push_back({item.kind, item.index, item.hd != 0,
                              std::vector<uint16_t>(item.pixels, item.pixels + item.count),
                              std::vector<uint8_t>(item.write, item.write + item.count),
                              item.label});
    }
    return 1;
}

std::string hex(uint16_t color)
{
    char text[5];
    std::snprintf(text, sizeof text, "%04x", static_cast<unsigned>(color));
    return text;
}

// A color of its own for every pixel of an HD picture.
uint16_t colorAt(uint32_t x, uint32_t y)
{
    return static_cast<uint16_t>(y * 256 + x);
}

// The part of that picture from (x, y), as an item.
json part(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    json rows = json::array();
    for (uint32_t row = 0; row < height; ++row) {
        std::string line;
        for (uint32_t column = 0; column < width; ++column) {
            line += hex(colorAt(x + column, y + row));
        }
        rows.push_back(line);
    }
    return {{"index", 2},
            {"plane", "hd"},
            {"patches", json::array({{{"x", x}, {"y", y}, {"rgb565", rows}}})}};
}

}  // namespace

void runPicturesTests()
{
    ColorizingDMDEditorAPI api{};
    api.version = 16;
    api.GetProjectInfo = &projectInfo;
    api.GetReleaseTerms = &terms;
    api.RequestReleaseTerms = &request;
    api.GetColorizedFrame = &picture;
    api.GetBackgroundPicture = &picture;
    api.ReviewPictures = &reviewPictures;
    const Editor editor(&api, 1, [](const std::function<void()>& work) { work(); });
    const auto propose = [&editor](const json& pictures) {
        return callTool(editor, "propose_pictures", {{"pictures", pictures}});
    };
    const auto text = [](const json& result) {
        return result["content"][0]["text"].get<std::string>();
    };
    const auto refused = [&](const json& patch, const std::string& reason) {
        const int before = g_reviews;
        const json result = propose(json::array(
            {{{"index", 0}, {"palette", {{"a", "#ff0000"}}}, {"patches", json::array({patch})}}}));
        return result.value("isError", false) && g_reviews == before &&
               text(result).find(reason) != std::string::npos;
    };

    // Four parts of an HD picture of 16384 colors, with the frame's SD picture between them.
    const json sd = {{"index", 2},
                     {"palette", {{"a", "#ff0000"}}},
                     {"patches", json::array({{{"x", 1}, {"rows", {"a.a"}}}})}};
    json parts = json::array(
        {part(0, 0, 128, 32), sd, part(128, 0, 128, 32), part(0, 32, 128, 32),
         part(128, 32, 128, 32)});
    parts[2]["label"] = "Second";
    parts[3]["label"] = "Third";
    json result = propose(parts);
    expect(!result.value("isError", false) && g_proposed.size() == 2,
           "the parts are one picture, SD and HD are two");
    expect(text(result).find("shows 2 pictures") != std::string::npos,
           "the answer counts the pictures");
    expect(g_proposed[0].hd && g_proposed[0].index == 2 && g_proposed[0].label == "Second" &&
               !g_proposed[1].hd && g_proposed[1].label.empty(),
           "in the order they came, with the first label given");
    bool same = g_proposed[0].pixels.size() == 256 * 64;
    for (uint32_t index = 0; same && index < 256 * 64; ++index) {
        same = g_proposed[0].pixels[index] == colorAt(index % 256, index / 256) &&
               g_proposed[0].write[index] == 1;
    }
    expect(same, "every pixel has the color sent");
    // The call as it always was: palette characters, '.' keeps the pixel.
    expect(g_proposed[1].pixels[0] == kNow && g_proposed[1].write[0] == 0 &&
               g_proposed[1].pixels[1] == 0xf800 && g_proposed[1].write[1] == 1 &&
               g_proposed[1].pixels[2] == kNow && g_proposed[1].write[2] == 0 &&
               g_proposed[1].pixels[3] == 0xf800 && g_proposed[1].write[3] == 1,
           "palette rows still work");

    // Overlapping parts of both kinds: the later one counts, a pixel it keeps stays the
    // earlier part's. Another kind with the same index is another picture.
    result = propose(json::array(
        {{{"index", 0},
          {"palette", {{"a", "#ff0000"}}},
          {"patches", json::array({{{"rows", {"aaaa"}}}})}},
         {{"index", 0},
          {"patches", json::array({{{"x", 1}, {"rgb565", {"07E0....001f"}}}})}},
         {{"kind", "background"},
          {"index", 0},
          {"patches", json::array({{{"rgb565", {"ffff"}}}})}}}));
    expect(!result.value("isError", false) && g_proposed.size() == 2 &&
               g_proposed[1].kind == CDMDPI_PICTURE_BACKGROUND &&
               g_proposed[1].pixels[0] == 0xffff,
           "a frame and a background");
    expect(g_proposed[0].pixels[0] == 0xf800 && g_proposed[0].pixels[1] == 0x07e0 &&
               g_proposed[0].pixels[2] == 0xf800 && g_proposed[0].pixels[3] == 0x001f &&
               g_proposed[0].pixels[4] == kNow && g_proposed[0].write[4] == 0,
           "the later part counts where they overlap");

    expect(refused({{"rgb565", {"f80"}}}, "four characters"), "half a pixel is refused");
    expect(refused({{"rgb565", {"f80g"}}}, "four hex digits"), "and what is no hex digit");
    expect(refused({{"rgb565", {"-001"}}}, "four hex digits"), "a sign");
    expect(refused({{"rgb565", {"f8.."}}}, "four hex digits"), "a pixel kept in part");
    expect(refused({{"x", 127}, {"rgb565", {"f800f800"}}}, "outside"),
           "a color outside the picture");
    expect(refused({{"rows", {"a"}}, {"rgb565", {"f800"}}}, "either"), "both formats at once");
    expect(refused({{"x", 1}}, "either"), "a patch without pixels");
    expect(refused({{"rows", {"b"}}}, "not in the palette"), "an unknown palette character");
    std::cout << "pictures tests passed\n";
}
