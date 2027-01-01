# ColorizingDMD AI Assist

A plugin for the [PPUC Colorizing DMD](https://github.com/PPUC/PPUC-Colorizing-DMD) editor
that lets an AI assistant (Claude Code, Claude Desktop) work on the project open in the editor,
through a local MCP endpoint. The author stays in control: the assistant reads the project,
analyses it and proposes; changes become ordinary undoable edits in the editor.

For a closed group of testers; it is not part of the editor's public releases. See
[docs/plan.md](docs/plan.md) for why and how.

## License of the projects it changes

- AI Assist works only with your signing key and its certificate (Settings -> Signing in the
  editor), also for reading.
- It changes only projects released under the PPUC Colorization License 1.0, PPUC/DMD only
  (PPUC-CL-1.0-PDO), and signed. Before the first change the editor asks you, once per project;
  when you agree, the license and the signature are fixed for this project, also against Undo.
- A project that has both already is not asked about; they are only fixed.
- When you decline, the project stays as it is and AI Assist only reads it.
  If you change your mind, choose this license and the signature in `File -> Project Settings`;
  the next change then fixes them.
- Agree only if everyone who worked on the colorization does.

This is your decision for your colorization, not a condition of the plugin's own license.

## State

- Needs editor API version 16.
- Reading: project summary, frame list, frames as images for the model, selection; pointing
  the author at frames.
- Retheming template: a survey, a preview per frame and the strip itself, applied as one
  undoable step (needs editor API version 2).
- Identification: comparison masks and the frames they catch, originals as text, which frames
  an original matches; libserum run over sequences of ROM frames (also frames the project
  lacks), and changes to masks, shape modes, dynamic zones and colors tried on such sequences
  and taken back, or applied as one undoable step (needs editor API version 5); new frames
  from a dump for ROM frames no project frame can catch, with the settings of another frame, and
  frames moved, as the
  search order matters (needs version 6).
- Tidying up: which frames and sprites lack HD (`hd_survey`), Create HD with the editor's
  filters, deleting frames, naming and deleting sections (needs editor API version 8).
- Colorizing: a reference frame's colors carried to frames that show the same picture, the
  differing pixels filled as the reference colors that shade nearby (`colorize_from_reference`),
  and pictures the assistant draws (`propose_pictures`: palette characters or exact RGB565
  colors, a large picture also in parts), both proposed in the editor's review window; sprites and backgrounds as pictures (needs editor API version 3).
- Analyses: what varies in the frames of a scene (`varying_regions`), patterns that recur at
  other places as sprite candidates (`sprite_candidates`), comparison masks that can be merged
  without frames catching each other (`mask_merges`, the change `merge_masks`).
- New projects from a ROM: when wpc-re recorded the dump, it also proposes the comparison masks
  and dynamic zones and has checked them against every recorded frame (`dump_proposal`, the
  change `apply_dump_proposal`, one undoable step). Frames that have a mask stay as they are.
  A proposal by scenes (its default since the end of 2026) also sets shape modes, and its zones
  cover the whole frame as layers of color for the numbers, the texts and the picture. Frames you
  have painted in more than one color per shade are left as they are, unless you ask for them.
- PUP packs: the bitmaps on which a pack plays its videos (`PupCapture/<n>.bmp`) are found in the
  project's frames, which then fire the trigger from Serum (`pup_trigger_proposal`, the change
  `apply_pup_triggers`, one undoable step; needs editor API version 15).
- Scenes: scenes made of project frames, the frames that start them (needs editor API version
  9) and the frames' durations (version 13); the editor's own Edit menu helpers such as shadows
  and dynamic to static (`run_editor_actions`, version 12).
- The rest of the editor's sections (needs editor API version 15): sprites captured from frames,
  their names, shape modes and detection areas and the frames' sprite slots; palettes and color
  sets; color rotations; PUP and monochrome triggers and DOF events; speaker lights and light
  effects; brightness and frames pasted onto frames (`get_frame_details`, `get_project_colors`
  and the changes of `apply_identification_changes`).
- Backgrounds: new ones, the frames that have them, and a background mask per frame, SD and HD
  (`add_background`, `set_frame_background`, `set_background_mask`; new backgrounds and masks
  need editor API version 18).
