# AI-Assisted Colorization: the plan

Status: in development. This repository is the plugin; the editor API it uses is part of the
editor (`plugin-api/ColorizingDMDPlugin.h` in the ColorizingDMD repository).

This is an add-on for a closed group of testers, not part of the public editor releases. The goal
is to save authors time on the tedious parts, without making it easy to publish low-quality,
machine-made colorizations.

## What the first experiment showed

A user had a general-purpose AI chat colorize Pinball Magic (`pmv112`, 128x32, 4 shades,
4161 frames) from a VPX table, its ROM and gameplay videos, then write a ColorizingDMD project
(`pmv112.cRom` + `.cRP`) from the format's source code. The project loads in this editor and
saves back byte-identical, so writing the format was not the problem. What it contains is:

| | AI project | AFM (human) | TRON (human) |
|---|---|---|---|
| Frames | 4161 | 3047 | 5211 |
| Sections | 2 | 68 | 70 |
| Mean share of a frame that is dynamic | 100% | 21% | 37% |
| Distinct static colors per frame | 0 | 26 | 321 |
| Sprites / backgrounds | 0 / 0 | 55 / 102 | 31 / 0 |
| Frames with a comparison mask / shape mode | 13% / 0% | 59% / 48% | 98% / 0% |
| Color rotations | none | 2% of frames | rare |

Every frame is 100% dynamic: the dynamic sets serve as a per-region "shade -> color" lookup
(up to 32 regions per frame, 110 distinct tables). Nothing is painted, and there is no static
content. Its 44 comparison masks are rectangles cutting away 25-87% of the frame, chosen without
looking at what actually varies. The authors' first reactions:

- the result is recognizable but flat, with a lot of room for improvement;
- "all frames seem to be fully dynamic, no static content at all";
- masking oversights: the masks cover the player and ball numbers (so frames of different
  players match each other), and they will fail on large scores, which grow past the masked
  rectangle.

The way it worked was costly too. The chat had to reverse-engineer the file format, render
frames itself to look at them, and could not check its masks against the real frame stream. The
person steering it described results ("muddy", "needs more separation") instead of the AI
seeing them.

Conclusion: the weak points are decisions (what is static, what varies, what a mask must hide,
what is a sprite), and the missing feedback loop. The file format is not one of them. Both are
where the editor can help, for a human author as much as for an AI.

## Shape of the add-on

A plugin in its own repository, which authors in the tester group install into the editor's
plugin folder. (A build option of the editor was the fallback; the plugin route was chosen.)

- **Inside the editor only.** No standalone server: the AI works on the project the author has
  open, through the same edits a human makes. Each change is an ordinary named `EditCommand`:
  visible on the canvas, reviewable, undoable. The author drives, and the AI proposes.
- **A real plugin, through the plugin host the editor already has.** The editor loads VPX
  plugins (DMDUtil for DMD output) through libvpxhost on all three platforms. That interface is
  a C ABI over a message bus: a plugin depends neither on the editor's compiler nor on its Qt
  version, and is found in the plugin folder (`plugins/` beside the exe, `PlugIns/vpx` in the
  macOS bundle). The AI plugin uses the same mechanism, so loading and packaging exist already.
- **What the editor adds: a small editor API on that bus**, versioned and generic (nothing about
  AI in it), so it can live in the main branch and ship in public releases:
  - read: project summary, sections, frames (original, colorized, masks, dynamic data), sprites,
    backgrounds, palettes; frames rendered through libserum; the coverage of a dump;
  - edit: a batch of changes under one name, applied as one undoable step (pixels, dynamic
    zones and sets, comparison masks and their assignment, shape mode, sections, sprites,
    backgrounds), and proposals shown on the canvas before they are applied;
  - UI: a menu entry and a status line for the plugin, the selected frames, a notification when
    the project changes.
- **The plugin repository** (for example `PPUC/ColorizingDMD-AI-Assist`): the analysis code
  (variation, mask merging, sprite candidates, carry-over of colors), the local MCP endpoint
  (Streamable HTTP on `127.0.0.1`, a token shown in the editor), the playbook skill, and CI
  that builds the plugin for macOS arm64, Windows x64 and Linux x64/aarch64. It needs no Qt:
  the API's C types, a header-only HTTP server and a PNG encoder (frames go to the model as
  images).
