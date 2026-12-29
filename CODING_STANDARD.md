# Trophy C++ Coding Standard

Trophy uses C++20 and Qt 6. This standard combines the LLVM coding conventions,
selected C++ Core Guidelines, and Qt's object/lifetime conventions. Qt's API and
ownership rules take precedence where a general C++ rule would conflict with
them. Existing public interfaces, media formats, and native backend contracts
are not changed merely to satisfy a stylistic preference.

Responsibilities are split across four places, and none overrides the others:

- This document is the authoritative statement of Trophy's engineering
  conventions, requirement levels, and the rationale for cases that require
  judgement.
- `.clang-format` is the authoritative machine-readable formatting
  configuration: what clang-format does is defined there, not restated here.
- `.clang-tidy` is the authoritative machine-readable static-analysis
  configuration: which checks run — and which are deliberately not run — is
  defined there.
- `CONTRIBUTING.md` is concise contributor-facing guidance: it summarises the
  expectations and how to comply, and is not a second copy of this standard.

If the prose and the tooling appear to disagree, treat that as an
inconsistency to investigate and correct in whichever place is wrong. Do not
assume this document overrides `.clang-format` or `.clang-tidy`, or the other
way round, and do not hand-edit code to fight what the tools produce (§3, §18).

### How to read this standard: requirement levels and enforcement

Each requirement in this document has one of three levels. Unless explicitly
stated otherwise, the primary level in the summary table below applies to all
bullets in that section. Where an individual rule has a different level, or
applies only in particular circumstances, that exception is stated explicitly
— in the table (for example, "Required for externally visible identifiers" in
§1) or in the bullet's own wording ("in new code", "only when…", "where…") —
so individual bullets are not labelled where the section level already makes
their status clear.

- **Required** — must be followed. Deviating needs a reason a reviewer can
  accept, recorded in the pull request or in a comment at the site. This
  includes correctness, ownership/lifetime, threading, and externally visible
  API stability. Formatting is Required as defined by `.clang-format` (§3);
  this document explains the choices it encodes rather than restating them.
- **Recommended** — the default choice. Deviate when the context makes the
  recommendation worse, and say why briefly if the deviation is not obvious.
  A recommendation is not waived by preference alone, but it is not an
  absolute rule either: readability and the surrounding subsystem win ties.
- **Situational** — applies only when the condition a bullet names is present
  (a cross-thread handoff, a protocol boundary, a measured hot path, …).
  Outside that condition there is nothing to comply with.

Automated enforcement is uneven, and the difference matters. Formatting uses
exactly **clang-format 18.1.3**; the development configuration rejects another
formatter version rather than producing toolchain-dependent diffs.

- **clang-format** (`.clang-format`) is the only development check that runs
  in CI for C++, as the `format-check` target. An unformatted change fails the CI
  build job, so §3, §4, and the namespace trailing comments in §5 are
  effectively blocking. clang-format does not judge naming, ownership, or
  whether braces are needed for clarity (`InsertBraces` is off).
- **clang-tidy** (`.clang-tidy`) and **cppcheck** (the `static-analysis`
  target) run only when a contributor runs them locally (§18); neither runs
  in CI, so neither gates a merge. Exit behaviour differs, though: `.clang-tidy`
  sets no `WarningsAsErrors`, so clang-tidy findings are warnings to
  investigate, while the cppcheck target passes `--error-exitcode=1` and
  therefore exits non-zero when cppcheck reports an issue. Tools being
  unavailable locally explains a skipped run; it does not turn a finding into
  a non-issue.
- **Clazy is not configured** in this repository: no Clazy checks run locally
  or in CI. Qt-specific guidance (§12, §13) is therefore enforced by review
  and by the compiler/MOC. QML has a separate advisory lint run (§18).
- The **compiler, MOC, and tests** catch some problems incidentally, but many
  breaches compile cleanly — a virtual function missing `override` simply
  becomes a separate overload, and a header that relies on incidental
  transitive includes may build today and break with another compiler. A
  passing build is therefore not evidence of compliance, and proves nothing
  about ownership, lifetime, or threading.
