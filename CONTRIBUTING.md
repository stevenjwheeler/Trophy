# Contributing to Trophy

Thank you for your interest in contributing to Trophy! Community contributions are welcome, whether they involve bug fixes, new features, translations, documentation or general improvements.

## Reporting Bugs

Before submitting a bug report, please check whether the issue has already been reported.

When reporting a bug, please include:

- Trophy version.
- Linux distribution and version.
- Desktop environment and compositor.
- Relevant hardware or software information.
- Steps to reproduce the issue.
- Expected and actual behaviour.
- Relevant logs or screenshots, where applicable.

Please remove any sensitive or personal information from logs before submitting them.

## Suggesting Features

Feature suggestions are welcome. Please open a GitHub issue describing:

- The proposed feature.
- The problem it addresses.
- How it would benefit Trophy and its users.

For substantial features or architectural changes, please discuss your proposal with the maintainers before beginning implementation.

## Development Principles

Contributions should respect Trophy's core development principles:

- **Wayland-first:** Trophy is designed for Linux systems running Wayland.
- **Compositor independence:** Avoid unnecessary dependencies on specific desktop environments or compositors.
- **Compatibility:** Avoid approaches that unnecessarily interfere with games, anti-cheat systems or other applications.
- **Performance:** Minimise unnecessary resource consumption and background processing.
- **Privacy:** Respect user privacy and avoid unnecessary collection or transmission of user data.
- **Maintainability:** Prefer straightforward, documented and maintainable implementations over unnecessary complexity.
- **Consistency:** Follow Trophy's existing architecture, [C++ coding standard](CODING_STANDARD.md) and visual design.

New dependencies should be justified and compatible with Trophy's licence.

## C++ Coding Guidelines

Trophy is C++20 with Qt 6. This section is the short summary; the detailed rules are split by responsibility: the [C++ coding standard](CODING_STANDARD.md) is authoritative for engineering conventions, requirement levels, and rationale, while [`.clang-format`](.clang-format) and [`.clang-tidy`](.clang-tidy) are authoritative for the machine-readable formatting and static-analysis configuration. This guide explains the expectations and how to comply. If the prose and the tooling ever appear to disagree, treat it as an inconsistency to raise or fix — not as one side overriding the other.

Build and test affected behaviour, keep changes focused, and do not rename public Qt/QML APIs, DBus members, settings keys, or file formats for style alone.

Most often needed:

- **Names/files:** types in `PascalCase`, functions/variables in `camelCase`, members prefixed `m_`, constants `kPascalCase`; `#pragma once`, self-contained headers, matching header first in the `.cpp`, no non-trivial bodies in headers.
- **Design/ownership:** one responsibility per class; `std::unique_ptr`/values/containers by default, Qt parenting (or `deleteLater()`) for `QObject`s, RAII for native resources; `explicit`/`override` where applicable, members initialised at declaration.
- **Everyday/Qt/threading:** `const &` for expensive inputs, `const` methods that do not mutate, scoped enums/`nullptr`/standard algorithms where they aid clarity, fixed-width integers at protocol boundaries; compile-time-checked connections in new code, GUI thread only for GUI/QML objects, stop/join workers before destroying their state, and comment the *why*.

Requirements are **Required**, **Recommended**, or **Situational**. Required items must be followed or justified in the pull request. Recommended items are defaults, not absolutes: deviate where context calls for it, saying why if not obvious. Situational items apply only in the circumstances they name.

### Formatting and static-analysis checks

Optional for a normal build (packagers do not need them). Formatting is pinned to clang-format **18.1.3** (`clang-format-18` on Ubuntu 24.04, or `python3 -m pip install clang-format==18.1.3`). With a development build configured and the tools installed:

```sh
cmake -S . -B build -DTROPHY_ENABLE_DEVELOPMENT_CHECKS=ON
cmake --build build --parallel
cmake --build build --target format           # apply formatting, then inspect the diff
cmake --build build --target format-check     # verify formatting
cmake --build build --target clang-tidy       # checks from .clang-tidy
cmake --build build --target static-analysis  # cppcheck
```

- **clang-format is blocking:** CI runs `format-check` in its build job, so unformatted C++ fails that job. Prefer the `format` target over hand-aligning (it formats the `.cpp`/`.h` sources under `src/` and `tests/`, so drop unrelated churn from the diff).
- **clang-tidy/cppcheck are local review aids,** not run by CI, so they do not gate a merge. Investigate new diagnostics either way (the cppcheck target exits non-zero when cppcheck reports an issue; clang-tidy findings are warnings, as `.clang-tidy` sets no `WarningsAsErrors`). Suppress only with the narrowest named `NOLINT`/cppcheck suppression plus a reason, never to silence a real defect.
- **Clazy is not used** here, so Qt-specific guidance is checked by reviewers, not a linter. A missing tool leaves its target undefined with a configure-time warning (invoking it then reports an unknown target); checks never replace building and running the relevant tests.

## Submitting Contributions

### Before submitting

Please ensure that:

- Your changes build successfully.
- The affected functionality has been appropriately tested, and existing functionality has not been unintentionally affected.
- For C++ changes: the code follows the [coding standard](CODING_STANDARD.md), formatting passes `format-check` (enforced by CI), and any relevant clang-tidy/cppcheck findings have been investigated or justified where the optional tools are available (see C++ Coding Guidelines above).
- Relevant documentation has been updated where necessary.
- No unrelated changes, generated files, sensitive information, or unnecessary dependencies have been included; any third-party code or assets are appropriately attributed and licensed.

Keep contributions focused on a specific feature, improvement, or bug fix. Screenshots or recordings are encouraged for changes affecting the user interface.

### Submitting a contribution

1. Fork the Trophy repository.
2. Create a branch for your changes.
3. Make and test your changes, then commit them with a clear, descriptive message and push the branch to your fork.
4. Open a pull request to the official Trophy repository, clearly explaining what has changed, why it is necessary, and how you tested it.

## AI-Assisted Contributions

The use of AI-assisted development tools is permitted.

However, contributors are responsible for understanding, reviewing and testing all submitted code, regardless of how it was produced.

AI-generated contributions must meet the same quality, security, licensing and maintainability standards as any other contribution.

## Security Vulnerabilities

Please do not publicly disclose security vulnerabilities through ordinary GitHub issues.

Where available, use GitHub's private vulnerability reporting feature or contact the maintainers privately through an official project contact channel.

## Licensing and Attribution

Trophy is licensed under the GNU General Public License version 3 (GPLv3).

By submitting a contribution, you agree that your contribution will be made available under the project's applicable licence terms.

You must have the necessary rights to submit your contribution and must preserve applicable copyright notices, author attributions and third-party licence notices.

Contributors retain copyright over their own contributions.

Please review the [LICENSE](LICENSE.md) and [Trademark and Attribution Policy](TRADEMARK.md) for further information.

## Forks and Branding

Development forks and community contributions are encouraged.

Independently distributed modified versions of Trophy must respect the project's [Trademark and Attribution Policy](TRADEMARK.md).

Development forks intended for contribution to Trophy do not need to adopt separate branding.

## Review Process

All contributions are subject to review by the project maintainers.

Maintainers may request changes or decline contributions that do not align with the project's technical requirements, design direction, security standards or overall objectives.

Submitting a contribution does not guarantee its acceptance.

## Community Conduct

Please treat other contributors, maintainers and users with respect.

Constructive criticism and technical disagreements are welcome. Harassment, discrimination, personal attacks and deliberately disruptive behaviour are not acceptable.

Thank you for helping improve Trophy!
