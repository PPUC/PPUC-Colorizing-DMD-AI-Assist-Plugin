#pragma once

// The editor API (ColorizingDMDPlugin.h) with C++ types, for the server's threads: every call
// runs on the editor's main thread through the runner (the API is main-thread only) and waits
// for it. Each call costs a round trip to the main thread (up to the editor's 20 ms bus tick),
// so tools that need many frames take a Snapshot, all in one go.

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "ColorizingDMDPlugin.h"

namespace aiassist {

template <typename T>
struct Plane {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<T> pixels;
    [[nodiscard]] bool empty() const { return pixels.empty(); }
    [[nodiscard]] T at(uint32_t x, uint32_t y) const { return pixels[y * width + x]; }
};

struct Section {
    std::string name;
    uint32_t firstFrame = 0;
};

// The project at one moment: what the analyses need of every frame.
struct Snapshot {
    ColorizingDMDProjectInfo project{};
    std::vector<ColorizingDMDFrameInfo> frames;
    std::vector<Plane<uint8_t>> originals;
    std::vector<Plane<uint8_t>> comparisonMasks;
    std::vector<Section> sections;
    // The dynamic zones of the frames that have any (empty for the others); only when the
    // snapshot was asked for them.
    std::vector<Plane<uint8_t>> dynamicMasks;
};

// The editing part of the API (version 2) inside one edit batch, see Editor::edit(). Each call
// returns whether the editor made the change.
class EditSession {
public:
    EditSession(const ColorizingDMDEditorAPI* api, uint32_t endpointId)
        : m_api(api)
        , m_endpoint(endpointId)
    {
    }

    // fill: RGB565, or CDMDPI_NONE for the original's plain look.
    bool resetFramePixels(uint32_t frame, const std::vector<uint8_t>& keep, uint32_t fill) const
    {
        return m_api->ResetFramePixels(m_endpoint, frame, keep.data(),
                                       static_cast<uint32_t>(keep.size()), fill) != 0;
    }
    bool setDynamicZones(uint32_t frame, const std::vector<uint8_t>& sets) const
    {
        return m_api->SetDynamicZones(m_endpoint, frame, sets.data(),
                                      static_cast<uint32_t>(sets.size())) != 0;
    }
    bool setFrameBackground(uint32_t frame, uint32_t background) const
    {
        return m_api->SetFrameBackground(m_endpoint, frame, background) != 0;
    }
    bool deleteBackground(uint32_t background) const
    {
        return m_api->DeleteBackground(m_endpoint, background) != 0;
    }
    bool clearColorRotations(uint32_t frame) const
    {
        return m_api->ClearColorRotations(m_endpoint, frame) != 0;
    }