- Everything else is **review/manual**. That is deliberate for the rules in
  §9–§14: `.clang-tidy` intentionally excludes checks that misunderstand Qt
  parenting, native media handles, or FFI boundaries (see the header comment
  in `.clang-tidy`).

| § | Primary level | Automated enforcement |
| --- | --- | --- |
| 1. Naming | Recommended; Required for externally visible identifiers | None — naming checks are excluded from `.clang-tidy` |
| 2. File organisation and headers | Required | Compiler catches some self-containment failures; include grouping via clang-format (§4) |
| 3. Formatting and indentation | Required | clang-format; CI `format-check` blocks |
| 4. Include ordering | Required | clang-format (`IncludeBlocks: Regroup`); duplicate includes also flagged by local clang-tidy |
| 5. Namespaces | Required for headers (`using namespace` ban); Recommended in sources | Namespace comments via clang-format; nesting style via local clang-tidy |
| 6. Class and struct design | Recommended, with Required bits (virtual destructor, `Q_OBJECT` visibility) | Local clang-tidy (explicit constructors, `override`, virtual destructors, defaulted/deleted members) |
| 7. Function and variable declarations | Recommended / Situational | Local clang-tidy (performance and readability families), partial only |
| 8. Const correctness | Recommended | Local clang-tidy (`misc-const-correctness`, const-member-function checks) |
| 9. Memory management and ownership | Required for ownership correctness; Situational for pointer choice | Compiler plus partial local clang-tidy; QObject parenting rules are manual (see §12) |
| 10. RAII and resource lifetimes | Required | Local clang-analyzer and cppcheck, partial; lease validity is manual |
| 11. Error handling | Required for checking native returns and not swallowing errors; Recommended for style | Local clang-tidy/cppcheck, partial; logging privacy is manual |
| 12. Qt ownership and parent-child | Required | Manual/review, compiler and MOC only; no Clazy |
| 13. Signals and slots | Recommended (new code) / Situational | Manual/review; no Clazy |
| 14. Threading and concurrency | Required for affinity and teardown ordering; Situational for primitives | Partial local clang-tidy (`concurrency-*`); most invariants are manual |
| 15. Documentation and commenting | Recommended | Manual/review |
| 16. Modern C++ practices | Recommended / Situational; C++20 with extensions off is Required | Compiler; local clang-tidy `modernize-*`, partial |
| 17. Performance and portability | Situational / Recommended | Manual and measurement; partial local clang-tidy/cppcheck portability |
| 18. Automated checks and suppressions | Required | Process rule; the targets themselves are described here |

## 1. Naming conventions

- Name classes, structs, enums, enum classes, concepts, and type aliases with
  `PascalCase`: `RecordingEngine`, `CaptureConfig`, `VideoColorInfo`.
- Name functions, methods, variables, parameters, and data members with
  `camelCase`. Use descriptive verbs for actions and nouns for values.
- Prefix non-static class data members with `m_`: `m_captureSource`. Public
  members of small aggregate structs do not need the prefix.
- Prefix compile-time and namespace-scope constants with `k` followed by
  `PascalCase`: `kTrackCount`, `kDefaultFrameRate`. A constant that is part of a
  third-party ABI retains the third-party name.
- Use `PascalCase` for scoped enumerator values: `RecordingState::Idle`.
- Name macros with `UPPER_SNAKE_CASE`. Keep new macros rare; Qt macros and
  platform feature macros are established exceptions.
- Use nouns that describe ownership or role (`observer`, `owner`, `callback`)
  when a pointer's lifetime is not obvious. Do not encode C++ types into names.
- Prefer Qt property conventions: a getter named `fps()`, a setter named
  `setFps()`, and a change signal named `fpsChanged()`. Avoid a new `get` prefix.
- Name a production header and implementation after its principal type, for
  example `RecordingSession.h` and `RecordingSession.cpp`. Keep the established
  `test_` prefix for test sources and descriptive lower-case names for entry
  points and small modules.