- **Distribution**: plugin builds go to the tester group only; public releases have the API and
  no AI plugin.

Points to keep in mind:

- The plugin is GPLv3-or-later like the editor, and its source is open to the authors. The
  point of the closed group is only that not everyone who downloads the editor gets it.
- The editor API makes it easier for anyone to write such a plugin. The editor is open source,
  so this cannot be prevented anyway; what the closed group avoids is a ready-made tool in
  everybody's hands.

## Dedicated tools

Each tool has a deterministic part (measured from the project and the dump, testable, and
often useful to authors without any AI) and a judgment part (labels, artistic choices), which
the AI proposes and the author accepts or rejects. Results are proposals shown in the editor
first, then applied as undoable commands.

### Colorize a set of static frames

Authors paint one frame of a scene; the frames around it show the same picture with small
differences.

- Deterministic: carry the reference frame's colors to every frame of the set where the original
  pixel is the same, and list what is left: pixels whose original differs (as `Auto Copy` does
  for a selection, but for whole frames and sets).
- Judgment: the leftover pixels, in the style of the reference: which shade maps to which color
  in which region, from what the reference does with the same shades nearby. Shown as a preview
  per frame.

### Optimize masks for reuse

Authors spend a lot of time merging comparison masks so that fewer remain: fewer masks mean
fewer hashes for libserum per incoming frame.

- Deterministic: for the frames that use masks, find masks that can be merged or replaced by
  another mask without any two frames that must stay apart starting to match (checked against
  the project's frames and, with a dump, against the real frame stream); propose the merges with
  the number of masks saved, and refuse those that break identification.
- Judgment: little; the AI can explain a proposal or rank them.

### Identify dynamic parts

Points, ball in play, player number, credits, timers.

- Deterministic: variation analysis across the frames of a scene in the dump: which pixels
  change, grouped into regions, with how they change (digit-like glyphs that grow to the left,
  a single changing character).
- Judgment: what each region is (score, ball, player), and so what it needs: a comparison mask
  over a score that may grow (sized for the longest score, not the one in the dump), never a mask
  over the player or ball number when frames of different players must stay apart; dynamic
  zones where the content's color must follow its shade.

### Identify possible sprites

- Deterministic: patterns of original pixels that recur at different positions across frames
  (translation-invariant matching), with where and how often they appear, as sprite candidates
  with detection areas.
- Judgment: which candidates are real objects (a ball, a character) and which are coincidences
  (letters of a font), and whether a sprite is needed at all.

Sprites are not the goal: they cost libserum more than dynamic zones. The order is

1. a comparison mask and dynamic zones;
2. pixels painted into the frames, where the same drawing recurs in known frames;
3. a sprite, where a figure with colors of its own moves over a background that changes by
   chance: no set of frames can hold the two together.

### Stamps (idea, for the editor)

Authors also use sprites to save work and to get the same drawing everywhere. For that a stamp
would do: a drawing with its shape, kept in the project and set into frames. Setting it writes
its pixels into the frame. The project remembers where it was set, so that a changed stamp can be
set again everywhere in one step. It is never written to the cROMc and costs nothing when it
plays. It needs a place in the project format and in the editor; nothing is built yet.

### Every maker's displays

Serum is the format for the DMDs of every maker and era, not only WPC. The tools go by the
project's size (128x16 to 256x64) and shades (4, 16, 64). `dump_proposal` reads a file that is
not tied to a maker either, but only wpc-re writes it so far, for 128x32. Dumps of 128x16 are not
matched yet, as the editor stores those frames padded to 128x32.

The file has two versions. In version 1 a mask hides what changes, and only that gets zones. In
version 2 (`byScene`) a mask leaves open what tells the scene, each frame says whether it is
compared in shape mode, and the zones of every frame, also of those without a mask, cover the
whole display. A zone shows one color per shade, so frames the author has painted are left as they
are. Tried with libserum on two games: every recorded frame is found and shown with the ROM's dots.

### Retheming template

Retheming gives a game a new look while keeping what an existing colorization already solved:
which frames are told apart by which comparison masks, and where the content that varies sits
(scores, bonus counts, ball in play, number of players, credits). The template is the project
stripped down to that, for a new author (or the assistant) to paint the new theme on.

What `afm_113b` shows (3047 frames, 68 sections): 1816 frames have dynamic zones, and they are
used for more than the varying content: in many sections they cover 25-60% of the frame, to
color fixed text by its shades. But about 90% of the dynamic pixels lie under the frame's
comparison mask, which hides exactly the content that varies from identification. The
exceptions are few sections (6% in one, 37% in another, two with dynamic zones and no mask).

- Deterministic: the original frames are read as text lines (glyphs of a DMD font side by
  side, inverse text in a bar included) and graphics. A text line where any of it lies under the
  frame's comparison mask varies; it stays whole with its colors, and so do the lines right
  above and below it (its labels: `BALL 1`, `HITS FOR SUPER JETS`). Dynamic zones stay where
  they reach kept text: whole when they hold no graphics (a zone sized for a growing score),
  else around the text. Everything else is blacked out, graphics always, as they are the old
  theme's artwork (getting a label back is less work for the new author than removing artwork
  from every frame). All backgrounds and color rotations go. Sprites, comparison masks, shape
  modes, triggers, sections and durations stay. The first rule (dynamic zones under the mask)
  cut words at the mask's edge in 774 of `afm_113b`'s frames and kept graphics in dynamic
  zones; this one keeps whole lines. A survey lists, per section, the frames where the rule is
  doubtful (text in a dynamic zone that is not kept), the text frames nothing is kept of with a
  few candidates that differ (64 for the 404 of `afm_113b`), and representative frames, which
  contact sheets show many at a time, as the runtime colors them.
