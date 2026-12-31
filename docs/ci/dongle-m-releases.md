# Dongle-M builds, qualification and release

A protected annotated version tag on a commit reachable from `main` starts the release. Push it only after the owner accepts the hardware evidence and authorizes that release. The workflow selects the source of the images from the **tagged tree**.

| Event | Firmware and site | Production effect |
| --- | --- | --- |
| Branch push, PR to main, manual `validate` | Source, browser and release-tool regressions | None |
| Manual `candidate` on an allowed revision | Clean ESP-IDF v5.5.6 build, Full, Upgrade, two sidecars, SONOFF notice, offline site ZIP and candidate evidence | Downloadable Actions artifact for 30 days |
| Version tag without a qualified record | Same CI build and validation, followed by release publication | Release and Pages |
| Version tag with `tools/release/qualified/<version>.json` | Verify the staged bytes against the committed qualification record | Release and Pages using those exact bytes |
| Manual `validate` with `pages_release_tag` on main | Verify and redeploy the latest published release | Pages only |

v3.0.0 requires its qualified record. Missing records for this version, mismatched bytes, changed firmware source, incomplete prebuilt drafts and failed gates stop the release. The publisher only adds missing assets to a matching tag-build draft. A prebuilt draft must already be complete. Both routes share one tag publisher and a serialized production workflow. The publisher checks GitHub's uploaded asset digests before and after publication. Re-running against identical published assets verifies them without editing them. A different timestamped build cannot replace them.

The publisher retries transient API reads (HTTP 429, 5xx or timeout) up to four times with 1, 2, 4 and 8 second delays. After a successful or uncertain draft creation it checks all release pages immediately and on that same schedule. Only a transient creation failure followed by five successful empty searches permits another creation attempt (three attempts total). A successful creation is never replayed. Ambiguity, failed discovery or a changed release ID stops publication. Upload and publish writes are never blindly retried. Keep the workflow the sole writer and inspect the draft before rerunning with the original assets.

## Release checks

Before restructuring CI, review prior fixes, engineering decisions and tests for the affected steps. Keep each safeguard ahead of the operations it protects. Test each affected route independently with disposable inputs and record the results and any untested conditions. A pass on one route gives no coverage for steps skipped on that route.

- **Tagged build** — Exercise annotated-tag restoration in the build container, then check redistribution approval before private input access, version and artifact verification, and publication only after a successful build.
- **Qualified prebuilt** — Confirm the build is skipped. Verify the source, exact record approval and staged asset digests. Missing or mismatched evidence must block publication.
- **Manual candidate** — Check the allowed ref and version, skip tag restoration, retain the build safeguards and produce only a candidate artifact.

For container changes, check the image, effective user, mount ownership, workspace path, permissions and writable step HOME. Reproduce checkout's temporary HOME separately. Before the first subsequent Git read, trust only the exact workspace in the job's HOME. Verify another foreign repository remains untrusted.

**Before tagging**, determine the route from the qualified record table above on the exact authorised commit. Confirm the intended route and its validation evidence, clean synchronised source, required checks, versioned notes, tag and release availability, environment policies, distribution inputs and approvals. For prebuilt publication, confirm the qualified record, matching assets and draft staging plan. After creating the local annotated tag, run `python3 tools/release/qualified_release.py tag-route "$version"` at that commit and verify the expected route before pushing.

**After failure**, retain the tag object, commit, run and asset evidence. Check publication state before planning recovery. A rerun uses the original revision. Never move, delete or replace a protected release tag, including an unpublished tag. Published release tags are immutable. Keep protections enabled. If the correction requires a different commit, obtain owner authorisation for a new version. Check local and remote refs, releases and drafts for collisions. Document the failed version, update the new version's notes and asset names, and repeat the route checks before tagging.

## One-time owner configuration

1. Under **Settings → Actions → General** enable Actions, GitHub-hosted Ubuntu runners, the official actions used in the two workflows, and at least 30 days' artifact retention. Select read-only default workflow permissions. The release job explicitly requests `contents: write`. Only the deploy job requests `pages: write` and `id-token: write`. No PAT, self-hosted runner, runner filesystem mount or SONOFF download URL is used.
2. Protect `main` with review of workflow, release tooling and qualified-record changes. Under **Rules → Rulesets** restrict creation of `v*` tags to the release owner, and protect against update and deletion. Configure the rules for the repository's actual release actor before enabling tag workflows. Use GitHub's release immutability setting to lock published assets and tags.
3. Under **Environments** create `firmware-candidate`. Use **Selected branches and tags**. Allow branch `main` and tag pattern `v*`. To build a pre-merge candidate, add only the exact owner-controlled, reviewed release-candidate branch and remove it when done. Protect that branch from unreviewed writes. Do not allow PR refs, forks or arbitrary branches to access this environment. The branch source-validation job needs no environment.
4. Create `firmware-publication` with **selected tags** `v*` only. For the first v3.0.0 publication, configure the owner as a required reviewer so the tag run waits while the exact draft is staged. If the same owner initiates and approves, leave self-review available. Disable administrator bypass where supported. For normal future releases the owner can use tag creation as the authorization event and omit a second environment review if that matches repository policy.
5. Under **Pages → Build and deployment** choose **GitHub Actions**. Restrict the existing `github-pages` environment to `v*` tags and branch `main` for an intentional latest-release redeployment. Keep the upstream checker read-only.
6. Set the following repository Actions variables. Use environment scope only for the publication approval in the next section. All three verification jobs need the repository-wide provenance values.

