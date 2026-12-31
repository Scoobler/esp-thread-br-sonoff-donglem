"""Promotion and routing tests use synthetic ESP images and never contact GitHub."""

import base64
import contextlib
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import provision_mg24 as provision
import publish_tag as publisher
import qualified_release as release
import restore_annotated_tag as restore_tag

VERSION = "v9.1.0"
REV = "a" * 40
GBL = release.GBL_HEADER + bytes(120260)


def candidate_files(root):
    full_name, upgrade_name, *_ = release.release_names(VERSION)
    full = bytearray(b"\xff" * (release.WEB + 0x80000))
    full[0x1000] = 0xE9
    for index, (label, (address, size)) in enumerate(release.EXPECTED.items()):
        struct.pack_into("<HBBII16sI", full, 0x8000 + index * 32, 0x50AA, 0, 0,
                         address, size, label.encode(), 0)
    slot = bytearray(b"\xff" * (release.APP1 - release.APP0))
    slot[0] = 0xE9
    slot[32:36] = bytes.fromhex("3254cdab")
    for offset, field in ((48, VERSION), (144, "v5.5.6"), (256, "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4")):
        data = field.encode() + b"\0"
        slot[offset:offset + len(data)] = data
    slot[1024:1024 + len(GBL)] = GBL
    full[release.APP0:release.APP1] = slot
    for name, data in ((full_name, full), (upgrade_name, slot + slot + full[release.WEB:])):
        path = root / name
        path.write_bytes(data)
        (root / (name + ".sha256")).write_text(f"{release.digest(path)}  {name}\n")
    release.assemble(root / "site", root, VERSION)
    for directory in (root, root / "site"):
        shutil.copyfile(release.CI_DOCS / release.NOTICE, directory / release.NOTICE)


class PromotionTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.candidate = self.root / "candidate"
        self.candidate.mkdir()
        self.output = self.root / "promotion"
        self.assets = self.output / "assets"
        candidate_files(self.candidate)
        self.addCleanup(patch.stopall)
        patch.object(release, "GBL_HASH", hashlib.sha256(GBL).hexdigest()).start()

    def pack(self):
        return release.pack(VERSION, self.candidate, self.output, REV, REV)

    def test_qualified_round_trip_delivers_original_pages(self):
        record = self.pack()
        pages = self.root / "pages"
        release.verify(VERSION, self.assets, pages, record)
        self.assertEqual(release.inventory(pages), release.inventory(self.candidate / "site"))

    def test_refuses_modified_manifest_browser_and_unlisted_files(self):
        for relative in ("firmware.json", "flasher/flasher.js", ".private"):
            path = self.candidate / "site" / relative
            before = path.read_bytes() if path.exists() else None
            path.write_bytes(b"unexpected")
            with self.subTest(path=relative), self.assertRaises(ValueError):
                self.pack()
            if before is None:
                path.unlink()
            else:
                path.write_bytes(before)

    def test_rejects_record_offsets_sizes_version_source_hash_and_extra_assets(self):
        record = self.pack()
        for key, wrong in (("offset", 0), ("size", 1), ("sha256", "0"*64)):
            changed = json.loads(json.dumps(record))
            changed["images"]["upgrade"][key] = wrong
            with self.subTest(key=key), self.assertRaises(ValueError):
                release.verify(VERSION, self.assets, self.root / "pages", changed)
        for key in ("version", "provenance_sha256", "esp_idf"):
            with self.subTest(key=key), self.assertRaises(ValueError):
                release.verify(VERSION, self.assets, self.root / "pages", dict(record, **{key: "wrong"}))
        (self.assets / "private.gbl").touch()
        with self.assertRaises(ValueError):
            release.verify(VERSION, self.assets, self.root / "pages", record)

    def test_tag_built_pages_uses_published_evidence_and_actual_site(self):
        self.pack()
        shutil.copyfile(self.output / "candidate.json", self.assets / "candidate.json")
        with patch.object(release, "tagged_source", return_value=REV):
            assets, record = release.published_record(VERSION, self.assets, self.root)
        pages = self.root / "pages"
        release.verify(VERSION, assets, pages, record)
        self.assertEqual(release.inventory(pages), release.inventory(self.candidate / "site"))

    def test_rejects_modified_image_even_with_modified_sidecar(self):
        record = self.pack()
        path = self.assets / release.release_names(VERSION)[0]
        path.write_bytes(b"other build")
        path.with_name(path.name + ".sha256").write_text(f"{release.digest(path)}  {path.name}\n")
        with self.assertRaises(ValueError):
            release.verify(VERSION, self.assets, self.root / "pages", record)

    def test_rejects_incorrect_embedded_bytes_with_consistent_sidecars(self):
        with patch.object(release, "GBL_HASH", "0" * 64), self.assertRaisesRegex(ValueError, "GBL"):
            self.pack()

    def test_remote_draft_assets_are_add_only_and_conflicts_fail_closed(self):
        record = self.pack()
        expected = record["assets"]
        remote = dict(tag_name=VERSION, name=VERSION, prerelease=False, body="notes", draft=True,
                      assets=[dict(name=n, state="uploaded", digest="sha256:" + h) for n, h in expected.items()])
        self.assertEqual(publisher.validate_remote(remote, VERSION, "notes", expected), [])
        asset = remote["assets"].pop()
        self.assertEqual(publisher.validate_remote(remote, VERSION, "notes", expected, True), [asset["name"]])
        for draft, allow in ((False, True), (True, False)):
            with self.assertRaises(ValueError):
                publisher.validate_remote(dict(remote, draft=draft), VERSION, "notes", expected, allow)
        remote["assets"][0]["digest"] = "sha256:" + "0"*64
        with self.assertRaises(ValueError):
            publisher.validate_remote(remote, VERSION, "notes", expected, True)

    def exercise_publisher(self, route, lost_response=False):
        record = self.pack()
        records = self.root / "records"
        records.mkdir()
        if route == "prebuilt":
            (records / (VERSION + ".json")).write_text(json.dumps(record))
        notes_path = self.root / "docs/releases" / (VERSION + ".md")
        notes_path.parent.mkdir(parents=True)
        notes_path.write_text("Reviewed notes")
        remote = dict(id=3, draft=True, name=VERSION, tag_name=VERSION, prerelease=False,
                      body=notes_path.read_text(), assets=[])
        created = route == "prebuilt"
        writes = []

        def remote_asset(name, checksum):
            return dict(name=name, digest="sha256:" + checksum, state="uploaded")

        if created:
            remote["assets"] = [remote_asset(name, checksum) for name, checksum in record["assets"].items()]

        def fake_gh(*args):
            nonlocal created
            if args[:2] == ("api", "--paginate"):
                return json.dumps([[remote] if created else []])
            if args[:2] == ("release", "create"):
                self.assertFalse(created)
                self.assertIn("--draft", args)
                self.assertIn("--verify-tag", args)
                created = True
                writes.append("draft")
                if lost_response:
                    raise subprocess.CalledProcessError(1, "gh", stderr="HTTP 500")
            elif args[:2] == ("release", "upload"):
                for name in map(Path, args[3:]):
                    remote["assets"].append(remote_asset(name.name, release.digest(name)))
                writes.append("upload")
            elif args[:2] == ("release", "download"):
                shutil.copytree(self.assets, args[-1])
            elif args[:3] == ("api", "--method", "PATCH"):
                self.assertEqual(args[-1], "draft=false")
                remote["draft"] = False
                writes.append("publish")
            else:
                self.assertEqual(args, ("api", "repos/{owner}/{repo}/releases/3"))
                return json.dumps(remote)
            return ""

        with contextlib.chdir(self.root), patch.object(release, "RECORDS", records), \
                patch.object(publisher, "RECORDS", records), patch.object(publisher, "ROOT", self.root), \
                patch.object(publisher, "publication_gate", return_value=REV), \
                patch.object(publisher, "gh", side_effect=fake_gh):
            for attempt in ("first", "retry"):
                scratch = self.root / attempt
                scratch.mkdir()
                publisher.publish(VERSION, route, scratch)
            self.assertEqual(writes, ["publish"] if route == "prebuilt" else ["draft", "upload", "publish"])
            remote["assets"][0]["digest"] = "sha256:" + "0"*64
            scratch = self.root / "conflict"
            scratch.mkdir()
            with self.assertRaisesRegex(ValueError, "digest"):
                publisher.publish(VERSION, route, scratch)
            self.assertEqual(writes.count("publish"), 1)

    def test_tag_build_publishes_once_and_retries_safely(self):
        self.exercise_publisher("build")

    def test_draft_committed_before_http_500_is_published_once(self):
        self.exercise_publisher("build", lost_response=True)

    def test_prebuilt_promotes_only_existing_matching_assets(self):
        self.exercise_publisher("prebuilt")


