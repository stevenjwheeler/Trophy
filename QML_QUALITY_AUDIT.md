# Trophy QML Quality Audit — checkpoint report

Status: **initial inspection completed; no application source fixes applied**
Baseline after pulling `main`: `53dd7e3b55939ecfcfd815a2e3805759c1e1c55b`
(“C++ quality audit: tooling, correctness fixes, and formatting (#64)”)

This document preserves the audit findings and the proposed next phase. It is a
checkpoint/reporting artifact, not a claim that the findings below have been
fixed. No QML, C++, settings-key, public QML API, or UI-behaviour changes were
made as part of the inspection.

## 1. What was completed

- Pulled the merged C++ quality audit into `main` by fast-forward from
  `c36b91a` to `53dd7e3`; confirmed a clean worktree before and after.
- Read the merged C++ standard/tooling baseline: `CODING_STANDARD.md`,
  `docs/coding-standards.md`, `.clang-format`, `.clang-tidy`,
  `cmake/TrophyDevelopmentChecks.cmake`, the root CMake development-check
  option, and the CI changes that make clang-format blocking while
  clang-tidy/cppcheck remain local-only.
- Inventoried and inspected **all 42 project QML files** (16,353 lines) plus
  `qml/styles/qmldir`. There are no project QML-side standalone `.js` files;
  the two `.js` files under `website/` are unrelated browser assets.
- Inspected the QML/C++ integration points that affect the frontend:
  `src/main.cpp`, `Application` QML initial/context properties, image
  providers, `WindowChrome`, `SettingsManager`, recording/library/player
  cache services, and the existing QML test fixtures.
- Ran Qt 6.12.1 `qmllint` and `qmlformat` baselines without modifying source
  files (scratch output only).
- Ran focused offscreen runtime probes for two suspected settings-state
  defects. Both reproduced.

## 2. Repository state established

- Qt: CMake declares a Qt 6.5 minimum (`CMakeLists.txt:106`), but the docs
  explicitly warn that this does not guarantee every Qt 6.5 installation
  works because newer policies such as `QTP0004` are used. CI pins Qt 6.12.0;
  the audit host has Qt 6.12.1. Tooling recommendations below therefore use
  Qt 6.12 tools while avoiding features that would silently require newer
  formatting options.
- C++ baseline: C++20, `CODING_STANDARD.md` is authoritative,
  `.clang-format` 18.1.3 is the only CI-blocking formatter, clang-tidy and
  cppcheck are optional/local, Clazy is not configured.
- QML is one CMake module, `TrophyBackend`, declared in `CMakeLists.txt`.
  `Theme.qml` is marked `QT_QML_SINGLETON_TYPE`. The generated module
  `qmldir` correctly declares the singleton; the source directory fallback
  `qml/styles/qmldir` contains only the singleton line and no `module`
  declaration, so standalone linting needs that file passed explicitly with
  `-i` (or `-M`) rather than relying on directory-import discovery.
- Backend exposure is primarily context properties plus a smaller set of
  initial properties for `main.qml`’s required properties. There are 25
  context properties in `Application::exposeServicesToQml()` and six initial
  properties. Only `WindowChrome` is a C++-registered QML element in normal
  use; most services are injected objects, not registered QML types.
- `Application` explicitly resets the QML engine before backend services in
  its destructor, and image providers are engine-owned. No Critical
  QML/C++ lifetime defect was found in the inspected ownership paths.

## 3. QML inventory

| Area | Files | Notes |
| --- | --- | --- |
| Entry/shell | `qml/main.qml` | Window, selection state, global search, dialogs, page stack, player overlay. |
| Pages | Dashboard, Settings, Player, GameList, Info | Large page components; Settings and Player own substantial state machines. |
| Components | SetupWizard, ShareExportDialog, ToastStack, AudioLevelMeter, NavigationRail, OriginalCopyDialog | Wizard/share dialogs contain significant workflow logic. |
| Controls | Trophy* controls, VoiceAppComboBox, AccentColorPicker, SettingsSectionCard, troubleshooter dialogs, GameLibrariesTable | Reusable themed controls; several dialogs override TrophyDialog content. |
| Views | RecordingGrid/List/Card/ListItem, ActiveRecordingCard, RecordingGameIcon, HoverPreview, VideoPlayer | Library delegates and hover-preview lifecycle. |
| Theme | `qml/styles/Theme.qml`, `qmldir` | Singleton palette/typography/spacing/animation tokens. |

Largest files: PlayerPage (2,352 lines), SettingsPage (2,086), DashboardPage
(1,673), main.qml (1,061), GameListPage (986), SetupWizard (962), and
ShareExportDialog (950). Size alone is not treated as a defect; several are
cohesive screens, but PlayerPage, SetupWizard, and ShareExportDialog carry
multiple responsibilities.

## 4. Overall assessment

Trophy’s QML is functional, heavily test-covered at the behaviour level, and
already follows several good patterns: a central Theme singleton, reusable
Trophy* controls, explicit dependency/default properties in many components,
Bound component behaviour in newer files, C++-owned models/workers, and
careful async guards in HoverPreview, waveforms, filmstrips, and snapshots.

The main structural weakness is **state ownership**. Many pages mix three
sources of truth at once: declarative bindings to C++ properties, imperative
writes from `on*Changed` handlers, and QML-local mirrors of backend state.
That is where the verified defects are. The second weakness is consistency:
26 backend/service names are still accessed through context properties in
hundreds of places, formatting helpers are duplicated, and several custom
clickable rectangles bypass normal control focus/accessibility semantics.

No Critical findings were identified. No repository-wide qmlformat migration
is recommended at this stage.

## 5. Findings

### Critical

None found in the inspected QML/C++ lifetime, model, or async paths.

### High — verified

#### H1. Auto-Cleanup confirmation re-enters and can remain open after acceptance

- Locations: `qml/pages/SettingsPage.qml:176-201`, `:1063-1073`, `:1829-1837`;
  backend notifications in `src/settings/SettingsManager.cpp:589-594`.
- `setAutoCleanupEnabled(true)` opens the confirmation, then imperatively
  resets the switch. The backend `autoDeleteOldestChanged` connection also
  writes the switch, producing another `onToggled`; the pending flag is used
  to swallow that synthetic toggle. On acceptance the callback enables the
  setting and calls cleanup, but the resulting synthetic toggle is not
  reliably swallowed because `autoCleanupConfirmPending` is still set and is
  cleared only when that toggle is consumed. The runtime probe showed:
  `settingsEnabled=1 pendingAfterAccept=1 cleanupCalls=1 dialogVisible=1`.
- Risk: confirmation can re-open/remain visible and the pending state leaks
  into later interactions.
- Fix direction: make the switch a pure view of backend state plus an
  explicit user-intent handler; clear/suppress confirmation state before
  applying, or guard programmatic writes separately from user toggles.
- Regression test: required. Accept and reject paths while already over the
  limit; assert dialog closed, pending flag clear, backend value correct, and
  cleanup called once.

#### H2. Dashboard library view mirror diverges from backend on external/reset changes

- Locations: `qml/pages/DashboardPage.qml:26`, `:497-506`;
  `SettingsManager::resetToDefaults()` emits `libraryListViewChanged`.
- The page copies the setting into a local `libraryListView` at completion,
  then writes back on every local change. It does not listen for backend
  changes after initialization. Runtime probe: backend initially `true`,
  externally reset to `false`, page remained `true` while backend was
  `false`.
- Risk: after Reset to Defaults (or any external write), the visible library
  layout no longer represents persisted configuration until restart/reload.
- Fix direction: bind the Loader/control directly to backend state and write
  only from explicit user actions, with a loop guard if a local mirror is
  retained for animation/scroll reasons.
- Regression test: required. Change the backend property externally and
  assert the Dashboard view follows without a write-back.

#### H3. Same-path recovered recordings can leave stale player lanes

- Locations: `qml/pages/PlayerPage.qml:378-392`, `:1275-1314`, `:1991-2007`;
  `src/library/RecordingLibrary.cpp:89-104`;
  `src/library/WaveformCache.{h,cpp}` request APIs;
  `src/library/FilmstripCache.{h,cpp}` request APIs.
- Recovery atomically replaces the same path and emits
  `recordingRecovered(path)`. The video lane refreshes its filmstrip, but
  WaveLane does not subscribe to recovery. Waveform/filmstrip requests are
  keyed only by path (+ track/count), with no generation or media
  fingerprint in the QML-facing request. A request started before replacement
  can therefore deliver/decode against the old contents, and a waveform job
  finishing after replacement can associate decoded data with the new file’s
  size/mtime when writing its cache.
- Risk: after in-player recovery reload, audio waveforms may be stale or
  mismatched to the replaced media.
- Fix direction: add a narrow generation/fingerprint to player cache
  requests (or invalidate/refresh all lanes on `recordingRecovered`), and
  ensure cache writes validate the fingerprint captured at decode start.
- Regression test: required. Start a peaks/filmstrip request, replace the
  same path, deliver the old result, and assert the lane requests/displays
  only the replacement.

#### H4. DMA-BUF Settings row can be enabled when DMA-BUF is unavailable

- Locations: `qml/pages/SettingsPage.qml:599-619`; compare the wizard gate at
  `qml/components/SetupWizard.qml:666-681`.
- Settings computes `softwareEncoder` but `rowEnabled` does not include
  `hardwareInfo.dmaBufAvailable`. The switch remains interactive and writes
  `useDmaBuf` on systems where the capability is unavailable; the wizard
  correctly disables it.
- Fix direction: mirror the wizard capability condition in Settings while
  preserving the saved value for display.
- Regression test: recommended. Fake `dmaBufAvailable=false` and assert the
  control is disabled and cannot write.

### Medium

#### M1. Context-property coupling is the dominant architectural debt

- Locations: `src/core/Application.cpp:618-645`; widespread unqualified
  backend identifiers across SettingsPage, DashboardPage, PlayerPage,
  SetupWizard, and GameListPage.
- `main.qml` correctly uses required initial properties, and newer
  components expose dependency properties with creation-context defaults.
  Many pages still bypass those properties and read context globals directly
  (141 `settingsManager`, 62 `recordingManager`, and 46 `app` unqualified
  diagnostic occurrences in the lint baseline).
- Why it matters: renames, missing-service behaviour, standalone component
  tests, and lint precision all suffer. Theme also has a dual source for
  settings (context property plus a `Binding` from `main.qml`).
- Recommendation: converge gradually on explicit required/dependency
  properties at component boundaries and a single settings injection path.
  Do not attempt a big-bang context-property removal.

#### M2. Four layout-positioning diagnostics are genuine undefined behaviour

- Locations: `qml/controls/GameLibrariesTable.qml:97-98`,
  `qml/pages/DashboardPage.qml:1084`.
- Plain `width`/`height` on layout-managed items is flagged by
  `Quick.layout-positioning`. Use `Layout.preferredWidth/Height` or implicit
  sizes.
- Automatically detectable: yes (`qmllint`, Quick layouts category).

#### M3. Several primary controls are mouse-only rectangles/handlers

- Examples: SettingsSectionCard header (`MouseArea`, no focus/role),
  FPS segment rectangles (`TapHandler`), ShareExport ModeOption and
  audio/save-to rows (`TapHandler`), GameListPage `TwoPoleSwitch`
  (`TapHandler`), seek/scrub/clip-handle surfaces in PlayerPage.
- Many icon buttons correctly use Controls with `Accessible.name` and
  tooltips, but these custom surfaces are not keyboard-operable and are
  inconsistently exposed to assistive technology.
- Recommendation: use `AbstractButton`/Controls or add explicit focus,
  keyboard activation, role/name/state, and visible focus indication.
  Keep purely visual overlays non-interactive where input belongs to a real
  control beneath them.

#### M4. GameLibrariesTable delegates index a replaced QVariantList

- Location: `qml/controls/GameLibrariesTable.qml:51-58` and nested repeaters.
- The outer Repeater model is only the list length, while each delegate reads
  `root.detector.gameLibraries[index]`. If a scan replaces/shortens the list,
  an existing delegate can observe a stale or out-of-range entry before the
  repeater settles. The row also instantiates popup content for every
  launcher.
- Recommendation: bind delegates to model data directly or guard/rebuild on
  list identity; consider lazy popup content only if profiling shows a need.

#### M5. Settings combos use change signals as write paths

- Locations: `qml/pages/SettingsPage.qml:341-367`, `:548-563`, `:580-595`,
  `:856-872`, `:893-909`; similar switch helpers throughout the page.
- Most backend setters are idempotent no-ops when unchanged, so this is not
  currently a correctness defect. It is still fragile: programmatic binding
  evaluation, availability rejection, and user activation share one path.
  The encoder combo already needs special revert logic.
- Recommendation: prefer declarative `currentIndex` bindings plus explicit
  activation handlers (`onActivated`) for user writes; retain change-signal
  writes only where normalization/rejection is intentional and tested.

#### M6. Duplicated formatting and long-line maintainability problems

- `formatSize`/`formatDuration`/`formatTime` variants appear in main,
  Dashboard, Settings, Player, RecordingCard, RecordingListItem,
  ActiveRecordingCard, TrophySearchBox, and VideoPlayer. Zero/invalid-unit
  semantics differ (`0 B`, `00:00`, `0:00`, KB/MB binary vs decimal estimate
  formatting).
- SetupWizard, SettingsPage, and DashboardPage contain hundreds of lines
  over 100 columns, including 300+ character one-line controls/help strings.
  qmlformat with default settings does not wrap these; `MaxColumnWidth`
  arrived in Qt 6.9, so it cannot be assumed for the declared Qt 6.5 floor.
- Recommendation: extract only the pure formatters actually shared again,
  and reflow touched long lines opportunistically. Do not mass-format.

#### M7. PlayerPage and wizard/dialog state machines are oversized

- PlayerPage owns transport fan-out, audio pipelines, lanes, clip editing,
  snapshots, bookmarks, recovery reload, fullscreen, and file info.
  WaveLane/VideoLane duplicate scrub/pan/clip-handle/playhead logic.
  ShareExportDialog owns batch probing, audio gains, mode defaults, and
  destination state. SetupWizard repeats storage/audio/hardware/shortcut
  controls also present in Settings.
- Recommendation: extract only when a feature is next touched: e.g. a shared
  lane interaction component, a wizard/Settings recording-options component,
  and pure formatting helpers. No speculative component framework.

#### M8. Muted text and some accent text are below comfortable contrast

- `Theme.textMutedColor` (`#6c6c6c`) measures about 4.00:1 on black,
  3.79:1 on AMOLED card, 2.83:1 on charcoal card, and 2.76:1 on Original
  card. It is used for small help/status text in many places. The blue
  highlighted colour (`#1c62b8`) used for small Clip/status text is also
  low-contrast on card surfaces.
- Recommendation: validate with the actual theme/accent combinations and
  screen-reader/keyboard testing; increase muted/secondary contrast for
  essential small text before considering brand changes.

### Low

- **L1. Unused import:** `qml/components/SetupWizard.qml:13` imports
  `QtQuick.Effects` but the lint baseline reports it unused. Automatically
  detectable.
- **L2. Block-scoped `var`:** 35 diagnostics. Mostly harmless today, but
  `let`/`const` in new/edited blocks matches Qt guidance and prevents
  accidental hoisting surprises.
- **L3. Missing-property diagnostics are mostly dynamic-type limits:**
  `Loader.item` (`QObject`), `Instantiator.objectAt()` (`QObject`), and
  `ScrollView.contentItem` typed as `QQuickItem` produce 13 warnings. Prefer
  typed component properties/casts over global suppression.
- **L4. Standalone Theme lint needs explicit type metadata:** passing
  `qml/styles/qmldir` with `-i` removes the singleton warning. The runtime
  generated module is correct; this is a tooling/configuration issue.
- **L5. Defensive colour fallbacks:** many controls use
  `Theme.accentColor || "#3498db"` and similar fallbacks. They protect
  standalone hosts but can silently substitute a non-Theme palette. Prefer
  tested explicit defaults at component boundaries.
- **L6. Small dead code:** TrophyButton’s invisible colour-overlay rectangle
  (`qml/controls/TrophyButton.qml:55-60`) has no effect; TrophySearchBox
  carries unused duplicate formatters. Remove only when touching those files.
- **L7. Translation consistency:** most user strings use `qsTr`, but several
  combo models use hard-coded English labels (`SettingsPage.qml:339`, `:546`,
  `:578`; `ShareExportDialog.qml:578` mixes translated and raw labels).
  Dynamic `qsTr` arrays also re-evaluate less predictably than bindings.
  Treat as low unless Trophy adds translations.

## 6. QML/C++ integration findings

- Settings propagation is mostly sound: `SettingsManager` setters are
  change-guarded, persist, and emit NOTIFY; `notifyPropertiesChanged()`
  covers load/reset. The defects above are QML-side mirrors/handlers, not
  backend notification gaps.
- `SettingsManager::load()`/`resetToDefaults()` emit the full property set;
  QML pages that cache backend values locally must subscribe or bind rather
  than copy at completion (see H2).
- Audio device combos correctly retain saved identities and use activation
  signals in most places. VoiceAppComboBox’s `Qt.callLater(restoreSelection)`
  pattern is intentional and tested; keep it.
- Player cache services are well fenced for close/reopen of the same path in
  the audio-track-count probe (request ID + path check), but peaks/filmstrip
  lack an equivalent generation/fingerprint (see H3).
- HoverPreview is a good model for async QML: request IDs, target identity,
  parked ownership, cancellation on release/destruction, and retained-frame
  release are all explicit. Use it as the pattern for other async surfaces.
- `WindowChrome` is the only normally registered C++ QML element; all other
  services are context/initial objects. Lint/type tooling therefore needs
  generated `.qmltypes` plus context-property configuration; it cannot infer
  backend APIs from QML types alone.

## 7. Performance and lifecycle

Positive patterns found:

- Library delegates are virtualized; HoverPreview uses one shared animated
  image and a bounded frame cache; waveform/filmstrip decoding is off the GUI
  thread; the player throttles scrub seeks; Dashboard capture polling is
  visibility-gated.
- Dashboard’s 30-second activity timer and hidden `StackLayout` pages remain
  instantiated. Most timers are visibility-gated, but hidden-page bindings
  still exist. This is acceptable for a desktop app; do not redesign around
  page unloading without measurement.
- ToastStack’s 100 ms deletion sync timer runs only while deletions are
  pending. Capture health polls at 1 s and audio meters at 100 ms only while
  Dashboard is visible.
- RecordingGridView’s `Loader` delegate is justified for live/saved card
  switching; ListView uses direct delegates. No unnecessary Loader epidemic
  was found.
- MultiEffect layers in recording cards are per-delegate and could be costly
  on very large libraries, but no measurement was taken. Treat as a profiling
  candidate, not a defect.

Lifecycle risks are concentrated in stale async results (H3) and synthetic
change-signal re-entry (H1, H2), not in QObject ownership.

## 8. Tooling baseline

Environment used: Qt 6.12.1 system tools (`/usr/lib/qt6/bin/qmllint`,
`qmlformat`). CI pins Qt 6.12.0.

### qmllint

Command concept (scratch): `qmllint -i qml/styles/qmldir -I <Qt qml>
-I <generated TrophyBackend import dir> --json ... <all 42 QML files>`.

Result: **524 warnings, no syntax errors**

- `unqualified`: 471
- `block-scope-var-declaration`: 35
- `missing-property`: 13
- `Quick.layout-positioning`: 4
- `unused-imports`: 1

The 471 unqualified warnings are dominated by context-property access
(settings/recording/app/storage/library/window). They are useful debt
measurement, not 471 defects. The four layout warnings and the unused import
are actionable now.

A fresh `qt_add_qml_module()` configure ordinarily creates
`Trophy_qmllint`/`all_qmllint` targets (Qt 6.5 docs), but:

- the existing local build tree is stale and has no such target;
- the repository does not invoke or gate on it;
- CI does not run qmllint.

### qmlformat

Default Qt 6.12 formatting was run to scratch stdout for all 42 files:

- all files parse successfully;
- second-pass output is identical for every file (idempotent);
- **39 of 42 files would change**, with 3,108 added and 2,400 removed lines.

That is too much churn for an audit/fix branch. Formatting should be adopted
per touched file or in a dedicated, separately reviewed formatting commit
with `.git-blame-ignore-revs` handling, after the config below is accepted.

Version constraints:

- `.qmlformat.ini` support exists in older Qt, but `MaxColumnWidth` line
  breaking is a Qt 6.9 feature and `SemicolonRule` is Qt 6.10+. Do not put
  either in a config that must work with the declared Qt 6.5 minimum unless
  Trophy first raises/raises-tooling minimums explicitly.
- CI’s pinned Qt 6.12.0 can use newer options, but local contributors on
  older Qt would silently get different results. Pin the tool version in CI
  and document the supported range.

## 9. Proposed QML coding standard (not yet created)

Create `QML_CODING_STANDARD.md` in the implementation phase, mirroring the
C++ standard’s three levels (Required / Recommended / Situational). Proposed
structure:

1. Scope and relationship to `CODING_STANDARD.md`, `.qmllint.ini`, and
   `.qmlformat.ini`; tooling files are authoritative for machine rules.
2. Naming: files/types `PascalCase`; properties/functions `camelCase`;
   ids descriptive (`root`/`control` only by convention); signals as events;
   no renaming of public QML APIs/settings keys for style.
3. File/component organisation: one primary component per file; inline
   components only when cohesive and local; pages own workflow state, views
   render, controls stay presentation-only.
4. Formatting: delegated to `.qmlformat.ini`; 4-space indent, spaces not
   tabs, Unix newlines; no sorting imports initially; no normalize/group
   reordering until migrated deliberately.
5. Imports/modules: versionless Qt imports as today; explicit dependency
   properties over context globals at boundaries; `pragma ComponentBehavior:
   Bound` for files with delegates/inline components.
6. Properties/bindings: declarative bindings by default; imperative writes
   only for user intent or one-way synchronization that cannot be expressed
   declaratively; never write a bound property from a change handler without
   a loop/re-entry guard and a test.
7. Signals/handlers: explicit parameters; prefer interaction signals
   (`activated`, `toggled`, `moved`) over value-change signals for writes;
   `Connections` targets must be nullable-safe and generation-aware where
   async.
8. JavaScript: small helpers in their owning component; pure shared
   formatters extracted once a third use appears; no business logic beyond
   presentation state in QML; typed function signatures where practical.
9. Models/delegates: required model roles, no authoritative state stored only
   in delegates, stable identities for selection/picks, guard index-based
   access against replaced models.
10. C++ integration: backend is source of truth; QML mirrors must subscribe
    or bind; public QML/C++ APIs and settings keys are not renamed for
    style; context properties are legacy compatibility, new boundaries use
    explicit properties/initial properties.
11. Lifetimes/async: every async result carries path + request/generation
    identity; cancellation/release on destruction or supersession; timers
    gated by visibility/activity; `Qt.callLater` only for ordering that is
    documented.
12. Settings/persistence: controls reflect backend values; writes occur on
    explicit user confirmation/activation; reset/external changes must flow
    back into views; destructive confirmations need accept/reject tests.
13. Performance: profile before optimizing; keep delegates light; avoid
    Layouts in hot delegates where anchors suffice; bound timers/polling.
14. Accessibility: real Controls or focusable equivalents for interactive
    surfaces; Accessible name/description/state; visible focus; tooltip is
    supplementary, never the only label; contrast checked per theme.
15. Comments/docs: explain why (races, portal quirks, ownership), not what;
    narrow lint suppressions with reasons, never blanket disables.

## 10. Proposed tooling and enforcement

### `.qmllint.ini` (initial baseline)

Use Qt 6.12 settings names generated/validated with the pinned tool:

- `Syntax`/`ImportFailure`/`UnresolvedType`/`MissingType`: error or warning
  that fails CI.
- `Quick.LayoutsPositioning`: warning now, error after the four current
  sites are fixed.
- `UnqualifiedAccess`: `info` initially (471-site debt), with a tracked
  ratchet; new files should be clean. Consider `.contextProperties.ini`
  only as a transitional measure for named backend globals, not as a
  permanent hiding mechanism.
- `BlockScopeVarDeclaration`: warning for new/touched code; baseline the
  existing 35 rather than mass-editing.
- `MissingProperty`: warning, but fix dynamic casts/types instead of
  globally disabling.
- `UnusedImports`: info initially (Qt default), warning after L1.
- `CompilerWarnings`: disable initially; evaluate after syntax baseline is
  clean, because Trophy uses some dynamic QML patterns.
- Avoid `qmllint --fix` repository-wide. It can rewrite hundreds of
  unqualified accesses without proving the backend-boundary design.

### `.qmlformat.ini` (initial, Qt 6.5-compatible subset)

```ini
[General]
UseTabs=false
IndentWidth=4
NewlineType=unix
NormalizeOrder=false
GroupAttributesTogether=false
SortImports=false
ObjectsSpacing=false
FunctionsSpacing=false
SingleLineEmptyObjects=false
MaxColumnWidth=-1
```

Omit `SemicolonRule` until the supported tool floor is Qt 6.10+. Do not set
a positive `MaxColumnWidth` until the tool floor is Qt 6.9+ and Trophy
accepts the resulting reflow.

### CMake/CI

- Keep all QML checks inside the existing optional
  `TROPHY_ENABLE_DEVELOPMENT_CHECKS` gate so normal/package builds do not
  require qmllint/qmlformat.
- Add a `qml-format` (apply to changed files) and `qml-format-check`
  (compare stdout in a CMake script; qmlformat has no native check mode)
  only after the config is accepted. Initially format touched files only.
- Run the generated `all_qmllint` (or a wrapper target) locally; in CI,
  upload JSON diagnostics and fail only on the ratchet categories above.
  Do not make the full 524-warning baseline blocking.
- Pin/record the exact Qt tool version in CI (already Qt 6.12.0) and warn
  when a developer’s qmllint/qmlformat version differs.
- Optional extras (`qmlls` in IDEs) are useful but should not become build
  dependencies. No third-party QML linters/formatters are recommended.

## 11. Prioritized implementation plan

1. **Fix H1–H4 with regression tests.** Small, isolated patches; no public
   API or settings-key changes. H1/H2 are pure QML state fixes. H3 may need a
   narrow cache-request fingerprint. H4 is a one-condition gate.
2. **Fix the four layout-positioning sites and unused import.** Enable those
   qmllint categories as CI warnings/errors.
3. **Add `.qmllint.ini`, `.qmlformat.ini`, and optional CMake targets** using
   the baselines above. Run qmllint in CI non-blocking first; publish the
   JSON artifact.
4. **Create `QML_CODING_STANDARD.md`** from §9 and link it from
   `CONTRIBUTING.md`/`docs/development.md` in the same change.
5. **Accessibility pass for custom clickable surfaces** (M3/M8): focusable
   controls, names/states, visible focus, and contrast validation per theme.
6. **Gradual boundary cleanup:** replace context-global reads with explicit
   properties in files as they are touched; extract shared formatters after
   a third genuine use; split PlayerPage/Wizard/ShareExport only around
   features being changed.
7. **Formatting migration decision:** either format touched files going
   forward, or schedule one dedicated formatting commit (with blame-ignore
   rev) after H1–H4 and tooling are in place. Do not combine it with fixes.

## 12. Remaining work after this checkpoint

- [ ] Decide whether to apply H1–H4 in one fix branch or separate scoped
      branches (recommended: separate H1/H2 Settings/Dashboard fix,
      H3 player-cache fix, H4 DMA-BUF gate).
- [ ] Add the regression tests named for H1–H4.
- [ ] Fix layout-positioning sites and the unused import.
- [ ] Add `.qmllint.ini` and `.qmlformat.ini`; wire optional CMake/CI checks
      with the ratchet baseline.
- [ ] Write `QML_CODING_STANDARD.md` and contributor links.
- [ ] Accessibility/contrast pass for custom controls and muted text.
- [ ] Decide and execute the formatting-migration strategy.
- [ ] Re-run qmllint/qmlformat baselines and the focused QML UI tests after
      each fix; record counts before/after.

## 13. Evidence and scratch artifacts

Scratch evidence was kept outside the repository under
`/tmp/opencode/trophy-qml-audit/` during the audit (qmllint JSON for the
stale-build and current-import runs, qmlformat reports, and the settings
probe source/log). `/tmp` is volatile; this report is the durable summary.
The probe reproduced H1 and H2 with fake backend objects and offscreen
software rendering.