- Judgment: the frames with text any game has (`BONUS 12X`, `MULTIBALL`, `SHOOT AGAIN`,
  `PLAYER 1`, `EXTRA BALL`, `JACKPOT`), read from the candidates, which keep all their text; the doubtful frames (dynamic zones outside the mask that are
  varying content after all, or masked ones that are not). The assistant finds them on the
  contact sheets and proposes them, the author picks.
- Applied as one undoable step (editor API 2: an edit batch).
- Later: the same from a dump without a project, finding the varying content itself.

### DMD triggers of PUP packs

A PUP pack plays its videos when the DMD shows one of its bitmaps. With the triggers in the
colorization Serum fires them, and the PUP plugin compares no bitmaps any more.

- Deterministic: the bitmaps and `triggers.pup` are read as the PUP plugin reads them, each
  bitmap is compared with every frame inside its magenta border, and the frames that show it get
  the trigger.
- Judgment: what is left over. For a bitmap no frame shows, the captured picture tells which
  frame the runtime takes for it and whether that one fires another trigger.
- What a pack for `spagb_100` shows (147 bitmaps, 117 of them used, 7099 frames): 115 are found,
  in 415 frames. One of the other two is in the project in darker shades. The other is missing,
  and a frame whose mask ignores the difference would fire its neighbor's trigger. Two frames
  show the bitmaps of two triggers each.
- Not built: triggers for frames that only a mask makes ambiguous. They need a frame of their
  own, which only a dump can bring: neither the assistant nor a pack's bitmap makes frames.

### Masks for a whole project without wpc-re (planned)

`dump_proposal` needs the file wpc-re writes, so it helps only for games analyzed there. Planned
is the same search on the open project, or on a dump, of any maker's game. Not built yet.

- The search needs only the frames and what changes in each of them, not where they come from:
  few masks shared by many frames, each checked against every frame known.
- What changes has to be found in the frames: digits by their shape and by taking each other's
  place, areas that change while all else stays, small dots that move. That is less certain than
  wpc-re, which knows the score and changes one value at a time. The author has more to check.
- Numbers are seen only as long as they were played, so zones are widened for longer ones.
- Every display size and 4, 16 and 64 shades; no assumption about one maker's fonts.
- The result has the form of a proposal, so showing, trying and applying it exist already.
- It proves only that the frames of the dump are found, not all the ROM can show.

### Read and check