class ControlsTest(unittest.TestCase):
    def test_distribution_inputs_each_required(self):
        env = dict(MG24_REDISTRIBUTION_APPROVED="true", MG24_FIRMWARE_VERSION="2.4.4",
                   MG24_FIRMWARE_SHA256=release.GBL_HASH, MG24_SOURCE_REFERENCE=release.SOURCE_REFERENCE,
                   MG24_ATTRIBUTION=(release.CI_DOCS / release.NOTICE).read_text().strip())
        release.distribution_gate(env)
        for key in env:
            with self.subTest(key=key), self.assertRaises(ValueError):
                release.distribution_gate(dict(env, **{key: ""}))

    def test_separate_routes_and_no_fallback_for_rc1(self):
        self.assertEqual(release.tag_route("v3.0.0"), "prebuilt")
        with tempfile.TemporaryDirectory() as directory, patch.object(release, "RECORDS", Path(directory)):
            self.assertEqual(release.tag_route("v9.0.0"), "build")
            with self.assertRaises(ValueError):
                release.tag_route("v3.0.0")
        with self.assertRaises(ValueError):
            publisher.publish("v3.0.0", "build", None)

    def test_recovery_release_uses_new_version_for_build_and_downloads(self):
        version = "v3.1.1"
        self.assertEqual(release.tag_route(version), "build")
        notes = (release.ROOT / "docs/releases" / f"{version}.md").read_text()
        self.assertTrue(notes.startswith(f"# {version} "))
        self.assertIn(f"/blob/{version}/README.md", notes)
        for name in (*release.release_names(version)[:2], release.archive_name(version)):
            self.assertIn(f"`{name}`", notes)
        self.assertNotIn("-v3.1.0.", notes)
        self.assertIn("`candidate.json`", notes)

    def test_qualified_publication_requires_approval_for_exact_record(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            notes = root / "docs/releases/v3.0.0.md"
            notes.parent.mkdir(parents=True)
            notes.write_text("reviewed")
            record = release.RECORDS / "v3.0.0.json"
            approval = "v3.0.0@" + release.digest(record)
            with patch.object(release, "ROOT", root), patch.object(release, "distribution_gate"), \
                    patch.object(release, "tagged_source", return_value=REV), patch.object(release, "check_source"):
                for wrong in ("", "true", "v3.0.0@wrong"):
                    with self.assertRaisesRegex(ValueError, "owner approval"):
                        release.publication_gate("v3.0.0", {"QUALIFIED_PUBLICATION_APPROVAL": wrong})
                self.assertEqual(release.publication_gate("v3.0.0", {"QUALIFIED_PUBLICATION_APPROVAL": approval}), REV)

    def test_source_guard_rejects_firmware_and_browser_changes(self):
        record = dict(firmware_source=REV, candidate_source=REV)
        for name in ("components/unreviewed.c", "components/esp_br_settings/src/esp_br_settings.c",
                     "site/flasher/flasher.js", "examples/basic_thread_border_router/sdkconfig.defaults",
                     "examples/basic_thread_border_router/partitions.csv"):
            with self.subTest(path=name), patch.object(release, "git", side_effect=["", "", name]), \
                    self.assertRaises(ValueError):
                release.check_source(record, REV)

    def test_source_guard_accepts_documentation_ci_and_test_infrastructure(self):
        record = dict(firmware_source=REV, candidate_source=REV)
        paths = (
            "README.md", "docs/releases/v3.0.0.md", ".github/workflows/build_dongle_m.yml",
            "tools/release/restore_annotated_tag.py",
            "pytest.ini", *sorted(release.RELEASE_PREPARATION_FILES),
        )
        for name in paths:
            with self.subTest(path=name), patch.object(release, "git", side_effect=["", "", name]):
                release.check_source(record, REV)

    def test_source_guard_allows_multiple_and_deletion_diffs_without_widening(self):
        record = dict(firmware_source=REV, candidate_source=REV)
        names = "\n".join(("docs/ci/dongle-m-releases.md", "components/esp_ot_br_server/tests/run_host_tests.py"))
        with patch.object(release, "git", side_effect=["", "", names]):
            release.check_source(record, REV)
        with patch.object(release, "git", side_effect=["", "", "components/esp_ot_br_server/src/esp_br_web.c"]), \
                self.assertRaises(ValueError):
            release.check_source(record, REV)

    def test_restore_checkout_induced_lightweight_tag_from_remote_annotation(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            remote = root / "origin.git"
            source = root / "source"
            runner = root / "runner"

            def git(cwd, *args):
                return subprocess.check_output(["git", *args], cwd=cwd, text=True).strip()

            subprocess.run(["git", "init", "--bare", str(remote)], check=True, capture_output=True)
            subprocess.run(["git", "init", str(source)], check=True, capture_output=True)
            git(source, "config", "user.name", "Release Test")
            git(source, "config", "user.email", "release-test@example.invalid")
            (source / "source.txt").write_text("qualified source\n")
            git(source, "add", "source.txt")
            git(source, "commit", "-m", "fixture")
            commit = git(source, "rev-parse", "HEAD")
            git(source, "tag", "-a", "v9.1.0", "-m", "fixture release")
            tag_object = git(source, "rev-parse", "refs/tags/v9.1.0")
            git(source, "remote", "add", "origin", str(remote))
            git(source, "push", "origin", "HEAD:refs/heads/main", "refs/tags/v9.1.0")
            subprocess.run(["git", "clone", "--branch", "main", str(remote), str(runner)],
                           check=True, capture_output=True)

            # Reproduce checkout@v5's commit-to-refs/tags update.
            git(runner, "update-ref", "refs/tags/v9.1.0", commit)
            self.assertEqual(git(runner, "cat-file", "-t", "refs/tags/v9.1.0"), "commit")
            restored_object, restored_commit = restore_tag.restore(
                "v9.1.0", "refs/tags/v9.1.0", commit, runner)
            self.assertEqual(restored_object, tag_object)
            self.assertEqual(restored_commit, commit)
            self.assertEqual(git(runner, "cat-file", "-t", "refs/tags/v9.1.0"), "tag")
            with self.assertRaisesRegex(ValueError, "event ref"):
                restore_tag.restore("v9.1.0", "refs/heads/main", commit, runner)
            with self.assertRaisesRegex(ValueError, "event SHA"):
                restore_tag.restore("v9.1.0", "refs/tags/v9.1.0", "0" * 40, runner)
            subprocess.run(["git", "--git-dir", str(remote), "update-ref",
                            "refs/tags/v9.1.0", commit], check=True)
            with self.assertRaisesRegex(ValueError, "not an annotated tag"):
                restore_tag.restore("v9.1.0", "refs/tags/v9.1.0", commit, runner)

    def test_container_trusts_only_workspace_immediately_after_checkout(self):
        workflow = (release.ROOT / ".github/workflows/build_dongle_m.yml").read_text()
        build = workflow.split("\n  build:\n", 1)[1].split("\n  release:\n", 1)[0]
        steps = build.split("\n      - ")[1:]
        self.assertTrue(steps[0].startswith("uses: actions/checkout@"))
        # Checkout's temporary HOME is gone before the first container Git call.
        command = 'git config --global --add safe.directory "$GITHUB_WORKSPACE"'
        self.assertEqual(build.count("safe.directory"), 1)
        self.assertTrue(steps[1].startswith("name: "))
        self.assertEqual(steps[1].splitlines()[1:], [f"        run: {command}"])
        self.assertIn("tools/release/restore_annotated_tag.py", steps[2])

    def test_checkout_home_does_not_grant_trust_to_container_steps(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            workspace, other = root / "runner workspace", root / "unrelated"
            checkout, job = root / "checkout", root / "job"
            checkout.mkdir()
            job.mkdir()

            def git(home, *args, check=True):
                env = dict(PATH=os.environ["PATH"], HOME=str(home), LC_ALL="C",
                           GIT_CONFIG_NOSYSTEM="1", GIT_TEST_ASSUME_DIFFERENT_OWNER="1")
                return subprocess.run(["git", *args], env=env, text=True,
                                      capture_output=True, check=check)

            for repo in (workspace, other):
                git(checkout, "init", "-q", str(repo))
            trust = ("config", "--global", "--add", "safe.directory", str(workspace))
            git(checkout, *trust)
            probe = ("rev-parse", "--show-toplevel")
            git(checkout, "-C", str(workspace), *probe)
            rejected = git(job, "-C", str(workspace), *probe, check=False)
            self.assertIn("dubious ownership", rejected.stderr)
            git(job, *trust)
            git(job, "-C", str(workspace), *probe)
            rejected = git(job, "-C", str(other), *probe, check=False)
            self.assertIn("dubious ownership", rejected.stderr)

    def test_build_and_publication_route_guards(self):
        workflow = (release.ROOT / ".github/workflows/build_dongle_m.yml").read_text()
        build, rest = workflow.split("\n  build:\n", 1)[1].split("\n  release:\n", 1)
        publish = rest.split("\n  pages_prepare:\n", 1)[0]
        # Both candidate and tagged builds must gate private input before use.
        ordered = ["restore_annotated_tag.py", "distribution-gate", "provision_mg24.py restore",
                   "build_dongle_m.py", "validate_no_fault_injection.py", "actions/upload-artifact@"]
        positions = [build.index(marker) for marker in ordered]
        self.assertEqual(positions, sorted(positions))
        self.assertIn("github.event_name == 'workflow_dispatch' && inputs.operation == 'candidate'", build)
        self.assertIn("inputs.pages_release_tag == ''", build)
        self.assertIn("github.event_name == 'push' && github.ref_type == 'tag'", publish)
        self.assertIn("needs.web_syntax.result == 'success'", publish)
        for route, result in (("build", "success"), ("prebuilt", "skipped")):
            with self.subTest(route=route):
                self.assertIn(f"needs.web_syntax.outputs.route == '{route}' && "
                              f"needs.build.result == '{result}'", publish)
        self.assertLess(publish.index("restore_annotated_tag.py"), publish.index("publish_tag.py"))

    def test_workflow_restores_tag_in_each_tag_job_and_keeps_manual_pages_route(self):
        workflow = (release.ROOT / ".github/workflows/build_dongle_m.yml").read_text()
        self.assertEqual(workflow.count("restore_annotated_tag.py"), 4)
        self.assertEqual(workflow.count("if: github.event_name == 'push' && github.ref_type == 'tag'"), 4)
        self.assertIn("needs.web_syntax.outputs.route == 'build'", workflow)
        self.assertIn("needs.web_syntax.outputs.route == 'prebuilt'", workflow)
        self.assertIn("inputs.operation == 'validate' && inputs.pages_release_tag != ''", workflow)
        self.assertIn("VERSION: ${{ inputs.pages_release_tag || github.ref_name }}", workflow)

    def test_environment_secret_round_trip_and_corruption(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "input.gbl"
            parts = {key: base64.b64encode(GBL[i*provision.CHUNK:(i+1)*provision.CHUNK]).decode()
                     for i, key in enumerate(provision.KEYS)}
            self.assertTrue(all(len(part) < 48 * 1024 for part in parts.values()))
            with patch.object(provision, "GBL_HASH", hashlib.sha256(GBL).hexdigest()), patch.dict(os.environ, parts):
                provision.restore(path)
                self.assertEqual(path.read_bytes(), GBL)
                with self.assertRaises(FileExistsError):
                    provision.restore(path)
                os.environ[provision.KEYS[-1]] = ""
                with self.assertRaises(ValueError):
                    provision.restore(path.parent / "wrong.gbl")


@patch.object(publisher.time, "sleep")
class DraftReconciliationTest(unittest.TestCase):
    empty = "[[]]"
    visible = json.dumps([[], [{"tag_name": VERSION, "id": 7}]])
    failure = subprocess.CalledProcessError(1, "gh", stderr="HTTP 500 (https://api.github.com)")

    def test_slow_discovery_after_success_or_lost_response(self, sleep):
        for result in ("", self.failure, subprocess.TimeoutExpired("gh", 180)):
            sleep.reset_mock()
            with patch.object(publisher, "gh", side_effect=[
                    result, self.empty, self.empty, self.visible]) as gh:
                self.assertEqual(publisher.create_draft(VERSION, "notes"), 7)
                self.assertEqual([call.args for call in sleep.call_args_list], [(1,), (2,)])
                self.assertEqual(sum(c.args[:2] == ("release", "create") for c in gh.call_args_list), 1)

    def test_retry_only_after_confirmed_absence(self, sleep):
        with patch.object(publisher, "gh", side_effect=[
                self.failure, *([self.empty] * 5), "", self.visible]) as gh:
            self.assertEqual(publisher.create_draft(VERSION, "notes"), 7)
            self.assertEqual(gh.call_args_list[0], gh.call_args_list[6])
            self.assertEqual([c.args[0] for c in sleep.call_args_list], [1, 2, 4, 8])

    def test_bounded_exhaustion(self, sleep):
        for result, attempts in (("", 1), (self.failure, 3)):
            with patch.object(publisher, "gh", side_effect=([result] + [self.empty]*5)*attempts) as gh:
                with self.assertRaisesRegex(ValueError, "missing"):
                    publisher.create_draft(VERSION, "notes")
                self.assertEqual(gh.call_count, attempts * 6)

    def test_failed_listing_never_authorizes_creation(self, sleep):
        with patch.object(publisher, "gh", side_effect=self.failure) as gh:
            with self.assertRaises(subprocess.CalledProcessError):
                publisher.create_draft(VERSION, "notes")
            self.assertEqual(gh.call_count, 6)
            self.assertTrue(all(c.args[:2] == ("api", "--paginate") for c in gh.call_args_list[1:]))
        with patch.object(publisher, "gh", side_effect=[self.failure, self.visible]):
            self.assertEqual(publisher.release_id(VERSION), 7)

    def test_conflicts_and_permanent_errors_stop(self, sleep):
        duplicate = json.dumps(json.loads(self.visible)*2)
        for listing in (duplicate, "[]", "malformed"):
            with patch.object(publisher, "gh", side_effect=[self.failure, listing]):
                with self.assertRaises(ValueError):
                    publisher.create_draft(VERSION, "notes")
        for code in (403, 422):
            with patch.object(publisher, "gh", side_effect=subprocess.CalledProcessError(
                    1, "gh", stderr=f"HTTP {code}")) as gh:
                with self.assertRaises(subprocess.CalledProcessError):
                    publisher.create_draft(VERSION, "notes")
                gh.assert_called_once()
        sleep.assert_not_called()