    // Version 5: identification.
    bool setFrameComparison(uint32_t frame, uint32_t mask, bool shape) const
    {
        return m_api->SetFrameComparison(m_endpoint, frame, mask, shape ? 1 : 0) != 0;
    }
    bool addComparisonMask(const std::vector<uint8_t>& ignored,
                           const std::vector<uint32_t>& frames) const
    {
        return m_api->AddComparisonMask(m_endpoint, ignored.data(),
                                        static_cast<uint32_t>(ignored.size()), frames.data(),
                                        static_cast<uint32_t>(frames.size())) != 0;
    }
    bool setComparisonMask(uint32_t mask, const std::vector<uint8_t>& ignored) const
    {
        return m_api->SetComparisonMask(m_endpoint, mask, ignored.data(),
                                        static_cast<uint32_t>(ignored.size())) != 0;
    }
    bool setDynamicColors(uint32_t frame, uint32_t set, const std::vector<uint16_t>& colors) const
    {
        return m_api->SetDynamicColors(m_endpoint, frame, set, colors.data(),
                                       static_cast<uint32_t>(colors.size())) != 0;
    }
    // Version 6: a frame with the original, made like the frame `like`; nullopt when refused.
    std::optional<uint32_t> addFrame(const std::vector<uint8_t>& original, uint32_t like) const
    {
        if (m_api->version < 6) {
            return std::nullopt;
        }
        uint32_t frame = CDMDPI_NONE;
        if (!m_api->AddFrame(m_endpoint, original.data(), static_cast<uint32_t>(original.size()),
                             like, &frame)) {
            return std::nullopt;
        }
        return frame;
    }
    // Version 8: Create HD of frames (CDMDPI_UPSCALE_*, CDMDPI_HD_*) and of a sprite, deleting
    // frames, sections.
    bool createFrameHd(const std::vector<uint32_t>& frames, uint32_t filter, uint32_t flags) const
    {
        return m_api->version >= 8 &&
               m_api->CreateFrameHd(m_endpoint, frames.data(),
                                    static_cast<uint32_t>(frames.size()), filter, flags) != 0;
    }
    bool createSpriteHd(uint32_t sprite, uint32_t filter) const
    {
        return m_api->version >= 8 && m_api->CreateSpriteHd(m_endpoint, sprite, filter) != 0;
    }
    bool deleteFrames(const std::vector<uint32_t>& frames) const
    {
        return m_api->version >= 8 &&
               m_api->DeleteFrames(m_endpoint, frames.data(),
                                   static_cast<uint32_t>(frames.size())) != 0;
    }
    bool setSection(uint32_t frame, const std::string& name) const
    {
        return m_api->version >= 8 && m_api->SetSection(m_endpoint, frame, name.c_str()) != 0;
    }
    bool deleteSection(uint32_t section) const
    {
        return m_api->version >= 8 && m_api->DeleteSection(m_endpoint, section) != 0;
    }
    // Version 7: Edit -> Copy Frame Settings, the parts (CDMDPI_SETTINGS_*) of source on the
    // frames.
    bool copyFrameSettings(uint32_t source, const std::vector<uint32_t>& frames,
                           uint32_t parts) const
    {
        return m_api->version >= 7 &&
               m_api->CopyFrameSettings(m_endpoint, source, frames.data(),
                                        static_cast<uint32_t>(frames.size()), parts) != 0;
    }
    // Version 6: the frames as one block before the frame `before` (the frame count: behind the
    // last).
    bool moveFrames(const std::vector<uint32_t>& frames, uint32_t before) const
    {
        return m_api->version >= 6 &&
               m_api->MoveFrames(m_endpoint, frames.data(), static_cast<uint32_t>(frames.size()),
                                 before) != 0;
    }
    // Version 9: a scene of the frames (group by group); its ID and first frame, or nullopt
    // when refused.
    std::optional<std::pair<uint32_t, uint32_t>> createScene(
        const ColorizingDMDScene& scene, const std::vector<uint32_t>& frames) const
    {
        if (m_api->version < 9) {
            return std::nullopt;
        }
        uint32_t sceneId = CDMDPI_NONE;
        uint32_t firstFrame = CDMDPI_NONE;
        if (!m_api->CreateScene(m_endpoint, &scene, frames.data(),
                                static_cast<uint32_t>(frames.size()), &sceneId, &firstFrame)) {
            return std::nullopt;
        }
        return std::make_pair(sceneId, firstFrame);
    }
    bool setFrameScene(uint32_t frame, uint32_t scene) const
    {
        return m_api->version >= 9 && m_api->SetFrameScene(m_endpoint, frame, scene) != 0;
    }
    // Version 18: a background of the pictures (RGB565, the planes' sizes; an empty one for a
    // plane without), its index or nullopt when refused.
    std::optional<uint32_t> addBackground(const std::vector<uint16_t>& sd,
                                          const std::vector<uint16_t>& hd) const
    {
        if (m_api->version < 18) {
            return std::nullopt;
        }
        const uint32_t background = m_api->AddBackground(
            m_endpoint, sd.empty() ? nullptr : sd.data(), static_cast<uint32_t>(sd.size()),
            hd.empty() ? nullptr : hd.data(), static_cast<uint32_t>(hd.size()));
        return background == CDMDPI_NONE ? std::nullopt : std::optional<uint32_t>(background);
    }
    // Version 18: where the frame's background shows through on the plane (1), else 0.
    bool setBackgroundMask(uint32_t frame, bool hd, const std::vector<uint8_t>& shown) const
    {
        return m_api->version >= 18 &&
               m_api->SetBackgroundMask(m_endpoint, frame, hd ? 1 : 0, shown.data(),
                                        static_cast<uint32_t>(shown.size())) != 0;
    }
    // Version 19: tags given to the frames and taken from them, each list separated by commas.
    bool changeFrameTags(const std::vector<uint32_t>& frames, const std::string& add,
                         const std::string& remove) const
    {
        return m_api->version >= 19 &&
               m_api->ChangeFrameTags(m_endpoint, frames.data(),
                                      static_cast<uint32_t>(frames.size()), add.c_str(),
                                      remove.c_str()) != 0;
    }
    // Version 13: the frame's duration; CDMDPI_NONE gives a frame of a scene the scene's.
    bool setFrameDuration(uint32_t frame, uint32_t durationMs) const
    {
        return m_api->version >= 13 && m_api->SetFrameDuration(m_endpoint, frame, durationMs) != 0;
    }
    // Version 3: a colorized picture (RGB565, the plane's size), written where write is not 0.
    bool setFramePicture(uint32_t frame, bool hd, const std::vector<uint16_t>& pixels,
                         const std::vector<uint8_t>& write) const
    {
        return m_api->version >= 3 &&
               m_api->SetFramePicture(m_endpoint, frame, hd ? 1 : 0, pixels.data(),
                                      write.empty() ? nullptr : write.data(),
                                      static_cast<uint32_t>(pixels.size())) != 0;
    }
    [[nodiscard]] const ColorizingDMDEditorAPI* api() const { return m_api; }
    [[nodiscard]] uint32_t endpoint() const { return m_endpoint; }

private:
    const ColorizingDMDEditorAPI* m_api;
    uint32_t m_endpoint;
};

// A picture proposed to the author (ReviewPictures): of a frame, background or sprite
// (CDMDPI_PICTURE_*), on one plane, written where write is not 0 (empty write: everywhere).
struct ProposedPicture {
    uint32_t kind = CDMDPI_PICTURE_FRAME;
    uint32_t index = 0;
    bool hd = false;
    std::vector<uint16_t> pixels;
    std::vector<uint8_t> write;
    std::string label;
};

// A sprite as the editor has it (version 3).
struct SpriteData {
    Plane<uint16_t> picture;
    Plane<uint8_t> mask;
};

// What the runtime did with a run of originals (RunOriginals).
struct RuntimeRun {
    std::vector<ColorizingDMDRuntimeResult> results;
    // The display after each frame, RGB565, width x height each; empty without pictures.
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint16_t> pictures;
};

// RunOriginals on the main thread (inside the runner): the originals one after the other, each
// of the original size. nullopt when the editor refused (no project, a bad shade, libserum).
inline std::optional<RuntimeRun> runOriginalsNow(const ColorizingDMDEditorAPI* api,
                                                 const std::vector<uint8_t>& originals,
                                                 uint32_t frameCount, bool withPictures,
                                                 bool hd = false)
{
    if (api->version < 5 || !frameCount) {
        return std::nullopt;
    }
    RuntimeRun run;
    run.results.resize(frameCount);
    if (withPictures) {
        // The SD plane's size is that of a colorized frame; a frame may have no HD picture.
        uint32_t size = 0;
        ColorizingDMDProjectInfo info{};
        if (!hd) {
            size = api->GetColorizedFrame(0, 0, nullptr, 0, &run.width, &run.height);
        } else if (api->GetProjectInfo(&info)) {
            run.width = info.hdWidth;
            run.height = info.hdHeight;
            size = run.width * run.height;
        }
        run.pictures.resize(static_cast<std::size_t>(size) * frameCount);
    }
    if (!api->RunOriginals(originals.data(), frameCount, hd ? 1 : 0, run.results.data(),
                           withPictures ? run.pictures.data() : nullptr)) {
        return std::nullopt;
    }
    return run;
}

class Editor {
public:
    using Runner = std::function<void(const std::function<void()>&)>;