| Repository variable | Required value |
| --- | --- |
| `MG24_REDISTRIBUTION_APPROVED` | `true`, while the owner approves embedded redistribution |
| `MG24_FIRMWARE_VERSION` | `2.4.4` |
| `MG24_FIRMWARE_SHA256` | `d134ae0b0d3082598cb89434212ec40043c37ab338e8ac5fefa48cfe672a2a5f` |
| `MG24_SOURCE_REFERENCE` | `docs/ci/sonoff-mg24-2.4.4.json#sha256=d134ae0b0d3082598cb89434212ec40043c37ab338e8ac5fefa48cfe672a2a5f` |
| `MG24_ATTRIBUTION` | Exact contents of `docs/ci/SONOFF-RCP-NOTICE.txt`, ignoring surrounding whitespace |

The provenance record identifies the retained official SONOFF download, file, size, Spinel identity, baud rates, immutable digest and written permission for embedding. Private correspondence and the standalone GBL stay with the owner. The tag also fixes the revision of the provenance file.

Supply the existing verified GBL once, from a trusted owner checkout with Python 3.12 and an authenticated GitHub CLI. This command writes **four environment secrets** only after checking the local file. Each independently encoded 30,066-byte chunk fits within GitHub's 48 KB secret limit. Restore verifies the decoded bytes before installing the single private file on the ephemeral runner. The build's independent CMake verification, linked firmware checks and runtime digest checks still apply.

```bash
repo=Scoobler/esp-thread-br-sonoff-donglem
gh variable set MG24_ATTRIBUTION --repo "$repo" < docs/ci/SONOFF-RCP-NOTICE.txt
python3 tools/release/provision_mg24.py configure \
  .local/firmware/donglem_mg24_openthread_stable_2.4.4_115200.gbl --repo "$repo"
gh secret list --repo "$repo" --env firmware-candidate
```