- Do not rename public Qt/QML APIs, DBus members, settings keys, file formats,
  PipeWire properties, or other externally visible identifiers for style.

## 2. File organisation and headers

- Use `.h` for C++ headers and `.cpp` for implementation files. Put a class in
  its own header unless it is a small implementation detail used by one module.
- Start project-owned files with the project's copyright/SPDX notice where the
  surrounding files already use one. Preserve existing notices and attribution.
- Use `#pragma once` in every header. Do not add redundant traditional include
  guards.
- Keep headers self-contained: a header must compile after being included first
  in a translation unit. Include what the header uses; do not rely on incidental
  transitive includes. Forward-declare types when a declaration is sufficient.
- Put the corresponding header first in a `.cpp` file. Keep platform-specific
  includes and definitions inside the smallest necessary feature guard.
- Do not put non-trivial function bodies in headers merely to avoid a source
  file. Small getters, templates, and deliberately header-only native helpers
  are acceptable.
- Keep generated MOC/RCC/UIC files, build trees, and generated QML language
  server metadata out of source control.

## 3. Formatting and indentation

Formatting is based on LLVM with Trophy's explicit overrides:

- Four spaces per indentation level; never tabs.
- Maximum line length of 100 columns, except unbreakable URIs, strings, or
  externally prescribed declarations.
- Attached braces for namespaces, types, functions, and control statements.
- Pointer and reference alignment to the right: `Type *pointer`,
  `const Type &reference`.
- No indentation inside namespaces or for access specifiers relative to the
  class. `public:`, `protected:`, and `private:` align with `class`.
- One declaration per statement. Split conditions and argument lists at logical
  boundaries rather than at arbitrary columns.
- Use braces for multiline, nested, or otherwise ambiguous control statements.
  A simple single-statement body may be unbraced when it remains clear.
- Keep empty lines purposeful, with at most one consecutive empty line. Do not
  vertically align unrelated declarations with runs of spaces.
- Do not manually reflow code to disagree with clang-format. Run the `format`
  target on changed C++ files and `format-check` before submitting.

Example:

```cpp
namespace TrophyBackend {

class CaptureController : public QObject {
    Q_OBJECT

public:
    explicit CaptureController(QObject *parent = nullptr);

    bool start(const CaptureConfig &config);

private:
    void finishStart();

    std::unique_ptr<IVideoCaptureSource> m_captureSource;
    bool m_starting = false;
};

} // namespace TrophyBackend
```

## 4. Include ordering

Sort includes case-sensitively and group them in this order, with one blank line
between groups:

1. The corresponding header for an implementation file.
2. Trophy project headers in quotes.
3. Qt headers.
4. Other third-party and platform headers, including PipeWire/SPA, FFmpeg,
   libdrm, EGL, VA-API, GoogleTest, and POSIX headers.
5. C++ standard-library headers.

Keep `extern "C"` blocks required by C headers intact. Respect any documented
third-party include-order requirement; add a short comment when such an order is
mandatory. Remove duplicate and unused includes when that can be verified, but
do not remove an apparently redundant include that supplies a required
third-party macro or platform definition.

## 5. Namespaces

- Put Trophy backend types in `namespace TrophyBackend`, including types exposed
  to QML where that matches the existing registration.
- Use anonymous namespaces for translation-unit-local helpers and constants.
- Do not place `using namespace` directives in headers. Avoid them in source
  files; a narrow `using` declaration is acceptable when it materially improves
  readability.
- Qualify names at API boundaries when ambiguity is possible, especially POSIX
  functions (`::close`, `::dup`) and C library types.
- Close named namespaces with a trailing comment, as produced by clang-format.

## 6. Class and struct design

- Give each class one clear responsibility. Preserve Trophy's separation among
  capture, encoding, output consumers, game detection, and UI services.
- Use a struct for a small value/aggregate with public data and little or no
  invariant. Use a class when invariants or ownership must be enforced.
- Mark a constructor explicit when one argument could otherwise cause an
  implicit conversion.
