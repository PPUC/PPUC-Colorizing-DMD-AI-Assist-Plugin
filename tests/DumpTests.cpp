// A dump the editor checked (editor API 22): the findings and the frames a tool takes from it,
// on a project and a dump made up here.

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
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
        std::cerr << "FAIL: dumps: " << message << '\n';
        std::exit(1);
    }
}

constexpr uint32_t kPixels = 128 * 32;
constexpr uint32_t kFrames = 4;
constexpr uint32_t kDumpFrames = 5;
// Dump frame n has n + 1 lit pixels at the start. Frame 3 is unknown, 2 does not follow the ROM.
constexpr uint32_t kIdentified[kDumpFrames] = {0, 1, 1, CDMDPI_NONE, 2};

uint64_t g_revision = 5;
// The check: what it was asked for, whether it is under way, and the revision it was made with.
std::vector<std::string> g_checked;
cdmdpi_dump_callback g_done = nullptr;
void* g_doneData = nullptr;
bool g_hasDump = false;
uint64_t g_dumpRevision = 0;
uint32_t g_answer = CDMDPI_DUMP_OK;
bool g_busy = false;
// What libserum was fed last: the lit pixels of each frame.
std::vector<uint32_t> g_fed;
std::vector<uint8_t> g_added;

int MSGPIAPI projectInfo(ColorizingDMDProjectInfo* info)
{
    *info = {};
    info->hasProject = 1;
    info->frameCount = kFrames;
    info->colorCount = 4;
    info->originalWidth = info->sdWidth = 128;
    info->originalHeight = info->sdHeight = 32;
    info->revision = g_revision;
    return 1;
}
int MSGPIAPI frameInfo(uint32_t, ColorizingDMDFrameInfo* info)
{
    *info = {};
    info->comparisonMask = info->triggerId = info->background = info->section = CDMDPI_NONE;
    return 1;
}
uint32_t fill(uint32_t lit, uint8_t* pixels, uint32_t capacity, uint32_t* width, uint32_t* height)
{
    if (width) {
        *width = 128;
    }
    if (height) {
        *height = 32;
    }
    if (pixels && capacity >= kPixels) {
        std::fill(pixels, pixels + kPixels, uint8_t{0});
        std::fill(pixels, pixels + lit, uint8_t{3});
    }
    return kPixels;
}
uint32_t MSGPIAPI originalFrame(uint32_t, uint8_t* pixels, uint32_t capacity, uint32_t* width,
                                uint32_t* height)
{
    return fill(100, pixels, capacity, width, height);
}
uint32_t MSGPIAPI colorizedFrame(uint32_t, int, uint16_t*, uint32_t, uint32_t* width,
                                 uint32_t* height)
{
    *width = 128;
    *height = 32;
    return kPixels;
}
int MSGPIAPI section(uint32_t, char*, uint32_t, uint32_t*)
{
    return 0;
}
uint32_t MSGPIAPI terms()
{
    return CDMDPI_RELEASE_CAN_SIGN | CDMDPI_RELEASE_PPUC_DMD_ONLY | CDMDPI_RELEASE_FIXED;
}
uint32_t MSGPIAPI frameTags(uint32_t frame, char* tags, uint32_t capacity)
{
    const std::string text = frame == 1 || frame == 2 || frame == 3 ? "review required" : "";
    if (tags && capacity > text.size()) {
        std::copy_n(text.c_str(), text.size() + 1, tags);
    }
    return static_cast<uint32_t>(text.size() + 1);
}
int MSGPIAPI runOriginals(const uint8_t* originals, uint32_t count, int,
                          ColorizingDMDRuntimeResult* results, uint16_t* pictures)
{
    g_fed.clear();
    for (uint32_t frame = 0; frame < count; ++frame) {
        const uint8_t* first = originals + static_cast<std::size_t>(frame) * kPixels;
        g_fed.push_back(static_cast<uint32_t>(std::count(first, first + kPixels, uint8_t{3})));
        results[frame] = {CDMDPI_RUNTIME_NEW, 1, 1};
    }
    if (pictures) {
        std::fill(pictures, pictures + static_cast<std::size_t>(count) * kPixels, uint16_t{0xf800});
    }
    return 1;
}
int MSGPIAPI beginEdit(uint32_t, const char*)
{
    return 1;
}
int MSGPIAPI endEdit(uint32_t, int)
{
    return 1;
}
int MSGPIAPI addFrame(uint32_t, const uint8_t* original, uint32_t count, uint32_t, uint32_t* frame)
{
    g_added.assign(original, original + count);
    *frame = kFrames;
    return 1;
}