Project summary, sections, frames with filters, masks, dynamic sets, sprites, backgrounds;
rendering through libserum (Runtime view); a detection coverage report for a dump (identified
frames, frames matching the wrong scene, unidentified frames, as the Frame Tester does). These
close the feedback loop the first experiment lacked.

## License and signature of assisted projects

Wanted: a project edited with AI Assist is released under `PPUC-CL-1.0-PDO` and signed.
Built with editor API version 16 (`GetReleaseTerms`, `RequestReleaseTerms`); the wording has not
been checked by a lawyer.

**Not as terms of the plugin.** Plugin and editor are GPLv3 or later, and so is the plugin
SDK's `MsgPlugin.h`. The GPL allows running the program without conditions (section 2), and a
further restriction (section 10) may be removed by whoever gets it (section 7). What the program
makes is not covered by its license either (section 2).

**As a choice the author makes for the project.** The license comes from the author, who agrees
before the first edit; the software sets it and keeps it. Whoever changes the source can take
that out, and the GPL allows it. Rules for what PPUC itself offers (certificates, lists of
colorizations, membership of the tester group) are separate from the program's license and can
ask for the same.

How it works:

- **Key first:** AI Assist needs a signing key with a trusted certificate (`canSign()`) for
  everything. Without one it says where to get it (Settings -> Signing).
- **Asked once per project,** before the first edit; reading asks nothing. The dialog names the
  license, that it and the signature stay fixed for this project, and what that means. Declining
  changes nothing, and AI Assist does not edit the project; it is not asked again until the
  editor starts anew; an author who changes their mind sets the license and the signature in the
  project settings, and the next change fixes them.
  The tool call does not wait for the answer: the assistant is told that the author is being asked.
- **No question** when the project has this license and signs already: it is only locked, and a
  status line says so.
- **Locked** are the license, `PPUC/DMD only` and `Sign the exported .cROMc`. Author, contact and
  URL stay free. The settings show why they are locked. Undo does not lift the lock.
- **The export** of a locked project is refused without a usable key, instead of being unsigned.
- **In the editor, not in the plugin:** the lock is saved in the project, also holds without the
  plugin, and goes along in team projects. The editor API gets a generic call for it (a plugin
  asks for a license and signature) and stays free of anything about AI.

To settle:

- Projects of several authors: all of them have to agree, not only the one at the editor.
- Projects released before under another license: copies already out keep it.
- An older editor does not know the lock and would drop or ignore it.
- How far a colorization made mostly by an AI is protected by copyright at all, as the license
  rests on that.

## Knowledge instead of training

Fine-tuning a model is out of reach and unnecessary at first. What helps is context:

- **A colorization playbook** (a Claude skill shipped with the add-on): the workflow authors
  follow, how to split scenes into sections, when to use static paint, dynamic zones, comparison
  masks, shape mode, sprites, backgrounds and rotations, common mistakes (the ones above), and
  that the AI asks the author about artistic choices instead of guessing them.
- **Reference statistics from authors' projects**, only with their consent: how existing
  projects solved similar scenes, as numbers and examples the tools can retrieve. The projects
  stay local; only derived patterns go into the playbook.
- **MCP prompts** for the main tasks (colorize a set of static frames, review the masks of a
  section, find dynamic parts in a dump), each pulling in the playbook and the relevant tools.

## How to tell whether it works

- Coverage of a real dump: identified frames, wrong matches, unidentified frames.
- Fewer masks after optimization with identical coverage.
- Testers' time for a section with and without the add-on, and their review of the result.
- The statistics of the first section as a smell test (fully dynamic frames, masks over player
  numbers).

## First steps

1. The editor API's read part on the plugin bus (main branch), and the plugin repository with an
   endpoint that only reads (project summary, frames as images, coverage report), built on CI
   for every platform.
2. Variation analysis and the mask merge check in the plugin, with tests; then the
   "identify dynamic parts" and "optimize masks" tools on top.
3. "Colorize a set of static frames": the deterministic carry-over first, the judgment part
   after.
4. Sprite candidates.
5. The playbook draft, reviewed by testers.

Open questions:

- Who is in the tester group, and on what terms authors share projects for reference
  statistics.
- Whether a project saved with assisted edits should say so (a note in the `.cRPX` chunks, for
  example), so that assistance is visible to whoever later works on it.