- Declare inherited virtual functions with `override`; use `final` only when a
  type or override is intentionally closed to further inheritance.
- Give polymorphic interfaces a public virtual destructor or a protected
  non-virtual destructor, as appropriate.
- Disable copying for QObject-derived types and unique resource owners with
  `Q_DISABLE_COPY` or deleted copy operations. Implement move operations only
  when ownership remains valid and they are useful.
- Initialise members at their declaration where practical. Keep constructor
  initialiser order identical to declaration order.
- Avoid unnecessary inheritance and empty abstraction layers. Introduce an
  interface only for real substitutability, test seams, or backend isolation.
- Keep Qt meta-object requirements intact: `Q_OBJECT`, property declarations,
  invokables, and public slots must remain visible to MOC.

## 7. Function and variable declarations

- Keep functions focused and their contracts clear. Do not split a coherent
  state transition solely to reduce line count.
- Pass expensive-to-copy inputs by `const &`. Pass small trivially copyable
  values by value. Use move-only values to make ownership transfer explicit.
- Return values directly; use output parameters only for multiple results,
  established interfaces, or APIs that naturally report status separately.
- Use `auto` when the type is obvious from the right-hand side or irrelevant to
  understanding. Write the type explicitly for media layout, protocol, integer
  width, and non-obvious iterator/API cases.
- Use fixed-width integer types at binary/protocol boundaries. Use `qsizetype`
  for Qt container sizes and indices in new code, converting explicitly at C
  APIs after checking the range.
- Initialise every variable before use. Do not use uninitialized variables as
  placeholders for an error path.
- Prefer standard algorithms and range-based loops when they make intent
  clearer. Preserve index loops where indices, multiple containers, or native
  layouts are part of the logic.

## 8. Const correctness

- Mark member functions `const` when they do not change logical object state.
- Return const references to internal heavyweight values only when the returned
  lifetime is clear. Do not return references to temporaries.
- Make local variables const when they are not mutated, unless doing so would
  inhibit a required move or obscure a native API call.
- Distinguish `const Type *`, `Type *const`, and `const Type *const`; place const
  deliberately and do not cast it away to bypass an invariant.
- Use `mutable` only for genuine implementation state such as a mutex or cache,
  not to make an otherwise mutating operation appear const.
- Use atomics for the specific cross-thread flags/counters that require them;
  an atomic does not make a compound state transition thread-safe.
- Do not add top-level const to by-value parameters in declarations. Add it in
  the definition when useful.

## 9. Memory management and ownership

- Use values and standard containers by default. Use `std::unique_ptr` for sole
  dynamic ownership and `std::shared_ptr` only for genuinely shared lifetime,
  such as immutable packet data or a native lease shared by independent users.
- Raw pointers and references may be non-owning observers. Document the required
  lifetime when it is not evident from the containing object.
- Never manually delete a `std::unique_ptr`/`std::shared_ptr` resource or use a
  smart pointer with an incompatible deleter.
- Prefer `std::make_unique` and `std::make_shared` for C++-owned objects. Do not
  apply this mechanically to QObject construction where a parent or a Qt engine
  assumes ownership.
- Treat `QObject *parent`, image providers handed to `QQmlEngine`, QML-created
  objects, and Qt factory return values according to their documented ownership
  rules. A raw `new` is correct when ownership is transferred immediately.
- Use `QPointer` for a QObject that may be destroyed independently before an
  asynchronous callback. `QPointer` is not a cross-thread synchronisation tool.
- Do not use an owning raw pointer for new non-Qt C++ objects. Existing raw
  pointers should be converted only after all owners and teardown paths are
  understood.

## 10. RAII and resource lifetimes

- Acquire every file descriptor, mapping, codec/context, native lock, dynamic
  library, and PipeWire/EGL resource with a clear owner and release path.
- Use Qt RAII types (`QFile`, `QTemporaryFile`, `QSaveFile`) and small dedicated
  wrappers/deleters for C resources. Preserve API-specific free functions.