int MSGPIAPI checkDump(uint32_t, const char* path, cdmdpi_dump_callback done, void* userData)
{
    if (g_busy) {
        return 0;
    }
    g_checked.emplace_back(path);
    g_done = done;
    g_doneData = userData;
    return 1;
}
int MSGPIAPI dumpInfo(uint32_t, ColorizingDMDDumpInfo* info)
{
    if (!g_hasDump) {
        return 0;
    }
    *info = {};
    info->frameCount = kDumpFrames;
    info->findingCount = 3;
    info->hasPlayed = 1;
    info->playedCompared = 4;
    info->playedSame = 3;
    info->damagedLine = 77;
    info->revision = g_dumpRevision;
    return 1;
}
int MSGPIAPI dumpFinding(uint32_t, uint32_t index, ColorizingDMDDumpFinding* finding)
{
    const ColorizingDMDDumpFinding findings[] = {
        {CDMDPI_FINDING_NOT_IDENTIFIED, CDMDPI_NONE, 1, 3, 0},
        {CDMDPI_FINDING_CONTENT_MISSING, 1, 2, 2, 42},
        {CDMDPI_FINDING_PLAYED_DIFFERS, 0, 1, 0, 9},
    };
    *finding = findings[index];
    return 1;
}
uint32_t MSGPIAPI findingPositions(uint32_t, uint32_t index, uint32_t* positions, uint32_t capacity)
{
    const std::vector<uint32_t> all[] = {{3}, {1, 2}, {0}};
    if (positions && capacity >= all[index].size()) {
        std::copy(all[index].begin(), all[index].end(), positions);
    }
    return static_cast<uint32_t>(all[index].size());
}
int MSGPIAPI dumpFrame(uint32_t, uint32_t position, ColorizingDMDDumpFrame* frame)
{
    *frame = {position * 40, 40, kIdentified[position], CDMDPI_NONE};
    return 1;
}
uint32_t MSGPIAPI dumpOriginal(uint32_t, uint32_t position, uint8_t* pixels, uint32_t capacity,
                               uint32_t* width, uint32_t* height)
{
    return fill(position + 1, pixels, capacity, width, height);
}
uint32_t MSGPIAPI dumpPlayed(uint32_t, uint32_t position, uint16_t* pixels, uint32_t capacity,
                             uint32_t* width, uint32_t* height)
{
    // The recording of the machine ends before the last frame.
    if (position + 1 == kDumpFrames) {
        return 0;
    }
    if (width) {
        *width = 128;
    }
    if (height) {
        *height = 32;
    }
    if (pixels && capacity >= kPixels) {
        std::fill(pixels, pixels + kPixels, uint16_t{0x07e0});
    }
    return kPixels;
}

}  // namespace

