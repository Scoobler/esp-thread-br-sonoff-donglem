# AGENTS.md

## Purpose and authority

Maintain Sonoff Dongle-M / Dongle Max support on Espressif `esp-thread-br`.
Upstream: https://github.com/espressif/esp-thread-br
Keep the board-specific delta small, isolated and maintainable. Public `main`
is the canonical published history; never rewrite it.

- Follow the user's current explicit instructions. A later explicit decision
  supersedes an older decision on the same subject; record the change when relevant.
- For private development, read `.local/ACTIVE_REQUIREMENTS.md` and
  `.local/ROADMAP.md` when present. They define current scope and status.
  Do not require these files in a public checkout or CI environment.
- `.local/ENGINEERING_NOTES.md`, historical plans, migration records and old
  acceptance records are evidence/reference material, not standing commands.
  Consult relevant sections as needed; do not reapply superseded decisions.
- Local release/upstream prompts apply only when invoked for those workflows.
  A recorded STOP is the end of that historical task, not a perpetual ban.

## Engineering autonomy

An implementation request authorizes ordinary engineering decisions, design
refinement, source changes, debugging, dependency/build work where needed,
proportionate tests, documentation and local commits within its scope.
Implement, test and iterate; do not stop merely because an approach fails,
requires nontrivial work or differs from an earlier proposed implementation.
Requirements describe outcomes; implementation proposals are not mandatory
unless explicitly identified as such in the active scope. Preserve working
incremental changes and commit coherent, tested progress with honest limitations.
Do not discard a useful implementation solely because a later milestone is pending.

Ask only when changing an essential product requirement, introducing a material
unapproved risk, making an unauthorized destructive or remote operation, or
facing genuinely incompatible requirements after reasonable investigation.
If blocked, describe the concrete evidence, attempted solutions and smallest
necessary decision; continue independent work where safe. A hardware gate is
not a prerequisite for implementing, testing or committing development code.

## Git and working tree

- Start by inspecting the current branch, HEAD and working-tree status.
  Continue an approved existing development branch or exact test checkpoint;
  do not reset, rebase, switch away or recreate it from `main` unnecessarily.
- For new public fixes, housekeeping or upstream integration, fetch current
  `origin/main` and base the new branch on the appropriate current public base.
  For upstream comparisons fetch `upstream` as well. No branch for an empty
  upstream range. Do not fetch just to perform a local read-only review.
- Protect existing work, user changes, accepted checkpoint refs and artifacts.
  Never force-push, rewrite published history or delete protected refs/artifacts.
- Prefer focused commits. Local commits are permitted during authorized
  implementation. Remote pushes, PRs, tags and publication need authorization
  from the requested workflow/user; a local implementation request is not
  authorization to publish. Keep private planning, diagnostics and secrets local.
- Generated binaries belong under ignored `artifacts/` or private artifact
  directories, not Git. Do not force-add `.local` or local maintenance prompts.

## Product and safety invariants

- Preserve upstream behavior wherever practical; board-specific changes behind
  the Dongle-M profile/components. Keep the upstream Web UI; do not restore
  the legacy monolithic UI. Preserve non-Dongle-M builds and behavior.
- Extend released functionality, not remove it: retain v2.3.0, v2.3.1, v2.4.0
  and v2.4.1 features, effective configuration (including TREL), UI/runtime
  availability, defaults, persisted settings and supported direct upgrades,
  except for explicitly approved changes. Validate affected behavior, not just
  source presence. Historical tests remain evidence for their exact candidates.
- Previous public upgrade baseline: v3.1.2. Retain direct upgrades from v2.4.1. Do not require
  unpublished development partition layouts, staged payloads or transaction
  state for supported public upgrades. Unpublished-candidate compatibility is
  optional unless explicitly requested. Preserve the stable partition layout.
- Preserve board hardware, Ethernet/Wi-Fi policy, backbone selection, LEDs,
  Thread dataset, Web UI and RCP handling. Protect credentials, datasets and
  backup keys; no secrets in logs, diagnostics, commits or public artifacts.
- Stock Sonoff EFR32MG24 Thread RCP is supported. No unapproved destructive
  radio updates, live UART1 takeover, or uncontrolled automatic replacement.
  Only explicitly authorized RCP policy may be implemented; preserve bounded
  attempts, recovery and physical-validation gates. The one authorized
  application-embedded Sonoff Dongle-M GBL exception requires verified
  immutable source, redistribution permission, attribution and hardware
  validation before distribution; no standalone MG24 flash segment or general
  third-party firmware licence. Do not enable new automatic update policies
  without explicit approval. Respect existing accepted recovery behavior.
- Fault injection (FI) and development diagnostics are private, default-off,
  excluded from production builds/releases. Never bypass a device/flash/NVS
  preflight safety check. Do not flash hardware or perform destructive device
  operations without explicit authorization.

## Build and validation