- Tags: the assistant reads the frames' tags, works on the frames of a tag or takes them as an
  example ("colorize the frames tagged Multiball like those tagged Multiball done"), and tags
  frames itself, for example `review required` (the change `change_tags`; needs editor API
  version 19). The editor's frame filter lists the frames of a tag.
- Checking a dump: `check_dump` has the editor feed a recording of the game to libserum and lists
  the frames it does not identify or whose picture does not follow the ROM, with the ROM's frame,
  what the player sees and, when it was recorded, what the machine showed. With a tag such as
  `review required` it works on the frames you tagged. Frames of the dump can be fed to libserum
  to try a fix (`{"dump_frame": n}`, `{"dump_from": n, "dump_to": m}`) and added to the project
  (needs editor API version 22). It does not find wrong colors or zones a few pixels too narrow:
  look yourself as well.
- Skills: how you work, written down for the assistant, and passed on to other authors as a file
  (`list_skills`, `get_skill`, `save_skill`; see "Skills" below; saving, importing and exporting
  need editor API version 20, the skill store version 21).

## Build

Needs the ColorizingDMD sources (for the editor API header) and the vpinball sources the editor
is built with (for the plugin SDK headers); nothing else to install: the HTTP server
(cpp-httplib 0.18.3) and JSON (nlohmann/json 3.11.3) are in `third-party/`.

    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCOLORIZINGDMD_DIR=/path/to/ColorizingDMD \
        -DVPINBALL_DIR=/path/to/vpinball \
        -DCOLORIZINGDMD_PLUGIN_DIR=/path/to/editor/build/vpx-plugins
    cmake --build build

The plugin's folder is `build/AIAssist` (`plugin.cfg`, the library, `LICENSE`, this README
and `THIRD-PARTY-NOTICES.md`); with
`COLORIZINGDMD_PLUGIN_DIR` it is copied into a development editor's plugin folder. For a
packaged editor, copy `AIAssist` into its plugin folder (`plugins` beside the program on
Windows and Linux, `ColorizingDMD.app/Contents/PlugIns/vpx` on macOS).

CI (`.github/workflows/build.yml`) builds and tests the plugin with warnings as errors for
Windows (MinGW), Linux x86_64 and aarch64 and macOS arm64, against the editor API of a pinned
editor commit (`COLORIZINGDMD_SHA`) and the vpinball plugin SDK the editor pins
(`VPINBALL_SHA`). Every run uploads a plugin package per platform; a tag `v<version>` (as in
`CMakeLists.txt` and `plugin.cfg`) collects them into a draft release.

## Use

1. In the editor, check `AI Assist` under Settings -> Plugins (it loads at once and at every
   start).
2. The `AI Assist` tab of the editor's `Settings` (in an editor with API version 16:
   `Plugins -> AI Assist: Connection...`) shows the address and the command for Claude Code:
   `claude mcp add --transport http colorizingdmd http://127.0.0.1:8975/mcp --header
   "Authorization: Bearer <token>"`. The token is kept by the editor and stays the same.
3. Set up your signing key under Settings -> Signing, if you have none yet.
4. Open a project in the editor and ask Claude about it.

The endpoint listens on 127.0.0.1 only (port 8975, or the next free one up to 8984; the settings
tab sets another) and answers only requests with the token.

Tools: `project_summary`, `list_frames`, `get_frame_image` (original, colorized, comparison
mask, dynamic zones; enlarged with a pixel grid), `get_selection`, `show_frames`,
`get_contact_sheet` (many frames in one picture), for the retheming template `retheme_survey`,
`retheme_preview` and `retheme_apply`, and for identification `comparison_masks`,
`find_identification_conflicts`, `get_frame_text`, `identify_original`, `run_runtime`,
`try_identification_changes` and `apply_identification_changes` (which also take the HD,
frame and section changes), `check_dump`, and `hd_survey`.

### Skills

A skill is a text that tells the assistant how you want a kind of work done, for example how you
colorize score screens. Skills belong to you, not to a project.

- **Save one:** ask the assistant, for example "save how we just did the score screens as a
  skill". The editor shows you the text; change what you like, and press `Save`. Nothing is saved
  without that.