- Destructors must not throw. Error reporting during destruction must not hide
  the original failure or trigger new work on a partly destroyed object.
- Native buffer leases and frame references must remain valid until the
  consumer releases them. Do not shorten a lease for a local simplification.
- Stop callbacks and retire native events before destroying the state they
  access. Keep existing generation/attempt fences when asynchronous completion
  can arrive late.
- Release resources in reverse dependency order. Document any deliberate leak
  required by process-level signal or loader safety rather than leaving it
  unexplained.

## 11. Error handling

- Preserve the existing status-return interfaces where practical. Return
  `bool`, a status enum, or a result type consistently, and expose a useful
  error string or structured error when callers need details.
- Check return values from FFmpeg, PipeWire, DBus, file, and process operations.
  Handle partial completion and cleanup explicitly.
- Use `std::optional` for a legitimately absent value, not as a substitute for
  an error description.
- Exceptions must not cross Qt slots/signals, DBus callbacks, PipeWire
  callbacks, C ABI boundaries, or destructors. Catch and translate internal
  exceptions at the boundary if exceptions are used at all.
- Report actionable context with `qInfo()`, `qWarning()`, or `qCritical()`;
  avoid noisy debug logging in hot paths. Never log credentials, full restore
  tokens, private recording contents, or unnecessary personal paths.
- Do not silently swallow errors. An intentional fallback must state why it is
  safe and, where relevant, make the degraded behaviour visible to the caller.
- Keep user-facing errors translatable with `tr()` and avoid exposing unstable
  implementation details as instructions to users.

## 12. Qt ownership and parent-child relationships

- Construct long-lived child QObjects with their actual owner as parent. Match
  parent and child thread affinity.
- A `nullptr` parent requires a clear alternate owner, `deleteLater()`, or a
  documented top-level lifetime. Do not add a parent merely to silence analysis
  when it would extend an object's lifetime incorrectly.
- Do not stack-allocate a QObject that a parent or Qt engine will also own, and
  do not manually delete a child before its parent's normal teardown unless the
  relationship is intentionally being ended.
- Use `deleteLater()` when deletion must return to the object's event loop,
  especially across threads or during signal delivery.
- Watchers and pending replies need a parent/lifetime that covers completion.
  Cancel or invalidate stale results as well as destroying the watcher.
- Give `QQuickImageProvider`, QML context objects, models, and other engine-handoff
  objects the exact ownership documented by the corresponding Qt API.

## 13. Signals and slots

- Use compile-time-checked pointer-to-member connections in new code. Avoid new
  string-based `SIGNAL`/`SLOT` connections except where Qt's low-level DBus
  connection API or dynamic QML signal introspection requires a member signature.
- Specify `Qt::QueuedConnection` for cross-thread delivery when automatic
  connection selection is not sufficient or the intent needs to be explicit.
  Use `Qt::UniqueConnection` only when duplicate connection is otherwise
  possible and harmless suppression is intended.
- Supply a context object for functor connections. Do not connect a lambda that
  dereferences a raw `this` without a lifetime guarantee.
- Keep slots and signal handlers bounded and non-blocking on the GUI thread.
  Move expensive media, filesystem, and network work to an appropriate worker.
- Emission of a signal may synchronously run arbitrary slots in a direct
  connection. Do not emit while holding a lock unless that interaction is part
  of the design and free of re-entrancy hazards.
- Preserve generation, attempt, and identity checks around portal, capture, and
  game-detection signals. Delivery order alone is not a validity guarantee.

## 14. Threading and concurrency

- Respect QObject thread affinity. GUI objects and the QML engine are used from
  the GUI thread; native PipeWire loop objects remain under their loop's
  synchronisation rules.
- Use `QtConcurrent`, `std::async`, or worker QObjects according to the existing
  subsystem. Do not add another thread pool or threading framework.
- Join/get futures and stop workers before destroying captured state. A
  fire-and-forget lambda must not capture owning or borrowing state unsafely.
- Protect shared compound state with a mutex or redesign ownership. Use
  `std::lock_guard` for one lock and `std::scoped_lock` for multiple locks.