    Editor(const ColorizingDMDEditorAPI* api, uint32_t endpointId, Runner runOnMainThread)
        : m_api(api)
        , m_endpoint(endpointId)
        , m_run(std::move(runOnMainThread))
    {
    }

    [[nodiscard]] int apiVersion() const { return m_api->version; }
    // Runs reads of the API on the main thread, in one go.
    void read(const std::function<void(const ColorizingDMDEditorAPI*)>& reads) const
    {
        m_run([&]() { reads(m_api); });
    }
    // CDMDPI_RELEASE_... (version 16).
    [[nodiscard]] uint32_t releaseTerms() const
    {
        uint32_t terms = 0;
        if (m_api->version >= 16) {
            m_run([&]() { terms = m_api->GetReleaseTerms(); });
        }
        return terms;
    }
    // Has the editor fix the project's license and signature; an author who declined is not
    // asked again. Returns CDMDPI_TERMS_... (version 16).
    [[nodiscard]] int requestReleaseTerms() const
    {
        int answer = CDMDPI_TERMS_REFUSED;
        if (m_api->version >= 16) {
            m_run([&]() { answer = m_api->RequestReleaseTerms(m_endpoint, 0); });
        }
        return answer;
    }
    [[nodiscard]] bool canEdit() const { return m_api->version >= 2; }
    [[nodiscard]] bool canRunRuntime() const { return m_api->version >= 5; }
    // Whether each sprite has an HD picture.
    [[nodiscard]] std::vector<bool> spritesWithHd(uint32_t spriteCount) const
    {
        std::vector<bool> hd(spriteCount, false);
        m_run([&]() {
            for (uint32_t sprite = 0; sprite < spriteCount; ++sprite) {
                hd[sprite] = m_api->GetSpritePicture(sprite, 1, nullptr, 0, nullptr, nullptr) > 0;
            }
        });
        return hd;
    }