void runDumpTests()
{
    ColorizingDMDEditorAPI api{};
    api.version = 22;
    api.GetProjectInfo = &projectInfo;
    api.GetFrameInfo = &frameInfo;
    api.GetOriginalFrame = &originalFrame;
    api.GetColorizedFrame = &colorizedFrame;
    api.GetSection = &section;
    api.GetReleaseTerms = &terms;
    api.GetFrameTags = &frameTags;
    api.RunOriginals = &runOriginals;
    api.BeginEdit = &beginEdit;
    api.EndEdit = &endEdit;
    api.AddFrame = &addFrame;
    api.CheckDump = &checkDump;
    api.GetDumpInfo = &dumpInfo;
    api.GetDumpFinding = &dumpFinding;
    api.GetDumpFindingPositions = &findingPositions;
    api.GetDumpFrame = &dumpFrame;
    api.GetDumpOriginal = &dumpOriginal;
    api.GetDumpPlayed = &dumpPlayed;
    // The editor answers a check after the call, between two others.
    const Editor editor(&api, 1, [](const std::function<void()>& work) {
        if (g_done) {
            const cdmdpi_dump_callback done = std::exchange(g_done, nullptr);
            if (g_answer == CDMDPI_DUMP_OK) {
                g_hasDump = true;
                g_dumpRevision = g_revision;
            }
            done(g_doneData, g_answer, g_answer == CDMDPI_DUMP_FAILED ? "no such file" : "");
        }
        work();
    });
    const auto text = [](const json& result) {
        return result["content"][0]["text"].get<std::string>();
    };
    const auto has = [&text](const json& result, const std::string& part) {
        const bool found = text(result).find(part) != std::string::npos;
        if (!found) {
            std::cerr << "answer: " << text(result) << '\n';
        }
        return found;
    };
    const auto refused = [&](const json& result, const std::string& reason) {
        return result.value("isError", false) && has(result, reason);
    };

    expect(refused(callTool(editor, "check_dump", json::object()), "'path'"), "no dump named");
    expect(refused(callTool(editor, "get_frame_text", {{"dump_frame", 1}}), "Run check_dump"),
           "no frames before a check");
    g_busy = true;
    expect(refused(callTool(editor, "check_dump", {{"path", "/game.txt"}}), "busy"), "busy");
    g_busy = false;
    g_answer = CDMDPI_DUMP_FAILED;
    expect(refused(callTool(editor, "check_dump", {{"path", "/game.txt"}}), "no such file"),
           "why it failed");
    g_answer = CDMDPI_DUMP_CANCELLED;
    expect(refused(callTool(editor, "check_dump", {{"path", "/game.txt"}}), "author cancelled"),
           "the author cancelled");
    g_answer = CDMDPI_DUMP_OK;
    g_checked.clear();

    json result = callTool(editor, "check_dump", {{"path", "/game.txt"}});
    expect(!result.value("isError", false) && g_checked == std::vector<std::string>{"/game.txt"},
           "the editor checks the dump");
    expect(has(result, "0: not identified | - | - | 0 | 3 | 3\n") &&
               has(result, "1: does not follow the ROM | 1 (-, mask -) | review required | 42 | 2 "
                           "| 1, 2\n") &&
               has(result, "1 hints not listed") && has(result, "3 of 4 frames") &&
               has(result, "damaged from line 77") &&
               text(result).find("another picture |") == std::string::npos,
           "the errors, the hints only counted");
    expect(result["content"].size() == 3 && result["content"][2]["type"] == "image" &&
               g_fed == std::vector<uint32_t>{3, 4, 2, 3},
           "pictured with libserum fed the identified frame before, then the one that shows it");
    result = callTool(editor, "check_dump", {{"hints", true}, {"start", 2}, {"pictures", false}});
    expect(g_checked.size() == 1 && result["content"].size() == 1 &&
               has(result, "2: hint: machine showed another picture | 0 ") &&
               text(result).find("\n1: ") == std::string::npos,
           "the next page does not check again");

    // The author's tag: also frames without a finding.
    result = callTool(editor, "check_dump", {{"tag", "review required"}});
    expect(has(result, "0: does not follow the ROM | 1 ") &&
               has(result, "1: nothing found | 2 (-, mask -) | review required | 0 | 4 | 4\n") &&
               has(result, "2: not in this dump | 3 ") &&
               text(result).find("not identified") == std::string::npos,
           "the frames of a tag, where the dump shows them");
    expect(g_fed == std::vector<uint32_t>{2, 3, 3, 5},
           "an unidentified frame before is no start for libserum's search: the one before it");
    result = callTool(editor, "check_dump", {{"frames", {0}}});
    expect(has(result, "0: hint: machine showed another picture | 0 "), "frames with their hints");
    expect(refused(callTool(editor, "check_dump", {{"frames", {9}}}), "does not exist"),
           "a frame the project does not have");

    // The project or the file changed.
    ++g_revision;
    result = callTool(editor, "check_dump", json::object());
    expect(g_checked == std::vector<std::string>({"/game.txt", "/game.txt"}),
           "a changed project is checked again");
    result = callTool(editor, "check_dump", {{"path", "/other.txt"}});
    expect(g_checked.size() == 3 && g_checked.back() == "/other.txt", "another dump");

    // Dump frames where an original is taken.
    result = callTool(editor, "get_frame_text", {{"dump_frame", 2}});
    expect(has(result, "Dump frame 2") && has(result, "\n33300"), "a dump frame as text");
    expect(refused(callTool(editor, "get_frame_text", {{"dump_frame", 5}}), "(0 .. 4)") &&
               refused(callTool(editor, "get_frame_text", {{"dump_frame", -1}}), "from 0 on"),
           "one the dump does not have");
    expect(has(callTool(editor, "identify_original", {{"dump_frame", 2}}), "matches no frame"),
           "a dump frame identified");
    result = callTool(editor, "run_runtime",
                      {{"sequence",
                        {0, {{"dump_from", 1}, {"dump_to", 3}}, {{"dump_frame", 4}, {"repeat", 2}}}},
                       {"pictures", false}});
    expect(g_fed == std::vector<uint32_t>{100, 2, 3, 4, 5, 5} && has(result, "1: dump frame 1 |") &&
               has(result, "5: dump frame 4 |"),
           "a run of the dump's frames through libserum");
    expect(refused(callTool(editor, "run_runtime",
                            {{"sequence", {{{"dump_from", 3}, {"dump_to", 1}}}}}),
                   "in the dump's order"),
           "a run backwards");
    const json add = {{"op", "add_frame"}, {"like", 0}, {"original", {{"dump_frame", 3}}}};
    result = callTool(editor, "apply_identification_changes", {{"changes", json::array({add})}});
    expect(!result.value("isError", false) && g_added.size() == kPixels &&
               std::count(g_added.begin(), g_added.end(), uint8_t{3}) == 4,
           "a dump frame added to the project");

    api.version = 21;
    expect(refused(callTool(editor, "check_dump", {{"path", "/game.txt"}}), "version 22") &&
               refused(callTool(editor, "get_frame_text", {{"dump_frame", 0}}), "version 22"),
           "an older editor");
    std::cout << "dump tests passed\n";
}