Expect `MG24_GBL_PART_1` through `MG24_GBL_PART_4` in that environment. Remove any obsolete runner-path configuration once the transition is complete. Keep these secrets out of repository scope. [GitHub environment protection](https://docs.github.com/en/actions/reference/workflows-and-actions/deployments-and-environments) and [Actions limits](https://docs.github.com/en/actions/reference/limits).

## First remote validation

After authorization to push the branch, its push and its draft PR to `main` run source validation. In the Actions run for the pushed SHA, require the source job to pass and the build, release, Pages preparation and deployment jobs to be skipped. No private input setup is needed for this run. To repeat explicitly after authorization, use the existing workflow filename and exact branch.

```bash
branch=release-candidate/v3.0.0-rc1-integration
gh workflow run build_dongle_m.yml --ref "$branch" -f operation=validate
gh run list --workflow build_dongle_m.yml --branch "$branch" --commit "$(git rev-parse HEAD)" --limit 10
read -rp "Run ID for the intended event and SHA: " run_id
gh run watch "$run_id" --exit-status
gh run view "$run_id" --json headSha,event,jobs
```

The source job runs Node 22 and Python regressions. The optional private NVS parser suite skips in an ordinary checkout without its historical fixtures. Check skips and the job summary. Do not use a new build to validate the identity of v3.0.0 RC1.

## Exact v3.0.0 publication after approval

1. Finish the owner-led README, changelog and nonempty `docs/releases/v3.0.0.md` before promotion. Review the draft PR, merge normally into public `main` and verify that the release commit contains production source `127a09c940651bfeb7aaba630fd1e99e951a22cc` and qualification checkpoint `1c83fc92a57585ee9849429ff9d99af3e52f092b` in its ancestry. Later documentation and CI commits are distinct from these revisions. The source guard rejects differences outside the release-preparation paths.
2. On the promoted commit, use the six files in the preserved `artifacts/v3.0.0-qualified-promotion/assets/`. To reconstruct this **transport directory** from an archival copy of RC1, run the optional `pack` command below with a new output directory. It reads the frozen firmware and packages the original site bytes. Use `verify` to compare against the committed record, including image size, offset, app version, embedded GBL, stable layout, checksum sidecars, notice, site file list and hashes.

```bash
version=v3.0.0
assets="$PWD/artifacts/v3.0.0-qualified-promotion/assets"
# Optional if restoring from the frozen directory; choose a new output path.
python3 tools/release/qualified_release.py pack "$version" artifacts/v3.0.0-rc1-20261212 \
  artifacts/v3.0.0-restored-transport --source 127a09c940651bfeb7aaba630fd1e99e951a22cc \
  --candidate-source 1c83fc92a57585ee9849429ff9d99af3e52f092b
# For a restored transport set assets to its assets/ directory.
checkdir=$(mktemp -d)
python3 tools/release/qualified_release.py verify "$version" "$assets" "$checkdir/pages"
```

3. **At final authorization only**, set environment variable `QUALIFIED_PUBLICATION_APPROVAL` in `firmware-publication` to `v3.0.0@04738765ef8836822654b2fab8f0a301e6a0b0ae35b1d1deac585cb7c824fd9b`. The suffix is the SHA-256 of the committed qualified JSON. This variable is unnecessary for ordinary tag-built releases. Confirm the publication reviewer hold is in place before creating the v3.0.0 tag.
4. From the approved public merge commit, push one annotated tag, stage one **draft** against that existing tag, then approve the waiting publication job. The draft title is exactly the version, its body is the tagged notes, and its only assets are the two binaries, two sidecars, notice and matched site ZIP. Make the workflow the sole writer once the draft is staged.

```bash
git fetch origin main
test "$(git rev-parse HEAD)" = "$(git rev-parse origin/main)"
git tag -a "$version" -m "Release $version" HEAD
git cat-file -t "refs/tags/$version"
git rev-parse "refs/tags/$version^{commit}"
git push origin "refs/tags/$version"
gh release create "$version" --verify-tag --draft --title "$version" \
  --notes-file "docs/releases/$version.md" "$assets"/*
```

5. Confirm the tag run selected `prebuilt` and skipped the candidate build. Approve the environmental hold. The workflow verifies every staged asset and publishes the existing draft. Pages then independently downloads the public assets, verifies them and deploys the contents of the approved site ZIP. Review both job results and the actual public endpoints. From the tagged checkout, use a fresh directory for the public download, compare the served manifest, and independently hash the two hosted downloads.

```bash
public_check=$(mktemp -d)
gh release download "$version" --dir "$public_check/assets"
python3 tools/release/qualified_release.py verify-published "$version" "$public_check/assets" "$public_check/pages"
pages_url=$(gh api 'repos/{owner}/{repo}/pages' --jq .html_url)
curl -fsSL "${pages_url%/}/firmware.json" -o "$public_check/firmware.json"
cmp "$public_check/pages/firmware.json" "$public_check/firmware.json"
for image in "$public_check"/assets/*.bin; do
  name=$(basename "$image")
  curl -fsSL "${pages_url%/}/$name" -o "$public_check/$name"
  cmp "$image" "$public_check/$name" || exit 1
done
```

Clear the qualified-publication variable after the release. For an authorised retry, use the same tag and original assets. An incomplete prebuilt draft must be completed with the originally verified missing files. Investigate conflicting digests before taking any other action. The manual latest-release Pages redeployment on `main` is available after a successful publication. Its `pages_release_tag` input uses the release's archived site for v3 and later, and the existing compatibility assembler for v1/v2.

## Future releases

**Normal automated tag release.** After engineering acceptance and release authorization, merge to `main`, include versioned notes and push the annotated stable tag. Without a qualified record, the tag run builds, verifies and publishes both images, sidecars, notice and matched site ZIP. The additional public `candidate.json` binds the generated assets to the tagged source and IDF. This route preserves automatic CI builds. Build timestamps can change the resulting hashes.

**Promotion of an exact CI candidate.** Use this route whenever the physically tested bytes must be the delivered bytes.

1. Dispatch `build_dongle_m.yml` with `operation=candidate`, a stable `version=vX.Y.Z` and a trusted allowed branch. The same production wrapper builds fresh defaults, checks TREL and rejects FI and development diagnostics. Each run attempt has a distinct downloadable archive. No publication jobs run.
2. Use `gh run download RUN_ID --name dongle-m-RUN_ID-ATTEMPT --dir ARCHIVE`. Preserve the **entire** archive, its run URL and ID, build log and source SHA in durable owner storage before Actions retention expires. Extract the site ZIP for physical use, check both image hashes, and record explicit operator qualification for that version, source and asset set. The ordinary Full and Upgrade binaries support manual and browser installation.
3. After hardware acceptance, review and commit the exact `ARCHIVE/candidate.json` as `tools/release/qualified/vX.Y.Z.json`. Verify the retained `ARCHIVE/assets` with the `verify` command. Keep the unaltered candidate source in the later tag's history. The qualification record is a choice of release path, separate from final authorization.
4. Follow the same protected tag, draft staging and approval procedure as v3.0.0 using the new version, archived assets, and `vX.Y.Z@<SHA-256 of the reviewed record>`. Restoration from durable storage works after the originating CI run or artifact expires. The tag path cannot fall back to a rebuild after selecting a prebuilt record.