    [[nodiscard]] std::optional<RuntimeRun> runOriginals(const std::vector<uint8_t>& originals,
                                                         uint32_t frameCount,
                                                         bool withPictures,
                                                         bool hd = false) const
    {
        std::optional<RuntimeRun> run;
        m_run([&]() { run = runOriginalsNow(m_api, originals, frameCount, withPictures, hd); });
        return run;
    }

    // ---- Version 22: a dump checked by the editor ------------------------------------------
    struct DumpAnswer {
        bool finished = false;
        uint32_t result = CDMDPI_DUMP_FAILED;
        std::string error;
    };
    // Has the editor read and check the dump, and waits for it. nullopt when it did not begin.
    [[nodiscard]] std::optional<DumpAnswer> checkDump(const std::string& path) const
    {
        // The editor answers later on its main thread; what the answer is written to lives
        // until then, also when the wait below ends with an exception as the plugin unloads.
        using Shared = std::shared_ptr<DumpAnswer>;
        const Shared answer = std::make_shared<DumpAnswer>();
        bool begun = false;
        m_run([&]() {
            auto* held = new Shared(answer);
            begun = m_api->version >= 22 &&
                    m_api->CheckDump(m_endpoint, path.c_str(), &dumpChecked, held) != 0;
            if (!begun) {
                delete held;
            }
        });
        if (!begun) {
            return std::nullopt;
        }
        while (true) {
            DumpAnswer now;
            m_run([&]() { now = *answer; });
            if (now.finished) {
                return now;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
    }
    [[nodiscard]] uint32_t endpoint() const { return m_endpoint; }

    // Runs the changes as one edit batch under the name, in one call on the main thread, so
    // the author cannot edit in between: recorded as one undo step when changes returns true,
    // taken back otherwise. Returns false when no batch could begin (no project, or the editor's
    // API has no editing part). *refused (unless null) tells whether the editor refused to record
    // the batch and took it back (from API version 6: in a team project, a partner's claim).
    bool edit(const std::string& name, const std::function<bool(const EditSession&)>& changes,
              bool* refused = nullptr) const
    {
        if (refused) {
            *refused = false;
        }
        if (!canEdit()) {
            return false;
        }
        bool begun = false;
        m_run([&]() {
            if (!m_api->BeginEdit(m_endpoint, name.c_str())) {
                return;
            }
            begun = true;
            bool apply = false;
            try {
                apply = changes(EditSession(m_api, m_endpoint));
            } catch (...) {
                m_api->EndEdit(m_endpoint, 0);
                throw;
            }
            if (!m_api->EndEdit(m_endpoint, apply ? 1 : 0) && apply && refused) {
                *refused = true;
            }
        });
        return begun;
    }

    // The plain color of each original shade (RGB565); empty before API version 2.
    [[nodiscard]] std::vector<uint16_t> plainColors() const
    {
        std::vector<uint16_t> colors;
        if (!canEdit()) {
            return colors;
        }
        m_run([&]() {
            colors.resize(m_api->GetPlainColors(nullptr, 0));
            if (!colors.empty()) {
                m_api->GetPlainColors(colors.data(), static_cast<uint32_t>(colors.size()));
            }
        });
        return colors;
    }

    // A frame's dynamic sets: colors[set * shades + shade], RGB565.
    [[nodiscard]] std::vector<uint16_t> dynamicColors(uint32_t frame) const
    {
        std::vector<uint16_t> colors;
        m_run([&]() {
            colors.resize(m_api->GetDynamicColors(frame, nullptr, 0));
            if (!colors.empty()) {
                m_api->GetDynamicColors(frame, colors.data(), static_cast<uint32_t>(colors.size()));
            }
        });
        return colors;
    }

    // Everything of the project the analyses use, read on the main thread in one go; nullopt
    // without a project.
    [[nodiscard]] std::optional<Snapshot> snapshot(bool withDynamicMasks = false) const
    {
        std::optional<Snapshot> result;
        m_run([&]() {
            ColorizingDMDProjectInfo info{};
            if (!m_api->GetProjectInfo(&info) || !info.hasProject) {
                return;
            }
            Snapshot snapshot;
            snapshot.project = info;
            snapshot.frames.resize(info.frameCount);
            snapshot.originals.resize(info.frameCount);
            for (uint32_t frame = 0; frame < info.frameCount; ++frame) {
                m_api->GetFrameInfo(frame, &snapshot.frames[frame]);
                snapshot.originals[frame] = readOriginal(frame);
            }
            for (uint32_t mask = 0; mask < info.comparisonMaskCount; ++mask) {
                snapshot.comparisonMasks.push_back(readComparisonMask(mask));
            }
            snapshot.sections = readSections();
            if (withDynamicMasks) {
                snapshot.dynamicMasks.resize(info.frameCount);
                for (uint32_t frame = 0; frame < info.frameCount; ++frame) {
                    if (snapshot.frames[frame].hasDynamicPixels) {
                        snapshot.dynamicMasks[frame] = readDynamicMask(frame);
                    }
                }
            }
            result = std::move(snapshot);
        });
        return result;
    }

    // The colorized SD pictures of the frames, in one go.
    [[nodiscard]] std::vector<Plane<uint16_t>> colorizedFrames(const std::vector<uint32_t>& frames) const
    {
        std::vector<Plane<uint16_t>> result;
        m_run([&]() {
            for (uint32_t frame : frames) {
                result.push_back(readColorized(frame, false));
            }
        });
        return result;
    }

    [[nodiscard]] std::optional<ColorizingDMDProjectInfo> project() const
    {
        std::optional<ColorizingDMDProjectInfo> result;
        m_run([&]() {
            ColorizingDMDProjectInfo info{};
            if (m_api->GetProjectInfo(&info) && info.hasProject) {
                result = info;
            }
        });
        return result;
    }

    [[nodiscard]] std::optional<ColorizingDMDFrameInfo> frame(uint32_t index) const
    {
        std::optional<ColorizingDMDFrameInfo> result;
        m_run([&]() {
            ColorizingDMDFrameInfo info{};
            if (m_api->GetFrameInfo(index, &info)) {
                result = info;
            }
        });
        return result;
    }

    // ---- The API itself: on the main thread only (inside m_run) ---------------------------
    [[nodiscard]] Plane<uint8_t> readOriginal(uint32_t frame) const
    {
        Plane<uint8_t> plane;
        const uint32_t size = m_api->GetOriginalFrame(frame, nullptr, 0, &plane.width, &plane.height);
        plane.pixels.resize(size);
        if (size) {
            m_api->GetOriginalFrame(frame, plane.pixels.data(), size, nullptr, nullptr);
        }
        return plane;
    }

    [[nodiscard]] Plane<uint16_t> readColorized(uint32_t frame, bool hd) const
    {
        Plane<uint16_t> plane;
        const uint32_t size =
            m_api->GetColorizedFrame(frame, hd ? 1 : 0, nullptr, 0, &plane.width, &plane.height);
        plane.pixels.resize(size);
        if (size) {
            m_api->GetColorizedFrame(frame, hd ? 1 : 0, plane.pixels.data(), size, nullptr, nullptr);
        }
        return plane;
    }

    [[nodiscard]] Plane<uint8_t> readComparisonMask(uint32_t mask) const
    {
        Plane<uint8_t> plane;
        const uint32_t size = m_api->GetComparisonMask(mask, nullptr, 0, &plane.width, &plane.height);
        plane.pixels.resize(size);
        if (size) {
            m_api->GetComparisonMask(mask, plane.pixels.data(), size, nullptr, nullptr);
        }
        return plane;
    }

    [[nodiscard]] Plane<uint8_t> readDynamicMask(uint32_t frame) const
    {
        Plane<uint8_t> plane;
        const uint32_t size = m_api->GetDynamicMask(frame, nullptr, 0, &plane.width, &plane.height);
        plane.pixels.resize(size);
        if (size) {
            m_api->GetDynamicMask(frame, plane.pixels.data(), size, nullptr, nullptr);
        }
        return plane;
    }

    [[nodiscard]] std::vector<Section> readSections() const
    {
        std::vector<Section> result;
        char name[64];
        uint32_t first = 0;
        for (uint32_t index = 0; m_api->GetSection(index, name, sizeof(name), &first); ++index) {
            result.push_back(Section{name, first});
        }
        return result;
    }

    [[nodiscard]] std::optional<uint32_t> currentFrame() const
    {
        uint32_t frame = CDMDPI_NONE;
        m_run([&]() { frame = m_api->GetCurrentFrame(); });
        return frame == CDMDPI_NONE ? std::nullopt : std::optional<uint32_t>(frame);
    }

    [[nodiscard]] std::vector<uint32_t> selectedFrames() const
    {
        std::vector<uint32_t> frames;
        m_run([&]() {
            frames.resize(m_api->GetSelectedFrames(nullptr, 0));
            if (!frames.empty()) {
                m_api->GetSelectedFrames(frames.data(), static_cast<uint32_t>(frames.size()));
            }
        });
        return frames;
    }

    // ---- Version 3: backgrounds, sprites and the author's review window --------------------
    [[nodiscard]] Plane<uint8_t> readBackgroundMask(uint32_t frame, bool hd) const
    {
        Plane<uint8_t> plane;
        const uint32_t size =
            m_api->GetBackgroundMask(frame, hd ? 1 : 0, nullptr, 0, &plane.width, &plane.height);
        plane.pixels.resize(size);
        if (size) {
            m_api->GetBackgroundMask(frame, hd ? 1 : 0, plane.pixels.data(), size, nullptr,
                                     nullptr);
        }
        return plane;
    }
    [[nodiscard]] Plane<uint16_t> readBackgroundPicture(uint32_t background, bool hd) const
    {
        Plane<uint16_t> plane;
        const uint32_t size = m_api->GetBackgroundPicture(background, hd ? 1 : 0, nullptr, 0,
                                                          &plane.width, &plane.height);
        plane.pixels.resize(size);
        if (size) {
            m_api->GetBackgroundPicture(background, hd ? 1 : 0, plane.pixels.data(), size,
                                        nullptr, nullptr);
        }
        return plane;
    }
    [[nodiscard]] std::vector<uint32_t> readFrameSprites(uint32_t frame) const
    {
        std::vector<uint32_t> sprites(m_api->GetFrameSprites(frame, nullptr, 0));
        if (!sprites.empty()) {
            m_api->GetFrameSprites(frame, sprites.data(), static_cast<uint32_t>(sprites.size()));
        }
        return sprites;
    }
    [[nodiscard]] SpriteData readSprite(uint32_t sprite, bool hd) const
    {
        SpriteData data;
        const uint32_t size = m_api->GetSpritePicture(sprite, hd ? 1 : 0, nullptr, 0,
                                                      &data.picture.width, &data.picture.height);
        data.picture.pixels.resize(size);
        if (size) {
            m_api->GetSpritePicture(sprite, hd ? 1 : 0, data.picture.pixels.data(), size, nullptr,
                                    nullptr);
        }
        const uint32_t maskSize = m_api->GetSpriteMask(sprite, hd ? 1 : 0, nullptr, 0,
                                                       &data.mask.width, &data.mask.height);
        data.mask.pixels.resize(maskSize);
        if (maskSize) {
            m_api->GetSpriteMask(sprite, hd ? 1 : 0, data.mask.pixels.data(), maskSize, nullptr,
                                 nullptr);
        }
        return data;
    }

    [[nodiscard]] Plane<uint8_t> backgroundMask(uint32_t frame, bool hd) const
    {
        Plane<uint8_t> plane;
        m_run([&]() { plane = readBackgroundMask(frame, hd); });
        return plane;
    }
    [[nodiscard]] Plane<uint16_t> backgroundPicture(uint32_t background, bool hd) const
    {
        Plane<uint16_t> plane;
        m_run([&]() { plane = readBackgroundPicture(background, hd); });
        return plane;
    }
    [[nodiscard]] std::vector<uint32_t> frameSprites(uint32_t frame) const
    {
        std::vector<uint32_t> sprites;
        m_run([&]() { sprites = readFrameSprites(frame); });
        return sprites;
    }
    // The sprites of every frame, in one go.
    [[nodiscard]] std::vector<std::vector<uint32_t>> allFrameSprites(uint32_t frameCount) const
    {
        std::vector<std::vector<uint32_t>> sprites(frameCount);
        m_run([&]() {
            for (uint32_t frame = 0; frame < frameCount; ++frame) {
                sprites[frame] = readFrameSprites(frame);
            }
        });
        return sprites;
    }
    [[nodiscard]] SpriteData sprite(uint32_t index, bool hd) const
    {
        SpriteData data;
        m_run([&]() { data = readSprite(index, hd); });
        return data;
    }
    // The background and sprite panels' current ones; CDMDPI_NONE without.
    [[nodiscard]] std::pair<uint32_t, uint32_t> currentBackgroundAndSprite() const
    {
        std::pair<uint32_t, uint32_t> current{CDMDPI_NONE, CDMDPI_NONE};
        m_run([&]() {
            current = {m_api->GetCurrentBackground(), m_api->GetCurrentSprite()};
        });
        return current;
    }

    // Opens the editor's review window with the pictures; the author applies those they want
    // as one undo step. Returns whether the window opened.
    bool reviewPictures(const std::string& title, const std::string& undoName,
                        const std::vector<ProposedPicture>& pictures) const
    {
        if (m_api->version < 3 || pictures.empty()) {
            return false;
        }
        std::vector<ColorizingDMDPicture> entries;
        for (const ProposedPicture& picture : pictures) {
            ColorizingDMDPicture entry{};
            entry.kind = picture.kind;
            entry.index = picture.index;
            entry.hd = picture.hd ? 1 : 0;
            entry.pixels = picture.pixels.data();
            entry.write = picture.write.empty() ? nullptr : picture.write.data();
            entry.count = static_cast<uint32_t>(picture.pixels.size());
            entry.label = picture.label.c_str();
            entries.push_back(entry);
        }
        bool opened = false;
        // The editor copies the pictures at the call; the window tells nothing back the
        // assistant needs (it reads the project again).
        m_run([&]() {
            opened = m_api->ReviewPictures(m_endpoint, title.c_str(), undoName.c_str(),
                                           entries.data(), static_cast<uint32_t>(entries.size()),
                                           &reviewClosed, nullptr) != 0;
        });
        return opened;
    }

    // ---- Version 12: the editor's own actions ----------------------------------------------
    [[nodiscard]] bool editorActionEnabled(const std::string& action) const
    {
        bool enabled = false;
        if (m_api->version >= 12) {
            m_run([&]() { enabled = m_api->IsEditorActionEnabled(action.c_str()) != 0; });
        }
        return enabled;
    }
    bool runEditorAction(const std::string& action) const
    {
        bool ran = false;
        if (m_api->version >= 12) {
            m_run([&]() { ran = m_api->RunEditorAction(m_endpoint, action.c_str()) != 0; });
        }
        return ran;
    }

    bool showFrames(uint32_t current, const std::vector<uint32_t>& frames) const
    {
        bool shown = false;
        m_run([&]() {
            shown = m_api->ShowFrames(current, frames.data(),
                                      static_cast<uint32_t>(frames.size())) != 0;
        });
        return shown;
    }

    // ---- From any thread ------------------------------------------------------------------
    [[nodiscard]] Plane<uint8_t> original(uint32_t frame) const
    {
        Plane<uint8_t> plane;
        m_run([&]() { plane = readOriginal(frame); });
        return plane;
    }
    [[nodiscard]] Plane<uint16_t> colorized(uint32_t frame, bool hd) const
    {
        Plane<uint16_t> plane;
        m_run([&]() { plane = readColorized(frame, hd); });
        return plane;
    }
    [[nodiscard]] Plane<uint8_t> comparisonMask(uint32_t mask) const
    {
        Plane<uint8_t> plane;
        m_run([&]() { plane = readComparisonMask(mask); });
        return plane;
    }
    [[nodiscard]] Plane<uint8_t> dynamicMask(uint32_t frame) const
    {
        Plane<uint8_t> plane;
        m_run([&]() { plane = readDynamicMask(frame); });
        return plane;
    }
    [[nodiscard]] std::vector<Section> sections() const
    {
        std::vector<Section> result;
        m_run([&]() { result = readSections(); });
        return result;
    }

private:
    static void MSGPIAPI reviewClosed(void*, uint32_t) {}
    static void MSGPIAPI dumpChecked(void* userData, uint32_t result, const char* error)
    {
        const std::unique_ptr<std::shared_ptr<DumpAnswer>> held(
            static_cast<std::shared_ptr<DumpAnswer>*>(userData));
        (*held)->result = result;
        (*held)->error = error ? error : "";
        (*held)->finished = true;
    }

    const ColorizingDMDEditorAPI* m_api;
    uint32_t m_endpoint;
    Runner m_run;
};

}  // namespace aiassist