- Keep critical sections small. Do not perform blocking I/O, wait on another
  lock, invoke unknown external code, or emit re-entrant signals while holding
  a shared-state mutex.
- Prefer predicates with condition variables and always handle spurious wakeups.
  Use steady clocks for timeouts and elapsed durations.
- Avoid sleeping or polling on the GUI thread. Existing bounded native-loop
  barriers must retain their timeout and error paths.
- Keep real-time audio/video callbacks allocation-light and avoid logging,
  blocking calls, and non-real-time-safe container growth in hot paths.

## 15. Documentation and commenting

- Comment on invariants, ownership, sequencing, protocol requirements, and
  non-obvious trade-offs. Explain **why**, especially in portal recovery,
  PipeWire teardown, timestamp handling, colour conversion, and process identity.
- Document non-obvious public contracts and lifetime requirements concisely.
  Use the surrounding Doxygen style where it already exists; do not add boilerplate
  comments to every getter or self-explanatory local.
- Update comments and architecture documentation when behaviour changes. Do not
  preserve comments that describe an older implementation.
- Use `TODO` only for concrete, scoped follow-up work with enough context to act
  on it. Do not use comments to hide known correctness defects.
- Keep comments grammatically clear and within the formatting line limit where
  practical.

## 16. Modern C++ practices

- Use C++20 without compiler extensions (`CMAKE_CXX_EXTENSIONS` remains off).
- Prefer scoped enums, `nullptr`, `override`, deleted/defaulted special members,
  structured bindings, `contains`, `std::scoped_lock`, and standard algorithms
  where they improve clarity.
- Use `std::string_view`, `QStringView`, `QByteArrayView`, and `std::span` only
  when the referenced storage provably outlives the view. Do not retain views of
  temporary Qt or FFmpeg data.
- Use move semantics for ownership transfer and expensive completed values; do
  not move from an object that is subsequently read without a valid-state rule.
- Use designated initialisers for aggregates when supported consistently by the
  toolchain and not forbidden by a third-party C layout/version requirement.
- Do not replace working Qt types with standard types at Qt boundaries, or use a
  newer standard-library facility that Trophy's supported compilers do not yet
  provide consistently.
- Avoid unnecessary cleverness, template metaprogramming, and generic abstractions.
  Straightforward type-safe code is preferred.

## 17. Performance and portability

- Profile before substantial optimisation. Preserve readability unless a
  measured capture, encode, detection, or startup path requires otherwise.
- Avoid repeated heap allocation, container copies, detached Qt containers in
  range loops, repeated string conversion, and synchronous disk/network work on
  the GUI thread.
- Reserve containers when a reliable final size is known. Move completed values
  instead of copying them where the source is no longer needed.
- Reuse frame buffers and preserve DMA-BUF/zero-copy paths. Do not introduce an
  extra frame copy or colour conversion merely for code symmetry.
- Keep per-frame/per-sample work bounded. Cache expensive metadata only when the
  invalidation and thread-safety rules are explicit.
- Use `QStringLiteral`/`QStringView` appropriately for static Qt text and avoid
  repeated implicit conversions in hot paths; do not contort cold-path code for
  negligible gains.
- Trophy targets Linux/Wayland, but supported compositors, libc implementations,
  architectures, Qt minor versions, FFmpeg versions, and optional GPU backends
  still vary. Guard optional headers/features and provide the existing fallback.
- Do not assume a compositor-specific protocol, desktop file layout, PID reuse
  behaviour, byte order, `char` signedness, integer width, GPU modifier support,
  or that a PipeWire/portal property is always present.
- Keep platform assumptions close to the native boundary and test both available
  and unavailable dependency paths where possible.

## 18. Automated checks and suppressions

Optional development tools do not participate in a normal build. Configure a
developer build with:

```sh
cmake -S . -B build -DTROPHY_ENABLE_DEVELOPMENT_CHECKS=ON
cmake --build build --parallel
cmake --build build --target format-check
cmake --build build --target clang-tidy
cmake --build build --target static-analysis
```