- **Use it:** the assistant reads a skill when its description fits the work, or when you name it.
  In Claude Code each one is a slash command too (`/mcp__colorizingdmd__<name>`; new ones appear
  after connecting again).
- **Manage them:** `Plugins -> AI Assist: Skills...` shows each skill with its whole text, turns it
  off and on, imports, exports and deletes.
- **Pass one on:** `Export...` writes one file (`<name>.skill.md`). Read the text first and take out
  what is not meant for others; that changes the file only, not your own skill. It has to name an
  author and a license.
- **Import one:** `Import...` shows the whole text of the file. A skill tells your assistant what to
  do, so read it and import it only if you trust who wrote it. A text with characters that do not
  show is refused, as it could say more than you see.
- **Skill store:** `Store...` lists the skills other authors share, with author, description, the
  GitHub account that published it and whether you have it or an older version. `Install...` shows
  the whole text first. `Publish...` in the skills window sends one of yours to the review group;
  it is in the store once one of them approves it, under your GitHub name. `Withdraw...` takes
  yours out again. The store is a private GitHub repository for invited authors
  (`PPUC/colorizing-skills`). The editor asks you once whether AI Assist may use it with your
  GitHub account, and signs you in if you are not; the plugin does not get your access token.

A skill does not replace your agreement to changes, nor the license a project needs. The files are
`<name>/SKILL.md`, the format of Claude's skills, in the folder `skills` of the editor's user data
(`~/Library/Application Support/ppuc.org/PPUC Colorizing DMD` on macOS,
`%APPDATA%\ppuc.org\PPUC Colorizing DMD` on Windows, `~/.local/share/ppuc.org/PPUC Colorizing DMD`
on Linux). An update of the plugin leaves them alone.

Identification: when a wrong frame or no frame shows (players report a score that is not
shown after the game, say), ask Claude to find out why. It looks for masks that compare
little and frames that catch others, builds the ROM frames the project lacks (a score with
other digits) from the glyphs of project frames, runs them through libserum in the order a
game shows them, tries a fix on the same sequences and shows you the result; it applies the
fix only when you agree, as one undo step.

Retheming: ask for a retheming template of the open project. The template keeps the text that
varies (scores, counts, ball, player) as whole lines with their labels and blacks out the rest,
graphics always, as they are the old theme's artwork. The assistant runs the survey, reads the
text frames nothing is kept of on contact sheets for text any game has (BONUS 12X, MULTIBALL,
SHOOT AGAIN, PLAYER 1) to keep, looks at the frames where the rule is doubtful, shows its
proposals, and strips the project only when you agree. One Undo takes it back; save the template under a new name.

PUP packs: ask Claude to carry the DMD triggers of a pack over to the open project, and name the
pack's folder (the one with `triggers.pup` and `PupCapture`).

- **What it does:** it compares each bitmap with every frame, as the PUP plugin compares it with
  the ROM's frames, and gives the frames that show it the trigger `D<n>`.
- **All or nothing:** once one frame has a PUP trigger, the PUP plugin leaves the DMD triggers to
  Serum and compares no bitmaps any more. A trigger without a frame then never fires.
- **Bitmaps no frame shows** are listed with their pictures, with the frames that show them in
  other shades and with what the runtime shows instead. When that is a frame of another trigger,
  the wrong video would play until a dump brings the missing picture. A pack's bitmap never
  becomes a frame.
- **Several bitmaps in one frame:** a frame has one trigger. The lowest number is taken, as the
  PUP plugin does; another choice is made by hand.
- **Masks:** a frame whose mask ignores part of the bitmap's picture also fires for other content
  there. The list names these frames and how much is ignored.
- **Repeated triggers:** Serum fires a trigger again when a frame without it came in between, the
  PUP plugin only after another trigger.

Triggers the pack does not use are left out, and frames that have another PUP trigger keep it,
unless you want it otherwise.

Tests (no editor needed): `ctest --test-dir build`.

## License

GPLv3 or later, as the editor.

cpp-httplib and nlohmann/json are MIT licensed; `THIRD-PARTY-NOTICES.md` has their notices and
goes into the plugin's folder.