Known-good ESP-IDF: v5.5.6. Use the version required/recommended by a new
upstream revision; do not pin an obsolete toolchain merely to avoid change.
Record the exact toolchain and upstream revision used.

Use a fresh candidate build directory and the existing wrapper, e.g.:

```sh
python3 tools/release/build_dongle_m.py \
  --build-dir examples/basic_thread_border_router/build-sonoff-dongle-m-<candidate> \
  --project-ver <project-version>
```

Do not reuse stale effective SDK configuration; validate mandatory effective
symbols, including TREL, and production FI/diagnostic exclusion. Generate
images with the existing release tools, using generated ESP-IDF flash metadata.
For a full merged image use `tools/release/merge_dongle_m_image.py` (offset
`0x0`); use `tools/release/create_upgrade_image.py` for the supported upgrade
layout (offset `0x20000`), not a renamed full image. Check layout/offsets and
hashes; use current tooling's actual CLI and artifact conventions.

Match testing to the change: focused unit/regression tests while developing;
relevant integration, configuration checks and a clean target build for a
hardware candidate. Run broader regressions before stage acceptance/release.
Reuse applicable evidence; do not repeat unrelated qualification after every
edit. Record failures, skips and limitations accurately. Host tests and a
successful compile do not establish hardware behavior. Target/physical checks
may remain pending while implementation progresses.

Record candidate source commit, ESP-IDF version, upstream baseline, artifact
paths, sizes, flash offsets and SHA-256. Keep the exact accepted candidate and
qualification record. Never claim hardware validation without user evidence.

## Upstream integration (only for upstream-sync work)

Current incorporated Espressif baseline in v3.1.3: `5d833edc747c5e28253e0798af1e5f7b1378e387`.
Update this maintenance reference for a new validated upstream integration;
record proposed baseline on the candidate branch before promotion.

Fetch, inspect the actual upstream-only range, and stop without creating a
branch or build if empty. Otherwise use `upstream-sync/<date-or-commit>` from
current `origin/main`. Merge normally (`--no-commit --no-ff`); never rebase
published history. Resolve conflicts deliberately and review the remaining
board delta. **Only for upstream integration**, stop and seek a decision if
upstream demands a major redesign rather than an incremental merge. This is
not a restriction on explicitly authorized feature development.

Approved `.github/workflows/` files: `build_dongle_m.yml`, `check_upstream.yml`.
Preserve both unchanged from pre-merge `origin/main` during upstream merges;
remove all inherited unapproved workflows before committing/pushing and verify
exact names and contents. CI allowlist enforcement remains authoritative.
No new workflows without explicit approval of triggers, purpose and permissions.
Tagged Pages deployment is part of the existing build workflow; no separate
Pages workflow. Do not indiscriminately delete other upstream config files.
Authorized Draft PRs and CI artifacts are allowed before hardware validation;
never represent them as stable releases.

## Release gate and documentation

Maintain concise factual `CHANGELOG.md` entries for user-visible changes;
credit contributors where appropriate. Keep README user-facing, migration
notes technical and historical, and version-specific release notes under
`docs/releases/<version>.md`. For private development, avoid prematurely
changing public latest-version/download links or publishing private plans.

A stable release, upstream-sync promotion to `main`, version tag or published
firmware/Pages update requires explicit user `HARDWARE PASS` for the exact
firmware-relevant candidate and authorization for promotion. A successful CI
build/Draft PR is not a hardware pass. Validate the relevant functionality;
for upstream releases include boot, RCP, Thread/dataset, Ethernet, Wi-Fi as
applicable, Web UI, Home Assistant and LEDs. Include TREL and public upgrade
preservation when affected. Any firmware-relevant change after hardware pass
requires new qualification; documentation-only release preparation is allowed.
After a failure, retain the tested source and investigate; never promote it.

Before changing release infrastructure, review relevant history, engineering
decisions and regression tests. Preserve safeguards and their execution order.
Follow the [release checks](docs/ci/dongle-m-releases.md#release-checks) for
each affected route independently and the actual production route before tagging.

For promotion use the normal merge path, compare the firmware-relevant tree
with the validated candidate, push authorized `main`, create and verify an
annotated semantic-version tag on the promoted commit, then push that tag.
Check GitHub Actions and the actual release assets/Pages outcome; do not claim
success from a tag push alone. Never move, delete or replace a protected
release tag, even if unpublished. Published tags are always immutable.
For a corrected release, use a new version with explicit owner authorisation.
Use existing asset conventions and accurate release notes.
Update README links, CHANGELOG and upstream baseline when applicable.

## Local development environment

For private development, consult `.local/DEVELOPMENT_ENVIRONMENT.md`
when present. Discover and initialize the existing toolchains before
concluding that dependencies are unavailable. Maintain this reference
when verified toolchain paths or initialization procedures change.
It is an operational reference, not an additional approval gate.