Use `cmake --build build --target format` to apply the repository format to all
production and test C++ sources, then check the resulting diff so unrelated
formatting churn is not swept into a change. `clang-tidy` uses the configured
build's `compile_commands.json`; `static-analysis` uses cppcheck when
available. The `format`/`format-check` targets cover the C++ sources under
`src/` and `tests/` (`.cpp` and `.h` files). Of these checks, only
`format-check` runs in CI — in the build job, where a failure fails that job
(and the jobs that depend on it); `clang-tidy` and `static-analysis` are local
contributor checks, and Clazy is not configured anywhere in the repository.
Optional tools are genuinely optional: the targets exist only when
`TROPHY_ENABLE_DEVELOPMENT_CHECKS` is on, a missing tool produces a
configure-time warning and simply leaves its target undefined (invoking it
then reports an unknown target) — a normal or package build neither needs the
tools nor fails without them.

Treat new diagnostics as review items before merging. A passing build does not
prove callback lifetime, portal behaviour, or media correctness; run the related
unit and private-service tests as well.

- Do not disable a check globally because one subsystem has legitimate FFI or Qt
  cases.
- Use the narrowest possible `NOLINT`/`NOLINTNEXTLINE` or cppcheck suppression,
  name the specific diagnostic, and add a reason on the same or preceding line.
- Never suppress a diagnostic without determining whether it identifies a real
  defect. Suppression is for a verified false positive or an unavoidable API
  contract, not for reducing warning counts.
- clang-format may be disabled only around externally prescribed layouts or
  generated data, with a short explanation and the smallest possible region.

### QML development checks

With `TROPHY_ENABLE_DEVELOPMENT_CHECKS=ON`, use the Qt SDK selected by CMake.
The CI SDK pins both tools to Qt 6.12.0. Use that version for CI comparisons
and formatting commits. Other supported Qt versions can produce different
diagnostics or formatting. The application still supports Qt 6.5.

```sh
cmake --build build --target qml-lint
cmake --build build --target qml-format-check
```

`qml-lint` delegates to Qt's `Trophy_qmllint_json` target and writes
`build/Trophy_qmllint.json`. Qt derives the production file list and resource
and import paths from the module, and generates the C++ QML type metadata
before linting. Generated metadata resolves imports. The input list contains
only the module's source QML, excluding tests, generated copies and third-party
files. The lint configuration keeps backlog categories visible. Syntax, import
and type failures, layout-positioning warnings and unused imports fail the local
target. Use the generated target context to reproduce a diagnostic before
adding a narrow, justified source directive.

`qml-format-check` compares formatter output byte for byte and lists differences
in `build/qml-format-drift.txt`. It leaves source files untouched. Existing
formatting drift makes the full check fail until migration. To work on a
specific set of production files, configure a separate development directory
or reset the selection after use.

```sh
cmake -S . -B build -DTROPHY_ENABLE_DEVELOPMENT_CHECKS=ON \
  '-DTROPHY_QML_FORMAT_FILES=qml/controls/TrophyIcon.qml;qml/views/HoverPreview.qml'
cmake --build build --target qml-format
cmake --build build --target qml-format-check
```

`qml-format` exists only with an explicit selection and writes those files in
place. Review the diff before including formatting in a change. Reset
`TROPHY_QML_FORMAT_FILES` to an empty string for the whole-module read-only
check. `.qmlformat.ini` uses four spaces, Unix newlines and preserves member
ordering. Keep import order and avoid option keys introduced after Qt 6.5.

CI publishes both reports as advisory artifacts during adoption. First confirm
the clean structural categories on the pinned CI SDK, then make those categories
blocking. For existing warning categories, compare the base and PR reports using
the same SDK and generated imports. Ratchet by source file, category and message
while ignoring line-number movement. A new diagnostic should get review even
when a warning disappeared elsewhere. Keep temporary exceptions specific and
documented. Gate formatting only for files already migrated or newly added,
then expand coverage in a separate formatting change.
