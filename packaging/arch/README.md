# AUR release automation

Trophy CI builds the native package, verifies the release assets and prepares
a GitHub draft from a successful push to `main`. After a maintainer publishes
the stable release on GitHub, **AUR release recipes** runs on the
`release.published` event. It also supports manual dispatch from `main` with
the published `vX.Y.Z` tag.

The workflow verifies that the tag is on `main` and has a successful Trophy CI
release pipeline. It generates each recipe with the corresponding official source
archive or native Arch package. The native package must match both GitHub’s
asset digest and the release’s `SHA256SUMS`, and the checksum manifest must
match its own GitHub digest. The source recipe pins the SHA-256 of the archive
downloaded from the exact release tag URL.

A disposable Arch builder checks both `.SRCINFO` files and verifies both
downloads with makepkg. It builds the source package with tests enabled,
builds the binary recipe, and compares the binary payload with the official
native archive. The workflow uploads both validated recipes and their release
digest record as the `aur-release-recipes` artifact. Recipe generation,
validation and artifact upload require no AUR credentials.

## One-time setup before enabling publication

1. Establish an AUR account and register or obtain maintainer access to the
   `trophy-recorder` and `trophy-recorder-bin` package bases. Each repository
   must already have a `master` branch with its own `PKGBUILD` and
   `.SRCINFO`. Use the validated recipe artifact for the first submission
   once the official native package is available. Follow the
   [AUR submission guidelines](https://wiki.archlinux.org/title/AUR_submission_guidelines).
2. Generate a dedicated Ed25519 SSH key for the CI account and add its public
   key to that AUR account. GitHub’s unattended SSH job needs a key it can
   unlock without a prompt. Use a key dedicated to this purpose so it can
   be revoked independently. Keep its private key out of the repository and
   workflow logs.
3. In GitHub, create the **aur-production** Actions environment. Add the
   private key as the environment secret `AUR_SSH_PRIVATE_KEY`. Add
   `AUR_GIT_NAME` and `AUR_GIT_EMAIL` as environment variables for the
   AUR commit author. Restrict the environment to `main` for retries and
   release tags for automatic runs. Add required reviewers if you want to
   approve each AUR publication.
4. Leave the repository Actions variable `AUR_PUBLISH_ENABLED` unset or
   set to `false` until both AUR package repositories and the environment
   are ready. Set it to exactly `true` to enable the publication job.

The upload job uses strict SSH host checking. It compares the server’s
Ed25519 key with the
[published Arch fingerprint](https://archlinux.org/news/aur-migration-new-ssh-hostkeys/)
before connecting. If Arch rotates that key, verify its replacement through
an official Arch announcement before updating the pinned fingerprint in the
workflow.

## Retry and event behavior

Run **AUR release recipes → Run workflow** on `main` with the same tag to
retry. For example, replace `vX.Y.Z` with the latest published stable tag.

```sh
gh workflow run aur-release.yml --ref main -f tag=vX.Y.Z
```

Before writing, the publish job rechecks the latest published stable release,
its tag commit and asset digests. It preflights both AUR repositories and
serializes AUR publication across workflow runs. An identical recipe is a
no-op. A different recipe at the same or a newer package version blocks
the update, and pushes are fast-forward only. The AUR repositories are
separate transactions. If one succeeds and the other fails, retrying the
same release leaves the first alone and retries the second. The job’s failure
is reported in Actions and leaves the published GitHub release available.

The current workflow creates drafts with `GITHUB_TOKEN`, and human
publication triggers the AUR run. GitHub suppresses a new release-triggered
workflow when a workflow publishes with the same repository token. If GitHub
release publication is automated later, explicitly dispatch `aur-release.yml`
on `main` after publication succeeds. The calling job needs `actions: write`
to dispatch a workflow using `GITHUB_TOKEN`. See
[GitHub’s workflow triggering rules](https://docs.github.com/en/actions/how-tos/write-workflows/choose-when-workflows-run/trigger-a-workflow#triggering-a-workflow-from-a-workflow).
