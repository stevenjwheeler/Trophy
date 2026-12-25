# Coding standards

[Back to README](../README.md) · [Building and contributing](development.md)

This page is a friendly overview of how Trophy's C++ code is written. It is
not the rulebook itself: the [C++ coding standard](../CODING_STANDARD.md) is
the authoritative document, with `.clang-format` and `.clang-tidy` defining
the machine-readable formatting and static-analysis rules. If this overview
and the standard ever disagree, the standard wins — and it's worth raising
the mismatch rather than guessing. [CONTRIBUTING](../CONTRIBUTING.md) has the
short version for pull requests.

Trophy is C++20 with Qt 6. The conventions blend LLVM style, selected C++
Core Guidelines, and Qt's object model; where a general C++ rule conflicts
with a Qt rule, Qt wins. Existing public interfaces, formats, and backend
contracts are not changed for style alone.

## How the rules work

Every rule in the standard has a level:

- **Required** — must be followed. Deviating is fine if you record a reason
  a reviewer can accept, in the pull request or in a comment at the site.
  Correctness, ownership, threading, and API stability live here.
- **Recommended** — the sensible default. Deviate when context makes it the
  worse choice, and say briefly why if it isn't obvious.
- **Situational** — applies only in the named circumstance (a cross-thread
  handoff, a protocol boundary, a measured hot path). Outside it, there is
  nothing to comply with.

Formatting is the one area that leaves no discretion: clang-format 18.1.3
(with the repository's `.clang-format`) decides layout, and CI rejects
unformatted code. Use the `format` target instead of hand-aligning, and drop
unrelated reformatting churn from your diff.

## Naming, files, and headers

- Types in `PascalCase`, functions and variables in `camelCase`, members
  prefixed `m_`, constants `kPascalCase`. Anything externally visible
  (public API, QML properties, D-Bus members, settings keys) is part of the
  contract — don't rename it for style.
- Headers use `#pragma once`, are self-contained (include what you use; don't
  rely on transitive includes), and the matching header comes first in the
  `.cpp`. Keep non-trivial function bodies out of headers.
- Includes are grouped and sorted by clang-format; don't add
  `using namespace` to headers.

## Classes and functions

- One clear responsibility per class. Mark single-argument constructors
  `explicit`, override virtuals with `override`, and give virtual classes a
  virtual destructor. A missing `override` compiles cleanly as a *different*
  overload, so neither the compiler nor a passing build proves compliance.
- Initialise members at declaration where possible, default or delete special
  members deliberately, and keep `struct`s as plain data bundles.
- Be `const` where you can: `const&` for expensive inputs, `const` methods
  that don't mutate. Prefer scoped enums, `nullptr`, and standard algorithms
  where they aid clarity; use fixed-width integers at protocol and file
  boundaries (FFmpeg, PipeWire, D-Bus, on-disk formats).

## Ownership and lifetimes

The default is boring on purpose:

- Own with values, containers, and `std::unique_ptr`. For `QObject`s, use a
  Qt parent and let it own the child (or `deleteLater()` when the parent
  can't) — never `delete` a parented object yourself.
- Wrap native handles — file descriptors, FFmpeg contexts, PipeWire objects,
  EGL surfaces — in RAII types that release them in the destructor, so error
  paths and early returns can't leak them.
- Raw pointers still appear where they mean something specific: a Qt-parented
  child, a non-owning observer, or a C API out-parameter. If you use one,
  make the non-owning intent clear rather than letting readers guess.

Alive-but-stale is the failure mode to design against in an asynchronous
recorder: capture, encode, and portal callbacks arriving after their owner
moved on are guarded by generation checks and stopped workers, not by hope.

## Errors, signals, and threads

- Check native and D-Bus return values; don't swallow errors silently. Log
  with enough context to act on, but never log secrets, tokens, or private
  paths/content.
- In new code, prefer compile-time-checked connects (function pointers) over
  string-based `SIGNAL`/`SLOT` connects, so renames break the build instead
  of failing quietly at runtime.
- GUI and QML objects live on the GUI thread, full stop. Workers do pure
  computation and hand results back to an object that lives somewhere safe —
  and must be stopped and joined before the state they touch is destroyed.
- Signal handlers may only do async-signal-safe work, which in practice
  means: write a short report with `write(2)` and re-raise. No allocation,
  no stdio, no backtraces from inside a handler.

## Comments and performance

- Comment the *why*, especially where the reason isn't visible in the code
  (a race avoided, a quirk of a portal backend, a workaround). Restating the
  code — `// increment the counter` — just adds maintenance.
- Optimise measured hot paths, not guesses. Trophy's capture/encode pipeline
  is performance-sensitive, but readability wins ties, and speculative
  micro-optimisations scattered through cold code are a net loss.

## Running the checks

The quality tools are opt-in, so packagers and normal builds don't need them:

```sh
cmake -S . -B build -DTROPHY_ENABLE_DEVELOPMENT_CHECKS=ON
cmake --build build --parallel
cmake --build build --target format         # apply formatting, then review the diff
cmake --build build --target format-check   # verify formatting (CI blocks on this)
cmake --build build --target clang-tidy     # .clang-tidy policy, production sources
cmake --build build --target static-analysis # cppcheck
```

What actually gates a merge:

- **clang-format: yes.** CI runs `format-check`; unformatted C++ fails.
- **clang-tidy and cppcheck: no.** They are local review aids and neither
  runs in CI. Investigate new findings either way — clang-tidy reports
  warnings, while the cppcheck target exits non-zero on any issue.
- **Clazy is not used.** Qt-specific guidance is enforced by review and the
  compiler/MOC, not a Qt linter.

Suppress a diagnostic only with the narrowest named `NOLINT` or cppcheck
suppression plus a reason, for a verified false positive (Qt parenting and
C interop produce a few). Never suppress to silence a real defect — fix it,
or explain in the pull request why it isn't one.

## Before submitting

- The code builds, and affected behaviour is tested; existing functionality
  is not unintentionally affected.
- `format-check` passes, and any clang-tidy/cppcheck findings in your changed
  code are investigated or justified.
- The diff is focused: no unrelated changes, no drive-by reformatting, no new
  dependencies without justification.
- Relevant documentation is updated — including this guide and the standard
  itself if you deviated, so the next contributor inherits the reasoning, not
  just the exception.
