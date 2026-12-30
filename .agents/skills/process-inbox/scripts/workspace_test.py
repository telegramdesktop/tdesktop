#!/usr/bin/env python3

import base64
import contextlib
import ctypes
import datetime
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import plistlib
import re
import shlex
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest import mock

import workspace


TASK_ID = "2026/07/19/correct-recent-search-peer-actions"
ISOLATED_AI_MAIN = None


def setUpModule():
	global ISOLATED_AI_MAIN
	previous = {
		key: os.environ.get(key)
		for key in (
			"AI_TDESKTOP_ROOT", "TDESKTOP_TEST_WINDOW", "TDESKTOP_WINDOWS_BUILD_WAIT",
		)
	}
	root = Path(tempfile.mkdtemp(prefix="workspace-test-")).resolve()

	def restore():
		global ISOLATED_AI_MAIN
		ISOLATED_AI_MAIN = None
		for key, value in previous.items():
			if value is None:
				os.environ.pop(key, None)
			else:
				os.environ[key] = value
		shutil.rmtree(root, ignore_errors=True)

	unittest.addModuleCleanup(restore)
	os.environ["AI_TDESKTOP_ROOT"] = str(root)
	os.environ.pop("TDESKTOP_TEST_WINDOW", None)
	os.environ.pop("TDESKTOP_WINDOWS_BUILD_WAIT", None)
	state = workspace.build_reservation_path()
	if root not in state.parents:
		raise RuntimeError(f"Build reservation {state} is outside {root}")
	ISOLATED_AI_MAIN = root


def tearDownModule():
	# Python 3.9 runs module cleanups only for a module with tearDownModule
	unittest.case.doModuleCleanups()


class CommitHashArtifactTests(unittest.TestCase):
	def test_rejects_explicit_commit_references(self):
		values = (
			"Commit: abcdef1",
			"commit hash = `abcdef1234567890abcdef1234567890abcdef1234`",
			"commit id: 1234567",
			"Commit SHA-1: abcdef1",
			"**Revision:** `abcdef1`",
			'{"revision": "abcdef1"}',
			json.dumps({"log": '{"revision": "abcdef1"}'}),
			"SHA-1: abcdef1",
			"sha: " + "a" * 64,
			"Task-Base-SHA: none",
			"Implementation-SHA: none",
		)
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			path = root / "result.md"
			for value in values:
				with self.subTest(value=value):
					path.write_text(value, encoding="utf-8")
					with self.assertRaises(workspace.WorkspaceError):
						workspace.ensure_no_persisted_commit_hashes(root)

	def test_preserves_runtime_values_and_content_digests(self):
		values = (
			'{"revision":3,"amount":1430000000}',
			json.dumps({"log": '{"revision":3,"amount":1430000000}'}),
			json.dumps({"log": '{"revision":3},{"amount":1430000000}'}),
			'revision and box generation - {"amount":2460000000',
			"revision-and-box-generation amount2460000000",
			"SHA-256 (not a commit reference): " + "a" * 64,
			"source-content SHA-256: " + "b" * 64,
			"commit #1234567",
			"revision3 amount1430000000",
		)
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			path = root / "raw.log"
			for value in values:
				with self.subTest(value=value):
					path.write_text(value, encoding="utf-8")
					workspace.ensure_no_persisted_commit_hashes(root)

	def test_exempts_supplied_inputs_only(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			report = root / "input" / "ANT-2026-TEST" / "REPORT.md"
			report.parent.mkdir(parents=True)
			report.write_text("Commit:   abcdef1234567", encoding="utf-8")
			workspace.ensure_no_persisted_commit_hashes(root, exempt=("input",))
			with self.assertRaises(workspace.WorkspaceError):
				workspace.ensure_no_persisted_commit_hashes(root)
			result = root / "work" / "input" / "result.md"
			result.parent.mkdir(parents=True)
			result.write_text("Commit: abcdef1", encoding="utf-8")
			with self.assertRaises(workspace.WorkspaceError):
				workspace.ensure_no_persisted_commit_hashes(
					root,
					exempt=("input",),
				)

	def test_finish_scan_skips_ignored_local_storage(self):
		line = "commit: abcdef1234567\n"
		for tracked in (None, "work/logs/run.log", "evidence/scan.json", "task.md"):
			with (
				self.subTest(tracked=tracked),
				tempfile.TemporaryDirectory() as temporary,
			):
				root = Path(temporary)
				slot = root / "slot"
				directory = write_task(slot, status="in-progress")
				(directory / "work" / "result.md").write_text(
					f"""# Task result: {TASK_ID}
STATUS: DONE
Outcome: changed
Touched: tracked.txt
Verdict: APPROVED
Test-Report: work/test.md
Checkout: clean-buildable
""",
					encoding="utf-8",
				)
				(directory / "work" / "test.md").write_text(
					"# Adaptive evidence\n",
					encoding="utf-8",
				)
				for exempt in (
					directory / ".local" / "runs" / "run-1" / "scan.json",
					directory / "input" / "REPORT.md",
				):
					exempt.parent.mkdir(parents=True)
					exempt.write_text(line, encoding="utf-8")
				if tracked is not None:
					path = directory / tracked
					path.parent.mkdir(parents=True, exist_ok=True)
					with path.open("a", encoding="utf-8") as file:
						file.write(line)
				config = {
					"ai_main": str(root / "main"),
					"checkout_tag": "macbook-twork",
					"slot_worktree": str(slot),
					"source_root": str(root / "source"),
				}
				arguments = SimpleNamespace(
					task=TASK_ID,
					status="approved",
					model="claude-opus-5",
				)
				with (
					mock.patch.object(
						workspace,
						"task_action_config",
						return_value=(config, slot),
					),
					mock.patch.object(workspace, "ensure_source_clean"),
					mock.patch.object(workspace, "validate_source_state"),
					mock.patch.object(workspace, "delete_source_refs"),
					mock.patch.object(workspace, "commit_paths") as commit,
					contextlib.redirect_stdout(io.StringIO()),
				):
					if tracked is None:
						workspace.command_finish(arguments)
					else:
						with self.assertRaises(workspace.WorkspaceError) as caught:
							workspace.command_finish(arguments)
				if tracked is None:
					commit.assert_called_once()
					state = workspace.load_state(slot, directory / "state.yaml")
					self.assertEqual(state["status"], "approved")
				else:
					self.assertEqual(
						str(caught.exception),
						f"Persisted commit hash found in {directory / tracked}",
					)


class FrozenDate(datetime.date):
	@classmethod
	def today(cls):
		return cls(2026, 7, 20)


def task_state(status, claimed_by="macbook-twork"):
	return {
		"id": TASK_ID,
		"title": "Correct recent-search peer actions",
		"status": status,
		"created": "2026-07-19",
		"project": None,
		"depends_on": [],
		"claimed_by": claimed_by,
		"claimed_at": "2026-07-19T14:28:01+04:00",
		"claim_order": 1,
		"lease_until": None,
		"phase": "blocked" if status == "blocked" else None,
	}


def write_task(slot, status="blocked", claimed_by="macbook-twork", project=None):
	directory = slot / "tasks" / TASK_ID
	(directory / "work").mkdir(parents=True)
	(directory / "task.md").write_text(
		"# Correct recent-search peer actions\n",
		encoding="utf-8",
	)
	owner = claimed_by or "null"
	claimed_at = "2026-07-19T14:28:01+04:00" if claimed_by else "null"
	claim_order = "1" if claimed_by else "null"
	phase = "blocked" if status == "blocked" else (
		"setup" if status == "in-progress" else "null"
	)
	(directory / "state.yaml").write_text(
		f"""status: {status}
created: 2026-07-19
project: {project or "null"}
depends_on: []
claimed_by: {owner}
claimed_at: {claimed_at}
claim_order: {claim_order}
lease_until: null
phase: {phase}
inbox_receipt: receipts/2026/07/19/test.md
""",
		encoding="utf-8",
	)
	return directory


def write_project(slot, slug):
	directory = slot / "projects" / slug
	directory.mkdir(parents=True)
	(directory / "project.md").write_text(f"# {slug}\n", encoding="utf-8")
	(directory / "tasks.md").write_text(
		"# Tasks\n\n- [Task](../../tasks/2026/01/10/some-task/task.md)\n",
		encoding="utf-8",
	)
	return directory


def write_project_task(slot, task_id, project, status, created):
	directory = slot / "tasks" / task_id
	directory.mkdir(parents=True)
	(directory / "task.md").write_text(
		f"# {task_id.rsplit('/', 1)[-1]}\n",
		encoding="utf-8",
	)
	claimed = status != "todo"
	(directory / "state.yaml").write_text(
		f"""status: {status}
created: {created}
project: {project}
depends_on: []
claimed_by: {"macbook-twork" if claimed else "null"}
claimed_at: {f"{created}T10:00:00+04:00" if claimed else "null"}
claim_order: {"1" if claimed else "null"}
lease_until: null
phase: {"complete" if status == "approved" else "null"}
inbox_receipt: receipts/2026/01/10/test.md
""",
		encoding="utf-8",
	)
	return directory


def write_retired_task(root, task_id):
	directory = root / "tasks" / task_id
	directory.mkdir(parents=True)
	(directory / "task.md").write_text(
		"# Retired task\n\n## Retired\n\nThe owner dropped it.\n",
		encoding="utf-8",
	)
	return directory


def write_split_source(root, task_id, targets):
	directory = root / "tasks" / task_id
	directory.mkdir(parents=True)
	(directory / "task.md").write_text("# Split source\n", encoding="utf-8")
	receipt = "receipts/2026/07/20/split.md"
	(root / receipt).parent.mkdir(parents=True, exist_ok=True)
	(root / receipt).write_text("# Split\n", encoding="utf-8")
	git(root, "add", "-A")
	git(root, "commit", "-q", "-m", "Retain the split source")
	(directory / "split.yaml").write_text(
		f"""split_into: [{", ".join(targets)}]
implementation_carrier: null
receipt: {receipt}
type: implement
created: 2026-07-18
project: null
depends_on: []
model: claude-opus-5
content_sha256: {workspace.retained_task_digest(directory)}
""",
		encoding="utf-8",
	)
	git(root, "add", "-A")
	git(root, "commit", "-q", "-m", "Split the source")
	return directory


def git(repo, *args):
	return subprocess.run(
		["git", "-C", str(repo), *args],
		check=True,
		stdout=subprocess.PIPE,
		stderr=subprocess.PIPE,
		text=True,
	).stdout.strip()


def git_bytes(repo, *args):
	return subprocess.run(
		["git", "-C", str(repo), *args],
		check=True,
		stdout=subprocess.PIPE,
		stderr=subprocess.PIPE,
	).stdout


def git_repo(path):
	path.mkdir(parents=True, exist_ok=True)
	git(path, "init")
	git(path, "config", "user.name", "Workflow Test")
	git(path, "config", "user.email", "workflow@example.invalid")


def inbox_worktrees(root):
	main = root / "ai-main"
	main.mkdir()
	git(main, "init", "--initial-branch=master")
	git(main, "config", "user.name", "Workflow Test")
	git(main, "config", "user.email", "workflow@example.invalid")
	(main / ".gitignore").write_text("inbox/\n", encoding="utf-8")
	(main / "AGENTS.md").write_text("# AI tasks\n", encoding="utf-8")
	active = main / "tasks" / "2026/07/18/active-task"
	active.mkdir(parents=True)
	(active / "task.md").write_text("# Active task\n", encoding="utf-8")
	(active / "state.yaml").write_text(
		"""status: todo
created: 2026-07-18
project: null
depends_on: []
claimed_by: null
claimed_at: null
claim_order: null
lease_until: null
phase: null
inbox_receipt: receipts/2026/07/18/seed.md
""",
		encoding="utf-8",
	)
	git(main, "add", ".gitignore", "AGENTS.md", "tasks")
	git(main, "commit", "-m", "Create AI workspace")
	worktrees = root / "worktrees"
	worktrees.mkdir()
	slot = worktrees / "macbook-twork"
	inbox_worktree = worktrees / "macbook-twork-inbox"
	git(
		main,
		"worktree",
		"add",
		"-b",
		"slot/macbook-twork",
		str(slot),
		"master",
	)
	git(
		main,
		"worktree",
		"add",
		"-b",
		"inbox/macbook-twork",
		str(inbox_worktree),
		"master",
	)
	inbox = main / "inbox"
	(inbox / "backup").mkdir(parents=True)
	(inbox / "inbox.md").write_text("Plan a parallel-safe task.\n", encoding="utf-8")
	return {
		"source_root": str(root / "tdesktop"),
		"machine_tag": "macbook",
		"checkout_folder": "twork",
		"checkout_tag": "macbook-twork",
		"ai_main": str(main),
		"worktrees_root": str(worktrees),
		"slot_worktree": str(slot),
		"slot_branch": "slot/macbook-twork",
		"inbox_worktree": str(inbox_worktree),
		"inbox_branch": "inbox/macbook-twork",
		"inbox": str(inbox),
	}


APPROVAL_TASK = "2026/07/18/active-task"
OTHER_APPROVAL_TASK = "2026/07/20/other-task"


def set_origin_url(main, url):
	git(main, "remote", "set-url", "origin", str(url))


def task_refs(source, task_id):
	return {
		name: workspace.resolved_ref(
			source, workspace.source_task_ref(task_id, name),
		)
		for name in ("base", "green", "run")
	}


def approval_recovery_fixture(root, outcome="changed"):
	config = inbox_worktrees(root)
	main = Path(config["ai_main"])
	slot = Path(config["slot_worktree"])
	origin = root / "origin.git"
	git(root, "init", "--bare", "--initial-branch=master", str(origin))
	git(main, "remote", "add", "origin", str(origin))
	git(main, "push", "origin", "master")
	git(main, "fetch", "origin")
	state = main / "tasks" / APPROVAL_TASK / "state.yaml"
	state.write_text(
		state.read_text(encoding="utf-8")
		.replace("status: todo", "status: in-progress")
		.replace("claimed_by: null", "claimed_by: macbook-twork")
		.replace("claimed_at: null", "claimed_at: 2026-07-18T10:00:00+04:00")
		.replace("claim_order: null", "claim_order: 1")
		.replace("phase: null", "phase: setup"),
		encoding="utf-8",
	)
	git(main, "add", "tasks")
	git(main, "commit", "-m", f"Start {APPROVAL_TASK}")
	git(main, "push", "origin", "master")
	git(main, "fetch", "origin")
	git(slot, "merge", "--ff-only", "master")

	source = root / "source"
	git_repo(source)
	(source / "Telegram" / "build").mkdir(parents=True)
	(source / "tracked.txt").write_text("base\n", encoding="utf-8")
	git(source, "add", "tracked.txt")
	git(source, "commit", "-m", "Create baseline")
	baseline = git(source, "rev-parse", "HEAD")
	git(source, "update-ref", workspace.source_task_ref(APPROVAL_TASK, "base"), "HEAD")
	if outcome == "changed":
		(source / "tracked.txt").write_text("changed\n", encoding="utf-8")
		git(
			source, "commit", "-am",
			f"Change tracked file\n\nTask: {APPROVAL_TASK}",
		)
		git(source, "update-ref", workspace.source_task_ref(APPROVAL_TASK, "green"), "HEAD")
	git(source, "update-ref", workspace.source_task_ref(APPROVAL_TASK, "run"), "HEAD")
	for name in ("base", "green", "run"):
		git(
			source, "update-ref",
			workspace.source_task_ref(OTHER_APPROVAL_TASK, name), baseline,
		)
	config["source_root"] = str(source)

	work = slot / "tasks" / APPROVAL_TASK / "work"
	work.mkdir(parents=True)
	(work / "result.md").write_text(
		f"""STATUS: DONE
Outcome: {outcome}
Touched: {"tracked.txt" if outcome == "changed" else "none"}
Verdict: APPROVED
Test-Report: work/test.md
Checkout: clean-buildable
""",
		encoding="utf-8",
	)
	(work / "test.md").write_text("# Test report\n\nPassed.\n", encoding="utf-8")
	return {
		"config": config,
		"main": main,
		"slot": slot,
		"origin": origin,
		"source": source,
		"head": git(source, "rev-parse", "HEAD"),
		"refs": task_refs(source, APPROVAL_TASK),
		"other_refs": task_refs(source, OTHER_APPROVAL_TASK),
	}


def finish_approval(fixture):
	with mock.patch.object(
		workspace, "worktree_config", return_value=fixture["config"],
	):
		return run_command(
			workspace.command_finish,
			task=APPROVAL_TASK,
			status="approved",
			model="claude-opus-5",
		)


def publish_approval(fixture, stderr=None):
	with (
		mock.patch.object(
			workspace, "worktree_config", return_value=fixture["config"],
		),
		contextlib.redirect_stderr(stderr or io.StringIO()),
	):
		return run_command(workspace.command_publish)


def head_subject(repo, revision="HEAD"):
	return git(repo, "show", "-s", "--format=%s", revision)


class WorkspaceTest(unittest.TestCase):
	def test_inbox_publication_paths_must_be_specific(self):
		for value in (
			"tasks",
			"projects",
			"projects/archive",
			"receipts/2026/07",
		):
			with self.subTest(value=value):
				with self.assertRaises(workspace.WorkspaceError):
					workspace.normalized_publish_path(value)
		self.assertEqual(
			workspace.normalized_publish_path(
				"tasks/2026/07/19/parallel-safe"
			),
			"tasks/2026/07/19/parallel-safe",
		)
		self.assertEqual(
			workspace.normalized_publish_path(
				"receipts/2026/07/19/parallel-safe.md"
			),
			"receipts/2026/07/19/parallel-safe.md",
		)

	def test_only_non_fast_forward_push_failures_are_retryable(self):
		self.assertTrue(workspace.retryable_push_failure(
			"! [rejected] HEAD -> master (fetch first)"
		))
		self.assertTrue(workspace.retryable_push_failure(
			"! [rejected] HEAD -> master (non-fast-forward)"
		))
		self.assertFalse(workspace.retryable_push_failure(
			"! [remote rejected] HEAD -> master (protected branch hook declined)"
		))

	def test_inbox_worktree_config_does_not_create_task_slot(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source = root / "twork"
			source.mkdir()
			git(source, "init", "--initial-branch=master")
			build = source / "Telegram" / "build"
			build.mkdir(parents=True)
			(build / "ai-machine-tag").write_text("macbook\n", encoding="utf-8")
			main = root / "ai-main"
			main.mkdir()
			git(main, "init", "--initial-branch=master")
			git(main, "config", "user.name", "Workflow Test")
			git(main, "config", "user.email", "workflow@example.invalid")
			(main / "AGENTS.md").write_text("# AI tasks\n", encoding="utf-8")
			git(main, "add", "AGENTS.md")
			git(main, "commit", "-m", "Create AI workspace")
			worktrees = root / "worktrees"
			args = SimpleNamespace(
				source_root=str(source),
				ai_main=str(main),
				worktrees_root=str(worktrees),
			)

			config = workspace.inbox_worktree_config(args, create=True)

			self.assertTrue(Path(config["inbox_worktree"]).is_dir())
			self.assertFalse((worktrees / "macbook-twork").exists())
			self.assertNotIn("slot_worktree", config)

	def test_inbox_lifecycle_ignores_dirty_task_slot(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			config = inbox_worktrees(root)
			slot = Path(config["slot_worktree"])
			inbox_worktree = Path(config["inbox_worktree"])
			active = slot / "tasks" / "2026/07/18/active-task"
			state = active / "state.yaml"
			state.write_text(
				state.read_text(encoding="utf-8").replace(
					"status: todo",
					"status: in-progress",
				),
				encoding="utf-8",
			)
			dirty = active / "work" / "live.txt"
			dirty.parent.mkdir()
			dirty.write_text("active implementation\n", encoding="utf-8")

			prepared = io.StringIO()
			with (
				mock.patch.object(
					workspace,
					"inbox_worktree_config",
					return_value=config,
				),
				contextlib.redirect_stdout(prepared),
			):
				workspace.command_prepare(SimpleNamespace())
			prepared_result = json.loads(prepared.getvalue())
			transaction = prepared_result["transaction"]

			write_task(inbox_worktree, status="todo", claimed_by=None, project="search")
			write_project(inbox_worktree, "search")
			receipt = "receipts/2026/07/19/parallel-safe.md"
			receipt_path = inbox_worktree / receipt
			receipt_path.parent.mkdir(parents=True)
			receipt_path.write_text(
				f"# Inbox receipt\n\nInbox digest: {prepared_result['digest']}\n",
				encoding="utf-8",
			)
			published = io.StringIO()
			with (
				mock.patch.object(
					workspace,
					"inbox_worktree_config",
					return_value=config,
				),
				contextlib.redirect_stdout(published),
			):
				workspace.command_inbox_publish(SimpleNamespace(
					transaction=transaction,
					receipt=receipt,
					paths=[
						f"tasks/{TASK_ID}",
						"projects/search",
						receipt,
					],
				))

			result = json.loads(published.getvalue())
			self.assertTrue(result["committed"])
			self.assertTrue(result["published"])
			self.assertTrue((Path(config["ai_main"]) / receipt).is_file())
			self.assertTrue(dirty.is_file())
			self.assertIn(
				state.relative_to(slot).as_posix(),
				workspace.changed_paths(slot),
			)
			self.assertIn(
				dirty.relative_to(slot).as_posix(),
				workspace.changed_paths(slot),
			)

			finalized = io.StringIO()
			with contextlib.redirect_stdout(finalized):
				workspace.command_finalize(SimpleNamespace(
					transaction=transaction,
					receipt=receipt,
				))
			final = json.loads(finalized.getvalue())
			self.assertTrue(final["cleared"])
			self.assertEqual(
				(Path(config["inbox"]) / "inbox.md").read_text(encoding="utf-8"),
				"",
			)
			self.assertTrue(Path(final["backup"]).is_dir())

	def test_inbox_publish_handles_restored_project_deletion(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			config = inbox_worktrees(root)
			main = Path(config["ai_main"])
			archived = main / "projects" / "archive" / "legacy"
			archived.mkdir(parents=True)
			(archived / "project.md").write_text(
				"# Legacy project\n",
				encoding="utf-8",
			)
			(archived / "tasks.md").write_text("# Tasks\n", encoding="utf-8")
			git(main, "add", "projects/archive/legacy")
			git(main, "commit", "-m", "Archive legacy project")

			prepared = io.StringIO()
			with (
				mock.patch.object(
					workspace,
					"inbox_worktree_config",
					return_value=config,
				),
				contextlib.redirect_stdout(prepared),
			):
				workspace.command_prepare(SimpleNamespace())
			result = json.loads(prepared.getvalue())
			with (
				mock.patch.object(
					workspace,
					"inbox_worktree_config",
					return_value=config,
				),
				contextlib.redirect_stdout(io.StringIO()),
			):
				workspace.command_inbox_unarchive(
					SimpleNamespace(project="legacy")
				)

			receipt = "receipts/2026/07/19/restored-project.md"
			receipt_path = Path(config["inbox_worktree"]) / receipt
			receipt_path.parent.mkdir(parents=True)
			receipt_path.write_text(
				f"# Inbox receipt\n\nInbox digest: {result['digest']}\n",
				encoding="utf-8",
			)
			with (
				mock.patch.object(
					workspace,
					"inbox_worktree_config",
					return_value=config,
				),
				contextlib.redirect_stdout(io.StringIO()),
			):
				workspace.command_inbox_publish(SimpleNamespace(
					transaction=result["transaction"],
					receipt=receipt,
					paths=[
						"projects/legacy",
						"projects/archive/legacy",
						receipt,
					],
				))

			self.assertTrue((main / "projects" / "legacy").is_dir())
			self.assertFalse((main / "projects" / "archive" / "legacy").exists())

	def test_inbox_publish_stages_a_removed_non_ascii_publication_path(self):
		name = "\u00e9\u6587.md"
		self.assertEqual(name.encode("utf-8"), b"\xc3\xa9\xe6\x96\x87.md")
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			config = inbox_worktrees(root)
			main = Path(config["ai_main"])
			project = main / "projects" / "sample"
			project.mkdir(parents=True)
			(project / name).write_text("# Sample note\n", encoding="utf-8")
			git(main, "add", "projects/sample")
			git(main, "commit", "-m", "Add sample project")

			prepared = io.StringIO()
			with (
				mock.patch.object(
					workspace,
					"inbox_worktree_config",
					return_value=config,
				),
				contextlib.redirect_stdout(prepared),
			):
				workspace.command_prepare(SimpleNamespace())
			result = json.loads(prepared.getvalue())

			worktree = Path(config["inbox_worktree"])
			(worktree / "projects" / "sample" / name).unlink()
			(worktree / "projects" / "sample").rmdir()
			receipt = "receipts/2026/07/19/removed-note.md"
			receipt_path = worktree / receipt
			receipt_path.parent.mkdir(parents=True)
			receipt_path.write_text(
				f"# Inbox receipt\n\nInbox digest: {result['digest']}\n",
				encoding="utf-8",
			)
			with (
				mock.patch.object(
					workspace,
					"inbox_worktree_config",
					return_value=config,
				),
				contextlib.redirect_stdout(io.StringIO()),
			):
				workspace.command_inbox_publish(SimpleNamespace(
					transaction=result["transaction"],
					receipt=receipt,
					paths=["projects/sample", receipt],
				))

			self.assertFalse((main / "projects" / "sample").exists())
			self.assertEqual(
				git_bytes(
					main,
					"-c", "core.quotePath=false",
					"show", "--name-status", "--format=", "HEAD",
				).decode("utf-8").strip().splitlines(),
				["D\tprojects/sample/" + name, "A\t" + receipt],
			)

	def test_finalize_rejects_receipt_outside_master(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			config = inbox_worktrees(root)
			prepared = io.StringIO()
			with (
				mock.patch.object(
					workspace,
					"inbox_worktree_config",
					return_value=config,
				),
				contextlib.redirect_stdout(prepared),
			):
				workspace.command_prepare(SimpleNamespace())
			result = json.loads(prepared.getvalue())
			(root / "outside.md").write_text(
				f"Inbox digest: {result['digest']}\n",
				encoding="utf-8",
			)

			with self.assertRaises(workspace.WorkspaceError):
				workspace.command_finalize(SimpleNamespace(
					transaction=result["transaction"],
					receipt="../outside.md",
				))

			self.assertTrue(Path(result["transaction"]).is_dir())
			self.assertTrue(
				(Path(config["inbox"]) / "inbox.md")
				.read_text(encoding="utf-8")
				.strip()
			)

	def test_finalize_requires_receipt_from_master_head(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			config = inbox_worktrees(root)
			prepared = io.StringIO()
			with (
				mock.patch.object(
					workspace,
					"inbox_worktree_config",
					return_value=config,
				),
				contextlib.redirect_stdout(prepared),
			):
				workspace.command_prepare(SimpleNamespace())
			result = json.loads(prepared.getvalue())
			receipt = "receipts/2026/07/19/untracked.md"
			receipt_path = Path(config["ai_main"]) / receipt
			receipt_path.parent.mkdir(parents=True)
			receipt_path.write_text(
				f"Inbox digest: {result['digest']}\n",
				encoding="utf-8",
			)

			with self.assertRaisesRegex(
				workspace.WorkspaceError,
				"master HEAD",
			):
				workspace.command_finalize(SimpleNamespace(
					transaction=result["transaction"],
					receipt=receipt,
				))

			self.assertTrue(Path(result["transaction"]).is_dir())
			self.assertTrue(
				(Path(config["inbox"]) / "inbox.md")
				.read_text(encoding="utf-8")
				.strip()
			)

	def test_prepare_rejects_another_checkouts_transaction(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			main = root / "ai-main"
			inbox = main / "inbox"
			transaction = inbox / "backup" / ".processing-existing"
			transaction.mkdir(parents=True)
			(inbox / "inbox.md").write_text("New note\n", encoding="utf-8")
			(transaction / "transaction.json").write_text(
				json.dumps({
					"checkout_tag": "other-checkout",
					"ai_main": str(main),
					"inbox": str(inbox),
					"digest": "digest",
				}),
				encoding="utf-8",
			)
			config = {
				"checkout_tag": "macbook-twork",
				"ai_main": str(main),
				"inbox": str(inbox),
			}

			with (
				mock.patch.object(
					workspace,
					"inbox_worktree_config",
					return_value=config,
				),
				self.assertRaisesRegex(
					workspace.WorkspaceError,
					"other-checkout",
				),
			):
				workspace.command_prepare(SimpleNamespace())

	def test_resolve_prefers_blocked_over_approved_history(self):
		blocked = task_state("blocked")
		approved = {
			**task_state("approved"),
			"id": "2026/07/18/correct-recent-search-peer-actions",
		}
		states = {task["id"]: task for task in (approved, blocked)}

		with tempfile.TemporaryDirectory() as temporary:
			resolved = workspace.resolve_task(
				Path(temporary),
				states,
				"correct-recent-search-peer-actions",
			)

		self.assertEqual(resolved["id"], TASK_ID)

	def test_resolve_follows_durable_superseded_task_alias(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			git_repo(root)
			write_task(root, status="todo", claimed_by=None)
			old_id = "2026/07/18/old-recent-search-task"
			old = root / "tasks" / old_id
			old.mkdir(parents=True)
			(old / "task.md").write_text("# Old task\n", encoding="utf-8")
			git(root, "add", "-A")
			git(root, "commit", "-m", "Retain the old task")
			content_digest = workspace.retained_task_digest(old)
			(old / "superseded.yaml").write_text(
				f"""superseded_by: {TASK_ID}
receipt: receipts/2026/07/20/consolidation.md
type: implement
project: null
content_sha256: {content_digest}
""",
				encoding="utf-8",
			)
			states = workspace.load_states(root)

			resolved = workspace.resolve_task(root, states, old_id)

			self.assertEqual(resolved["id"], TASK_ID)
			self.assertEqual(resolved["superseded_from"], old_id)

	def test_dependency_validation_rejects_missing_and_cyclic_edges(self):
		first = {**task_state("todo", None), "depends_on": ["missing"]}
		with self.assertRaisesRegex(workspace.WorkspaceError, "missing dependencies"):
			workspace.validate_dependency_graph({TASK_ID: first})

		other_id = "2026/07/20/other-task"
		first = {**task_state("todo", None), "depends_on": [other_id]}
		other = {
			**task_state("todo", None),
			"id": other_id,
			"depends_on": [TASK_ID],
		}
		with self.assertRaisesRegex(workspace.WorkspaceError, "dependency cycle"):
			workspace.validate_dependency_graph({TASK_ID: first, other_id: other})

	def test_a_retired_dependency_counts_as_met(self):
		retired_id = "2026/07/18/retired-task"
		task = {**task_state("todo", None), "depends_on": [retired_id]}
		states = {TASK_ID: task}

		self.assertFalse(workspace.task_ready(task, states))
		self.assertTrue(workspace.task_ready(task, states, {retired_id}))
		workspace.validate_dependency_graph(states, {retired_id})
		with self.assertRaisesRegex(workspace.WorkspaceError, "missing dependencies"):
			workspace.validate_dependency_graph(states)

	def test_a_split_may_name_a_retired_successor(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			git_repo(root)
			git(root, "symbolic-ref", "HEAD", "refs/heads/master")
			write_task(root, status="todo", claimed_by=None)
			retired_id = "2026/07/20/retired-successor"
			write_retired_task(root, retired_id)
			source_id = "2026/07/18/split-source"
			write_split_source(root, source_id, [TASK_ID, retired_id])
			states = workspace.load_states(root)
			superseded = workspace.load_superseded(root)
			splits = workspace.load_splits(root)

			self.assertEqual(
				workspace.load_retired(root),
				{retired_id},
			)
			self.assertEqual(
				workspace.resolve_split_targets(
					states,
					superseded,
					splits,
					source_id,
					retired={retired_id},
				),
				[TASK_ID],
			)
			workspace.validate_queue_graph(root)

	def test_a_graph_problem_on_master_blocks_only_its_own_records(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			git_repo(root)
			git(root, "symbolic-ref", "HEAD", "refs/heads/master")
			write_task(root, status="todo", claimed_by=None)
			broken_id = "2026/07/20/broken-dependency"
			broken = write_project_task(root, broken_id, "null", "todo", "2026-07-20")
			state = broken / "state.yaml"
			state.write_text(
				state.read_text(encoding="utf-8").replace(
					"depends_on: []", "depends_on: [2026/07/18/never-existed]",
				),
				encoding="utf-8",
			)
			git(root, "add", "-A")
			git(root, "commit", "-q", "-m", "Break a dependency on master")
			git(root, "checkout", "-q", "-b", "routing")
			task_file = root / "tasks" / TASK_ID / "task.md"
			task_file.write_text("# Revised unrelated task\n", encoding="utf-8")

			stderr = io.StringIO()
			with contextlib.redirect_stderr(stderr):
				workspace.validate_queue_graph(root)
			self.assertIn("already on master", stderr.getvalue())

			(broken / "task.md").write_text("# Revised broken task\n", encoding="utf-8")
			with self.assertRaisesRegex(workspace.WorkspaceError, "missing dependencies"):
				workspace.validate_queue_graph(root)

	def test_queue_inventory_finds_pending_consolidation_markers(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			directory = write_task(root, status="approved")
			marker = directory / workspace.CONSOLIDATION_PENDING
			marker.write_text("Created: one\n", encoding="utf-8")

			self.assertEqual(workspace.pending_consolidations(root), [{
				"source_task": TASK_ID,
				"marker": f"tasks/{TASK_ID}/{workspace.CONSOLIDATION_PENDING}",
			}])

	def test_generic_publish_recognizes_consolidation_validation(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			git_repo(root)
			directory = write_task(root, status="approved")
			pending = directory / workspace.CONSOLIDATION_PENDING
			pending.write_text("pending\n", encoding="utf-8")
			git(root, "add", ".")
			git(root, "commit", "-m", "Seed completed task")
			pending.unlink()
			complete = directory / workspace.CONSOLIDATION_COMPLETE
			complete.write_text(
				f"# Consolidation\n\nSource: {TASK_ID}\nSTATUS: NO_MERGE\n",
				encoding="utf-8",
			)
			git(root, "add", "-A")
			git(
				root,
				"commit",
				"-m",
				f"Consolidate pending tasks after {TASK_ID}",
			)

			validate = workspace.consolidation_validation_for_head(root)

			self.assertIsNotNone(validate)
			validate(root)

	def test_consolidation_validation_rejects_a_non_ascii_superseded_path(self):
		slug = "\u00e9\u6587"
		self.assertEqual(slug.encode("utf-8"), b"\xc3\xa9\xe6\x96\x87")
		planted = f"tasks/2026/07/19/{slug}/work/superseded.yaml"
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			git_repo(root)
			directory = write_task(root, status="approved")
			pending = directory / workspace.CONSOLIDATION_PENDING
			pending.write_text("pending\n", encoding="utf-8")
			git(root, "add", ".")
			git(root, "commit", "-m", "Seed completed task")
			pending.unlink()
			complete = directory / workspace.CONSOLIDATION_COMPLETE
			complete.write_text(
				f"# Consolidation\n\nSource: {TASK_ID}\nSTATUS: NO_MERGE\n",
				encoding="utf-8",
			)
			alias = root / planted
			alias.parent.mkdir(parents=True)
			alias.write_text(
				"superseded_by: 2026/07/20/successor-task\n"
				"receipt: receipts/2026/07/19/test.md\n"
				"type: implement\n"
				"project: null\n"
				"content_sha256: " + "0" * 64 + "\n",
				encoding="utf-8",
			)
			git(root, "add", "-A")
			git(
				root,
				"commit",
				"-m",
				f"Consolidate pending tasks after {TASK_ID}",
			)
			self.assertEqual(
				git_bytes(
					root,
					"-c", "core.quotePath=false",
					"diff-tree", "--no-commit-id", "--name-only", "-r",
					"HEAD^", "HEAD",
				).decode("utf-8").splitlines().count(planted),
				1,
			)
			self.assertEqual(workspace.superseded_paths(root), [])

			with self.assertRaises(workspace.WorkspaceError) as caught:
				workspace.consolidation_validation_for_head(root)

			self.assertEqual(
				str(caught.exception),
				"Invalid superseded path in consolidation commit: " + planted,
			)

	def test_no_merge_consolidation_publishes_durable_completion(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			config = inbox_worktrees(root)
			main = Path(config["ai_main"])
			slot = Path(config["slot_worktree"])
			source_task = "2026/07/18/active-task"
			directory = main / "tasks" / source_task
			state = directory / "state.yaml"
			state.write_text(
				state.read_text(encoding="utf-8")
				.replace("status: todo", "status: approved")
				.replace("phase: null", "phase: complete"),
				encoding="utf-8",
			)
			pending = directory / workspace.CONSOLIDATION_PENDING
			pending.parent.mkdir()
			pending.write_text("# Pending task consolidation\n", encoding="utf-8")
			git(main, "add", f"tasks/{source_task}")
			git(main, "commit", "-m", "Route follow-ups")
			git(slot, "merge", "--ff-only", "master")
			slot_directory = slot / "tasks" / source_task
			(slot_directory / workspace.CONSOLIDATION_PENDING).unlink()
			(slot_directory / workspace.CONSOLIDATION_COMPLETE).write_text(
				f"# Consolidation\n\nSource: {source_task}\nSTATUS: NO_MERGE\n",
				encoding="utf-8",
			)
			out = io.StringIO()
			with (
				mock.patch.object(workspace, "worktree_config", return_value=config),
				contextlib.redirect_stdout(out),
			):
				workspace.command_consolidate_publish(SimpleNamespace(
					source_task=source_task,
					mappings=[],
					receipt=None,
					paths=[f"tasks/{source_task}"],
				))

			result = json.loads(out.getvalue())
			self.assertTrue(result["committed"])
			self.assertTrue(result["published"])
			self.assertFalse(
				(main / "tasks" / source_task / workspace.CONSOLIDATION_PENDING).exists()
			)
			self.assertTrue(
				(main / "tasks" / source_task / workspace.CONSOLIDATION_COMPLETE).is_file()
			)

	def test_merged_consolidation_publishes_a_removed_directory(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			config = inbox_worktrees(root)
			main = Path(config["ai_main"])
			slot = Path(config["slot_worktree"])
			source_task = "2026/07/18/active-task"
			old_ids = ["2026/07/18/first-task", "2026/07/18/second-task"]
			new_id = "2026/07/20/combined-task"
			receipt = "receipts/2026/07/20/consolidation.md"
			directory = main / "tasks" / source_task
			state = directory / "state.yaml"
			state.write_text(
				state.read_text(encoding="utf-8")
				.replace("status: todo", "status: approved")
				.replace("phase: null", "phase: complete"),
				encoding="utf-8",
			)
			pending = directory / workspace.CONSOLIDATION_PENDING
			pending.parent.mkdir()
			pending.write_text("# Pending task consolidation\n", encoding="utf-8")
			for old_id in old_ids:
				old = main / "tasks" / old_id
				old.mkdir(parents=True)
				(old / "task.md").write_text(f"# {old_id}\n", encoding="utf-8")
				(old / "state.yaml").write_text(
					"""status: todo
type: implement
created: 2026-07-18
project: search
depends_on: []
claimed_by: null
claimed_at: null
claim_order: null
lease_until: null
phase: null
inbox_receipt: receipts/2026/07/18/seed.md
""",
					encoding="utf-8",
				)
			write_project(main, "search")
			retired = main / "projects" / "legacy"
			retired.mkdir(parents=True)
			(retired / "project.md").write_text("# Legacy project\n", encoding="utf-8")
			(retired / "tasks.md").write_text("# Tasks\n", encoding="utf-8")
			git(main, "add", "-A")
			git(main, "commit", "-m", "Route follow-ups")
			git(slot, "merge", "--ff-only", "master")
			slot_directory = slot / "tasks" / source_task
			(slot_directory / workspace.CONSOLIDATION_PENDING).unlink()
			(slot_directory / workspace.CONSOLIDATION_COMPLETE).write_text(
				f"# Consolidation\n\nSource: {source_task}\nSTATUS: MERGED\n",
				encoding="utf-8",
			)
			for old_id in old_ids:
				old = slot / "tasks" / old_id
				digest = workspace.retained_task_digest(old)
				(old / "state.yaml").unlink()
				(old / "superseded.yaml").write_text(
					f"""superseded_by: {new_id}
receipt: {receipt}
type: implement
project: search
content_sha256: {digest}
""",
					encoding="utf-8",
				)
			new = slot / "tasks" / new_id
			new.mkdir(parents=True)
			(new / "task.md").write_text("# Combined task\n", encoding="utf-8")
			(new / "state.yaml").write_text(
				f"""status: todo
type: implement
created: 2026-07-20
project: search
depends_on: []
claimed_by: null
claimed_at: null
claim_order: null
lease_until: null
phase: null
inbox_receipt: {receipt}
""",
				encoding="utf-8",
			)
			receipt_path = slot / receipt
			receipt_path.parent.mkdir(parents=True)
			receipt_path.write_text(
				"\n".join(old_ids + [new_id]) + "\n",
				encoding="utf-8",
			)
			git(slot, "rm", "-r", "-q", "--", "projects/legacy")
			self.assertEqual(git(slot, "ls-files", "--", "projects/legacy"), "")

			out = io.StringIO()
			with (
				mock.patch.object(workspace, "worktree_config", return_value=config),
				contextlib.redirect_stdout(out),
			):
				workspace.command_consolidate_publish(SimpleNamespace(
					source_task=source_task,
					mappings=[f"{old_id}={new_id}" for old_id in old_ids],
					receipt=receipt,
					paths=[
						f"tasks/{source_task}",
						f"tasks/{old_ids[0]}",
						f"tasks/{old_ids[1]}",
						f"tasks/{new_id}",
						receipt,
						"projects/legacy",
					],
				))

			result = json.loads(out.getvalue())
			self.assertTrue(result["committed"])
			self.assertTrue(result["published"])
			self.assertIn(
				"D\tprojects/legacy/project.md",
				git(slot, "show", "--name-status", "--no-renames", "--format=", "HEAD"),
			)
			self.assertFalse((main / "projects" / "legacy").exists())
			self.assertTrue((main / "tasks" / new_id / "state.yaml").is_file())

	def test_merged_consolidation_validates_aliases_and_dependencies(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			git_repo(root)
			source = write_task(root, status="approved")
			(source / workspace.CONSOLIDATION_COMPLETE).write_text(
				f"# Consolidation\n\nSource: {TASK_ID}\nSTATUS: MERGED\n",
				encoding="utf-8",
			)
			old_ids = ["2026/07/18/first-task", "2026/07/18/second-task"]
			new_id = "2026/07/20/combined-task"
			receipt = "receipts/2026/07/20/consolidation.md"
			for old_id in old_ids:
				directory = root / "tasks" / old_id
				directory.mkdir(parents=True)
				(directory / "task.md").write_text(
					f"# {old_id}\n", encoding="utf-8",
				)
				git(root, "add", "-A")
				git(root, "commit", "-m", f"Retain {old_id}")
				content_digest = workspace.retained_task_digest(directory)
				(directory / "superseded.yaml").write_text(
					f"""superseded_by: {new_id}
receipt: {receipt}
type: implement
project: null
content_sha256: {content_digest}
""",
					encoding="utf-8",
				)
			new = root / "tasks" / new_id
			new.mkdir(parents=True)
			(new / "task.md").write_text("# Combined task\n", encoding="utf-8")
			(new / "state.yaml").write_text(
				f"""status: todo
type: implement
created: 2026-07-20
project: null
depends_on: []
claimed_by: null
claimed_at: null
claim_order: null
lease_until: null
phase: null
inbox_receipt: {receipt}
""",
				encoding="utf-8",
			)
			receipt_path = root / receipt
			receipt_path.parent.mkdir(parents=True)
			receipt_path.write_text(
				"\n".join(old_ids + [new_id]) + "\n",
				encoding="utf-8",
			)
			mappings = {old_id: new_id for old_id in old_ids}

			workspace.validate_consolidation_tree(
				root,
				TASK_ID,
				mappings,
				receipt,
			)
			git(root, "checkout", "-q", "-b", "publication")
			(root / "tasks" / old_ids[0] / "task.md").write_text(
				"# Late changed acceptance\n", encoding="utf-8",
			)
			git(root, "add", "-A")
			git(root, "commit", "-m", "Change retained content")
			with self.assertRaisesRegex(
				workspace.WorkspaceError,
				"retained content changed",
			):
				workspace.validate_consolidation_tree(
					root,
					TASK_ID,
					mappings,
					receipt,
				)
			(root / "tasks" / old_ids[0] / "task.md").write_text(
				f"# {old_ids[0]}\n", encoding="utf-8",
			)
			git(root, "add", "-A")
			git(root, "commit", "-m", "Restore retained content")

			dependent = root / "tasks" / "2026/07/20/racing-dependent"
			dependent.mkdir(parents=True)
			(dependent / "task.md").write_text(
				"# Racing dependent\n", encoding="utf-8",
			)
			(dependent / "state.yaml").write_text(
				f"""status: todo
type: implement
created: 2026-07-20
project: null
depends_on: [{old_ids[0]}]
claimed_by: null
claimed_at: null
claim_order: null
lease_until: null
phase: null
inbox_receipt: receipts/2026/07/20/race.md
""",
				encoding="utf-8",
			)
			with self.assertRaisesRegex(workspace.WorkspaceError, "missing dependencies"):
				workspace.validate_consolidation_tree(
					root,
					TASK_ID,
					mappings,
					receipt,
				)

	def test_retry_reopens_owned_blocked_task_and_resets_routing_marker(self):
		with tempfile.TemporaryDirectory() as temporary:
			slot = Path(temporary)
			directory = write_task(slot)
			routed = directory / "work" / "discovered-routed.md"
			routed.write_text("routed\n", encoding="utf-8")
			pending = directory / workspace.CONSOLIDATION_PENDING
			pending.write_text("pending\n", encoding="utf-8")
			complete = directory / workspace.CONSOLIDATION_COMPLETE
			complete.write_text("complete\n", encoding="utf-8")
			config = {
				"checkout_tag": "macbook-twork",
				"slot_worktree": str(slot),
			}
			with (
				mock.patch.object(workspace, "worktree_config", return_value=config),
				mock.patch.object(workspace, "sync_canonical"),
				mock.patch.object(
					workspace,
					"source_lineage_report",
					return_value={"current_satisfies": True},
				),
				mock.patch.object(workspace, "commit_paths") as commit,
				contextlib.redirect_stdout(io.StringIO()),
			):
				workspace.command_retry(SimpleNamespace(task=TASK_ID))

			state = workspace.load_state(slot, directory / "state.yaml")
			self.assertEqual(state["status"], "in-progress")
			self.assertEqual(state["phase"], "resume")
			self.assertFalse(routed.exists())
			self.assertFalse(pending.exists())
			self.assertFalse(complete.exists())
			commit.assert_not_called()

	def test_start_atomically_assigns_unclaimed_todo(self):
		with tempfile.TemporaryDirectory() as temporary:
			slot = Path(temporary)
			directory = write_task(slot, status="todo", claimed_by=None)
			config = {
				"checkout_tag": "macbook-twork",
				"slot_worktree": str(slot),
			}
			with (
				mock.patch.object(workspace, "worktree_config", return_value=config),
				mock.patch.object(workspace, "sync_canonical"),
				mock.patch.object(
					workspace,
					"source_lineage_report",
					return_value={"current_satisfies": True},
				),
				mock.patch.object(workspace, "commit_paths", return_value=True) as commit,
				contextlib.redirect_stdout(io.StringIO()),
			):
				workspace.command_start(SimpleNamespace(task=TASK_ID))

			state = workspace.load_state(slot, directory / "state.yaml")
			self.assertEqual(state["status"], "in-progress")
			self.assertEqual(state["claimed_by"], "macbook-twork")
			self.assertIsNotNone(state["claimed_at"])
			self.assertEqual(state["claim_order"], 1)
			self.assertEqual(state["phase"], "setup")
			self.assertEqual(
				commit.call_args.args[1],
				[
					str(Path("tasks") / TASK_ID / "state.yaml"),
					"batches/macbook-twork.yaml",
				],
			)
			self.assertEqual(
				commit.call_args.args[2],
				f"Start {TASK_ID} on macbook-twork",
			)

	def test_start_refuses_source_dependency_absent_from_branch(self):
		with tempfile.TemporaryDirectory() as temporary:
			slot = Path(temporary)
			directory = write_task(slot, status="todo", claimed_by=None)
			config = {
				"checkout_tag": "macbook-twork",
				"slot_worktree": str(slot),
			}
			report = {
				"current_satisfies": False,
				"missing_source_tasks": ["2026/07/18/source-task"],
				"compatible_local_branches": ["layer229"],
			}
			with (
				mock.patch.object(workspace, "worktree_config", return_value=config),
				mock.patch.object(workspace, "sync_canonical"),
				mock.patch.object(
					workspace,
					"source_lineage_report",
					return_value=report,
				) as lineage,
				mock.patch.object(workspace, "commit_paths") as commit,
			):
				with self.assertRaisesRegex(
					workspace.WorkspaceError,
					"compatible local branches: layer229",
				):
					workspace.command_start(SimpleNamespace(
						task=TASK_ID,
						require=["2026/07/18/source-task"],
					))

			state = workspace.load_state(slot, directory / "state.yaml")
			self.assertEqual(state["status"], "todo")
			self.assertIsNone(state["claimed_by"])
			lineage.assert_called_once_with(
				config,
				slot,
				TASK_ID,
				["2026/07/18/source-task"],
			)
			commit.assert_not_called()

	def test_source_lineage_finds_compatible_local_branch(self):
		dependency_id = "2026/07/18/source-task"
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source = root / "source"
			slot = root / "slot"
			git_repo(source)
			tracked = source / "tracked.txt"
			tracked.write_text("base\n", encoding="utf-8")
			git(source, "add", "tracked.txt")
			git(source, "commit", "-m", "Create baseline")
			git(source, "branch", "without-dependency")
			tracked.write_text("source task\n", encoding="utf-8")
			git(
				source,
				"commit",
				"-am",
				"Add source behavior",
				"-m",
				f"Task: {dependency_id}",
			)
			git(source, "branch", "with-dependency")
			git(source, "switch", "without-dependency")

			dependency = slot / "tasks" / dependency_id
			dependency.mkdir(parents=True)
			(dependency / "task.md").write_text(
				"# Add source behavior\n",
				encoding="utf-8",
			)
			(dependency / "state.yaml").write_text(
				"""status: approved
type: implement
created: 2026-07-18
project: null
depends_on: []
claimed_by: macbook-twork
claimed_at: 2026-07-18T10:00:00+04:00
claim_order: 1
lease_until: null
phase: complete
inbox_receipt: receipts/2026/07/18/test.md
""",
				encoding="utf-8",
			)
			target = write_task(slot, status="todo", claimed_by=None)
			state_path = target / "state.yaml"
			state_path.write_text(
				state_path.read_text(encoding="utf-8").replace(
					"depends_on: []",
					f"depends_on: [{dependency_id}]",
				),
				encoding="utf-8",
			)

			config = {"source_root": str(source)}
			report = workspace.source_lineage_report(
				config,
				slot,
				TASK_ID,
			)
			self.assertFalse(report["current_satisfies"])
			self.assertEqual(report["missing_source_tasks"], [dependency_id])
			self.assertEqual(report["unavailable_source_tasks"], [])
			self.assertIn("with-dependency", report["compatible_local_branches"])

			result_path = dependency / "work" / "result.md"
			result_path.parent.mkdir()
			result_path.write_text(
				"Outcome: already-satisfied\n",
				encoding="utf-8",
			)
			report = workspace.source_lineage_report(
				config,
				slot,
				TASK_ID,
			)
			self.assertTrue(report["current_satisfies"])
			self.assertEqual(report["required_source_tasks"], [])
			result_path.unlink()

			git(source, "switch", "with-dependency")
			report = workspace.source_lineage_report(
				config,
				slot,
				TASK_ID,
			)
			self.assertTrue(report["current_satisfies"])
			self.assertEqual(report["missing_source_tasks"], [])

	def test_source_lineage_accepts_a_rewritten_prerequisite_with_a_witness(self):
		dependency_id = "2026/07/18/folded-task"
		witness_id = "2026/07/18/built-on-folded-task"
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source = root / "source"
			slot = root / "slot"
			git_repo(source)
			tracked = source / "tracked.txt"
			tracked.write_text("base\n", encoding="utf-8")
			git(source, "add", "tracked.txt")
			git(source, "commit", "-m", "Create baseline")
			git(source, "branch", "work")
			tracked.write_text("folded\n", encoding="utf-8")
			git(source, "commit", "-am", "Fold away", "-m", f"Task: {dependency_id}")
			git(source, "branch", "old-history")
			git(source, "switch", "work")

			for task_id, depends_on in (
				(dependency_id, "[]"),
				(witness_id, f"[{dependency_id}]"),
			):
				directory = slot / "tasks" / task_id
				directory.mkdir(parents=True)
				(directory / "task.md").write_text("# Task\n", encoding="utf-8")
				(directory / "state.yaml").write_text(
					f"""status: approved
type: implement
created: 2026-07-18
project: null
depends_on: {depends_on}
claimed_by: macbook-twork
claimed_at: 2026-07-18T10:00:00+04:00
claim_order: 1
lease_until: null
phase: complete
inbox_receipt: receipts/2026/07/18/test.md
""",
					encoding="utf-8",
				)
			target = write_task(slot, status="todo", claimed_by=None)
			state_path = target / "state.yaml"
			state_path.write_text(
				state_path.read_text(encoding="utf-8").replace(
					"depends_on: []",
					f"depends_on: [{dependency_id}]",
				),
				encoding="utf-8",
			)
			config = {"source_root": str(source)}

			report = workspace.source_lineage_report(config, slot, TASK_ID)
			self.assertFalse(report["current_satisfies"])
			self.assertEqual(report["witnessed_source_tasks"], {})

			tracked.write_text("rewritten with the folded change\n", encoding="utf-8")
			git(source, "commit", "-am", "Build on it", "-m", f"Task: {witness_id}")
			report = workspace.source_lineage_report(config, slot, TASK_ID)
			self.assertTrue(report["current_satisfies"])
			self.assertEqual(
				report["witnessed_source_tasks"],
				{dependency_id: witness_id},
			)

	def test_checkpoint_updates_only_local_task_state(self):
		with tempfile.TemporaryDirectory() as temporary:
			slot = Path(temporary)
			directory = write_task(slot, status="in-progress")
			config = {"checkout_tag": "macbook-twork"}
			with (
				mock.patch.object(
					workspace,
					"task_action_config",
					return_value=(config, slot),
				),
				mock.patch.object(workspace, "commit_paths") as commit,
				contextlib.redirect_stdout(io.StringIO()),
			):
				workspace.command_checkpoint(
					SimpleNamespace(task=TASK_ID, phase="review")
				)

			state = workspace.load_state(slot, directory / "state.yaml")
			self.assertEqual(state["phase"], "review")
			commit.assert_not_called()

	def test_normal_lifecycle_publishes_only_start_and_approve(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			slot = root / "slot"
			source = root / "source"
			source.mkdir()
			directory = write_task(slot, status="todo", claimed_by=None)
			config = {
				"ai_main": str(root / "main"),
				"checkout_tag": "macbook-twork",
				"slot_worktree": str(slot),
				"source_root": str(source),
			}
			subjects = []

			def record_commit(_config, _paths, subject):
				subjects.append(subject)
				return True

			with (
				mock.patch.object(workspace, "worktree_config", return_value=config),
				mock.patch.object(workspace, "sync_canonical"),
				mock.patch.object(
					workspace,
					"source_lineage_report",
					return_value={"current_satisfies": True},
				),
				mock.patch.object(workspace, "commit_paths", side_effect=record_commit),
				contextlib.redirect_stdout(io.StringIO()),
			):
				workspace.command_start(SimpleNamespace(task=TASK_ID))

			with (
				mock.patch.object(
					workspace,
					"task_action_config",
					return_value=(config, slot),
				),
				mock.patch.object(workspace, "commit_paths", side_effect=record_commit),
				contextlib.redirect_stdout(io.StringIO()),
			):
				workspace.command_checkpoint(
					SimpleNamespace(task=TASK_ID, phase="review")
				)

			(directory / "work" / "result.md").write_text(
				f"""# Task result: {TASK_ID}
STATUS: DONE
Outcome: changed
Touched: tracked.txt
Verdict: APPROVED
Test-Report: work/test.md
Checkout: clean-buildable
""",
				encoding="utf-8",
			)
			(directory / "work" / "test.md").write_text(
				"# Adaptive evidence\n",
				encoding="utf-8",
			)
			with (
				mock.patch.object(
					workspace,
					"task_action_config",
					return_value=(config, slot),
				),
				mock.patch.object(workspace, "ensure_source_clean"),
				mock.patch.object(workspace, "validate_source_state"),
				mock.patch.object(workspace, "delete_source_refs"),
				mock.patch.object(workspace, "commit_paths", side_effect=record_commit),
				contextlib.redirect_stdout(io.StringIO()),
			):
				workspace.command_finish(
					SimpleNamespace(
						task=TASK_ID,
						status="approved",
						model="gpt-5.6-sol",
					)
				)

			self.assertEqual(subjects, [
				f"Start {TASK_ID} on macbook-twork",
				f"Approve {TASK_ID}",
			])
			state = workspace.load_state(slot, directory / "state.yaml")
			self.assertEqual(state["status"], "approved")

	def test_retry_refuses_to_compete_with_active_task(self):
		with tempfile.TemporaryDirectory() as temporary:
			slot = Path(temporary)
			write_task(slot)
			active = slot / "tasks" / "2026/07/19/active-task"
			active.mkdir(parents=True)
			(active / "task.md").write_text("# Active task\n", encoding="utf-8")
			(active / "state.yaml").write_text(
				"""status: in-progress
created: 2026-07-19
project: null
depends_on: []
claimed_by: macbook-twork
claimed_at: 2026-07-19T15:00:00+04:00
claim_order: 1
lease_until: null
phase: setup
inbox_receipt: receipts/2026/07/19/test.md
""",
				encoding="utf-8",
			)
			config = {
				"checkout_tag": "macbook-twork",
				"slot_worktree": str(slot),
			}
			with (
				mock.patch.object(workspace, "worktree_config", return_value=config),
				mock.patch.object(workspace, "sync_canonical"),
				mock.patch.object(
					workspace,
					"source_lineage_report",
					return_value={"current_satisfies": True},
				),
			):
				with self.assertRaisesRegex(workspace.WorkspaceError, "already in progress"):
					workspace.command_retry(SimpleNamespace(task=TASK_ID))

	def test_retained_task_commit_can_precede_later_work(self):
		with tempfile.TemporaryDirectory() as temporary:
			repo = Path(temporary)
			git(repo, "init")
			git(repo, "config", "user.name", "Workflow Test")
			git(repo, "config", "user.email", "workflow@example.invalid")
			tracked = repo / "tracked.txt"
			tracked.write_text("base\n", encoding="utf-8")
			git(repo, "add", "tracked.txt")
			git(repo, "commit", "-m", "Create baseline")
			base = git(repo, "rev-parse", "HEAD")
			tracked.write_text("task\n", encoding="utf-8")
			git(repo, "commit", "-am", "Correct peer actions", "-m", f"Task: {TASK_ID}")
			green = git(repo, "rev-parse", "HEAD")
			tracked.write_text("later\n", encoding="utf-8")
			git(repo, "commit", "-am", "Add later independent work")

			self.assertEqual(workspace.task_series_refs(repo, TASK_ID), (base, green))
			config = {"source_root": str(repo)}
			with (
				mock.patch.object(workspace, "task_action_config", return_value=(config, None)),
				contextlib.redirect_stdout(io.StringIO()),
			):
				workspace.command_source_begin(SimpleNamespace(task=TASK_ID))
			self.assertEqual(
				workspace.resolved_ref(repo, workspace.source_task_ref(TASK_ID, "base")),
				base,
			)
			self.assertEqual(
				workspace.resolved_ref(repo, workspace.source_task_ref(TASK_ID, "green")),
				green,
			)
			self.assertEqual(
				workspace.resolved_ref(repo, workspace.source_task_ref(TASK_ID, "run")),
				git(repo, "rev-parse", "HEAD"),
			)
			workspace.validate_source_state(config, TASK_ID, True)
			workspace.delete_source_refs(config, TASK_ID, retain_implementation=True)
			self.assertIsNotNone(
				workspace.resolved_ref(repo, workspace.source_task_ref(TASK_ID, "base"))
			)
			self.assertIsNotNone(
				workspace.resolved_ref(repo, workspace.source_task_ref(TASK_ID, "green"))
			)
			self.assertIsNone(
				workspace.resolved_ref(repo, workspace.source_task_ref(TASK_ID, "run"))
			)

	def test_source_begin_initializes_new_task_without_a_green_ref(self):
		with tempfile.TemporaryDirectory() as temporary:
			repo = Path(temporary)
			git(repo, "init")
			git(repo, "config", "user.name", "Workflow Test")
			git(repo, "config", "user.email", "workflow@example.invalid")
			(repo / "tracked.txt").write_text("base\n", encoding="utf-8")
			git(repo, "add", "tracked.txt")
			git(repo, "commit", "-m", "Create baseline")
			config = {"source_root": str(repo)}
			with (
				mock.patch.object(workspace, "task_action_config", return_value=(config, None)),
				contextlib.redirect_stdout(io.StringIO()),
			):
				workspace.command_source_begin(SimpleNamespace(task=TASK_ID))

			head = git(repo, "rev-parse", "HEAD")
			self.assertEqual(
				workspace.resolved_ref(repo, workspace.source_task_ref(TASK_ID, "base")),
				head,
			)
			self.assertEqual(
				workspace.resolved_ref(repo, workspace.source_task_ref(TASK_ID, "run")),
				head,
			)
			self.assertIsNone(
				workspace.resolved_ref(repo, workspace.source_task_ref(TASK_ID, "green"))
			)

	def test_archive_stale_moves_only_old_fully_approved_projects(self):
		with tempfile.TemporaryDirectory() as temporary:
			slot = Path(temporary)
			git_repo(slot)
			write_project(slot, "old-project")
			write_project(slot, "fresh-project")
			write_project(slot, "pending-project")
			write_project_task(
				slot, "2026/01/10/old-task", "old-project", "approved", "2026-01-10"
			)
			write_project_task(
				slot, "2026/07/19/fresh-task", "fresh-project", "approved", "2026-07-19"
			)
			write_project_task(
				slot, "2026/01/11/pending-task", "pending-project", "blocked", "2026-01-11"
			)
			git(slot, "add", ".")
			git(slot, "commit", "-m", "Seed projects")
			config = {
				"checkout_tag": "macbook-twork",
				"slot_worktree": str(slot),
			}
			with (
				mock.patch.object(workspace, "worktree_config", return_value=config),
				mock.patch.object(workspace, "sync_canonical"),
				mock.patch.object(workspace, "commit_paths", return_value=True) as commit,
				mock.patch.object(workspace.datetime, "date", FrozenDate),
				contextlib.redirect_stdout(io.StringIO()),
			):
				workspace.command_archive_stale(SimpleNamespace(days=90))

			archived = slot / "projects" / "archive" / "old-project"
			self.assertTrue(archived.is_dir())
			self.assertFalse((slot / "projects" / "old-project").exists())
			self.assertIn(
				"](../../../tasks/",
				(archived / "tasks.md").read_text(encoding="utf-8"),
			)
			self.assertTrue((slot / "projects" / "fresh-project").is_dir())
			self.assertTrue((slot / "projects" / "pending-project").is_dir())
			commit.assert_called_once()
			self.assertEqual(
				commit.call_args.args[1],
				["projects/archive/old-project"],
			)
			self.assertEqual(commit.call_args.args[2], "Archive old-project")

	def test_archive_stale_without_candidates_reports_nothing(self):
		with tempfile.TemporaryDirectory() as temporary:
			slot = Path(temporary)
			config = {
				"checkout_tag": "macbook-twork",
				"slot_worktree": str(slot),
			}
			out = io.StringIO()
			with (
				mock.patch.object(workspace, "worktree_config", return_value=config),
				mock.patch.object(workspace, "sync_canonical"),
				mock.patch.object(workspace, "commit_paths") as commit,
				contextlib.redirect_stdout(out),
			):
				workspace.command_archive_stale(SimpleNamespace(days=90))

			commit.assert_not_called()
			self.assertIn('"archived": []', out.getvalue())

	def test_unarchive_restores_links_and_stages_the_project(self):
		with tempfile.TemporaryDirectory() as temporary:
			slot = Path(temporary)
			git_repo(slot)
			directory = slot / "projects" / "archive" / "old-project"
			directory.mkdir(parents=True)
			(directory / "project.md").write_text("# Old project\n", encoding="utf-8")
			(directory / "tasks.md").write_text(
				"# Tasks\n\n- [Task](../../../tasks/2026/01/10/some-task/task.md)\n",
				encoding="utf-8",
			)
			git(slot, "add", ".")
			git(slot, "commit", "-m", "Seed archive")
			config = {"slot_worktree": str(slot)}
			with (
				mock.patch.object(workspace, "worktree_config", return_value=config),
				contextlib.redirect_stdout(io.StringIO()),
			):
				workspace.command_unarchive(SimpleNamespace(project="old-project"))

			restored = slot / "projects" / "old-project"
			self.assertIn(
				"](../../tasks/",
				(restored / "tasks.md").read_text(encoding="utf-8"),
			)
			self.assertFalse((slot / "projects" / "archive").exists())
			staged = git(slot, "diff", "--cached", "--name-only")
			self.assertIn("projects/old-project/tasks.md", staged)


def write_fake_exe(path, script, windows_script):
	path.parent.mkdir(parents=True, exist_ok=True)
	if os.name == "nt":
		path = path.with_suffix(".cmd")
		path.write_text("@echo off\n" + windows_script, encoding="utf-8")
		return path
	path.write_text("#!/bin/sh\n" + script, encoding="utf-8")
	path.chmod(0o755)
	return path


def write_complete_markers_exe(path, started=None):
	start = f'echo started>"{started}"\n' if started else ""
	return write_fake_exe(path, start + (
		'LOG="$TDESKTOP_TEST_EVIDENCE_DIR/test_log.txt"\n'
		'echo "TEST_STEP: open settings" >> "$LOG"\n'
		'echo "TEST_RESULT: PASS: row painted" >> "$LOG"\n'
		'echo "SCREENSHOT: /tmp/fake.png" >> "$LOG"\n'
		"echo 'SCREENSHOT: \"screenshots/fake shot.png\"' >> \"$LOG\"\n"
		'echo "TEST_COMPLETE" >> "$LOG"\n'
		"exit 0\n"
	), start + (
		'set "LOG=%TDESKTOP_TEST_EVIDENCE_DIR%\\test_log.txt"\n'
		'echo TEST_STEP: open settings>>"%LOG%"\n'
		'echo TEST_RESULT: PASS: row painted>>"%LOG%"\n'
		'echo SCREENSHOT: /tmp/fake.png>>"%LOG%"\n'
		'echo SCREENSHOT: "screenshots/fake shot.png">>"%LOG%"\n'
		'echo TEST_COMPLETE>>"%LOG%"\n'
		"exit /b 0\n"
	))


def write_dump_after_complete_exe(path, dump, tail, windows_tail):
	directory = dump.parent
	return write_fake_exe(path, (
		'LOG="$TDESKTOP_TEST_EVIDENCE_DIR/test_log.txt"\n'
		'echo "TEST_COMPLETE" >> "$LOG"\n'
		f'mkdir -p "{directory}"\n'
		f'echo "MDMP fresh minidump" > "{dump}"\n'
		+ tail
	), (
		'set "LOG=%TDESKTOP_TEST_EVIDENCE_DIR%\\test_log.txt"\n'
		'echo TEST_COMPLETE>>"%LOG%"\n'
		f'if not exist "{directory}" mkdir "{directory}"\n'
		f'echo MDMP fresh minidump>"{dump}"\n'
		+ windows_tail
	))


def write_argv_recording_exe(path, env_names=()):
	# The cmd branch puts the redirection before `echo` on purpose, for
	# the argument and the environment lines alike. In
	# `echo %~1>>"%ARGS%"` a value ending in a digit would be read as a
	# stream handle, so an argument like `-scale 1` would silently lose
	# its last character and redirect stdout instead.
	envs = ""
	windows_envs = ""
	if env_names:
		envs = 'ENVS="$TDESKTOP_TEST_EVIDENCE_DIR/env.txt"\n' + "".join(
			f'if [ "${{{name}+set}}" = set ]; then '
			f'echo "{name}=${name}" >> "$ENVS"; '
			f'else echo "{name} unset" >> "$ENVS"; fi\n'
			for name in env_names
		)
		windows_envs = (
			'set "ENVS=%TDESKTOP_TEST_EVIDENCE_DIR%\\env.txt"\n'
			+ "".join(
				f'if defined {name} (>>"%ENVS%" echo {name}=%{name}%) '
				f'else (>>"%ENVS%" echo {name} unset)\n'
				for name in env_names
			)
		)
	return write_fake_exe(path, (
		'ARGS="$TDESKTOP_TEST_EVIDENCE_DIR/argv.txt"\n'
		'for value in "$@"; do echo "$value" >> "$ARGS"; done\n'
		+ envs
		+ 'LOG="$TDESKTOP_TEST_EVIDENCE_DIR/test_log.txt"\n'
		'echo "TEST_COMPLETE" >> "$LOG"\n'
		"exit 0\n"
	), (
		'set "ARGS=%TDESKTOP_TEST_EVIDENCE_DIR%\\argv.txt"\n'
		':argv\n'
		'if "%~1"=="" goto argvdone\n'
		'>>"%ARGS%" echo %~1\n'
		'shift\n'
		'goto argv\n'
		':argvdone\n'
		+ windows_envs
		+ 'set "LOG=%TDESKTOP_TEST_EVIDENCE_DIR%\\test_log.txt"\n'
		'echo TEST_COMPLETE>>"%LOG%"\n'
		"exit /b 0\n"
	))


def read_argv(run_dir):
	text = (run_dir / "argv.txt").read_text(encoding="utf-8")
	return [line.strip() for line in text.splitlines() if line.strip()]


def read_recorded_env(run_dir):
	recorded = {}
	text = (run_dir / "env.txt").read_text(encoding="utf-8")
	for line in text.splitlines():
		line = line.strip()
		if "=" in line:
			name, value = line.split("=", 1)
			recorded[name] = value
		elif line.endswith(" unset"):
			recorded[line[:-len(" unset")]] = None
	return recorded


def make_portable_root(root):
	debug = root / "out" / "Debug"
	golden = debug / workspace.PORTABLE_GOLDEN
	(golden / "tdata").mkdir(parents=True)
	(golden / "tdata" / "key_data").write_text("golden\n", encoding="utf-8")
	return debug


def write_app_version(checkout, version):
	header = checkout / "Telegram" / "SourceFiles" / "core" / "version.h"
	header.parent.mkdir(parents=True)
	header.write_text(
		'constexpr auto AppFile = "Telegram"_cs;\n'
		f"constexpr auto AppVersion = {version};\n"
		'constexpr auto AppVersionStr = "7.5.3";\n',
		encoding="utf-8",
	)


def write_key_datas(folder, version):
	if isinstance(version, int):
		version = b"TDF$" + version.to_bytes(4, "little") + b"local key"
	(folder / "tdata").mkdir(parents=True, exist_ok=True)
	(folder / "tdata" / "key_datas").write_bytes(version)


def make_versioned_root(root, golden, live, marked=True):
	debug = make_portable_root(root)
	write_key_datas(debug / workspace.PORTABLE_GOLDEN, golden)
	folder = debug / workspace.PORTABLE_LIVE
	folder.mkdir()
	if live is not None:
		write_key_datas(folder, live)
	if marked:
		(folder / workspace.PORTABLE_MARKER).write_text("1\n", encoding="utf-8")
	return debug


def folder_contents(root):
	return {
		path.relative_to(root).as_posix(): path.read_bytes() if path.is_file() else None
		for path in root.rglob("*")
	}


def plant_leftover_crash_state(live):
	dumps_dir = live / "tdata" / "dumps"
	dumps_dir.mkdir(parents=True, exist_ok=True)
	report = live / "tdata" / "working"
	report.write_bytes(b"Assertion: previous run\n" * 20)
	dump = dumps_dir / "stale.dmp"
	dump.write_bytes(b"MDMP stale minidump\n")
	return report, dump


def source_repo_with_task(root, kind="implement"):
	source = root / "source"
	git_repo(source)
	(source / "Telegram" / "build").mkdir(parents=True)
	tracked = source / "tracked.txt"
	tracked.write_text("base\n", encoding="utf-8")
	git(source, "add", "tracked.txt")
	git(source, "commit", "-m", "Create baseline")
	slot = root / "slot"
	work = slot / "tasks" / TASK_ID / "work"
	work.mkdir(parents=True)
	(work.parent / "task.md").write_text(
		"# Correct recent-search peer actions\n",
		encoding="utf-8",
	)
	(work.parent / "state.yaml").write_text(
		f"""status: in-progress
type: {kind}
created: 2026-07-19
project: null
depends_on: []
claimed_by: macbook-twork
claimed_at: 2026-07-19T14:28:01+04:00
claim_order: 1
lease_until: null
phase: setup
inbox_receipt: receipts/2026/07/19/test.md
""",
		encoding="utf-8",
	)
	config = {"source_root": str(source)}
	return source, slot, work, config


def overlay_bundle_bytes(work):
	result = {}
	for relative in (
		workspace.OVERLAY_PATCH_FILE,
		workspace.OVERLAY_SUBMODULES_FILE,
	):
		path = work / relative
		if path.is_file():
			result[relative] = path.read_bytes()
	patches = work / workspace.OVERLAY_SUBMODULES_DIR
	if patches.is_dir():
		for path in sorted(patches.rglob("*")):
			if path.is_file():
				result[path.relative_to(work).as_posix()] = path.read_bytes()
	return result


PINNED_MODULE = "Telegram/ThirdParty/dep"


def overlay_repo_with_nested_module(root, path="dep"):
	root = Path(root)
	source, slot, work, config = source_repo_with_task(root)
	dependency = root.resolve() / "dependency"
	git_repo(dependency)
	(dependency / "tracked.txt").write_text("module-base\n", encoding="utf-8")
	git(dependency, "add", "tracked.txt")
	git(dependency, "commit", "-m", "Create module")
	git(
		source, "-c", "protocol.file.allow=always", "submodule", "add",
		str(dependency), path,
	)
	git(source, "commit", "-am", "Record dependency")
	git(
		source, "update-ref",
		workspace.source_task_ref(TASK_ID, "run"), "HEAD",
	)
	(work / workspace.OVERLAY_PATHS_FILE).write_text(
		f"tracked.txt\n{path}/tracked.txt\n", encoding="utf-8",
	)
	return source, slot, work, config, source / path


def run_command(handler, **kwargs):
	out = io.StringIO()
	with contextlib.redirect_stdout(out):
		handler(SimpleNamespace(**kwargs))
	return json.loads(out.getvalue())


def run_test_run(exe, run_dir, **overrides):
	arguments = {
		"exe": str(exe),
		"run_dir": str(run_dir),
		"portable_root": None,
		"deadline": 20.0,
		"quiet": 10.0,
		"grace": 5.0,
		"wait_idle": None,
		"wait_idle_max": workspace.WAIT_IDLE_MAX_DEFAULT,
		"host_load": False,
		"host_load_threshold": workspace.HOST_LOAD_THRESHOLD_DEFAULT,
		"host_load_hold": workspace.HOST_LOAD_HOLD_DEFAULT,
		"host_load_max": workspace.HOST_LOAD_MAX_DEFAULT,
		"host_load_interval": workspace.HOST_LOAD_INTERVAL_DEFAULT,
		"activate": False,
		"window": None,
		"env": None,
		"keep_relaunched": None,
	}
	arguments.update(overrides)
	return run_command(workspace.command_test_run, **arguments)


@contextlib.contextmanager
def patched_background_launch(bundle, launcher):
	with (
		mock.patch.object(
			workspace, "background_launch_bundle", return_value=bundle,
		),
		mock.patch.object(
			workspace, "hidden_launch_bundle", side_effect=lambda bundle: bundle,
		),
		mock.patch.object(workspace, "MACOS_OPEN_TOOL", str(launcher)),
	):
		yield


LSAPPINFO_FRONT = b"ASN:0x0-0x55e55e:\n"


def lsappinfo_name_output(name):
	return (
		f'"{name}" ASN:0x0-0x55e55e: (in front) \n'
		"    bundleID=[ NULL ] \n"
		"    bundle path=[ NULL ] \n"
		"    executable path=[ NULL ] \n"
		" !cgsConnection !signalled type=[ NULL ]  flavor=[ NULL ]"
		"  Version=[ NULL ]  Arch=!!none \n"
	).encode("utf-8")


def hid_system_plist(idle_seconds):
	return plistlib.dumps([{
		"IOClass": "IOHIDSystem",
		"IOObjectClass": "IOHIDSystem",
		"HIDIdleTime": round(idle_seconds * 1e9),
	}])


def console_root_plist(locked):
	away = {
		"kCGSSessionOnConsoleKey": False,
		"kCGSSessionUserNameKey": "telegramdesktop",
		"CGSSessionScreenIsLocked": True,
	}
	here = {
		"kCGSSessionOnConsoleKey": True,
		"kCGSSessionUserIDKey": 501,
		"kCGSSessionUserNameKey": "preston",
		"kCGSessionLoginDoneKey": True,
	}
	if locked:
		here["CGSSessionScreenIsLocked"] = True
	return plistlib.dumps({
		"IOConsoleLocked": False,
		"IOConsoleUsers": [away, here],
	})


class FakeConsole:
	def __init__(self, idle, locked=False, app="cmux", on_sleep=None):
		self.idle = idle
		self.locked = locked
		self.app = app
		self.on_sleep = on_sleep
		self.now = 0.0
		self.sleeps = []

	def clock(self):
		return self.now

	def sleep(self, seconds):
		if not seconds >= 0:
			raise ValueError(f"time.sleep would refuse {seconds}")
		self.sleeps.append(seconds)
		self.now += seconds
		if self.on_sleep:
			self.on_sleep(seconds)

	def output(self, argv):
		if argv == ["ioreg", "-r", "-c", "IOHIDSystem", "-d", "1", "-a"]:
			idle = self.idle(self.now)
			if idle is None:
				return None, "ioreg timed out after 2 s"
			return hid_system_plist(idle), None
		if argv == ["ioreg", "-n", "Root", "-d", "1", "-a"]:
			return console_root_plist(self.locked), None
		if argv == ["lsappinfo", "front"]:
			return LSAPPINFO_FRONT, None
		if argv == ["lsappinfo", "info", "-only", "name", "ASN:0x0-0x55e55e:"]:
			return lsappinfo_name_output(self.app), None
		raise AssertionError(f"unexpected argv {argv}")

	@contextlib.contextmanager
	def installed(self):
		real_wait = workspace.wait_for_console_idle

		def wait(required, bound):
			return real_wait(
				required, bound, clock=self.clock, sleep=self.sleep,
			)

		with (
			mock.patch.object(
				workspace, "console_unsupported_reason", return_value=None,
			),
			mock.patch.object(
				workspace, "console_command_output", side_effect=self.output,
			),
			mock.patch.object(
				workspace, "wait_for_console_idle", side_effect=wait,
			),
		):
			yield self


needs_windows = unittest.skipUnless(
	os.name == "nt", "the Windows process reader runs on Windows only",
)
needs_macos = unittest.skipUnless(
	sys.platform == "darwin", "the macOS process reader runs on macOS only",
)
needs_host_load_reader = unittest.skipUnless(
	sys.platform in ("win32", "darwin"),
	"the host-load sampler reads processes on Windows and macOS only",
)
HOST_LOAD_FIXTURE_TIMEOUT = 60.0
BURN_SCRIPT = """\
import json, os, sys, time
seconds, record = float(sys.argv[1]), sys.argv[2]
shared = getattr(time, "CLOCK_UPTIME_RAW", None)
def now():
	return time.monotonic() if shared is None else time.clock_gettime(shared)
def save(path, **values):
	with open(path + ".tmp", "w") as file:
		json.dump({"pid": os.getpid(), **values}, file)
	os.replace(path + ".tmp", path)
start, cpu = now(), time.process_time()
save(record + ".ready", start=start)
while now() - start < seconds:
	pass
end, spent = now(), time.process_time()
save(record, start=start, end=end, cpu=spent - cpu, process_cpu=spent)
if len(sys.argv) > 3:
	time.sleep(float(sys.argv[3]))
"""
LOCK_HOLDER_SCRIPT = """\
import json, os, sys, time
held, ready, seconds = sys.argv[1], sys.argv[2], float(sys.argv[3])
with open(held, "wb"):
	with open(ready + ".tmp", "w") as file:
		json.dump({"pid": os.getpid()}, file)
	os.replace(ready + ".tmp", ready)
	time.sleep(seconds)
"""
SLEEPER_SOURCE = """\
#include <errno.h>
#include <stdlib.h>
#include <time.h>

int main(int argc, char **argv) {
	if (argc != 2) {
		return 2;
	}
	double seconds = atof(argv[1]);
	struct timespec left = {
		(time_t)seconds,
		(long)((seconds - (time_t)seconds) * 1e9),
	};
	while (nanosleep(&left, &left) != 0) {
		if (errno != EINTR) {
			return 1;
		}
	}
	return 0;
}
"""
BACKGROUND_CLIENT_SOURCE = """\
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *setting(const char *name) {
	const char *value = getenv(name);
	if (!value || !*value) {
		exit(2);
	}
	return value;
}

static int save(const char *path, const char *mode, const char *text) {
	FILE *file = fopen(path, mode);
	if (!file) {
		return -1;
	}
	int written = fputs(text, file);
	return (fclose(file) != 0 || written < 0) ? -1 : 0;
}

int main(void) {
	const char *announced = setting("HOST_LOAD_CLIENT_PID_FILE");
	const char *python = setting("HOST_LOAD_HELPER_PYTHON");
	const char *script = setting("HOST_LOAD_HELPER_SCRIPT");
	const char *seconds = setting("HOST_LOAD_HELPER_SECONDS");
	const char *record = setting("HOST_LOAD_HELPER_RECORD");
	const char *evidence = setting("TDESKTOP_TEST_EVIDENCE_DIR");
	char temporary[4096], marker[4096], text[64], byte;
	int fds[2], status;
	ssize_t got;
	if (snprintf(temporary, sizeof(temporary), "%s.tmp", announced) >= (int)sizeof(temporary)
		|| snprintf(marker, sizeof(marker), "%s/test_log.txt", evidence) >= (int)sizeof(marker)
		|| snprintf(text, sizeof(text), "{\\"pid\\": %d}", (int)getpid()) >= (int)sizeof(text)
		|| save(temporary, "w", text) != 0
		|| rename(temporary, announced) != 0
		|| pipe(fds) != 0) {
		return 1;
	}
	pid_t middle = fork();
	if (middle < 0) {
		return 1;
	}
	if (middle == 0) {
		pid_t parent = getpid();
		pid_t helper = fork();
		if (helper == 0) {
			close(fds[0]);
			while (getppid() == parent) {
				usleep(1000);
			}
			execl(python, python, "-I", script, seconds, record, (char *)NULL);
			_exit(write(fds[1], "e", 1) == 1 ? 126 : 127);
		}
		_exit(helper < 0 ? 1 : 0);
	}
	close(fds[1]);
	if (waitpid(middle, &status, 0) != middle
		|| !WIFEXITED(status)
		|| WEXITSTATUS(status) != 0) {
		return 1;
	}
	do {
		got = read(fds[0], &byte, 1);
	} while (got < 0 && errno == EINTR);
	return (got != 0 || save(marker, "a", "TEST_COMPLETE\\n") != 0) ? 1 : 0;
}
"""


def write_burn_script(directory):
	script = directory / "burn.py"
	script.write_text(BURN_SCRIPT, encoding="utf-8")
	return script


def compile_c_fixture(path, source):
	path.parent.mkdir(parents=True, exist_ok=True)
	subprocess.run(
		["/usr/bin/xcrun", "clang", "-x", "c", "-o", str(path), "-"],
		input=source,
		text=True,
		check=True,
	)
	return path


def compile_background_client(bundle):
	contents = bundle / "Contents"
	exe = compile_c_fixture(
		contents / "MacOS" / "Telegram", BACKGROUND_CLIENT_SOURCE,
	)
	(contents / "Info.plist").write_bytes(
		plistlib.dumps({"CFBundleExecutable": exe.name})
	)
	return exe


def sign_fixture(path, *options):
	subprocess.run(
		["/usr/bin/codesign", "--force", "--sign", "-", *options, str(path)],
		stderr=subprocess.PIPE,
		check=True,
	)


def make_signed_bundle(debug, entitlement="com.apple.security.device.camera"):
	bundle = debug / "Telegram.app"
	contents = bundle / "Contents"
	exe = compile_c_fixture(contents / "MacOS" / "Telegram", SLEEPER_SOURCE)
	sign_fixture(compile_c_fixture(contents / "Helpers" / "Helper", SLEEPER_SOURCE))
	(contents / "Info.plist").write_bytes(plistlib.dumps({
		"CFBundleExecutable": exe.name,
		"CFBundleIdentifier": "com.example.TestRunFixture",
	}))
	entitlements = debug / "fixture.entitlements"
	entitlements.write_bytes(plistlib.dumps({entitlement: True}))
	sign_fixture(bundle, "--options", "runtime", "--entitlements", str(entitlements))
	return bundle, exe


def signed_facts(bundle):
	shown = subprocess.run(
		["/usr/bin/codesign", "-dv", "--entitlements", "-", "--xml", str(bundle)],
		stdout=subprocess.PIPE,
		stderr=subprocess.PIPE,
		text=True,
		check=True,
	)
	return (
		re.search(r"^Identifier=.+$", shown.stderr, re.MULTILINE)[0],
		re.search(r" flags=(\S+)", shown.stderr)[1],
		shown.stdout,
	)


def bundle_files(bundle):
	return {
		path.relative_to(bundle).as_posix(): (path.read_bytes(), path.stat().st_mtime_ns)
		for path in bundle.rglob("*")
		if path.is_file()
	}


def background_client_env(script, seconds, record, announced):
	return [
		f"HOST_LOAD_CLIENT_PID_FILE={announced}",
		f"HOST_LOAD_HELPER_PYTHON={sys.executable}",
		f"HOST_LOAD_HELPER_SCRIPT={script}",
		f"HOST_LOAD_HELPER_SECONDS={seconds}",
		f"HOST_LOAD_HELPER_RECORD={record}",
	]


RELAUNCHING_CLIENT_SOURCE = """\
using System;
using System.Diagnostics;
using System.IO;
using System.Threading;

static class RelaunchingClient {
	static string Setting(string name) {
		string value = Environment.GetEnvironmentVariable(name);
		if (string.IsNullOrEmpty(value)) {
			Environment.Exit(2);
		}
		return value;
	}

	static int Main(string[] args) {
		string self = Process.GetCurrentProcess().MainModule.FileName;
		string record = Setting("RELAUNCH_FIXTURE_RECORD");
		if (args.Length == 3 && args[0] == "-update") {
			try {
				Process.GetProcessById(int.Parse(args[1])).WaitForExit();
			} catch (ArgumentException) {
			}
			Thread.Sleep(1000);
			ProcessStartInfo restart = new ProcessStartInfo(args[2], "-noupdate");
			restart.UseShellExecute = false;
			Process started = Process.Start(restart);
			File.WriteAllText(record + ".tmp", started.Id.ToString());
			File.Move(record + ".tmp", record);
			return 0;
		}
		if (args.Length == 1 && args[0] == "-noupdate") {
			Stopwatch alive = Stopwatch.StartNew();
			while (alive.ElapsedMilliseconds < 60000) {
				File.AppendAllText(
					record + ".beats", DateTime.UtcNow.ToFileTimeUtc() + "\\n");
				Thread.Sleep(100);
			}
			return 0;
		}
		ProcessStartInfo updater = new ProcessStartInfo(
			Path.Combine(Path.GetDirectoryName(self), "relaunch-updater.exe"),
			"-update " + Process.GetCurrentProcess().Id + " \\"" + self + "\\"");
		updater.UseShellExecute = false;
		Process.Start(updater);
		File.AppendAllText(
			Path.Combine(Setting("TDESKTOP_TEST_EVIDENCE_DIR"), "test_log.txt"),
			"TEST_COMPLETE\\n");
		return 0;
	}
}
"""


def compile_relaunching_client(debug):
	debug.mkdir(parents=True, exist_ok=True)
	source = debug / "relaunch-client.cs"
	source.write_text(RELAUNCHING_CLIENT_SOURCE, encoding="utf-8")
	exe = debug / "relaunch-client.exe"
	compiler = (
		Path(os.environ["SystemRoot"])
		/ "Microsoft.NET" / "Framework64" / "v4.0.30319" / "csc.exe"
	)
	subprocess.run(
		[str(compiler), "-nologo", f"-out:{exe}", str(source)],
		check=True,
	)
	updater = debug / "relaunch-updater.exe"
	shutil.copyfile(exe, updater)
	return exe, updater


def write_python_client(path, *arguments):
	command = subprocess.list2cmdline([sys.executable, "-I", *arguments])
	return write_fake_exe(path, (
		f"{command}\n"
		'echo "TEST_COMPLETE" >> "$TDESKTOP_TEST_EVIDENCE_DIR/test_log.txt"\n'
		"exit 0\n"
	), (
		f"{command}\n"
		'echo TEST_COMPLETE>>"%TDESKTOP_TEST_EVIDENCE_DIR%\\test_log.txt"\n'
		"exit /b 0\n"
	))


def owned_process(test, argv):
	process = subprocess.Popen(argv, stdout=subprocess.DEVNULL)

	def close():
		if process.poll() is None:
			process.kill()
		process.wait()

	test.addCleanup(close)
	return process


def start_burner(test, script, seconds, record, *, linger=None):
	argv = [sys.executable, "-I", str(script), str(seconds), str(record)]
	ready = Path(f"{record}.ready")
	if linger is not None:
		argv.append(str(linger))
		ready = Path(record)
	process = owned_process(test, argv)
	deadline = time.monotonic() + HOST_LOAD_FIXTURE_TIMEOUT
	while not ready.is_file():
		if process.poll() is not None or time.monotonic() > deadline:
			test.fail(f"burner {process.pid} never got ready: {process.poll()}")
		time.sleep(0.01)
	return process


def read_json(path):
	return json.loads(Path(path).read_text(encoding="utf-8"))


def read_burn_record(path):
	record = read_json(path)
	shared = getattr(time, "CLOCK_UPTIME_RAW", None)
	offset = 0.0 if shared is None else time.clock_gettime(shared) - time.monotonic()
	for key in ("start", "end"):
		if key in record:
			record[key] -= offset
	return record


def host_load_test_options(bound=30.0):
	return {
		"host_load": True,
		"host_load_threshold": 12.5 / os.cpu_count(),
		"host_load_hold": 0.5,
		"host_load_max": bound,
		"host_load_interval": 0.25,
	}


def host_load_series(result):
	series = {"wait": [], "trace": []}
	text = Path(result["host_load"]["samples_file"]).read_text(encoding="utf-8")
	for line in text.splitlines():
		sample = json.loads(line)
		series[sample.pop("phase")].append(sample)
	return series


def cpu_percent_within(work, start, end):
	# one thread spends at most its wall time outside the window
	overlap = max(0.0, min(work["end"], end) - max(work["start"], start))
	inside = work["cpu"] - (work["end"] - work["start"] - overlap)
	return 100 * inside / ((end - start) * os.cpu_count())


class ProcessScope:
	def __init__(self, announced=()):
		self.announced = [Path(path) for path in announced]
		self.real = (
			workspace.windows_process_snapshot
			if os.name == "nt"
			else workspace.macos_process_snapshot
		)
		self.announced_created = {}
		self.seen = {}

	def snapshot(self, size):
		size, records = self.real(size)
		return size, self.scoped(records)

	def macos_snapshot(self):
		records, _ = self.real()
		return self.scoped(records), None

	def scoped(self, records):
		root = os.getpid()
		kept = {root: records[root]}
		for path in self.announced:
			if not path.is_file():
				continue
			pid = read_json(path)["pid"]
			record = records.get(pid)
			if record is not None and self.announced_created.setdefault(
				pid, record["created"],
			) == record["created"]:
				kept[pid] = record
		grown = True
		while grown:
			grown = False
			for pid, record in records.items():
				parent = kept.get(record["parent_pid"])
				if (
					pid not in kept
					and parent is not None
					and parent["created"] <= record["created"]
				):
					kept[pid] = record
					grown = True
		self.seen.update(kept)
		return kept

	def installed(self):
		if os.name == "nt":
			return mock.patch.object(
				workspace, "windows_process_snapshot", side_effect=self.snapshot,
			)
		return mock.patch.object(
			workspace, "macos_process_snapshot", side_effect=self.macos_snapshot,
		)


class FakeClock:
	def __init__(self):
		self.now = 0.0
		self.sleeps = []

	def __call__(self):
		return self.now

	def sleep(self, seconds):
		self.sleeps.append(seconds)
		self.now += seconds


def unix_filetime(seconds):
	return workspace.FILETIME_UNIX_EPOCH_SECONDS * 10**7 + round(seconds * 10**7)


def fake_host_load_monitor(hold=2.0, bound=30.0, background_exe=None):
	with (
		mock.patch.object(
			workspace, "host_load_unsupported_reason", return_value=None,
		),
		mock.patch.object(workspace.os, "cpu_count", return_value=16),
	):
		return workspace.HostLoadMonitor({
			"hold_seconds": hold,
			"interval_seconds": 1.0,
			"max_seconds": bound,
			"threshold_percent": 6.25,
		}, background_exe)


def patch_monitor(name, side_effect=None):
	return mock.patch.object(
		workspace.HostLoadMonitor, name, autospec=True, side_effect=side_effect,
	)


def load_snapshots(pid, loads):
	cpu = 0
	step = 0
	while True:
		yield workspace.HOST_LOAD_SNAPSHOT_SIZE, {pid: {
			"cpu": cpu, "created": 1, "name": "other.exe", "parent_pid": 1,
		}}, None
		cpu += loads[min(step, len(loads) - 1)] * 10**7
		step += 1


class SourcePreparationTest(unittest.TestCase):
	def make_repo(self, path):
		git_repo(path)
		(path / "tracked.txt").write_text("base\n", encoding="utf-8")
		git(path, "add", "tracked.txt")
		git(path, "commit", "-m", "Create fixture")
		return path

	def add_module(self, source, dependency, name="dep space"):
		git(
			source, "-c", "protocol.file.allow=always", "submodule", "add",
			str(dependency), name,
		)
		git(source, "commit", "-am", "Record dependency")
		return source / name

	def test_linked_worktrees_are_ignored_only_by_source_checks(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			source = self.make_repo(root / "source")
			other = self.make_repo(root / "other")
			name = "nested space" if os.name == "nt" else "nested 'quote'\nleaf"
			for owner, name in ((source, name), (other, "other-linked")):
				linked = source / name
				git(owner, "worktree", "add", "--detach", str(linked))
				(linked / "tracked.txt").write_text("elsewhere\n", encoding="utf-8")
				(linked / "new.txt").write_text("preserve\n", encoding="utf-8")
				git(linked, "add", "tracked.txt")
			self.assertEqual(workspace.source_changed_paths(source), [])
			self.assertFalse(workspace.prepare_source(source))
			with self.assertRaises(workspace.WorkspaceError):
				workspace.ensure_clean(source, "AI workspace")
			(source / "ordinary.txt").write_text("stray\n", encoding="utf-8")
			(source / "tracked.txt").write_text("local\n", encoding="utf-8")
			self.assertEqual(
				workspace.source_changed_paths(source), ["ordinary.txt", "tracked.txt"],
			)
			with self.assertRaises(workspace.WorkspaceError):
				workspace.prepare_source(source)
			self.assertEqual((linked / "new.txt").read_text(), "preserve\n")
			self.assertEqual(git(linked, "diff", "--cached", "--name-only"), "tracked.txt")

	def test_unregistered_repositories_and_moved_worktrees_still_block(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			source = self.make_repo(root / "source")
			self.make_repo(source / "ordinary-repo")
			git(source, "worktree", "add", "--detach", str(source / "registered"))
			(source / "registered").rename(source / "moved")
			(source / "registered").mkdir()
			(source / "registered/file.txt").write_text("unregistered\n", encoding="utf-8")
			self.assertEqual(workspace.source_changed_paths(source), [
				"moved/", "ordinary-repo/", "registered/file.txt",
			])
			with self.assertRaises(workspace.WorkspaceError):
				workspace.prepare_source(source)

	@unittest.skipIf(os.name == "nt", "Requires unprivileged directory symlinks")
	def test_symlink_to_linked_worktree_is_not_ignored(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			source = self.make_repo(root / "source")
			linked = root / "linked"
			git(source, "worktree", "add", "--detach", str(linked))
			(source / "shortcut").symlink_to(linked, target_is_directory=True)
			self.assertEqual(workspace.source_changed_paths(source), ["shortcut"])

	def test_nested_module_worktree_does_not_make_parent_dirty(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			source = self.make_repo(root / "source")
			module = self.add_module(source, self.make_repo(root / "dependency"))
			linked = module / "nested worktree"
			git(module, "worktree", "add", "--detach", str(linked))
			(linked / "tracked.txt").write_text("elsewhere\n", encoding="utf-8")
			self.assertIn("dep space", workspace.literal_paths(
				source, "diff", "--name-only", "--ignore-submodules=none"
			))
			self.assertEqual(workspace.source_changed_paths(source), [])
			self.assertEqual(workspace.initialized_submodule_paths(source), ["dep space"])
			self.assertFalse(workspace.prepare_source(source))
			(module / "tracked.txt").write_text("owned overlay\n", encoding="utf-8")
			self.assertEqual(workspace.source_changed_paths(source), ["dep space"])
			with self.assertRaises(workspace.WorkspaceError):
				workspace.prepare_source(source)
			self.assertEqual((module / "tracked.txt").read_text(), "owned overlay\n")

	def test_preparation_updates_recursive_recorded_pins_without_following_remote(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			leaf = self.make_repo(root / "leaf")
			old_leaf = git(leaf, "rev-parse", "HEAD")
			(leaf / "tracked.txt").write_text("recorded\n", encoding="utf-8")
			git(leaf, "commit", "-am", "Recorded version")
			pinned_leaf = git(leaf, "rev-parse", "HEAD")
			dependency = self.make_repo(root / "dependency")
			old_dependency = git(dependency, "rev-parse", "HEAD")
			self.add_module(dependency, leaf, "nested leaf")
			pinned_dependency = git(dependency, "rev-parse", "HEAD")
			source = self.make_repo(root / "source")
			module = self.add_module(source, dependency)
			git(module, "checkout", "--detach", old_dependency)
			(source / "Telegram/build").mkdir(parents=True)
			git(leaf, "worktree", "add", "--detach", str(module / "scratch"), old_leaf)
			(leaf / "tracked.txt").write_text("remote tip\n", encoding="utf-8")
			git(leaf, "commit", "-am", "Newer remote version")
			source_tip = git(source, "rev-parse", "HEAD")
			with mock.patch.dict(os.environ, {"GIT_ALLOW_PROTOCOL": "file"}):
				result = run_command(
					workspace.command_source_prepare, source_root=str(source),
				)
				self.assertTrue(result["source_clean"])
				self.assertTrue(result["submodules_updated"])
				self.assertEqual(git(module, "rev-parse", "HEAD"), pinned_dependency)
				self.assertEqual(git(module / "nested leaf", "rev-parse", "HEAD"), pinned_leaf)
				git(module / "nested leaf", "checkout", "--detach", old_leaf)
				self.assertTrue(workspace.prepare_source(source))
				self.assertEqual(git(module / "nested leaf", "rev-parse", "HEAD"), pinned_leaf)
				self.assertFalse(workspace.prepare_source(source))
			self.assertEqual(git(source, "rev-parse", "HEAD"), source_tip)
			self.assertEqual((module / "scratch/tracked.txt").read_text(), "base\n")
			self.assertEqual(workspace.source_changed_paths(source), [])
			self.assertEqual(workspace.mismatched_submodules(source), [])

	def test_preparation_preserves_local_and_staged_changes_before_any_update(self):
		for kind in ("tracked", "untracked", "staged-module", "staged-gitlink", "staged-source"):
			with self.subTest(kind=kind), tempfile.TemporaryDirectory() as temporary:
				root = Path(temporary).resolve()
				dependency = self.make_repo(root / "dependency")
				old = git(dependency, "rev-parse", "HEAD")
				(dependency / "tracked.txt").write_text("new version\n", encoding="utf-8")
				git(dependency, "commit", "-am", "Advance dependency")
				source = self.make_repo(root / "source")
				module = self.add_module(source, dependency)
				git(module, "checkout", "--detach", old)
				if kind == "staged-gitlink":
					git(source, "add", "dep space")
				elif kind == "staged-source":
					(source / "tracked.txt").write_text("staged\n", encoding="utf-8")
					git(source, "add", "tracked.txt")
				else:
					name = "new.txt" if kind == "untracked" else "tracked.txt"
					(module / name).write_text("local edit\n", encoding="utf-8")
					if kind == "staged-module":
						git(module, "add", name)
				before = [git_bytes(p, "diff", "--binary", "HEAD") for p in (source, module)]
				indexes = [git_bytes(p, "ls-files", "--stage", "-z") for p in (source, module)]
				with self.assertRaises(workspace.WorkspaceError):
					workspace.prepare_source(source)
				self.assertEqual(git(module, "rev-parse", "HEAD"), old)
				self.assertEqual(before, [git_bytes(p, "diff", "--binary", "HEAD") for p in (source, module)])
				self.assertEqual(indexes, [git_bytes(p, "ls-files", "--stage", "-z") for p in (source, module)])
				if kind == "untracked":
					self.assertEqual((module / "new.txt").read_text(), "local edit\n")

	def test_registered_worktree_at_gitlink_path_is_never_updated(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			dependency = self.make_repo(root / "dependency")
			old = git(dependency, "rev-parse", "HEAD")
			(dependency / "tracked.txt").write_text("new version\n", encoding="utf-8")
			git(dependency, "commit", "-am", "Advance dependency")
			source = self.make_repo(root / "source")
			module = self.add_module(source, dependency)
			git(source, "submodule", "deinit", "-f", "--", "dep space")
			module.rmdir()
			git(dependency, "worktree", "add", "--detach", str(module), old)
			before = git_bytes(module, "ls-files", "--stage", "-z")
			self.assertTrue(workspace.is_linked_worktree(source, "dep space/"))
			with self.assertRaises(workspace.WorkspaceError):
				workspace.prepare_source(source)
			with self.assertRaises(workspace.WorkspaceError):
				workspace.initialized_submodule_paths(source)
			self.assertEqual(git(module, "rev-parse", "HEAD"), old)
			self.assertEqual(before, git_bytes(module, "ls-files", "--stage", "-z"))
			self.assertEqual((module / "tracked.txt").read_text(), "base\n")

	def test_submodule_target_cannot_enter_an_existing_linked_worktree(self):
		for kind in ("gitlink", "file", "ignored-file"):
			with self.subTest(kind=kind), tempfile.TemporaryDirectory() as temporary:
				root = Path(temporary).resolve()
				child = self.make_repo(root / "child")
				parent = self.make_repo(root / "parent")
				if kind == "ignored-file":
					(parent / ".gitignore").write_text("nested/\n", encoding="utf-8")
					git(parent, "add", ".gitignore")
					git(parent, "commit", "-m", "Ignore nested directory")
				old_parent = git(parent, "rev-parse", "HEAD")
				if kind == "gitlink":
					self.add_module(parent, child, "nested")
				else:
					(parent / "nested").mkdir()
					name = "tracked.txt" if kind == "ignored-file" else "addition.txt"
					(parent / "nested" / name).write_text("parent target\n", encoding="utf-8")
					git(parent, "add", "-f", "nested")
					git(parent, "commit", "-m", "Add target path")
				source = self.make_repo(root / "source")
				module = self.add_module(source, parent)
				git(module, "checkout", "--detach", old_parent)
				linked = module / "nested"
				if linked.exists():
					linked.rmdir()
				git(child, "worktree", "add", "--detach", str(linked))
				(linked / "tracked.txt").write_text("other owner's edit\n", encoding="utf-8")
				before = git_bytes(linked, "ls-files", "--stage", "-z")
				with self.assertRaises(workspace.WorkspaceError):
					workspace.prepare_source(source)
				self.assertEqual(git(module, "rev-parse", "HEAD"), old_parent)
				self.assertEqual(before, git_bytes(linked, "ls-files", "--stage", "-z"))
				self.assertEqual((linked / "tracked.txt").read_text(), "other owner's edit\n")
				self.assertFalse((linked / "addition.txt").exists())

	def test_preflight_is_read_only_and_fresh_baseline_updates_modules(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			source, slot, _, config = source_repo_with_task(root)
			dependency = self.make_repo(root / "dependency")
			old = git(dependency, "rev-parse", "HEAD")
			(dependency / "tracked.txt").write_text("new\n", encoding="utf-8")
			git(dependency, "commit", "-am", "Advance dependency")
			pinned = git(dependency, "rev-parse", "HEAD")
			module = self.add_module(source, dependency)
			git(module, "checkout", "--detach", old)
			with mock.patch.object(workspace, "task_action_config", return_value=(config, slot)):
				result = run_command(workspace.command_source_preflight, task=TASK_ID, exe=None)
				self.assertFalse(result["source_clean"])
				self.assertTrue(result["submodules_dirty"])
				self.assertEqual(git(module, "rev-parse", "HEAD"), old)
				run_command(workspace.command_source_begin, task=TASK_ID)
				self.assertEqual(git(module, "rev-parse", "HEAD"), pinned)

	def test_source_lifecycle_overlay_and_carry_checks_ignore_linked_worktree(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			source, slot, work, config = source_repo_with_task(root)
			linked = source / "tmp"
			git(source, "worktree", "add", "--detach", str(linked))
			(linked / "tracked.txt").write_text("other owner\n", encoding="utf-8")
			(work / "owned-paths.txt").write_text("tracked.txt\n", encoding="utf-8")
			with mock.patch.object(workspace, "task_action_config", return_value=(config, slot)):
				run_command(workspace.command_source_begin, task=TASK_ID)
				(source / "tracked.txt").write_text("retained\n", encoding="utf-8")
				preflight = run_command(workspace.command_source_preflight, task=TASK_ID, exe=None)
				self.assertEqual(preflight["dirty"], ["tracked.txt"])
				self.assertEqual(preflight["dirty_outside_owned"], [])
				run_command(
					workspace.command_source_commit, task=TASK_ID,
					subject="Correct recent search", mark_green=True,
				)
				self.assertNotIn("tmp", git(source, "ls-files").splitlines())
				(source / "tracked.txt").write_text("overlay\n", encoding="utf-8")
				(work / "test-overlay.paths").write_text("tracked.txt\n", encoding="utf-8")
				snapshot = workspace.source_worktree_snapshot(config, slot, TASK_ID)
				self.assertEqual(snapshot["owned_dirty_paths"], ["tracked.txt"])
				self.assertEqual(snapshot["outside_owned_paths"], [])
				run_command(workspace.command_overlay_save, task=TASK_ID, restore="run")
				run_command(workspace.command_overlay_apply, task=TASK_ID)
				run_command(workspace.command_overlay_save, task=TASK_ID, restore="run")
			workspace.ensure_source_clean(source)
			self.assertEqual((linked / "tracked.txt").read_text(), "other owner\n")


class MechanicsTest(unittest.TestCase):
	def test_git_children_get_long_paths_once_without_config(self):
		environment = {
			"GIT_CONFIG_COUNT": "1",
			"GIT_CONFIG_KEY_0": "user.name",
			"GIT_CONFIG_VALUE_0": "Test",
		}
		workspace.enable_git_long_paths(environment)
		workspace.enable_git_long_paths(environment)
		self.assertEqual(environment["GIT_CONFIG_COUNT"], "2")
		self.assertEqual(environment["GIT_CONFIG_KEY_1"], "core.longpaths")
		with tempfile.TemporaryDirectory() as directory:
			subprocess.run(["git", "init", "-q", directory], check=True)
			value = subprocess.run(
				["git", "-C", directory, "config", "core.longpaths"],
				stdout=subprocess.PIPE,
				text=True,
				env={**os.environ, **environment},
			)
			stored = subprocess.run(
				["git", "-C", directory, "config", "--local", "core.longpaths"],
				stdout=subprocess.PIPE,
				text=True,
			)
		self.assertEqual(value.stdout.strip(), "true")
		self.assertEqual(stored.returncode, 1)

	def test_build_lock_recovery_selects_only_exact_owned_processes(self):
		build = Path(
			"C:/Telegram/twin/out" if os.name == "nt" else "/Telegram/twin/out"
		)
		exe = build / "Debug/Telegram.exe"
		records = [
			{
				"pid": 10,
				"parent_pid": 1,
				"name": "cmake.exe",
				"executable": "C:/Tools/cmake.exe",
				"command_line": f"cmake --build {build.as_posix()}",
				"created": 1010,
			},
			{
				"pid": 11,
				"parent_pid": 10,
				"name": "cl.exe",
				"executable": "C:/Tools/cl.exe",
				"command_line": "cl @compile.rsp",
				"created": 1011,
			},
			{
				"pid": 12,
				"parent_pid": 1,
				"name": "mspdbsrv.exe",
				"executable": "C:/Tools/mspdbsrv.exe",
				"command_line": "mspdbsrv.exe",
				"created": 1012,
			},
			{
				"pid": 13,
				"parent_pid": 1,
				"name": "devenv.exe",
				"executable": "C:/Tools/devenv.exe",
				"command_line": "devenv.exe",
				"created": 1013,
			},
			{
				"pid": 14,
				"parent_pid": 1,
				"name": "Telegram.exe",
				"executable": str(exe),
				"command_line": str(exe),
				"created": 1014,
			},
			{
				"pid": 15,
				"parent_pid": 1,
				"name": "Telegram.exe",
				"executable": "C:/Users/test/Telegram Desktop/Telegram.exe",
				"command_line": "Telegram.exe",
				"created": 1015,
			},
		]
		with mock.patch.object(
			workspace,
			"process_sequence_number",
			create=True,
			side_effect=lambda pid, created: created,
		):
			selected = workspace.recoverable_build_processes(
				records,
				build,
				exe,
				{12: 1012, 13: 1013},
			)
		self.assertEqual(
			{process["pid"]: process["reason"] for process in selected},
			{
				10: "exact-build-tree-command",
				11: "verified-build-process-descendant",
				12: "direct-build-artifact-holder",
				14: "exact-checkout-executable",
			},
		)

	def test_build_lock_recovery_skips_another_build_trees_processes(self):
		build = Path(
			"C:/Telegram/twin/out" if os.name == "nt" else "/Telegram/twin/out"
		)
		root = build.as_posix()
		windows = root.replace("/", "\\")
		checkout = build.parent.as_posix()
		project = "Telegram/Telegram.vcxproj"
		commands = {
			20: f"MSBuild.exe {checkout}/out-timing/{project} -m",
			21: "cl.exe @compile.rsp",
			22: f'MSBuild.exe "{checkout}/out timing/{project}"',
			23: f"MSBuild.exe {root}/../out-timing/{project}",
			24: subprocess.list2cmdline([
				"cmake.exe",
				f"{checkout}/out\u00a0timing/{project}",
			]),
			25: subprocess.list2cmdline([
				"MSBuild.exe",
				f'/p:Note="{checkout}/out timing/{project}"',
			]),
			26: subprocess.list2cmdline([
				"cmake.exe",
				f"-DNOTE=built from {root}/Telegram",
			]),
			30: f"cmake.exe --build {root} --config Debug",
			31: f'MSBuild.exe "{root}/{project}"',
			32: f'link.exe @"{root}/Telegram/link.rsp"',
			33: f'cl.exe /Fo"{windows}\\Telegram\\Debug\\\\" /c',
			34: subprocess.list2cmdline([
				"cmake.exe",
				'-DNOTE=say "hi',
				f"-B{root}",
				f"-S{checkout}",
			]),
			35: f"link.exe {windows}\\Debug\\*.obj",
			40: subprocess.list2cmdline([
				"cmake.exe",
				f"-S{checkout}",
				f"-B{checkout}/out-timing",
				f"-DCMAKE_PREFIX_PATH={checkout}/out-timing"
				";D:/sdk/../../out/deps",
			]),
			41: "MSBuild.exe cmTC_1.vcxproj",
			42: subprocess.list2cmdline([
				"MSBuild.exe",
				f"{checkout}/out-timing/Telegram/gen/ui/Telegram.vcxproj",
				f"/p:OutDir={checkout}/out-timing/"
				",IntDir=../../../out/obj/",
			]),
			43: "cl.exe @compile.rsp",
			44: subprocess.list2cmdline([
				"MSBuild.exe",
				f"{checkout}/out-timing/Telegram/gen/ui/Telegram.vcxproj",
				f"/dl:{checkout}/out-timing/Central.dll"
				"*../../../out/Forward.dll",
			]),
			45: "cl.exe @compile.rsp",
			46: subprocess.list2cmdline([
				"cmake.exe",
				f"-S{checkout}",
				f"-B{checkout}/out-timing",
				f"-DCMAKE_PREFIX_PATH={root}/..;{checkout}/out-timing/deps",
			]),
			47: "MSBuild.exe ALL_BUILD.vcxproj",
			48: "cl.exe @compile.rsp",
		}
		records = [
			{
				"pid": pid,
				"parent_pid": {
					21: 20, 41: 40, 43: 42, 45: 44, 47: 46, 48: 47,
				}.get(pid, 1),
				"name": command_line.split()[0].casefold(),
				"executable": "C:/Tools/" + command_line.split()[0],
				"command_line": command_line,
				"created": 1000 + pid,
			}
			for pid, command_line in commands.items()
		]
		selected = workspace.recoverable_build_processes(
			records,
			build,
			build / "Debug/Telegram.exe",
			{},
		)
		self.assertEqual(
			{process["pid"]: process["reason"] for process in selected},
			{
				30: "exact-build-tree-command",
				31: "exact-build-tree-command",
				32: "exact-build-tree-command",
				33: "exact-build-tree-command",
				34: "exact-build-tree-command",
				35: "exact-build-tree-command",
			},
		)

	def test_build_lock_recovery_deletes_only_named_build_artifacts(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			source, _, _, _ = source_repo_with_task(root)
			build = source / "out"
			debug = build / "Debug"
			debug.mkdir(parents=True)
			(build / "CMakeCache.txt").write_text(
				f"CMAKE_HOME_DIRECTORY:INTERNAL={source}\n",
				encoding="utf-8",
			)
			exe = debug / "Telegram.exe"
			obj = build / "Telegram.dir" / "locked.obj"
			obj.parent.mkdir(parents=True)
			exe.write_bytes(b"exe")
			obj.write_bytes(b"obj")
			records = [
				{
					"pid": 21,
					"parent_pid": 1,
					"name": "Telegram.exe",
					"executable": str(exe),
					"command_line": str(exe),
					"created": 1021,
				},
				{
					"pid": 22,
					"parent_pid": 1,
					"name": "mspdbsrv.exe",
					"executable": "C:/Tools/mspdbsrv.exe",
					"command_line": "mspdbsrv.exe",
					"created": 1022,
				},
			]
			with (
				mock.patch.object(
					workspace,
					"processes_with_executable",
					return_value=[21],
				),
				mock.patch.object(
					workspace,
					"windows_process_snapshot",
					return_value=(0, {21: {"created": 1021}}),
				),
				mock.patch.object(
					workspace,
					"locking_process_ids",
					side_effect=[({22: 1022}, None), ({}, None)],
				),
				mock.patch.object(
					workspace,
					"windows_process_records",
					return_value=records,
				),
				mock.patch.object(
					workspace,
					"terminate_process_ids",
					side_effect=lambda processes: [
						{**process, "stopped": True, "error": None}
						for process in processes
					],
				) as terminate,
			):
				result = run_command(
					workspace.command_build_lock_recover,
					source_root=str(source),
					build_root=str(build),
					exe=str(exe),
					artifact=[str(exe), str(obj)],
					failed_log=None,
					wait=0,
				)
			self.assertTrue(result["safe_to_retry"])
			self.assertEqual(
				result["safety_basis"],
				"all-named-artifacts-deleted-or-absent",
			)
			self.assertEqual(result["exact_exe_killed"], [21])
			self.assertEqual(
				{Path(path) for path in result["deleted"]},
				{exe, obj},
			)
			self.assertFalse(exe.exists())
			self.assertFalse(obj.exists())
			self.assertEqual(
				[
					{process["pid"] for process in call.args[0]}
					for call in terminate.call_args_list
				],
				[{21}, {22}],
			)

	def test_build_lock_recovery_rejects_artifact_outside_build_tree(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, _, _, _ = source_repo_with_task(root)
			build = source / "out"
			debug = build / "Debug"
			debug.mkdir(parents=True)
			(build / "CMakeCache.txt").write_text(
				f"CMAKE_HOME_DIRECTORY:INTERNAL={source}\n",
				encoding="utf-8",
			)
			exe = debug / "Telegram.exe"
			exe.write_bytes(b"exe")
			outside = source / "Telegram" / "outside.obj"
			outside.write_bytes(b"obj")
			with self.assertRaisesRegex(
				workspace.WorkspaceError,
				"outside the build root",
			):
				run_command(
					workspace.command_build_lock_recover,
					source_root=str(source),
					build_root=str(build),
					exe=str(exe),
					artifact=[str(outside)],
					failed_log=None,
					wait=0,
				)

	def failed_build_tree(self, root):
		source, _, _, _ = source_repo_with_task(root)
		build = source / "out"
		project = build / "Telegram" / "Telegram.vcxproj"
		library = build / "Telegram" / "lib_widget_sandbox.vcxproj"
		project.parent.mkdir(parents=True)
		(build / "CMakeCache.txt").write_text(
			f"CMAKE_HOME_DIRECTORY:INTERNAL={source}\n",
			encoding="utf-8",
		)
		code = source / "Telegram" / "SourceFiles"
		tree = SimpleNamespace(
			source=source,
			build=build,
			project=project,
			library=library,
			exe=build / "Debug" / "Telegram.exe",
			watch=code / "test" / "test_widget_host.cpp",
			runtime=code / "tgw" / "tgw_runtime.cpp",
			unrelated=code / "tgw" / "tgw_bridge.cpp",
			escaped=code / "tgw" / "tgw_escaped.cpp",
			header=source / "Telegram" / "ThirdParty" / "widget_host.h",
			host=source / "Telegram" / "ThirdParty" / "widget_host.cpp",
			outside=source / "Telegram" / "outside.obj",
		)
		debug = build / "Telegram" / "Telegram.dir" / "Debug"
		release = build / "Telegram" / "Telegram.dir" / "Release"
		library_debug = build / "Telegram" / "lib_widget_sandbox.dir" / "Debug"
		tree.watch_obj = debug / "test_widget_host.obj"
		tree.runtime_obj = debug / "tgw_runtime.obj"
		tree.unrelated_obj = debug / "tgw_bridge.obj"
		tree.release_obj = release / "test_widget_host.obj"
		tree.host_obj = library_debug / "widget_host.obj"
		for path in (
			tree.exe,
			tree.watch,
			tree.runtime,
			tree.unrelated,
			tree.escaped,
			tree.header,
			tree.host,
			tree.outside,
			tree.watch_obj,
			tree.runtime_obj,
			tree.unrelated_obj,
			tree.release_obj,
			tree.host_obj,
		):
			path.parent.mkdir(parents=True, exist_ok=True)
			path.write_bytes(b"x")
		items = {
			debug / "Telegram.tlog": [
				(tree.watch, tree.watch_obj),
				(tree.runtime, tree.runtime_obj),
				(tree.unrelated, tree.unrelated_obj),
				(tree.escaped, tree.outside),
			],
			release / "Telegram.tlog": [(tree.watch, tree.release_obj)],
			library_debug / "lib_widg.F284E820.tlog": [(tree.host, tree.host_obj)],
		}
		for directory, rows in items.items():
			directory.mkdir(parents=True)
			(directory / "Cl.items.tlog").write_text(
				"".join(f"{item};{output}\n" for item, output in rows),
				encoding="utf-8",
			)
		return tree

	def test_build_lock_recovery_deletes_failed_compile_objects(self):
		with tempfile.TemporaryDirectory() as temporary:
			tree = self.failed_build_tree(Path(temporary).resolve())
			relative = "../../Telegram/SourceFiles"
			first = tree.build / "first.log"
			first.write_text(
				f"{tree.watch}(1,1): error C3859: Failed to create virtual"
				f" memory for PCH [{tree.project}]\n"
				"  tgw_runtime.cpp\n"
				f"  (compiling source file '{relative}/test/test_widget_host.cpp')\n"
				f"{tree.watch}(1,1): error C1076: compiler limit: internal"
				f" heap limit reached [{tree.project}]\n"
				f"  (compiling source file '{relative}/test/test_widget_host.cpp')\n"
				f"{tree.header}(12,5): error C2065: 'value': undeclared"
				f" identifier [{tree.project}]\n"
				f"  (compiling source file '{relative}/tgw/tgw_runtime.cpp')\n"
				f"{tree.header}(14,1): warning C4100: 'unused': unreferenced"
				f" parameter [{tree.project}]\n"
				f"  (compiling source file '{relative}/tgw/tgw_bridge.cpp')\n"
				f"{tree.unrelated}(3,1): warning C4996: 'old': deprecated"
				f" [{tree.project}]\n"
				f"LINK : fatal error LNK1104: cannot open file '{tree.exe}'"
				f" [{tree.project}]\n"
				f"{tree.unrelated}(1,1): error MSB6006: \"CL.exe\" exited with"
				f" code 2. [{tree.project}]\n"
				"cl : command line error D8016: '/ZI' and '/Gy-' command-line"
				f" options are incompatible [{tree.project}]\n",
				encoding="utf-8",
			)
			second = tree.build / "second.log"
			second.write_text(
				f"{tree.watch}(1,1): error C3859: Failed to create virtual"
				f" memory for PCH [{tree.project}]\n"
				f"{tree.host}(40,1): fatal error C1004: unexpected end-of-file"
				f" found [{tree.library}]",
				encoding="utf-8",
			)
			with (
				mock.patch.object(
					workspace,
					"processes_with_executable",
					return_value=[],
				),
				mock.patch.object(
					workspace,
					"locking_process_ids",
					side_effect=[({}, None), ({}, None)],
				),
				mock.patch.object(
					workspace,
					"windows_process_records",
					return_value=[],
				),
				mock.patch.object(
					workspace,
					"terminate_process_ids",
					return_value=[],
				),
			):
				result = run_command(
					workspace.command_build_lock_recover,
					source_root=str(tree.source),
					build_root=str(tree.build),
					exe=str(tree.exe),
					artifact=[str(tree.exe)],
					failed_log=[str(first), str(second), str(first)],
					wait=0,
				)
			self.assertTrue(result["safe_to_retry"])
			self.assertEqual(
				[Path(path) for path in result["failed_logs"]],
				[first, second, first],
			)
			self.assertEqual(
				[Path(path) for path in result["failed_sources"]],
				[tree.watch, tree.runtime, tree.host],
			)
			self.assertEqual(
				[Path(path) for path in result["artifacts"]],
				[tree.exe, tree.watch_obj, tree.runtime_obj, tree.host_obj],
			)
			self.assertEqual(
				{Path(path) for path in result["deleted"]},
				{tree.exe, tree.watch_obj, tree.runtime_obj, tree.host_obj},
			)
			for path in (tree.unrelated_obj, tree.release_obj, tree.outside):
				self.assertTrue(path.is_file())

	def test_build_lock_recovery_takes_attribution_from_the_error_stream(self):
		with tempfile.TemporaryDirectory() as temporary:
			tree = self.failed_build_tree(Path(temporary).resolve())
			relative = "../../Telegram/SourceFiles"
			log = tree.build / "failed.log"
			log.write_text(
				f"2>{tree.watch}(1,1): error C3859: Failed to create virtual"
				f" memory for PCH [{tree.project}]\n"
				f"3>  (compiling source file '{relative}/tgw/tgw_bridge.cpp')\n"
				f"2>  (compiling source file '{relative}/test/test_widget_host.cpp')\n"
				f"     1>{tree.header}(12,5): error C2065: 'value': undeclared"
				f" identifier [{tree.project}]\n"
				f"         (compiling source file '{relative}/tgw/tgw_runtime.cpp')\n",
				encoding="utf-8",
			)
			with (
				mock.patch.object(
					workspace,
					"processes_with_executable",
					return_value=[],
				),
				mock.patch.object(
					workspace,
					"locking_process_ids",
					side_effect=[({}, None), ({}, None)],
				),
				mock.patch.object(
					workspace,
					"windows_process_records",
					return_value=[],
				),
				mock.patch.object(
					workspace,
					"terminate_process_ids",
					return_value=[],
				),
			):
				result = run_command(
					workspace.command_build_lock_recover,
					source_root=str(tree.source),
					build_root=str(tree.build),
					exe=str(tree.exe),
					artifact=None,
					failed_log=[str(log)],
					wait=0,
				)
			self.assertTrue(result["safe_to_retry"])
			self.assertEqual(
				[Path(path) for path in result["failed_sources"]],
				[tree.watch, tree.runtime],
			)
			self.assertEqual(
				{Path(path) for path in result["deleted"]},
				{tree.watch_obj, tree.runtime_obj},
			)
			for path in (tree.exe, tree.unrelated_obj, tree.host_obj):
				self.assertTrue(path.is_file())

	def test_build_lock_recovery_rejects_unresolved_failed_build_before_mutation(self):
		with tempfile.TemporaryDirectory() as temporary:
			tree = self.failed_build_tree(Path(temporary).resolve())
			log = tree.build / "failed.log"
			outside_project = tree.source / "Telegram" / "Outside.vcxproj"
			debug = tree.watch_obj.parent
			untraced = tree.build / "Telegram" / "lib_untraced.vcxproj"
			uncompiled = tree.watch.parents[1] / "mtproto" / "session_engine.cpp"
			cache = tree.build / "CMakeCache.txt"
			configured = cache.read_text(encoding="utf-8")
			cases = {
				"neither": (None, "--artifact or --failed-log"),
				"missing": ("", "log not found"),
				"unassigned": (
					f"{tree.header}(12,5): error C2065: 'value': undeclared"
					f" identifier [{tree.project}]\n"
					"  tgw_runtime.cpp\n"
					"  (compiling source file '../../Telegram/SourceFiles/tgw/"
					"tgw_runtime.cpp')\n",
					"not attributed",
				),
				"contradictory": (
					f"{tree.runtime}(1,1): error C3859: Failed to create virtual"
					f" memory for PCH [{tree.project}]\n"
					f"{tree.watch}(1,1): error C3859: Failed to create virtual"
					f" memory for PCH [{tree.project}]\n"
					"  (compiling source file '../../Telegram/SourceFiles/tgw/"
					"tgw_runtime.cpp')\n"
					"  (compiling source file '../../Telegram/SourceFiles/test/"
					"test_widget_host.cpp')\n",
					"attributed to another source",
				),
				"other stream": (
					f"2>{tree.header}(12,5): error C2065: 'value': undeclared"
					f" identifier [{tree.project}]\n"
					"3>  (compiling source file '../../Telegram/SourceFiles/tgw/"
					"tgw_runtime.cpp')\n",
					"not attributed",
				),
				"unrecognized": (
					f"{tree.watch}(1,1): error C3859: Failed to create virtual"
					" memory for PCH\n",
					"Unrecognized compile error",
				),
				"untraced project": (
					f"{tree.source / 'Telegram' / 'untraced.cpp'}(1,1): error"
					f" C3859: Failed to create virtual memory for PCH"
					f" [{untraced}]\n",
					"No Debug compile item",
				),
				"unreadable subfolder": (
					f"{uncompiled}(9,10): fatal error C1083: Cannot open include"
					" file: 'mtproto_engine.h': No such file or directory"
					f" [{tree.project}]\n",
					"No Debug compile item",
				),
				"short layout": (
					f"{uncompiled}(9,10): fatal error C1083: Cannot open include"
					" file: 'mtproto_engine.h': No such file or directory"
					f" [{tree.project}]\n",
					"No Debug compile item",
				),
				"outside project": (
					f"{tree.watch}(1,1): error C3859: Failed to create virtual"
					f" memory for PCH [{outside_project}]\n",
					"project is outside the build root",
				),
				"outside object": (
					f"{tree.escaped}(1,1): error C3859: Failed to create virtual"
					f" memory for PCH [{tree.project}]\n",
					"artifact is outside the build root",
				),
				"utf-16": (
					f"{tree.watch}(1,1): error C3859: Failed to create virtual"
					f" memory for PCH [{tree.project}]\n".encode("utf-16"),
					"not UTF-8 text",
				),
			}
			objects = {
				"unreadable subfolder": debug / "mtproto" / "session_engine.obj",
				"short layout": tree.project.parent / ".o" / "5a6b7c8d.obj",
			}
			if sys.platform == "win32":
				import _winapi

				redirected = tree.build / "Telegram" / "lib_redirected.vcxproj"
				link = redirected.with_name("lib_redirected.dir") / "Debug" / "link"
				link.parent.mkdir(parents=True)
				elsewhere = tree.build / "elsewhere"
				elsewhere.mkdir()
				_winapi.CreateJunction(str(elsewhere), str(link))
				cases["redirected subfolder"] = (
					f"{uncompiled}(1,1): error C3859: Failed to create virtual"
					f" memory for PCH [{redirected}]\n",
					"No Debug compile item",
				)
				objects["redirected subfolder"] = elsewhere / "session_engine.obj"
			blocked = {"unreadable subfolder": debug / "mtproto"}
			layouts = {"short layout": "CMAKE_INTERMEDIATE_DIR_STRATEGY:STRING=Short\n"}
			listing = os.scandir

			def scandir(path="."):
				if Path(path) == blocked.get(name):
					raise PermissionError(f"Permission denied: {path}")
				return listing(path)

			for name, (content, message) in cases.items():
				with self.subTest(case=name):
					log.unlink(missing_ok=True)
					if isinstance(content, bytes):
						log.write_bytes(content)
					elif content:
						log.write_text(content, encoding="utf-8")
					cache.write_text(
						configured + layouts.get(name, ""), encoding="utf-8",
					)
					possible = objects.get(name)
					if possible is not None:
						possible.parent.mkdir(exist_ok=True)
						possible.write_bytes(b"x")
					with (
						mock.patch.object(os, "scandir", side_effect=scandir),
						mock.patch.object(
							workspace,
							"kill_processes_with_executable",
						) as kill,
						mock.patch.object(
							workspace,
							"processes_with_executable",
						) as executables,
						mock.patch.object(
							workspace,
							"windows_process_snapshot",
						) as snapshot,
						mock.patch.object(
							workspace,
							"locking_process_ids",
						) as holders,
						mock.patch.object(
							workspace,
							"terminate_process_ids",
						) as terminate,
						self.assertRaisesRegex(workspace.WorkspaceError, message),
					):
						run_command(
							workspace.command_build_lock_recover,
							source_root=str(tree.source),
							build_root=str(tree.build),
							exe=str(tree.exe),
							artifact=None,
							failed_log=None if content is None else [str(log)],
							wait=0,
						)
					kill.assert_not_called()
					executables.assert_not_called()
					snapshot.assert_not_called()
					holders.assert_not_called()
					terminate.assert_not_called()
					for path in (
						tree.exe,
						tree.watch_obj,
						tree.runtime_obj,
						tree.host_obj,
						tree.outside,
					):
						self.assertTrue(path.is_file())
					if possible is not None:
						self.assertTrue(possible.is_file())
						possible.unlink()
			if sys.platform == "win32":
				link.rmdir()

	def test_build_lock_recovery_deletes_nothing_for_a_unit_that_never_compiled(self):
		with tempfile.TemporaryDirectory() as temporary:
			tree = self.failed_build_tree(Path(temporary).resolve())
			uncompiled = tree.watch.parents[1] / "mtproto" / "session_engine.cpp"
			log = tree.build / "failed.log"
			log.write_text(
				f"{tree.watch}(1,1): error C3859: Failed to create virtual"
				f" memory for PCH [{tree.project}]\n"
				f"{uncompiled}(9,10): fatal error C1083: Cannot open include"
				" file: 'mtproto_engine.h': No such file or directory"
				f" [{tree.project}]\n",
				encoding="utf-8",
			)
			with (
				mock.patch.object(
					workspace,
					"processes_with_executable",
					return_value=[],
				),
				mock.patch.object(
					workspace,
					"locking_process_ids",
					side_effect=[({}, None), ({}, None)],
				),
				mock.patch.object(
					workspace,
					"windows_process_records",
					return_value=[],
				),
				mock.patch.object(
					workspace,
					"terminate_process_ids",
					return_value=[],
				),
			):
				result = run_command(
					workspace.command_build_lock_recover,
					source_root=str(tree.source),
					build_root=str(tree.build),
					exe=str(tree.exe),
					artifact=None,
					failed_log=[str(log)],
					wait=0,
				)
			self.assertTrue(result["safe_to_retry"])
			self.assertEqual(
				[Path(path) for path in result["failed_sources"]],
				[tree.watch, uncompiled],
			)
			self.assertEqual(
				[Path(path) for path in result["uncompiled_sources"]],
				[uncompiled],
			)
			self.assertEqual(
				[Path(path) for path in result["artifacts"]],
				[tree.watch_obj],
			)
			self.assertEqual(
				[Path(path) for path in result["deleted"]],
				[tree.watch_obj],
			)
			for path in (
				tree.exe,
				tree.runtime_obj,
				tree.unrelated_obj,
				tree.release_obj,
				tree.host_obj,
				tree.outside,
			):
				self.assertTrue(path.is_file())

	def test_build_lock_recovery_handles_failed_unit_without_debug_item(self):
		for case, has_log, has_old in (
			("no entry in the items log", True, True),
			("no items log and no object", False, False),
			("no items log and an old object", False, True),
		):
			with (
				self.subTest(case=case),
				tempfile.TemporaryDirectory() as temporary,
			):
				tree = self.failed_build_tree(Path(temporary).resolve())
				unit = tree.watch.parents[1] / "mtproto" / "session_engine.cpp"
				project = (
					tree.project
					if has_log
					else tree.project.with_name("lib_new.vcxproj")
				)
				debug = project.parent / f"{project.stem}.dir" / "Debug"
				old = [
					debug / "session_engine.obj",
					debug / "SourceFiles" / "mtproto" / "Session_Engine.CPP.obj",
				] if has_old else []
				kept = [
					debug / "session_engine_other.obj",
					debug.with_name("Release") / "session_engine.obj",
					tree.host_obj.with_name("session_engine.obj"),
					tree.exe.with_name("session_engine.obj"),
				]
				for path in (*old, *kept):
					path.parent.mkdir(parents=True, exist_ok=True)
					path.write_bytes(b"x")
				self.assertEqual(
					len(list(debug.glob("*.tlog/Cl.items.tlog"))),
					1 if has_log else 0,
				)
				log = tree.build / "failed.log"
				log.write_text(
					f"{unit}(1,1): error C3859: Failed to create virtual"
					f" memory for PCH [{project}]\n",
					encoding="utf-8",
				)
				with (
					mock.patch.object(
						workspace,
						"processes_with_executable",
						return_value=[],
					),
					mock.patch.object(
						workspace,
						"locking_process_ids",
						side_effect=[({}, None), ({}, None)],
					),
					mock.patch.object(
						workspace,
						"windows_process_records",
						return_value=[],
					),
					mock.patch.object(
						workspace,
						"terminate_process_ids",
						return_value=[],
					),
				):
					result = run_command(
						workspace.command_build_lock_recover,
						source_root=str(tree.source),
						build_root=str(tree.build),
						exe=str(tree.exe),
						artifact=None,
						failed_log=[str(log)],
						wait=0,
					)
				self.assertTrue(result["safe_to_retry"])
				self.assertCountEqual(
					[Path(path) for path in result["deleted"]],
					old,
				)
				self.assertEqual(
					[Path(path) for path in result["failed_sources"]],
					[unit],
				)
				self.assertEqual(
					[Path(path) for path in result["uncompiled_sources"]],
					[] if has_old else [unit],
				)
				for path in old:
					self.assertFalse(path.exists())
				for path in (
					*kept,
					tree.exe,
					tree.watch_obj,
					tree.runtime_obj,
					tree.unrelated_obj,
					tree.release_obj,
					tree.host_obj,
				):
					self.assertTrue(path.is_file())

	def test_build_lock_recovery_stops_only_the_processes_it_identified(self):
		with tempfile.TemporaryDirectory() as temporary:
			source = Path(temporary).resolve() / "source"
			build = source / "out"
			exe = build / "Debug" / "Telegram.exe"
			obj = build / "Telegram.dir" / "locked.obj"
			for path in (exe, obj):
				path.parent.mkdir(parents=True)
				path.write_bytes(b"x")
			(build / "CMakeCache.txt").write_text(
				f"CMAKE_HOME_DIRECTORY:INTERNAL={source}\n",
				encoding="utf-8",
			)
			started = 134_100_000_000_000_000
			records = [
				{
					"pid": 200,
					"parent_pid": 1,
					"name": "mspdbsrv.exe",
					"executable": "C:/Tools/mspdbsrv.exe",
					"command_line": "mspdbsrv.exe",
					"created": started + 1,
				},
				{
					"pid": 210,
					"parent_pid": 1,
					"name": "link.exe",
					"executable": "C:/Tools/link.exe",
					"command_line": "link.exe @link.rsp",
					"created": started + 2,
				},
				{
					"pid": 300,
					"parent_pid": 1,
					"name": "cmake.exe",
					"executable": "C:/Tools/cmake.exe",
					"command_line": subprocess.list2cmdline(
						["cmake.exe", "--build", build.as_posix()],
					),
					"created": started + 3,
				},
				{
					"pid": 301,
					"parent_pid": 300,
					"name": "cl.exe",
					"executable": "C:/Tools/cl.exe",
					"command_line": "cl.exe @compile.rsp",
					"created": started + 4,
				},
			]
			natives = {
				100: (0x2C4, started + (1 << 32)),
				200: (0x2C8, started + 60_000_000),
				210: (0x2CC, started + 2),
				300: (0x2D0, started + 60_000_001),
				301: (0x2D4, started + 60_000_002),
			}
			handles = dict(natives.values())

			def process_times(handle, creation, *others):
				creation.dwHighDateTime = handles[handle] >> 32
				creation.dwLowDateTime = handles[handle] & 0xFFFFFFFF
				return 1

			kernel32 = SimpleNamespace(
				OpenProcess=mock.Mock(
					side_effect=lambda access, inherit, pid: natives[pid][0],
				),
				GetProcessTimes=mock.Mock(side_effect=process_times),
				TerminateProcess=mock.Mock(return_value=1),
				CloseHandle=mock.Mock(return_value=1),
			)
			bare_stops = []

			def run(argv, **kwargs):
				self.assertEqual(argv[:2], ["taskkill", "/PID"])
				bare_stops.append(int(argv[2]))
				return subprocess.CompletedProcess(argv, 0, "", "")

			with (
				mock.patch.object(workspace, "source_root", return_value=source),
				mock.patch.object(
					workspace, "processes_with_executable", return_value=[100],
				),
				mock.patch.object(
					workspace,
					"windows_process_snapshot",
					return_value=(0, {100: {"created": started}}),
				),
				mock.patch.object(
					workspace,
					"process_sequence_number",
					create=True,
					side_effect=lambda pid, created: created,
				),
				mock.patch.object(
					workspace.os,
					"kill",
					side_effect=lambda pid, number: bare_stops.append(pid),
				),
				mock.patch.object(workspace.subprocess, "run", side_effect=run),
				mock.patch.object(
					workspace,
					"locking_process_ids",
					side_effect=[
						({200: started + 1, 210: started + 2}, None),
						({}, None),
					],
				),
				mock.patch.object(
					workspace, "windows_process_records", return_value=records,
				),
				mock.patch.object(
					ctypes, "WinDLL", create=True, return_value=kernel32,
				),
			):
				result = run_command(
					workspace.command_build_lock_recover,
					source_root=str(source),
					build_root=str(build),
					exe=str(exe),
					artifact=[str(exe), str(obj)],
					failed_log=None,
					wait=0,
				)
			self.assertEqual(bare_stops, [])
			opened = [call.args[2] for call in kernel32.OpenProcess.call_args_list]
			closed = [call.args[0] for call in kernel32.CloseHandle.call_args_list]
			self.assertEqual(sorted(opened), [100, 200, 210, 300, 301])
			self.assertEqual(sorted(closed), sorted(handles))
			self.assertEqual(
				kernel32.TerminateProcess.call_args_list, [mock.call(0x2CC, 1)],
			)
			mismatch = "the pid belongs to another process now"
			self.assertEqual(result["stopped_processes"][0], {
				"pid": 100,
				"created": started,
				"reason": "exact-checkout-executable",
				"stopped": False,
				"error": mismatch,
			})
			self.assertEqual(
				{
					process["pid"]: (
						process["reason"], process["stopped"], process["error"],
					)
					for process in result["stopped_processes"]
				},
				{
					100: ("exact-checkout-executable", False, mismatch),
					200: ("direct-build-artifact-holder", False, mismatch),
					210: ("direct-build-artifact-holder", True, None),
					300: ("exact-build-tree-command", False, mismatch),
					301: ("verified-build-process-descendant", False, mismatch),
				},
			)
			self.assertEqual(result["exact_exe_killed"], [])

	def test_build_lock_recovery_retries_a_client_born_during_its_query(self):
		secret = "fixture-only-secret"
		with tempfile.TemporaryDirectory() as temporary:
			source = Path(temporary).resolve() / "source"
			build = source / "out"
			exe = build / "Debug" / "Telegram.exe"
			exe.parent.mkdir(parents=True)
			(build / "CMakeCache.txt").write_text(
				f"CMAKE_HOME_DIRECTORY:INTERNAL={source}\n",
				encoding="utf-8",
			)
			records = [
				{
					"pid": 300,
					"parent_pid": 1,
					"name": "Telegram.exe",
					"executable": str(exe),
					"command_line": f'"{exe}" -- tg://socks?pass={secret}',
					"created": 1300,
				},
				{
					"pid": 304,
					"parent_pid": 300,
					"name": "MSBuild.exe",
					"executable": "C:/Tools/MSBuild.exe",
					"command_line": subprocess.list2cmdline([
						"MSBuild.exe",
						(source / "other-out" / "Telegram.vcxproj").as_posix(),
					]),
					"created": 1304,
				},
			]
			client = {300: {"created": 1300}}
			stops = []

			def stop(processes):
				stops.extend(process["pid"] for process in processes)
				return [
					{**process, "stopped": True, "error": None}
					for process in processes
				]

			def kill(pids):
				stops.extend(pids)
				return pids

			for snapshots, killed in (
				([{}, client, client, client], [300]),
				([{}, client, {}, client], []),
			):
				stops.clear()
				exe.write_bytes(b"x")
				with (
					mock.patch.object(
						workspace,
						"source_root",
						return_value=source,
					),
					mock.patch.object(
						workspace,
						"processes_with_executable",
						return_value=[300],
					),
					mock.patch.object(
						workspace,
						"windows_process_snapshot",
						side_effect=[(0, snapshot) for snapshot in snapshots],
					),
					mock.patch.object(
						workspace,
						"kill_process_ids",
						side_effect=kill,
					),
					mock.patch.object(
						workspace,
						"locking_process_ids",
						return_value=({}, None),
					),
					mock.patch.object(
						workspace,
						"windows_process_records",
						return_value=records,
					),
					mock.patch.object(
						workspace,
						"process_sequence_number",
						create=True,
						side_effect=lambda pid, created: created,
					),
					mock.patch.object(
						workspace,
						"terminate_process_ids",
						side_effect=stop,
					),
				):
					result = run_command(
						workspace.command_build_lock_recover,
						source_root=str(source),
						build_root=str(build),
						exe=str(exe),
						artifact=[str(exe)],
						failed_log=None,
						wait=0,
					)
				self.assertEqual(stops, killed)
				self.assertEqual(result["exact_exe_killed"], killed)
				self.assertEqual(result["stopped_processes"], [])
				self.assertNotIn(secret, json.dumps(result))

	def test_build_lock_recovery_reports_an_unverified_client_only_as_a_holder(self):
		secret = "fixture-only-secret"
		with tempfile.TemporaryDirectory() as temporary:
			source = Path(temporary).resolve() / "source"
			build = source / "out"
			exe = build / "Debug" / "Telegram.exe"
			exe.parent.mkdir(parents=True)
			exe.write_bytes(b"x")
			(build / "CMakeCache.txt").write_text(
				f"CMAKE_HOME_DIRECTORY:INTERNAL={source}\n",
				encoding="utf-8",
			)
			records = [
				{
					"pid": 300,
					"parent_pid": 1,
					"name": "Telegram.exe",
					"executable": str(exe),
					"command_line": f'"{exe}" -- tg://socks?pass={secret}',
					"created": 1300,
				},
				{
					"pid": 304,
					"parent_pid": 300,
					"name": "MSBuild.exe",
					"executable": "C:/Tools/MSBuild.exe",
					"command_line": subprocess.list2cmdline([
						"MSBuild.exe",
						(source / "other-out" / "Telegram.vcxproj").as_posix(),
					]),
					"created": 1304,
				},
				{
					"pid": 800,
					"parent_pid": 1,
					"name": "cmake.exe",
					"executable": "C:/Tools/cmake.exe",
					"command_line": subprocess.list2cmdline(
						["cmake.exe", "--build", build.as_posix()],
					),
					"created": 1800,
				},
			]
			client = (0, {300: {"created": 1300}})
			stops = []

			def stop(processes):
				stops.extend(process["pid"] for process in processes)
				return [
					{**process, "stopped": True, "error": None}
					for process in processes
				]

			def kill(pids):
				stops.extend(pids)
				return pids

			output = io.StringIO()
			with (
				mock.patch.object(workspace, "source_root", return_value=source),
				mock.patch.object(
					workspace,
					"processes_with_executable",
					side_effect=[[300], []],
				),
				mock.patch.object(
					workspace,
					"windows_process_snapshot",
					side_effect=[(0, {}), MemoryError(), client, client],
				) as snapshots,
				mock.patch.object(workspace, "kill_process_ids", side_effect=kill),
				mock.patch.object(
					workspace,
					"locking_process_ids",
					return_value=({300: 1300}, None),
				),
				mock.patch.object(
					workspace,
					"windows_process_records",
					return_value=records,
				),
				mock.patch.object(
					workspace,
					"process_sequence_number",
					create=True,
					side_effect=lambda pid, created: created,
				),
				mock.patch.object(
					workspace,
					"terminate_process_ids",
					side_effect=stop,
				),
				mock.patch.object(
					Path,
					"unlink",
					side_effect=PermissionError("held"),
				),
				mock.patch.object(workspace.time, "sleep"),
				contextlib.redirect_stdout(output),
				self.assertRaises(SystemExit) as exited,
			):
				workspace.command_build_lock_recover(SimpleNamespace(
					source_root=str(source),
					build_root=str(build),
					exe=str(exe),
					artifact=[str(exe)],
					failed_log=None,
					wait=0,
				))
			result = json.loads(output.getvalue())
			self.assertEqual(exited.exception.code, 2)
			self.assertEqual(stops, [800])
			self.assertEqual(result["exact_exe_killed"], [])
			self.assertEqual(
				[process["pid"] for process in result["stopped_processes"]],
				[800],
			)
			self.assertEqual(result["remaining_holders"], [{
				"pid": 300,
				"parent_pid": None,
				"name": "",
				"executable": "",
				"command_line": "",
				"created": 1300,
			}])
			self.assertNotIn(secret, output.getvalue())
			self.assertEqual(snapshots.call_count, 4)

	def test_build_lock_recovery_takes_a_holder_only_by_its_start_time(self):
		build = Path(
			"C:/Telegram/twin/out" if os.name == "nt" else "/Telegram/twin/out"
		)
		records = [
			{
				"pid": 20,
				"parent_pid": 1,
				"name": "mspdbsrv.exe",
				"executable": "C:/Tools/mspdbsrv.exe",
				"command_line": "mspdbsrv.exe",
				"created": 1020,
			},
			{
				"pid": 21,
				"parent_pid": 1,
				"name": "link.exe",
				"executable": "C:/Tools/link.exe",
				"command_line": "link.exe @link.rsp",
				"created": 1021,
			},
		]
		selected = workspace.recoverable_build_processes(
			records,
			build,
			build / "Debug/Telegram.exe",
			{20: 1020, 21: 1003},
		)
		self.assertEqual(
			{process["pid"]: process["reason"] for process in selected},
			{20: "direct-build-artifact-holder"},
		)

	def test_build_lock_recovery_takes_a_descendant_only_after_its_parent(self):
		build = Path(
			"C:/Telegram/twin/out" if os.name == "nt" else "/Telegram/twin/out"
		)
		records = [{
			"pid": 30,
			"parent_pid": 1,
			"name": "cmake.exe",
			"executable": "C:/Tools/cmake.exe",
			"command_line": f"cmake --build {build.as_posix()}",
			"created": 1030,
		}]
		for pid, created in ((31, 1029), (32, 1031), (33, 1032), (34, 1033)):
			records.append({
				"pid": pid,
				"parent_pid": 30,
				"name": "cl.exe",
				"executable": "C:/Tools/cl.exe",
				"command_line": "cl @compile.rsp",
				"created": created,
			})
		sequences = {
			(30, 1030): 500,
			(31, 1029): 499,
			(32, 1031): 501,
			(33, 1032): 498,
		}
		with mock.patch.object(
			workspace,
			"process_sequence_number",
			create=True,
			side_effect=lambda pid, created: sequences.get((pid, created)),
		):
			selected = workspace.recoverable_build_processes(
				records,
				build,
				build / "Debug/Telegram.exe",
				{},
			)
		self.assertEqual(
			{process["pid"]: process["reason"] for process in selected},
			{
				30: "exact-build-tree-command",
				32: "verified-build-process-descendant",
			},
		)

	def test_build_lock_recovery_records_only_identities_held_through_the_query(self):
		rows = [
			{
				"ProcessId": pid,
				"ParentProcessId": 4,
				"Name": "cl.exe",
				"ExecutablePath": "C:\\Tools\\cl.exe",
				"CommandLine": f"cl.exe @{pid}.rsp",
			}
			for pid in (50, 51, 52, 53)
		]
		snapshots = [
			{50: {"created": 1050}, 51: {"created": 1051}, 53: {"created": 1053}},
			{50: {"created": 1050}, 51: {"created": 1061}, 52: {"created": 1062}},
		]
		events = []

		def snapshot(size):
			events.append("snapshot")
			return size, snapshots.pop(0)

		def run(argv, **kwargs):
			events.append(argv[0])
			output = base64.b64encode(json.dumps(rows).encode("utf-8")).decode()
			return subprocess.CompletedProcess(argv, 0, output, "")

		with (
			mock.patch.object(workspace.sys, "platform", "win32"),
			mock.patch.object(
				workspace, "windows_process_snapshot", side_effect=snapshot,
			),
			mock.patch.object(workspace.subprocess, "run", side_effect=run),
		):
			records = workspace.windows_process_records()
		self.assertEqual(records, [{
			"pid": 50,
			"parent_pid": 4,
			"name": "cl.exe",
			"executable": "C:\\Tools\\cl.exe",
			"command_line": "cl.exe @50.rsp",
			"created": 1050,
		}])
		self.assertEqual(events, ["snapshot", "powershell", "snapshot"])

	@needs_windows
	def test_build_lock_recovery_stops_a_live_holder_by_its_identity(self):
		temporary = tempfile.TemporaryDirectory()
		self.addCleanup(temporary.cleanup)
		root = Path(temporary.name).resolve()
		script = root / "lock_holder.py"
		script.write_text(LOCK_HOLDER_SCRIPT, encoding="utf-8")
		held = root / "locked.obj"
		ready = root / "lock_holder.json"
		child = owned_process(self, [
			getattr(sys, "_base_executable", sys.executable),
			"-I",
			str(script),
			str(held),
			str(ready),
			str(3 * HOST_LOAD_FIXTURE_TIMEOUT),
		])
		deadline = time.monotonic() + HOST_LOAD_FIXTURE_TIMEOUT
		while not ready.is_file():
			if child.poll() is not None or time.monotonic() > deadline:
				self.fail(f"holder {child.pid} never got ready: {child.poll()}")
			time.sleep(0.01)
		self.assertEqual(read_json(ready)["pid"], child.pid)
		self.assertIsNone(child.poll())
		holders, error = workspace.locking_process_ids([held])
		records = {
			record["pid"]: record
			for record in workspace.windows_process_records()
		}
		self.assertIsNone(error)
		self.assertIn(child.pid, records)
		self.assertIn(os.getpid(), records)
		record = records[child.pid]
		own = records[os.getpid()]
		self.assertEqual(holders.get(child.pid), record["created"])
		older = workspace.process_sequence_number(own["pid"], own["created"])
		newer = workspace.process_sequence_number(child.pid, record["created"])
		self.assertIsInstance(older, int)
		self.assertIsInstance(newer, int)
		self.assertLess(older, newer)
		self.assertIsNone(
			workspace.process_sequence_number(child.pid, record["created"] + 1)
		)
		skipped = workspace.terminate_process_ids([
			{**record, "created": record["created"] + 1},
		])
		self.assertFalse(skipped[0]["stopped"])
		self.assertTrue(skipped[0]["error"])
		self.assertIsNone(child.poll())
		stopped = workspace.terminate_process_ids([record])
		self.assertEqual(stopped, [{**record, "stopped": True, "error": None}])
		self.assertEqual(child.wait(timeout=HOST_LOAD_FIXTURE_TIMEOUT), 1)

	def test_parse_env_values_requires_name_value_pairs(self):
		self.assertEqual(
			workspace.parse_env_values(["A=1", "B=x=y"]),
			{"A": "1", "B": "x=y"},
		)
		with self.assertRaises(workspace.WorkspaceError):
			workspace.parse_env_values(["NOVALUE"])
		with self.assertRaises(workspace.WorkspaceError):
			workspace.parse_env_values(["=x"])

	def test_setup_test_account_lifecycle(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			live = root / workspace.PORTABLE_LIVE
			real = root / workspace.PORTABLE_REAL
			golden = root / workspace.PORTABLE_GOLDEN

			with self.assertRaisesRegex(workspace.WorkspaceError, "golden"):
				workspace.setup_test_account(root)

			(golden / "tdata").mkdir(parents=True)
			(golden / "tdata" / "key_data").write_text("golden\n", encoding="utf-8")
			self.assertEqual(workspace.setup_test_account(root), "fresh-copy")
			self.assertTrue((live / workspace.PORTABLE_MARKER).is_file())
			self.assertTrue((golden / "tdata" / "key_data").is_file())

			self.assertEqual(
				workspace.setup_test_account(root),
				"reused-marked-live",
			)

			(live / workspace.PORTABLE_MARKER).unlink()
			(live / "tdata" / "user_file").write_text("mine\n", encoding="utf-8")
			self.assertEqual(workspace.setup_test_account(root), "preserved-real")
			self.assertTrue((real / "tdata" / "user_file").is_file())
			self.assertTrue((live / workspace.PORTABLE_MARKER).is_file())
			self.assertFalse((live / "tdata" / "user_file").exists())

			(live / workspace.PORTABLE_MARKER).unlink()
			self.assertEqual(
				workspace.setup_test_account(root),
				"replaced-manual-live",
			)
			self.assertTrue((real / "tdata" / "user_file").is_file())

			self.assertEqual(
				workspace.reset_broken_test_account(root),
				"fresh-copy",
			)
			(live / workspace.PORTABLE_MARKER).unlink()
			with self.assertRaisesRegex(workspace.WorkspaceError, "unmarked"):
				workspace.reset_broken_test_account(root)

	def test_reset_without_golden_folder_keeps_live_copy(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			live = root / workspace.PORTABLE_LIVE
			golden = root / workspace.PORTABLE_GOLDEN
			files = {
				"tdata/key_data": b"live\n",
				"test_fixture_obligations/pending.json": b"{}\n",
				workspace.PORTABLE_MARKER: b"1\n",
			}
			for name, data in files.items():
				path = live / name
				path.parent.mkdir(parents=True, exist_ok=True)
				path.write_bytes(data)
			with self.assertRaises(workspace.WorkspaceError) as refused:
				workspace.reset_broken_test_account(root)
			self.assertEqual(
				str(refused.exception),
				f"Missing golden test account: {golden}",
			)
			self.assertEqual({
				path.relative_to(live).as_posix(): path.read_bytes()
				for path in live.rglob("*") if path.is_file()
			}, files)

	def test_test_run_reports_complete_markers(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_complete_markers_exe(debug / "Telegram")
			result = run_test_run(exe, root / "run1", env=["EXTRA_FLAG=1"])
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["verdict_hint"], "complete")
			self.assertTrue(result["test_complete"])
			self.assertEqual(result["exit_code"], 0)
			self.assertEqual(result["account"], "fresh-copy")
			self.assertEqual(result["markers"]["pass"], ["row painted"])
			self.assertEqual(result["markers"]["screenshots"], [
				"/tmp/fake.png",
				str(Path(result["run_dir"]) / "screenshots" / "fake shot.png"),
			])
			self.assertFalse(result["crash_report_fresh"])

	def test_test_run_redirects_the_launch_for_a_portable_root(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			sandbox = make_portable_root(root / "sandbox")
			exe = write_argv_recording_exe(debug / "Telegram")

			isolated_dir = root / "run1"
			isolated = run_test_run(
				exe, isolated_dir, portable_root=str(sandbox),
			)
			live = sandbox / workspace.PORTABLE_LIVE
			self.assertTrue(isolated["test_complete"])
			self.assertEqual(isolated["account"], "fresh-copy")
			self.assertEqual(
				read_argv(isolated_dir),
				["-testagent", "-noupdate", "-workdir", str(live)],
			)
			self.assertEqual(isolated["portable_root"], str(sandbox))
			self.assertEqual(isolated["workdir"], str(live))
			self.assertEqual(
				isolated["golden_root"],
				str(debug / workspace.PORTABLE_GOLDEN),
			)
			self.assertTrue((live / workspace.PORTABLE_MARKER).is_file())
			self.assertFalse((debug / workspace.PORTABLE_LIVE).exists())

			default_dir = root / "run2"
			default = run_test_run(exe, default_dir)
			self.assertTrue(default["test_complete"])
			self.assertEqual(
				read_argv(default_dir),
				["-testagent", "-noupdate"],
			)
			self.assertEqual(default["portable_root"], str(debug))
			self.assertIsNone(default["workdir"])
			self.assertEqual(
				default["golden_root"],
				str(debug / workspace.PORTABLE_GOLDEN),
			)
			self.assertTrue((
				debug / workspace.PORTABLE_LIVE / workspace.PORTABLE_MARKER
			).is_file())

	def test_test_run_launches_without_activation_by_default(self):
		variable = workspace.LAUNCH_ACTIVATION_VARIABLE
		for inherited in (None, ""):
			with (
				self.subTest(inherited=inherited),
				tempfile.TemporaryDirectory() as temporary,
				mock.patch.dict(os.environ),
			):
				os.environ.pop(variable, None)
				if inherited is not None:
					os.environ[variable] = inherited
				root = Path(temporary).resolve()
				debug = make_portable_root(root)
				exe = write_argv_recording_exe(
					debug / "Telegram",
					env_names=(variable, "EXTRA_FLAG"),
				)
				run_dir = root / "run1"
				result = run_test_run(exe, run_dir, env=["EXTRA_FLAG=1"])
				self.assertEqual(
					read_recorded_env(run_dir),
					{variable: "1", "EXTRA_FLAG": "1"},
				)
				self.assertEqual(
					read_argv(run_dir),
					["-testagent", "-noupdate"],
				)
				self.assertEqual(result["launch_activation"], "suppressed")
				self.assertEqual(result["verdict_hint"], "complete")

	def test_test_run_window_selection(self):
		variable = "TDESKTOP_TEST_WINDOW"
		for options, expected in (
			({"window": "native"}, "native"),
			({"window": "hidden"}, "hidden"),
			({"activate": True}, "native"),
		):
			with self.subTest(options=options), tempfile.TemporaryDirectory() as temporary:
				root = Path(temporary).resolve()
				debug = make_portable_root(root)
				exe = write_argv_recording_exe(
					debug / "Telegram",
					env_names=(variable, workspace.LAUNCH_ACTIVATION_VARIABLE),
				)
				run_dir = root / "run1"
				run_test_run(exe, run_dir, **options)
				self.assertEqual(read_recorded_env(run_dir), {
					variable: expected,
					workspace.LAUNCH_ACTIVATION_VARIABLE: (
						None if options.get("activate") else "1"
					),
				})

	def test_test_run_activate_lets_the_launch_activate_the_client(self):
		variable = workspace.LAUNCH_ACTIVATION_VARIABLE
		for inherited in (None, "1"):
			with (
				self.subTest(inherited=inherited),
				tempfile.TemporaryDirectory() as temporary,
				mock.patch.dict(os.environ),
			):
				os.environ.pop(variable, None)
				if inherited is not None:
					os.environ[variable] = inherited
				root = Path(temporary).resolve()
				debug = make_portable_root(root)
				exe = write_argv_recording_exe(
					debug / "Telegram",
					env_names=(variable, "EXTRA_FLAG"),
				)
				run_dir = root / "run1"
				result = run_test_run(
					exe, run_dir, activate=True, env=["EXTRA_FLAG=1"],
				)
				self.assertEqual(
					read_recorded_env(run_dir),
					{variable: None, "EXTRA_FLAG": "1"},
				)
				self.assertEqual(
					read_argv(run_dir),
					["-testagent", "-noupdate"],
				)
				self.assertEqual(result["launch_activation"], "allowed")

	def test_test_run_refuses_an_env_that_sets_the_activation_variable(self):
		variable = workspace.LAUNCH_ACTIVATION_VARIABLE
		for overrides in (
			{"env": [f"{variable}=1"]},
			{"activate": True, "env": [f"{variable}="]},
		):
			with (
				self.subTest(overrides=overrides),
				tempfile.TemporaryDirectory() as temporary,
			):
				root = Path(temporary)
				debug = make_portable_root(root)
				exe = write_complete_markers_exe(debug / "Telegram")
				run_dir = root / "run1"
				with self.assertRaisesRegex(workspace.WorkspaceError, "--env"):
					run_test_run(exe, run_dir, **overrides)
				self.assertFalse(run_dir.exists())
				self.assertFalse((debug / workspace.PORTABLE_LIVE).exists())

	def test_background_launch_bundle_needs_macos_and_the_bundle_executable(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			bundle = root / "Telegram.app"
			contents = bundle / "Contents"
			main = contents / "MacOS" / "Telegram"
			other = contents / "MacOS" / "Updater"
			outside = contents / "Resources" / "Telegram"
			bare = root / "Telegram"
			for path in (main, other, outside, bare):
				path.parent.mkdir(parents=True, exist_ok=True)
				path.write_bytes(b"")
			(contents / "Info.plist").write_bytes(
				plistlib.dumps({"CFBundleExecutable": "Telegram"})
			)
			self.assertEqual(
				workspace.background_launch_bundle(main, platform="darwin"),
				bundle,
			)
			for exe, platform in (
				(other, "darwin"),
				(outside, "darwin"),
				(bare, "darwin"),
				(main, "linux"),
				(main, "win32"),
			):
				with self.subTest(
					exe=exe.relative_to(root).as_posix(),
					platform=platform,
				):
					self.assertIsNone(
						workspace.background_launch_bundle(exe, platform=platform)
					)

	def test_test_run_launches_a_macos_bundle_in_the_background(self):
		variable = workspace.LAUNCH_ACTIVATION_VARIABLE
		for isolated, inherited in (
			(False, None),
			(False, ""),
			(True, None),
			(True, ""),
		):
			with (
				self.subTest(isolated=isolated, inherited=inherited),
				tempfile.TemporaryDirectory() as temporary,
				mock.patch.dict(os.environ),
			):
				os.environ.pop(variable, None)
				if inherited is not None:
					os.environ[variable] = inherited
				root = Path(temporary).resolve()
				debug = make_portable_root(root)
				bundle = debug / "Telegram.app"
				exe = write_argv_recording_exe(
					bundle / "Contents" / "MacOS" / "Telegram",
					env_names=(variable, "EXTRA_FLAG"),
				)
				launcher = write_argv_recording_exe(
					root / "open",
					env_names=(variable, "EXTRA_FLAG"),
				)
				run_dir = root / "run1"
				run_dir.mkdir()
				stdout_path = run_dir / "app_stdout.txt"
				stderr_path = run_dir / "app_stderr.txt"
				stdout_path.write_text("stale stdout\n", encoding="utf-8")
				stderr_path.write_text("stale stderr\n", encoding="utf-8")
				overrides = {"env": ["EXTRA_FLAG=1"]}
				launch_args = ["-testagent", "-noupdate"]
				if isolated:
					sandbox = make_portable_root(root / "sandbox")
					overrides["portable_root"] = str(sandbox)
					launch_args += [
						"-workdir",
						str(sandbox / workspace.PORTABLE_LIVE),
					]
				with patched_background_launch(bundle, launcher):
					result = run_test_run(exe, run_dir, **overrides)
				self.assertEqual(read_argv(run_dir), [
					"-g", "-n", "-W", "-a", str(bundle),
					"--stdout", str(stdout_path), "--stderr", str(stderr_path),
					"--args", *launch_args,
				])
				self.assertEqual(
					read_recorded_env(run_dir),
					{variable: "1", "EXTRA_FLAG": "1"},
				)
				self.assertEqual(result["launch_method"], "background")
				self.assertIsNone(result["exit_code"])
				self.assertEqual(result["launcher_exit_code"], 0)
				self.assertEqual(result["launch_activation"], "suppressed")
				self.assertEqual(result["verdict_hint"], "complete")
				self.assertEqual(stdout_path.read_bytes(), b"")
				self.assertEqual(stderr_path.read_bytes(), b"")
				self.assertTrue((run_dir / "launcher_output.txt").is_file())

	@needs_macos
	def test_test_run_launches_a_signed_copy_without_a_dock_icon(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			bundle, exe = make_signed_bundle(debug)
			copy = debug / "Telegram-test-run-hidden.app"
			copied = copy / "Contents" / "MacOS" / "Telegram"
			helper = Path("Contents", "Helpers", "Helper")
			launcher = write_argv_recording_exe(root / "open")
			original = bundle_files(bundle)
			runs = []

			def run(launched, **options):
				run_dir = root / f"run{len(runs)}"
				runs.append(run_dir)
				with mock.patch.object(workspace, "MACOS_OPEN_TOOL", str(launcher)):
					result = run_test_run(exe, run_dir, **options)
				self.assertEqual(result["launch_method"], "background")
				self.assertEqual(result["exe"], str(exe))
				portable = options.get("portable_root")
				self.assertEqual(result["portable_root"], str(portable or debug))
				self.assertEqual(result["launched_exe"], str(
					launched / "Contents" / "MacOS" / "Telegram"
				))
				argv = read_argv(run_dir)
				self.assertEqual(argv[:5], ["-g", "-n", "-W", "-a", str(launched)])
				self.assertEqual(argv[argv.index("-noupdate") + 1:], [
					"-workdir", str(portable / workspace.PORTABLE_LIVE),
				] if portable else [])

			run(bundle, window="native")
			run(bundle, env=["TDESKTOP_TEST_WINDOW=native"])
			with mock.patch.dict(os.environ, {"TDESKTOP_TEST_WINDOW": "native"}):
				run(bundle)
			activated = run_test_run(exe, root / "activated", activate=True)
			self.assertEqual(activated["launch_method"], "exec")
			self.assertEqual(activated["launched_exe"], str(exe))
			self.assertFalse(copy.exists())

			run(copy)
			self.assertEqual(bundle_files(bundle), original)
			info = workspace.bundle_info(copy)
			self.assertIs(info.pop("LSUIElement"), True)
			info.pop(workspace.HIDDEN_COPY_SOURCE)
			self.assertEqual(info, workspace.bundle_info(bundle))
			self.assertEqual(signed_facts(copy), signed_facts(bundle))
			self.assertEqual(
				(copy / helper).read_bytes(), (bundle / helper).read_bytes(),
			)
			subprocess.run(
				["/usr/bin/codesign", "--verify", "--deep", "--strict", str(copy)],
				check=True,
			)

			made = copied.stat().st_ino
			run(copy, window="hidden", portable_root=make_portable_root(root / "other"))
			self.assertEqual(copied.stat().st_ino, made)

			sign_fixture(compile_c_fixture(
				bundle / helper, "int main(void) { return 7; }\n",
			))
			run(copy)
			self.assertNotEqual(copied.stat().st_ino, made)
			self.assertEqual(
				(copy / helper).read_bytes(), (bundle / helper).read_bytes(),
			)

			(bundle / helper).chmod(0o500)
			run(copy)
			self.assertEqual(stat.S_IMODE((copy / helper).stat().st_mode), 0o500)

			shutil.rmtree(copy)
			subprocess.run(
				["/usr/bin/codesign", "--remove-signature", str(bundle)], check=True,
			)
			run(copy)
			self.assertEqual(signed_facts(copy)[0], "Identifier=com.example.TestRunFixture")

			shutil.rmtree(copy)
			(bundle / "Contents" / "Info.plist").write_bytes(plistlib.dumps({
				**workspace.bundle_info(bundle), "LSUIElement": True,
			}))
			sign_fixture(bundle)
			original = bundle_files(bundle)
			run(bundle)
			self.assertEqual(bundle_files(bundle), original)
			self.assertFalse(copy.exists())

	@needs_macos
	def test_test_run_launches_nothing_without_a_hidden_copy(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			launcher = write_argv_recording_exe(root / "open")
			certified = write_fake_exe(
				root / "codesign",
				'echo "Executable=/code object is not signed at all" >&2\n'
				'echo "Signature size=9012" >&2\n',
				"",
			)

			def refused(name, exe, expected, tool=workspace.MACOS_CODESIGN_TOOL):
				with (
					self.subTest(name),
					mock.patch.object(workspace, "MACOS_OPEN_TOOL", str(launcher)),
					mock.patch.object(workspace, "MACOS_CODESIGN_TOOL", str(tool)),
				):
					with self.assertRaisesRegex(workspace.WorkspaceError, expected):
						run_test_run(exe, root / name)
					self.assertFalse((root / name / "argv.txt").exists())

			_, sandboxed = make_signed_bundle(
				make_portable_root(root / "store"), "com.apple.security.app-sandbox",
			)
			refused("sandboxed", sandboxed, "Set LSUIElement")
			bundle, exe = make_signed_bundle(make_portable_root(root / "own"))
			refused("certified", exe, "Set LSUIElement", certified)
			helper = bundle / "Contents" / "Helpers" / "Helper"
			subprocess.run(
				["/usr/bin/codesign", "--remove-signature", str(helper)], check=True,
			)
			refused("unsigned helper", exe, "codesign exited with 1")
			copy = workspace.hidden_copy_of(bundle)
			self.assertFalse(copy.exists())
			sign_fixture(helper)
			self.assertEqual(workspace.hidden_launch_bundle(bundle), copy)
			self.assertFalse(copy.with_suffix(".partial").exists())

	@needs_macos
	def test_the_hidden_copy_signs_an_unsigned_crash_handler(self):
		with tempfile.TemporaryDirectory() as temporary:
			bundle, _ = make_signed_bundle(Path(temporary).resolve() / "out")
			helpers = Path("Contents", "Helpers")
			handler = helpers / "crashpad_handler"
			compile_c_fixture(bundle / handler, SLEEPER_SOURCE)
			subprocess.run(
				["/usr/bin/codesign", "--remove-signature", str(bundle / handler)],
				check=True,
			)
			original = bundle_files(bundle)
			copy = workspace.hidden_launch_bundle(bundle)
			self.assertEqual(copy, workspace.hidden_copy_of(bundle))
			subprocess.run(
				["/usr/bin/codesign", "--verify", "--deep", "--strict", str(copy)],
				check=True,
			)
			self.assertEqual(
				(copy / helpers / "Helper").read_bytes(),
				(bundle / helpers / "Helper").read_bytes(),
			)
			self.assertEqual(bundle_files(bundle), original)

			sign_fixture(bundle / handler)
			self.assertEqual(workspace.hidden_launch_bundle(bundle), copy)
			self.assertEqual(
				(copy / handler).read_bytes(), (bundle / handler).read_bytes(),
			)

	@needs_macos
	def test_test_cleanup_ends_and_deletes_the_hidden_copy(self):
		with tempfile.TemporaryDirectory() as temporary:
			debug = Path(temporary).resolve() / "out"
			bundle, exe = make_signed_bundle(debug)
			copy = workspace.hidden_launch_bundle(bundle)
			copy.with_suffix(".partial").mkdir()
			(debug / "Telegram-hidden.app").mkdir()
			sleeper = owned_process(
				self, [str(copy / "Contents" / "MacOS" / "Telegram"), "60"],
			)
			kept = run_command(
				workspace.command_test_cleanup, exe=str(exe), delete_exe=False,
			)
			self.assertEqual(kept["killed"], [sleeper.pid])
			self.assertEqual(sleeper.wait(timeout=60), -signal.SIGKILL)
			self.assertIs(kept["deleted_copy"], False)
			self.assertTrue(copy.is_dir())
			deleted = run_command(
				workspace.command_test_cleanup, exe=str(exe), delete_exe=True,
			)
			self.assertIs(deleted["deleted_copy"], True)
			self.assertIs(deleted["deleted_exe"], True)
			self.assertEqual(
				{path.name for path in debug.glob("*.*")},
				{"Telegram.app", "Telegram-hidden.app", "fixture.entitlements"},
			)

	def test_test_run_activate_keeps_the_direct_launch_for_a_macos_bundle(self):
		variable = workspace.LAUNCH_ACTIVATION_VARIABLE
		with (
			tempfile.TemporaryDirectory() as temporary,
			mock.patch.dict(os.environ),
		):
			os.environ.pop(variable, None)
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			bundle = debug / "Telegram.app"
			exe = write_argv_recording_exe(
				bundle / "Contents" / "MacOS" / "Telegram",
				env_names=(variable, "EXTRA_FLAG"),
			)
			launcher = write_argv_recording_exe(
				root / "open",
				env_names=(variable, "EXTRA_FLAG"),
			)
			run_dir = root / "run1"
			with patched_background_launch(bundle, launcher):
				result = run_test_run(
					exe, run_dir, activate=True, env=["EXTRA_FLAG=1"],
				)
			self.assertEqual(read_argv(run_dir), ["-testagent", "-noupdate"])
			self.assertEqual(
				read_recorded_env(run_dir),
				{variable: None, "EXTRA_FLAG": "1"},
			)
			self.assertEqual(result["launch_method"], "exec")
			self.assertEqual(result["exit_code"], 0)
			self.assertIsNone(result["launcher_exit_code"])
			self.assertEqual(result["launch_activation"], "allowed")
			self.assertFalse((run_dir / "launcher_output.txt").exists())

	def test_test_run_reports_a_failed_background_launch(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			bundle = debug / "Telegram.app"
			exe = write_complete_markers_exe(
				bundle / "Contents" / "MacOS" / "Telegram",
			)
			launcher = write_fake_exe(root / "open", "exit 3\n", "exit /b 3\n")
			with patched_background_launch(bundle, launcher):
				result = run_test_run(exe, root / "run1")
			self.assertEqual(result["launch_method"], "background")
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["launcher_exit_code"], 3)
			self.assertIsNone(result["exit_code"])
			self.assertEqual(result["death_signals"], [])
			self.assertEqual(result["verdict_hint"], "died-without-complete")

	def test_test_run_ends_a_background_client_by_path(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			bundle = debug / "Telegram.app"
			exe = write_complete_markers_exe(
				bundle / "Contents" / "MacOS" / "Telegram",
			)
			launcher = write_fake_exe(
				root / "open", "sleep 30\n", ":loop\ngoto loop\n",
			)
			with (
				patched_background_launch(bundle, launcher),
				mock.patch.object(
					workspace,
					"kill_processes_with_executable",
					side_effect=[[], [4242]],
				) as kill,
			):
				result = run_test_run(
					exe, root / "run1", deadline=2.0, quiet=30.0,
				)
			self.assertEqual(result["outcome"], "deadline-killed")
			self.assertIsNone(result["launcher_exit_code"])
			self.assertEqual(
				kill.call_args_list,
				[mock.call(exe), mock.call(exe)],
			)
			self.assertEqual(result["stragglers_killed"], [])
			self.assertEqual(result["stragglers_killed_after"], [4242])

	def test_test_run_ends_a_background_client_when_interrupted(self):
		def interrupt():
			raise KeyboardInterrupt

		def terminate():
			signal.getsignal(signal.SIGTERM)(signal.SIGTERM, None)

		previous = signal.signal(signal.SIGTERM, signal.SIG_DFL)
		self.addCleanup(signal.signal, signal.SIGTERM, previous)
		real_popen = subprocess.Popen
		for stop, expected, args in (
			(interrupt, KeyboardInterrupt, ()),
			(terminate, SystemExit, (128 + signal.SIGTERM,)),
		):
			with (
				self.subTest(stop=stop.__name__),
				tempfile.TemporaryDirectory() as temporary,
			):
				root = Path(temporary).resolve()
				debug = make_portable_root(root)
				bundle = debug / "Telegram.app"
				exe = write_complete_markers_exe(
					bundle / "Contents" / "MacOS" / "Telegram",
				)
				launcher = write_fake_exe(
					root / "open", "exec sleep 30\n", ":loop\ngoto loop\n",
				)
				events = []
				launched = []

				def popen(*popen_args, **popen_kwargs):
					launched.append(real_popen(*popen_args, **popen_kwargs))
					return launched[-1]

				def kill(path):
					events.append(("kill", path))
					return []

				def sleep(seconds):
					events.append("poll")
					stop()

				try:
					with (
						patched_background_launch(bundle, launcher),
						mock.patch.object(
							workspace,
							"console_input_reading",
							return_value=(0.0, {}),
						),
						mock.patch.object(
							workspace,
							"kill_processes_with_executable",
							side_effect=kill,
						),
						mock.patch.object(
							workspace.subprocess, "Popen", side_effect=popen,
						),
						mock.patch.object(
							workspace.time, "sleep", side_effect=sleep,
						),
						self.assertRaises(expected) as raised,
					):
						run_test_run(exe, root / "run1")
				finally:
					for process in launched:
						if process.poll() is None:
							process.kill()
						process.wait()
				self.assertEqual(raised.exception.args, args)
				self.assertEqual(
					[process.args[0] for process in launched],
					[str(launcher)],
				)
				self.assertEqual(events, [("kill", exe), "poll", ("kill", exe)])
				self.assertEqual(
					signal.getsignal(signal.SIGTERM), signal.SIG_DFL,
				)

	def test_keep_relaunched_clients_tells_relaunches_from_stragglers(self):
		exe = Path("/synthetic/out/Debug/Telegram.exe")
		clock = FakeClock()
		clock.now = 1010.0
		reads = []

		def identities(path):
			reads.append(path)
			listed = {}
			if clock.now <= 1010.5:
				listed[11] = 990.0
			if clock.now <= 1011.5:
				listed[21] = 1009.8
			if clock.now >= 1011.0:
				listed[22] = 1010.6
			return [
				{
					"pid": pid,
					"created": unix_filetime(started),
					"reason": "exact-checkout-executable",
				}
				for pid, started in listed.items()
			], set(listed)

		with (
			mock.patch.object(
				workspace, "executable_process_identities", side_effect=identities,
			),
			mock.patch.object(
				workspace,
				"terminate_process_ids",
				side_effect=lambda processes: [
					{**process, "stopped": True, "error": None}
					for process in processes
				],
			) as terminate,
			mock.patch.object(
				workspace, "kill_processes_with_executable", return_value=[22],
			) as kill,
		):
			stragglers, report = workspace.keep_relaunched_clients(
				exe, 1000.0, 1010.0, 3.0, clock=clock, sleep=clock.sleep,
			)
		self.assertEqual(stragglers, [11])
		self.assertEqual(
			[
				[process["pid"] for process in call.args[0]]
				for call in terminate.call_args_list
			],
			[[11]],
		)
		self.assertEqual(kill.call_args_list, [mock.call(exe)])
		self.assertEqual(report, {
			"bound_seconds": 3.0,
			"clients": [
				{"exited_by_itself": True, "pid": 21, "started_seconds": -0.2},
				{"exited_by_itself": False, "pid": 22, "started_seconds": 0.6},
			],
			"ended_at_bound": [22],
		})
		self.assertEqual(reads, [exe] * 7)
		self.assertEqual(clock.sleeps, [workspace.RELAUNCH_POLL_INTERVAL] * 6)

	def test_test_run_and_test_cleanup_stop_no_reused_pid(self):
		exe = Path("/synthetic/out/Debug/Telegram.exe")

		def stops(found, reused, act):
			listed = dict(found)
			at_stop = {**found, **reused}
			bare = []

			def process_times(handle, creation, *others):
				creation.dwHighDateTime = at_stop[handle] >> 32
				creation.dwLowDateTime = at_stop[handle] & 0xFFFFFFFF
				return 1

			def terminate(handle, code):
				listed.pop(handle)
				return 1

			def run(argv, **kwargs):
				self.assertEqual(argv[:2], ["taskkill", "/PID"])
				bare.append(int(argv[2]))
				return subprocess.CompletedProcess(argv, 0, "", "")

			kernel32 = SimpleNamespace(
				OpenProcess=mock.Mock(side_effect=lambda access, inherit, pid: pid),
				GetProcessTimes=mock.Mock(side_effect=process_times),
				TerminateProcess=mock.Mock(side_effect=terminate),
				CloseHandle=mock.Mock(return_value=1),
			)
			with (
				mock.patch.object(workspace.sys, "platform", "win32"),
				mock.patch.object(
					workspace,
					"processes_with_executable",
					side_effect=lambda path: list(listed),
				),
				mock.patch.object(
					workspace,
					"windows_process_snapshot",
					side_effect=lambda size: (size, {
						pid: {"created": created} for pid, created in listed.items()
					}),
				),
				mock.patch.object(workspace.subprocess, "run", side_effect=run),
				mock.patch.object(
					workspace.os,
					"kill",
					side_effect=lambda pid, number: bare.append(pid),
				),
				mock.patch.object(
					ctypes, "WinDLL", create=True, return_value=kernel32,
				),
			):
				result = act()
			self.assertEqual(bare, [])
			return result, kernel32

		reused = {202: unix_filetime(1005.0)}
		cleanup, kernel32 = stops(
			{101: unix_filetime(990.0), 202: unix_filetime(995.0)},
			reused,
			lambda: run_command(
				workspace.command_test_cleanup, exe=str(exe), delete_exe=False,
			),
		)
		self.assertEqual(cleanup["killed"], [101])
		self.assertEqual(
			kernel32.TerminateProcess.call_args_list, [mock.call(101, 1)],
		)

		clock = FakeClock()
		clock.now = 1010.0
		(stragglers, report), kernel32 = stops(
			{
				101: unix_filetime(990.0),
				202: unix_filetime(995.0),
				303: unix_filetime(1010.5),
			},
			reused,
			lambda: workspace.keep_relaunched_clients(
				exe, 1000.0, 1010.0, 1.0, clock=clock, sleep=clock.sleep,
			),
		)
		self.assertEqual(stragglers, [101])
		self.assertEqual(report, {
			"bound_seconds": 1.0,
			"clients": [
				{"exited_by_itself": False, "pid": 303, "started_seconds": 0.5},
			],
			"ended_at_bound": [303],
		})
		self.assertEqual(
			kernel32.TerminateProcess.call_args_list,
			[mock.call(101, 1), mock.call(303, 1)],
		)

	def test_test_run_refuses_a_bad_or_unsupported_keep_relaunched(self):
		self.assertIsNone(workspace.relaunch_unsupported_reason(platform="win32"))
		for platform in ("darwin", "linux"):
			with self.subTest(platform=platform):
				self.assertIn(
					f"this host is {platform}",
					workspace.relaunch_unsupported_reason(platform=platform),
				)

		def refused(bound):
			with tempfile.TemporaryDirectory() as temporary:
				root = Path(temporary)
				debug = make_portable_root(root)
				exe = write_complete_markers_exe(debug / "Telegram")
				run_dir = root / "run1"
				with self.assertRaises(workspace.WorkspaceError) as raised:
					run_test_run(exe, run_dir, keep_relaunched=bound)
				self.assertFalse(run_dir.exists())
				self.assertFalse((debug / workspace.PORTABLE_LIVE).exists())
			return str(raised.exception)

		for bound in (0.0, -1.0, float("inf"), float("nan")):
			with self.subTest(bound=bound):
				self.assertRegex(refused(bound), "--keep-relaunched must be")
		unsupported = workspace.relaunch_unsupported_reason(platform="darwin")
		with mock.patch.object(
			workspace, "relaunch_unsupported_reason", return_value=unsupported,
		):
			self.assertEqual(refused(5.0), f"--keep-relaunched: {unsupported}")

	def test_test_run_ends_kept_clients_when_interrupted_during_the_bound(self):
		def interrupt():
			raise KeyboardInterrupt

		def terminate():
			signal.getsignal(signal.SIGTERM)(signal.SIGTERM, None)

		previous = signal.signal(signal.SIGTERM, signal.SIG_DFL)
		self.addCleanup(signal.signal, signal.SIGTERM, previous)
		for stop, expected, args in (
			(interrupt, KeyboardInterrupt, ()),
			(terminate, SystemExit, (128 + signal.SIGTERM,)),
		):
			with (
				self.subTest(stop=stop.__name__),
				tempfile.TemporaryDirectory() as temporary,
			):
				root = Path(temporary).resolve()
				debug = make_portable_root(root)
				exe = write_complete_markers_exe(debug / "Telegram")
				events = []

				def kill(path):
					events.append(("kill", path))
					return []

				def starts(path):
					events.append(("read", path))
					stop()

				with (
					mock.patch.object(
						workspace, "relaunch_unsupported_reason", return_value=None,
					),
					mock.patch.object(
						workspace, "console_input_reading", return_value=(0.0, {}),
					),
					mock.patch.object(
						workspace, "kill_processes_with_executable", side_effect=kill,
					),
					mock.patch.object(
						workspace, "executable_process_identities", side_effect=starts,
					),
					self.assertRaises(expected) as raised,
				):
					run_test_run(exe, root / "run1", keep_relaunched=30.0)
				self.assertEqual(raised.exception.args, args)
				self.assertEqual(
					events, [("kill", exe), ("read", exe), ("kill", exe)],
				)
				self.assertEqual(
					signal.getsignal(signal.SIGTERM), signal.SIG_DFL,
				)

	@needs_windows
	def test_test_run_keeps_a_relaunched_client_for_the_bound(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			exe, updater = compile_relaunching_client(debug)
			record = root / "restarted.txt"
			try:
				result = run_test_run(
					exe, root / "run1", keep_relaunched=6.0,
					env=[f"RELAUNCH_FIXTURE_RECORD={record}"],
				)
				returned = time.time()
				leftovers = workspace.processes_with_executable(exe)
			finally:
				workspace.kill_processes_with_executable(updater)
				workspace.kill_processes_with_executable(exe)
			restarted = int(record.read_text(encoding="utf-8"))
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["verdict_hint"], "complete")
			self.assertEqual(result["stragglers_killed_after"], [])
			relaunched = result["relaunched"]
			self.assertEqual(
				[client["pid"] for client in relaunched["clients"]], [restarted],
			)
			self.assertGreater(relaunched["clients"][0]["started_seconds"], 0)
			self.assertIs(relaunched["clients"][0]["exited_by_itself"], False)
			self.assertEqual(relaunched["ended_at_bound"], [restarted])
			self.assertEqual(relaunched["bound_seconds"], 6.0)
			self.assertEqual(leftovers, [])
			beats = Path(f"{record}.beats").read_text(encoding="utf-8")
			last_beat = (
				int(beats.splitlines()[-1]) / 10**7
				- workspace.FILETIME_UNIX_EPOCH_SECONDS
			)
			self.assertGreater(last_beat, returned - 2.0)

	@needs_windows
	def test_test_run_without_keep_relaunched_ends_the_relaunched_client(self):
		real_kill = workspace.kill_processes_with_executable
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			exe, updater = compile_relaunching_client(debug)
			record = root / "restarted.txt"
			calls = []

			def kill(path):
				calls.append(path)
				if len(calls) == 2:
					deadline = time.monotonic() + HOST_LOAD_FIXTURE_TIMEOUT
					while not record.is_file():
						if time.monotonic() > deadline:
							self.fail(f"the fixture never restarted the client: {record}")
						time.sleep(0.01)
				return real_kill(path)

			try:
				with mock.patch.object(
					workspace, "kill_processes_with_executable", side_effect=kill,
				):
					result = run_test_run(
						exe, root / "run1", env=[f"RELAUNCH_FIXTURE_RECORD={record}"],
					)
				leftovers = workspace.processes_with_executable(exe)
			finally:
				real_kill(updater)
				real_kill(exe)
			restarted = int(record.read_text(encoding="utf-8"))
			self.assertNotIn("relaunched", result)
			self.assertEqual(calls, [exe, exe])
			self.assertEqual(result["stragglers_killed"], [])
			self.assertEqual(result["stragglers_killed_after"], [restarted])
			self.assertEqual(leftovers, [])

	def test_parse_test_log_lists_skipped_rows_beside_pass_and_fail(self):
		markers = workspace.parse_test_log("\n".join([
			"TEST_STEP: gated stage self-test: arm",
			"TEST_RESULT: N/A: skipped stage - applies=0",
			"TEST_RESULT: PASS: applied stage - ran=1",
			"TEST_RESULT: FAIL: other stage - ran=0",
			"SCREENSHOT: /tmp/fake.png",
		]), Path("/synthetic/evidence"))
		self.assertEqual(markers["skipped"], ["skipped stage - applies=0"])
		self.assertEqual(markers["pass"], ["applied stage - ran=1"])
		self.assertEqual(markers["fail"], ["other stage - ran=0"])
		self.assertEqual(markers["steps"], ["gated stage self-test: arm"])
		self.assertEqual(markers["screenshots"], ["/tmp/fake.png"])

	def test_parse_test_log_resolves_quoted_screenshot_markers(self):
		# Rows as Test::SaveImage and LogRaw write them, transcribed by hand.
		rows = [
			(
				'SCREENSHOT: "screenshots/screenshot_marker_plain.png"',
				"screenshot_marker_plain.png",
			),
			(
				'SCREENSHOT: "screenshots/  screenshot marker '
				'\u0441\u043a\u0440\u0438\u043d\u0448\u043e\u0442_\U0001f600'
				'  .png"',
				"  screenshot marker "
				"\u0441\u043a\u0440\u0438\u043d\u0448\u043e\u0442_\U0001f600"
				"  .png",
			),
			(
				r'SCREENSHOT: "screenshots/screenshot_marker_quote_\"_.png"',
				'screenshot_marker_quote_"_.png',
			),
			(
				r'SCREENSHOT: "screenshots/screenshot_marker_literal_\\u000A_.png"',
				r"screenshot_marker_literal_\u000A_.png",
			),
			(
				r'SCREENSHOT: "screenshots/screenshot_marker_mixed_\\\u000A\u000B'
				r'\u000C\u000D\u001C\u001D\u001E\u0085\u2028\u2029\".png"',
				"screenshot_marker_mixed_\\"
				"\n\x0b\x0c\r\x1c\x1d\x1e\x85\u2028\u2029\".png",
			),
		]
		evidence = Path("/synthetic/evidence root")
		expected = [str(evidence / "screenshots" / name) for _, name in rows]
		for terminator in ("\n", "\r\n"):
			text = "".join(row + terminator for row, _ in rows)
			markers = workspace.parse_test_log(text, evidence)
			self.assertEqual(markers["screenshots"], expected, repr(terminator))

	def test_parse_test_log_keeps_historical_and_malformed_screenshots(self):
		payloads = [
			"/tmp/fake.png",
			r"/run/screenshots/a\u000Ab.png",
			r'/run/screenshots/a\"b.png',
			"C:/run/screenshots/a b.png",
			"//host/share/run/screenshots/a.png",
			r"\\host\share\run\screenshots\a.png",
			'"screenshots/a.png',
			r'"screenshots/a\tb.png"',
			r'"screenshots/a\u0041b.png"',
			r'"screenshots/a\u000ab.png"',
			r'"screenshots/a\u000"',
			r'"screenshots/a.png\"',
			'"screenshots/a"b.png"',
			'"screenshots/a.png" trailing',
			'"screenshots/a.png" ',
			' "screenshots/a.png"',
		]
		for terminator in ("\n", "\r\n"):
			text = "".join(
				"SCREENSHOT: " + payload + terminator for payload in payloads
			)
			markers = workspace.parse_test_log(text, Path("/synthetic/evidence"))
			self.assertEqual(markers["screenshots"], payloads, repr(terminator))

	def test_log_marks_complete_reads_the_marker_as_a_whole_line(self):
		for text in [
			"TEST_COMPLETE",
			"TEST_COMPLETE\n",
			"TEST_COMPLETE\r\n",
			"TEST_COMPLETE  ",
			"TEST_STEP: open settings\nTEST_COMPLETE\n",
			"NOTE: waiting\nTEST_COMPLETE",
		]:
			self.assertTrue(workspace.log_marks_complete(text), repr(text))
		for text in [
			"",
			"NOTE: waiting for TEST_COMPLETE\n",
			"NOTE: mtp: rpc retry code=500 type=TEST_COMPLETE "
			"request=0x0000002d\n",
			"TEST_COMPLETED\n",
			"TEST_COMPLETE_LATER\n",
			"  TEST_COMPLETE\n",
			"TEST_RESULT: PASS: TEST_COMPLETE\n",
		]:
			self.assertFalse(workspace.log_marks_complete(text), repr(text))

	def test_test_run_reports_a_death_after_complete(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_fake_exe(debug / "Telegram", (
				'LOG="$TDESKTOP_TEST_EVIDENCE_DIR/test_log.txt"\n'
				'echo "TEST_RESULT: PASS: row painted" >> "$LOG"\n'
				'echo "TEST_COMPLETE" >> "$LOG"\n'
				"exit 3\n"
			), (
				'set "LOG=%TDESKTOP_TEST_EVIDENCE_DIR%\\test_log.txt"\n'
				'echo TEST_RESULT: PASS: row painted>>"%LOG%"\n'
				'echo TEST_COMPLETE>>"%LOG%"\n'
				"exit /b 3\n"
			))
			result = run_test_run(exe, root / "run1")
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["verdict_hint"], "died-after-complete")
			self.assertTrue(result["test_complete"])
			self.assertEqual(result["exit_code"], 3)
			self.assertEqual(result["death_signals"], ["exit_code"])
			self.assertEqual(result["crashpad_dumps_added"], [])
			self.assertFalse(result["crash_report_fresh"])
			self.assertEqual(result["dumps"], [])

	def test_test_run_reports_both_death_signals_after_complete(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			fresh = (
				debug / workspace.PORTABLE_LIVE / "tdata" / "dumps"
				/ workspace.CRASHPAD_COMPLETED_DIR / "both.dmp"
			)
			exe = write_dump_after_complete_exe(
				debug / "Telegram", fresh, "exit 11\n", "exit /b 11\n",
			)
			result = run_test_run(exe, root / "run1")
			self.assertEqual(result["verdict_hint"], "died-after-complete")
			self.assertEqual(result["exit_code"], 11)
			self.assertEqual(
				result["death_signals"],
				["crashpad_dump", "exit_code"],
			)
			self.assertEqual(result["crashpad_dumps_added"], [str(fresh)])

	def test_test_run_counts_a_crashpad_dump_written_during_the_run(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			fresh = (
				debug / workspace.PORTABLE_LIVE / "tdata" / "dumps"
				/ workspace.CRASHPAD_COMPLETED_DIR / "fresh.dmp"
			)
			exe = write_dump_after_complete_exe(
				debug / "Telegram", fresh, "exit 0\n", "exit /b 0\n",
			)
			result = run_test_run(exe, root / "run1")
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["exit_code"], 0)
			self.assertTrue(result["test_complete"])
			self.assertEqual(result["verdict_hint"], "died-after-complete")
			self.assertEqual(result["death_signals"], ["crashpad_dump"])
			self.assertEqual(result["crashpad_dumps_added"], [str(fresh)])
			self.assertEqual(result["dumps"], [])

	def test_test_run_counts_a_breakpad_dump_written_during_the_run(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			fresh = (
				debug / workspace.PORTABLE_LIVE / "tdata" / "dumps"
				/ "breakpad.dmp"
			)
			exe = write_dump_after_complete_exe(
				debug / "Telegram", fresh, "exit 0\n", "exit /b 0\n",
			)
			result = run_test_run(exe, root / "run1")
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["exit_code"], 0)
			self.assertTrue(result["test_complete"])
			self.assertEqual(result["verdict_hint"], "died-after-complete")
			self.assertEqual(result["death_signals"], ["breakpad_dump"])
			self.assertEqual(result["dumps"], [str(fresh)])
			self.assertEqual(result["crashpad_dumps_added"], [])

	def test_test_run_ignores_a_crashpad_dump_from_before_the_run(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			self.assertEqual(workspace.setup_test_account(debug), "fresh-copy")
			completed = (
				debug / workspace.PORTABLE_LIVE / "tdata" / "dumps"
				/ workspace.CRASHPAD_COMPLETED_DIR
			)
			completed.mkdir(parents=True)
			old = completed / "old.dmp"
			old.write_bytes(b"MDMP old minidump\n")
			exe = write_complete_markers_exe(debug / "Telegram")
			run_dir = root / "run1"
			result = run_test_run(exe, run_dir)
			self.assertEqual(result["account"], "reused-marked-live")
			self.assertEqual(result["verdict_hint"], "complete")
			self.assertEqual(result["exit_code"], 0)
			self.assertEqual(result["death_signals"], [])
			self.assertEqual(result["crashpad_dumps_added"], [])
			self.assertEqual(result["stale_crash_cleared"], [])
			self.assertEqual(old.read_bytes(), b"MDMP old minidump\n")
			self.assertFalse((run_dir / workspace.STALE_CRASH_DIR).exists())

	def test_test_run_reports_crash_diagnostics(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			live_tdata = debug / workspace.PORTABLE_LIVE / "tdata"
			live_working = live_tdata / "working"
			exe = write_fake_exe(debug / "Telegram", (
				'LOG="$TDESKTOP_TEST_EVIDENCE_DIR/test_log.txt"\n'
				'echo "TEST_STEP: about to crash" >> "$LOG"\n'
				f'mkdir -p "{live_tdata}"\n'
				f'echo "Assertion: boom" > "{live_working}"\n'
				"exit 0\n"
			), (
				'set "LOG=%TDESKTOP_TEST_EVIDENCE_DIR%\\test_log.txt"\n'
				'echo TEST_STEP: about to crash>>"%LOG%"\n'
				f'if not exist "{live_tdata}" mkdir "{live_tdata}"\n'
				f'echo Assertion: boom>"{live_working}"\n'
				"exit /b 0\n"
			))
			result = run_test_run(exe, root / "run1")
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["verdict_hint"], "crash")
			self.assertFalse(result["test_complete"])
			self.assertTrue(result["crash_report_fresh"])
			self.assertIn("Assertion: boom", result["crash_report_excerpt"])

	def test_test_run_still_diagnoses_a_crash_after_clearing_stale_state(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			self.assertEqual(workspace.setup_test_account(debug), "fresh-copy")
			live = debug / workspace.PORTABLE_LIVE
			report, dump = plant_leftover_crash_state(live)
			report_payload = report.read_bytes()
			dump_payload = dump.read_bytes()
			exe = write_fake_exe(debug / "Telegram", (
				f'echo "Assertion: fresh boom" > "{report}"\n'
				"exit 0\n"
			), (
				f'echo Assertion: fresh boom>"{report}"\n'
				"exit /b 0\n"
			))
			run_dir = root / "run1"
			result = run_test_run(exe, run_dir)
			stale = run_dir / workspace.STALE_CRASH_DIR
			self.assertEqual(result["account"], "reused-marked-live")
			self.assertEqual(result["stale_crash_cleared"], [
				{
					"from": str(report),
					"kind": "report",
					"to": str(stale / "working"),
				},
				{
					"from": str(dump),
					"kind": "dump",
					"to": str(stale / "dumps" / "stale.dmp"),
				},
			])
			self.assertEqual((stale / "working").read_bytes(), report_payload)
			self.assertEqual(
				(stale / "dumps" / "stale.dmp").read_bytes(),
				dump_payload,
			)
			self.assertEqual(result["outcome"], "exited")
			self.assertFalse(result["test_complete"])
			self.assertEqual(result["verdict_hint"], "crash")
			self.assertTrue(result["crash_report_fresh"])
			self.assertEqual(result["crash_report"], str(report))
			self.assertIn(
				"Assertion: fresh boom",
				result["crash_report_excerpt"],
			)
			self.assertIn(
				"Assertion: fresh boom",
				report.read_text(encoding="utf-8"),
			)

	def test_test_run_kills_on_deadline(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_fake_exe(
				debug / "Telegram", "sleep 30\n", ":loop\ngoto loop\n",
			)
			result = run_test_run(
				exe, root / "run1", deadline=2.0, quiet=30.0,
			)
			self.assertEqual(result["outcome"], "deadline-killed")
			self.assertEqual(result["verdict_hint"], "hang")
			self.assertFalse(result["test_complete"])

	def test_test_run_keeps_a_grace_kill_complete(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_fake_exe(debug / "Telegram", (
				'LOG="$TDESKTOP_TEST_EVIDENCE_DIR/test_log.txt"\n'
				'echo "TEST_COMPLETE" >> "$LOG"\n'
				"sleep 30\n"
			), (
				'set "LOG=%TDESKTOP_TEST_EVIDENCE_DIR%\\test_log.txt"\n'
				'echo TEST_COMPLETE>>"%LOG%"\n'
				":loop\ngoto loop\n"
			))
			result = run_test_run(exe, root / "run1", grace=1.0)
			self.assertEqual(result["outcome"], "killed-after-complete")
			self.assertEqual(result["verdict_hint"], "complete")
			self.assertTrue(result["test_complete"])
			self.assertIsNone(result["exit_code"])
			self.assertEqual(result["death_signals"], [])

	def test_test_run_refuses_a_line_that_only_contains_the_marker(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			line = (
				"NOTE: mtp: rpc retry code=500 type=TEST_COMPLETE"
				" request=0x0000002d"
			)
			exe = write_fake_exe(debug / "Telegram", (
				'LOG="$TDESKTOP_TEST_EVIDENCE_DIR/test_log.txt"\n'
				f'echo "{line}" >> "$LOG"\n'
				"sleep 30\n"
			), (
				'set "LOG=%TDESKTOP_TEST_EVIDENCE_DIR%\\test_log.txt"\n'
				f'echo {line}>>"%LOG%"\n'
				":loop\ngoto loop\n"
			))
			result = run_test_run(
				exe, root / "run1", quiet=2.0, grace=1.0,
			)
			self.assertEqual(result["outcome"], "quiet-killed")
			self.assertEqual(result["verdict_hint"], "hang")
			self.assertFalse(result["test_complete"])
			self.assertIsNone(result["exit_code"])
			self.assertEqual(result["death_signals"], [])
			self.assertEqual(
				Path(result["log_path"]).read_text(
					encoding="utf-8", errors="replace"
				).splitlines(),
				[line],
			)

	def test_test_run_reports_a_grace_kill_with_a_dump(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			dump = (
				debug / workspace.PORTABLE_LIVE / "tdata" / "dumps"
				/ workspace.CRASHPAD_COMPLETED_DIR / "grace.dmp"
			)
			exe = write_dump_after_complete_exe(
				debug / "Telegram", dump, "sleep 30\n", ":loop\ngoto loop\n",
			)
			result = run_test_run(exe, root / "run1", grace=1.0)
			self.assertEqual(result["outcome"], "killed-after-complete")
			self.assertEqual(result["verdict_hint"], "died-after-complete")
			self.assertTrue(result["test_complete"])
			self.assertIsNone(result["exit_code"])
			self.assertEqual(result["death_signals"], ["crashpad_dump"])
			self.assertEqual(result["crashpad_dumps_added"], [str(dump)])

	def test_test_run_clears_and_preserves_stale_crash_state(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			golden = debug / workspace.PORTABLE_GOLDEN
			real = debug / workspace.PORTABLE_REAL
			(real / "tdata" / "dumps").mkdir(parents=True)
			(real / "tdata" / "working").write_bytes(b"real crash\n")
			(real / "tdata" / "dumps" / "real.dmp").write_bytes(b"real dump\n")
			self.assertEqual(workspace.setup_test_account(debug), "fresh-copy")
			live = debug / workspace.PORTABLE_LIVE
			report, dump = plant_leftover_crash_state(live)
			report_payload = report.read_bytes()
			dump_payload = dump.read_bytes()
			exe = write_complete_markers_exe(debug / "Telegram")
			run_dir = root / "run1"
			result = run_test_run(exe, run_dir)
			stale = run_dir / workspace.STALE_CRASH_DIR
			self.assertEqual(result["account"], "reused-marked-live")
			self.assertTrue(result["test_complete"])
			self.assertEqual(result["verdict_hint"], "complete")
			self.assertEqual(result["markers"]["pass"], ["row painted"])
			self.assertEqual(result["stale_crash_cleared"], [
				{
					"from": str(report),
					"kind": "report",
					"to": str(stale / "working"),
				},
				{
					"from": str(dump),
					"kind": "dump",
					"to": str(stale / "dumps" / "stale.dmp"),
				},
			])
			self.assertFalse(report.exists())
			self.assertFalse(dump.exists())
			self.assertEqual((stale / "working").read_bytes(), report_payload)
			self.assertEqual(
				(stale / "dumps" / "stale.dmp").read_bytes(),
				dump_payload,
			)
			self.assertIsNone(result["crash_report"])
			self.assertFalse(result["crash_report_fresh"])
			self.assertEqual(result["dumps"], [])
			self.assertEqual(
				(golden / "tdata" / "key_data").read_text(encoding="utf-8"),
				"golden\n",
			)
			self.assertFalse((golden / "tdata" / "working").exists())
			self.assertFalse((golden / workspace.PORTABLE_MARKER).exists())
			self.assertEqual(
				(real / "tdata" / "working").read_bytes(),
				b"real crash\n",
			)
			self.assertEqual(
				(real / "tdata" / "dumps" / "real.dmp").read_bytes(),
				b"real dump\n",
			)

	def test_test_run_without_leftovers_reports_nothing_cleared(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			self.assertEqual(workspace.setup_test_account(debug), "fresh-copy")
			exe = write_complete_markers_exe(debug / "Telegram")
			run_dir = root / "run1"
			result = run_test_run(exe, run_dir)
			self.assertEqual(result["account"], "reused-marked-live")
			self.assertEqual(result["stale_crash_cleared"], [])
			self.assertFalse((run_dir / workspace.STALE_CRASH_DIR).exists())
			self.assertTrue(result["test_complete"])

	def test_test_run_leaves_an_unmarked_live_folder_alone(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			golden = debug / workspace.PORTABLE_GOLDEN
			(golden / "tdata" / "dumps").mkdir(parents=True)
			(golden / "tdata" / "working").write_bytes(b"golden crash\n")
			golden_dump = golden / "tdata" / "dumps" / "golden.dmp"
			golden_dump.write_bytes(b"golden dump\n")
			live = debug / workspace.PORTABLE_LIVE
			(live / "tdata" / "dumps").mkdir(parents=True)
			(live / "tdata" / "working").write_bytes(b"user crash\n")
			(live / "tdata" / "dumps" / "user.dmp").write_bytes(b"user dump\n")
			(live / "tdata" / "user_file").write_text("mine\n", encoding="utf-8")
			exe = write_complete_markers_exe(debug / "Telegram")
			run_dir = root / "run1"
			result = run_test_run(exe, run_dir)
			real = debug / workspace.PORTABLE_REAL
			self.assertEqual(result["account"], "preserved-real")
			self.assertEqual(result["stale_crash_cleared"], [])
			self.assertFalse((run_dir / workspace.STALE_CRASH_DIR).exists())
			self.assertEqual(
				(real / "tdata" / "working").read_bytes(),
				b"user crash\n",
			)
			self.assertEqual(
				(real / "tdata" / "dumps" / "user.dmp").read_bytes(),
				b"user dump\n",
			)
			self.assertTrue((real / "tdata" / "user_file").is_file())
			self.assertEqual(
				(golden / "tdata" / "working").read_bytes(),
				b"golden crash\n",
			)
			self.assertEqual(golden_dump.read_bytes(), b"golden dump\n")
			self.assertTrue((live / workspace.PORTABLE_MARKER).is_file())
			self.assertEqual(
				(live / "tdata" / "working").read_bytes(),
				b"golden crash\n",
			)
			self.assertEqual(
				(live / "tdata" / "dumps" / "golden.dmp").read_bytes(),
				b"golden dump\n",
			)

	def test_test_run_ignores_a_stale_crash_report_copied_from_golden(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			golden = debug / workspace.PORTABLE_GOLDEN
			(golden / "tdata" / "dumps").mkdir(parents=True)
			report = golden / "tdata" / "working"
			report.write_bytes(b"Assertion: last month\n")
			dump = golden / "tdata" / "dumps" / "golden.dmp"
			dump.write_bytes(b"MDMP old minidump\n")
			for path in (report, dump):
				os.utime(path, (1600000000, 1600000000))
			exe = write_complete_markers_exe(debug / "Telegram")
			result = run_test_run(exe, root / "run1")
			live = debug / workspace.PORTABLE_LIVE
			working = live / "tdata" / "working"
			self.assertEqual(result["account"], "fresh-copy")
			self.assertTrue(result["test_complete"])
			self.assertEqual(working.read_bytes(), b"Assertion: last month\n")
			self.assertEqual(working.stat().st_mtime, report.stat().st_mtime)
			self.assertEqual(result["crash_report"], str(working))
			self.assertFalse(result["crash_report_fresh"])
			self.assertIsNone(result["crash_report_excerpt"])
			self.assertEqual(result["dumps"], [])
			self.assertEqual(result["death_signals"], [])
			self.assertEqual(result["verdict_hint"], "complete")

	def test_test_run_refuses_to_launch_when_the_stale_report_cannot_move(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			self.assertEqual(workspace.setup_test_account(debug), "fresh-copy")
			live = debug / workspace.PORTABLE_LIVE
			report, dump = plant_leftover_crash_state(live)
			report_payload = report.read_bytes()
			exe = write_complete_markers_exe(debug / "Telegram")
			run_dir = root / "run1"
			with mock.patch.object(
				workspace.shutil, "move", side_effect=OSError("locked"),
			):
				with self.assertRaisesRegex(workspace.WorkspaceError, "working"):
					run_test_run(exe, run_dir)
			self.assertEqual(report.read_bytes(), report_payload)
			self.assertTrue(dump.is_file())
			self.assertFalse((run_dir / "app_stdout.txt").exists())

	def test_test_run_refuses_a_test_copy_a_newer_client_wrote(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_versioned_root(root, golden=7003001, live=7005004)
			write_app_version(root, 7005003)
			live = debug / workspace.PORTABLE_LIVE
			plant_leftover_crash_state(live)
			started = root / "started"
			bundle = root / "out" / "Release" / "Telegram.app"
			exe = write_complete_markers_exe(
				bundle / "Contents" / "MacOS" / "Telegram", started,
			)
			before = folder_contents(root)
			result = subprocess.run(
				[
					sys.executable, "-B", workspace.__file__, "test-run",
					"--exe", str(exe), "--run-dir", str(live / "run"),
					"--portable-root", str(debug),
				],
				stdout=subprocess.PIPE,
				stderr=subprocess.PIPE,
				text=True,
			)
			self.assertEqual(result.returncode, 1, result.stdout)
			self.assertEqual(result.stdout, "")
			self.assertFalse(started.exists())
			self.assertEqual(folder_contents(root), before)
			self.assertIn(
				f"error: {exe} is version 7.5.3, but version 7.5.4 wrote {live}.",
				result.stderr,
			)
			self.assertIn("Use a client of version 7.5.4 or newer.", result.stderr)
			self.assertTrue(result.stderr.endswith(
				" test-account-reset deletes the live folder and copies the golden one "
				"again. Reset only after restoring pending fixtures "
				"(test_fixture_obligations in the live folder) and ruling out a wallet "
				"rotation in flight or a new key missing from the golden "
				"test_gram_account.txt; equal live and golden files prove nothing. If in "
				"doubt, use the newer client. Otherwise run test-account-reset with "
				f"--exe {exe} and --portable-root {debug}\n"
			), result.stderr)

	def test_test_run_offers_no_reset_that_cannot_help(self):
		useless = " test-account-reset does not help: it copies {golden}, which version "
		missing = " The golden folder {golden} is missing: restore it before any run."
		for case, golden, live, marked, writer, advice in (
			("newer golden", 7005005, 7005004, True, "live", useless + "7.5.5 wrote."),
			("golden to copy", 7005004, 7003001, False, "golden", useless + "7.5.4 wrote."),
			("missing golden", None, 7005004, True, "live", missing),
			("unread golden", b"TDF!\xff\xff\xff\x7f", 7005004, True, "live", ""),
		):
			with self.subTest(case), tempfile.TemporaryDirectory() as temporary:
				root = Path(temporary).resolve()
				write_app_version(root, 7005003)
				exe = write_complete_markers_exe(
					root / "out" / "release-nolto" / "Release" / "Telegram"
				)
				portable = make_versioned_root(
					root / "other", golden or 7003001, live, marked,
				)
				folders = {
					"golden": portable / workspace.PORTABLE_GOLDEN,
					"live": portable / workspace.PORTABLE_LIVE,
				}
				if golden is None:
					shutil.rmtree(folders["golden"])
				before = folder_contents(root)
				with self.assertRaises(workspace.WorkspaceError) as refused:
					run_test_run(exe, root / "run1", portable_root=str(portable))
				self.assertEqual(folder_contents(root), before)
				error = str(refused.exception)
				self.assertIn(
					f"{exe} is version 7.5.3, but version 7.5.4 wrote {folders[writer]}.",
					error,
				)
				self.assertTrue(error.endswith(
					"Use a client of version 7.5.4 or newer." + advice.format(**folders)
				), error)

	def test_test_run_judges_the_test_copy_after_the_clients_that_can_write_it(self):
		for writer, kills in (("account keys holder", 0), ("straggler", 1)):
			with self.subTest(writer), tempfile.TemporaryDirectory() as temporary:
				root = Path(temporary).resolve()
				debug = make_versioned_root(root, golden=7003001, live=7005003)
				write_app_version(root, 7005003)
				live = debug / workspace.PORTABLE_LIVE
				started = root / "started"
				exe = write_complete_markers_exe(debug / "Telegram", started)
				log = root / "run1" / workspace.TEST_LOG_FILE
				log.parent.mkdir()
				log.write_text("previous run\n", encoding="utf-8")

				def turn(portable, exe):
					if writer == "account keys holder":
						write_key_datas(live, 7005004)
					return contextlib.nullcontext(), None

				def kill(exe):
					write_key_datas(live, 7005004)
					return [22]

				with (
					mock.patch.object(workspace, "account_keys_turn", side_effect=turn),
					mock.patch.object(
						workspace, "kill_processes_with_executable", side_effect=kill,
					) as killed,
					self.assertRaisesRegex(workspace.WorkspaceError, (
						"version 7.5.4 wrote .+ --portable-root "
						+ re.escape(str(debug)) + "$"
					)),
				):
					run_test_run(exe, log.parent)
				self.assertEqual(killed.call_count, kills)
				self.assertFalse(started.exists())
				self.assertEqual(log.read_text(encoding="utf-8"), "previous run\n")

	def test_test_run_launches_for_a_compatible_or_unknown_client(self):
		for case, folder, live in (
			("equal version beside a newer golden", "out/Debug", 7005003),
			("older version", "out/Debug", 7003001),
			("no key_datas", "out/Debug", None),
			("short header", "out/Debug", b"TDF$\xff\xff\x7f"),
			("no TDF$", "out/Debug", b"TDF!\xff\xff\xff\x7f"),
			("capture client", "out/capture_bin", 7005004),
			("client outside a checkout", "elsewhere/Debug", 7005004),
		):
			with self.subTest(case), tempfile.TemporaryDirectory() as temporary:
				root = Path(temporary).resolve()
				portable = make_versioned_root(root, golden=7005004, live=live)
				write_app_version(root, 7005003)
				exe = write_complete_markers_exe(root / folder / "Telegram")
				result = run_test_run(
					exe, root / "run1", portable_root=str(portable),
				)
				self.assertEqual(result["account"], "reused-marked-live")
				self.assertIs(result["test_complete"], True)

	def test_test_run_reports_a_dump_that_could_not_be_moved(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			self.assertEqual(workspace.setup_test_account(debug), "fresh-copy")
			live = debug / workspace.PORTABLE_LIVE
			report, dump = plant_leftover_crash_state(live)
			dump_payload = dump.read_bytes()
			exe = write_complete_markers_exe(debug / "Telegram")
			run_dir = root / "run1"
			real_move = workspace.shutil.move

			def move_unless_dump(source, target):
				if str(source).endswith(".dmp"):
					Path(target).write_bytes(Path(source).read_bytes())
					raise OSError("locked")
				return real_move(source, target)

			with mock.patch.object(
				workspace.shutil, "move", side_effect=move_unless_dump,
			):
				result = run_test_run(exe, run_dir)
			stale = run_dir / workspace.STALE_CRASH_DIR
			self.assertTrue(result["test_complete"])
			self.assertEqual(result["verdict_hint"], "complete")
			self.assertEqual(result["stale_crash_cleared"], [
				{
					"from": str(report),
					"kind": "report",
					"to": str(stale / "working"),
				},
				{
					"from": str(dump),
					"kind": "dump",
					"to": None,
				},
			])
			self.assertEqual(dump.read_bytes(), dump_payload)
			self.assertEqual(result["dumps"], [])
			self.assertEqual(list((stale / "dumps").iterdir()), [])
			self.assertEqual(
				sorted(path.name for path in stale.iterdir()),
				["dumps", "working"],
			)

	def test_test_run_discards_a_partial_report_copy_from_a_failed_move(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			self.assertEqual(workspace.setup_test_account(debug), "fresh-copy")
			live = debug / workspace.PORTABLE_LIVE
			report, dump = plant_leftover_crash_state(live)
			report_payload = report.read_bytes()
			exe = write_complete_markers_exe(debug / "Telegram")
			run_dir = root / "run1"

			def write_then_fail(source, target):
				Path(target).write_bytes(Path(source).read_bytes())
				raise OSError("locked")

			with mock.patch.object(
				workspace.shutil, "move", side_effect=write_then_fail,
			):
				with self.assertRaisesRegex(workspace.WorkspaceError, "working"):
					run_test_run(exe, run_dir)
			stale = run_dir / workspace.STALE_CRASH_DIR
			self.assertEqual(report.read_bytes(), report_payload)
			self.assertTrue(dump.is_file())
			self.assertEqual(list(stale.iterdir()), [])
			self.assertFalse((run_dir / "app_stdout.txt").exists())

	def test_test_run_reports_input_during_the_run(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_complete_markers_exe(debug / "Telegram")
			values = iter([3600.0, 0.0])
			console = FakeConsole(lambda now: next(values), app="Google Chrome")
			with console.installed():
				result = run_test_run(exe, root / "run1")
			before = result["input_before"]
			after = result["input_after"]
			self.assertIs(result["input_during_run"], True)
			self.assertEqual(before["idle_seconds"], 3600.0)
			self.assertEqual(before["frontmost_app"], "Google Chrome")
			self.assertIs(before["screen_locked"], False)
			for name in ("idle_seconds", "frontmost_app", "screen_locked"):
				self.assertIsNone(before[f"{name}_error"])
				self.assertIsNone(after[f"{name}_error"])
			self.assertIsNotNone(
				datetime.datetime.fromisoformat(before["time"]).tzinfo
			)
			self.assertEqual(after["idle_seconds"], 0.0)
			self.assertGreater(after["seconds_since_launch"], 0)
			self.assertGreaterEqual(
				after["seconds_since_launch"],
				result["duration_seconds"] - 0.05,
			)
			self.assertIsNone(result["wait_idle"])
			self.assertEqual(console.sleeps, [])
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["verdict_hint"], "complete")
			self.assertTrue(result["test_complete"])

	def test_test_run_reports_no_input_when_idle_covers_the_run(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_complete_markers_exe(debug / "Telegram")
			console = FakeConsole(lambda now: 3600.0)
			with console.installed():
				result = run_test_run(exe, root / "run1")
			self.assertIs(result["input_during_run"], False)
			self.assertEqual(result["input_before"]["idle_seconds"], 3600.0)
			self.assertEqual(result["input_after"]["idle_seconds"], 3600.0)
			self.assertEqual(result["input_after"]["frontmost_app"], "cmux")
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["verdict_hint"], "complete")
			self.assertTrue(result["test_complete"])

	def test_test_run_leaves_input_unknown_when_a_reading_fails(self):
		timeout = "ioreg timed out after 2 s"
		for case, idles in (
			("before fails", [None, 0.0]),
			("after fails", [3600.0, None]),
		):
			with (
				self.subTest(case=case),
				tempfile.TemporaryDirectory() as temporary,
			):
				root = Path(temporary)
				debug = make_portable_root(root)
				exe = write_complete_markers_exe(debug / "Telegram")
				values = iter(idles)
				console = FakeConsole(lambda now: next(values))
				with console.installed():
					result = run_test_run(exe, root / "run1")
				self.assertIsNone(result["input_during_run"])
				readings = (result["input_before"], result["input_after"])
				for reading, idle in zip(readings, idles):
					self.assertEqual(reading["idle_seconds"], idle)
					self.assertEqual(
						reading["idle_seconds_error"],
						timeout if idle is None else None,
					)
					self.assertEqual(reading["frontmost_app"], "cmux")
					self.assertIsNone(reading["frontmost_app_error"])
					self.assertIs(reading["screen_locked"], False)
					self.assertIsNone(reading["screen_locked_error"])
				self.assertEqual(result["outcome"], "exited")
				self.assertEqual(result["verdict_hint"], "complete")

		with (
			self.subTest(case="gate read fails"),
			tempfile.TemporaryDirectory() as temporary,
		):
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_complete_markers_exe(debug / "Telegram")
			console = FakeConsole(lambda now: None)
			with console.installed():
				result = run_test_run(
					exe, root / "run1", wait_idle=5.0, wait_idle_max=10.0,
				)
			self.assertIsNone(result["wait_idle"]["met"])
			self.assertEqual(result["wait_idle"]["idle_seconds_error"], timeout)
			self.assertEqual(result["wait_idle"]["waited_seconds"], 0.0)
			self.assertEqual(console.sleeps, [])
			self.assertIsNone(result["input_during_run"])
			self.assertTrue(result["test_complete"])
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["verdict_hint"], "complete")

		with (
			self.subTest(case="unparseable output"),
			tempfile.TemporaryDirectory() as temporary,
		):
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_complete_markers_exe(debug / "Telegram")
			with (
				mock.patch.object(
					workspace, "console_unsupported_reason", return_value=None,
				),
				mock.patch.object(
					workspace,
					"console_command_output",
					return_value=(b"<plist><dict>", None),
				),
			):
				result = run_test_run(exe, root / "run1")
			for key in ("input_before", "input_after"):
				reading = result[key]
				for name in ("idle_seconds", "screen_locked", "frontmost_app"):
					self.assertIsNone(reading[name])
				self.assertRegex(reading["idle_seconds_error"], "^ExpatError: ")
				self.assertRegex(reading["screen_locked_error"], "^ExpatError: ")
				self.assertRegex(
					reading["frontmost_app_error"],
					"^lsappinfo front named no application: ",
				)
			self.assertIsNone(result["input_during_run"])
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["verdict_hint"], "complete")

	def test_test_run_gate_launches_once_the_console_is_idle(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			exe = write_complete_markers_exe(debug / "Telegram")
			late = (
				debug / workspace.PORTABLE_LIVE / "tdata" / "dumps"
				/ workspace.CRASHPAD_COMPLETED_DIR / "late.dmp"
			)

			def pause(seconds):
				time.sleep(seconds)
				late.parent.mkdir(parents=True, exist_ok=True)
				late.write_bytes(b"MDMP late minidump\n")

			self.assertEqual(workspace.setup_test_account(debug), "fresh-copy")
			console = FakeConsole(lambda now: now + 0.5, on_sleep=pause)
			with console.installed():
				result = run_test_run(
					exe, root / "run1", wait_idle=2.5, wait_idle_max=10.0,
				)
			self.assertEqual(result["wait_idle"], {
				"idle_seconds": 2.5,
				"idle_seconds_error": None,
				"max_seconds": 10.0,
				"met": True,
				"required_seconds": 2.5,
				"skipped": None,
				"waited_seconds": 2.0,
			})
			self.assertEqual(console.sleeps, [2.0])
			self.assertEqual(result["input_before"]["idle_seconds"], 2.5)
			self.assertTrue(late.is_file())
			self.assertTrue(result["test_complete"])
			self.assertEqual(result["crashpad_dumps_added"], [])
			self.assertEqual(result["death_signals"], [])
			self.assertEqual(result["verdict_hint"], "complete")
			self.assertLess(
				result["duration_seconds"],
				result["wait_idle"]["waited_seconds"],
			)

	def test_test_run_gate_launches_after_its_bound_when_never_idle(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_complete_markers_exe(debug / "Telegram")
			live_during_wait = []
			console = FakeConsole(
				lambda now: 0.5,
				on_sleep=lambda seconds: live_during_wait.append(
					(debug / workspace.PORTABLE_LIVE).exists()
				),
			)
			with console.installed():
				result = run_test_run(
					exe, root / "run1", wait_idle=5.0, wait_idle_max=10.0,
				)
			self.assertEqual(live_during_wait, [False, False, False])
			gate = result["wait_idle"]
			self.assertIs(gate["met"], False)
			self.assertEqual(gate["waited_seconds"], 10.0)
			self.assertEqual(gate["idle_seconds"], 0.5)
			self.assertEqual(console.sleeps, [4.5, 4.5, 1.0])
			self.assertLessEqual(sum(console.sleeps), 10.0)
			self.assertTrue(result["test_complete"])
			self.assertEqual(result["verdict_hint"], "complete")

	def test_test_run_skips_readings_and_gate_off_macos(self):
		reason = "console readings need macOS, this host is linux"
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_complete_markers_exe(debug / "Telegram")
			with (
				mock.patch.object(
					workspace, "console_unsupported_reason", return_value=reason,
				),
				mock.patch.object(
					workspace, "console_command_output",
				) as command_output,
			):
				result = run_test_run(exe, root / "run1", wait_idle=60.0)
			command_output.assert_not_called()
			self.assertEqual(result["wait_idle"], {
				"idle_seconds": None,
				"idle_seconds_error": None,
				"max_seconds": 600.0,
				"met": None,
				"required_seconds": 60.0,
				"skipped": reason,
				"waited_seconds": 0.0,
			})
			for key in ("input_before", "input_after"):
				reading = result[key]
				datetime.datetime.fromisoformat(reading["time"])
				for name in ("idle_seconds", "screen_locked", "frontmost_app"):
					self.assertIsNone(reading[name])
					self.assertEqual(reading[f"{name}_error"], reason)
			self.assertIsNone(result["input_during_run"])
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["verdict_hint"], "complete")

	def test_test_run_parses_the_screen_lock_state(self):
		for locked in (True, False):
			with (
				self.subTest(locked=locked),
				tempfile.TemporaryDirectory() as temporary,
			):
				root = Path(temporary)
				debug = make_portable_root(root)
				exe = write_complete_markers_exe(debug / "Telegram")
				console = FakeConsole(lambda now: 3600.0, locked=locked)
				with console.installed():
					result = run_test_run(exe, root / "run1")
				for key in ("input_before", "input_after"):
					self.assertIs(result[key]["screen_locked"], locked)
					self.assertIsNone(result[key]["screen_locked_error"])

	def test_test_run_rejects_a_bad_idle_gate(self):
		for overrides in (
			{"wait_idle": 0.0},
			{"wait_idle": -1.0},
			{"wait_idle": float("nan")},
			{"wait_idle": 5.0, "wait_idle_max": -1.0},
		):
			with (
				self.subTest(overrides=overrides),
				tempfile.TemporaryDirectory() as temporary,
			):
				root = Path(temporary)
				debug = make_portable_root(root)
				exe = write_complete_markers_exe(debug / "Telegram")
				run_dir = root / "run1"
				with (
					FakeConsole(lambda now: 3600.0).installed(),
					self.assertRaisesRegex(workspace.WorkspaceError, "--wait-idle"),
				):
					run_test_run(exe, run_dir, **overrides)
				self.assertFalse(run_dir.exists())
				self.assertFalse((debug / workspace.PORTABLE_LIVE).exists())

	def test_test_run_gate_fails_before_waiting_without_a_golden(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = root / "out" / "Debug"
			exe = write_complete_markers_exe(debug / "Telegram")
			console = FakeConsole(lambda now: 0.5)
			with (
				console.installed(),
				self.assertRaisesRegex(workspace.WorkspaceError, "golden"),
			):
				run_test_run(
					exe, root / "run1", wait_idle=5.0, wait_idle_max=10.0,
				)
			self.assertEqual(console.sleeps, [])
			self.assertFalse((debug / workspace.PORTABLE_LIVE).exists())

	@needs_host_load_reader
	def test_test_run_host_load_waits_out_a_burner_and_ignores_a_busy_client(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			script = write_burn_script(root)
			busy = root / "client.json"
			exe = write_python_client(
				debug / "Telegram", str(script), "1.5", str(busy),
			)
			scope = ProcessScope()
			burners = []
			marks = {}
			real_wait = workspace.HostLoadMonitor.wait
			real_start = workspace.HostLoadMonitor.start_trace

			def wait(monitor):
				marks["live"] = (debug / workspace.PORTABLE_LIVE).is_dir()
				burners.append(start_burner(self, script, 1.5, root / "burner.json"))
				marks["wait"] = time.monotonic()
				return real_wait(monitor)

			def start_trace(monitor, process):
				marks["client"] = process.pid
				real_start(monitor, process)
				marks["trace"] = monitor.trace_origin

			with (
				scope.installed(),
				patch_monitor("wait", wait),
				patch_monitor("start_trace", start_trace),
			):
				result = run_test_run(exe, root / "run1", **host_load_test_options())
			self.assertEqual(burners[0].wait(HOST_LOAD_FIXTURE_TIMEOUT), 0)
			burner = read_burn_record(root / "burner.json")
			client = read_burn_record(busy)
			host = result["host_load"]
			threshold = host["threshold_percent"]
			series = host_load_series(result)
			self.assertLessEqual(
				{os.getpid(), burner["pid"], marks["client"], client["pid"]},
				set(scope.seen),
			)
			self.assertTrue(marks["live"])
			self.assertGreaterEqual(burner["end"] - burner["start"], 1.5)
			self.assertIs(host["wait"]["met"], True)
			self.assertGreaterEqual(
				marks["wait"] + host["wait"]["waited_seconds"],
				burner["end"] - 0.001,
			)
			self.assertTrue(any(
				sample["others_percent"] > threshold
				and burner["pid"] in [entry["pid"] for entry in sample["top"]]
				for sample in series["wait"]
			), series["wait"])
			trace = host["trace"]
			self.assertGreaterEqual(trace["samples"], 3)
			self.assertEqual(trace["over_threshold"], 0, series["trace"])
			self.assertLess(trace["max_percent"], threshold)
			self.assertIsNone(trace["error"])
			excluded = host["excluded"]
			self.assertEqual(excluded["test_run_pid"], os.getpid())
			self.assertEqual(excluded["client_pid"], marks["client"])
			self.assertLessEqual(
				{marks["client"], client["pid"]},
				{entry["pid"] for entry in excluded["client_processes"]},
			)
			trace_end = marks["trace"] + series["trace"][-1]["seconds"]
			self.assertGreater(
				cpu_percent_within(client, marks["trace"], trace_end), threshold,
			)
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["verdict_hint"], "complete")

	@needs_host_load_reader
	def test_test_run_host_load_launches_at_its_bound_and_traces_a_burner(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			script = write_burn_script(root)
			exe = write_python_client(
				debug / "Telegram", "-c", "import time; time.sleep(2)",
			)
			scope = ProcessScope()
			burners = []
			marks = {}
			real_wait = workspace.HostLoadMonitor.wait
			real_start = workspace.HostLoadMonitor.start_trace

			def wait(monitor):
				burners.append(start_burner(self, script, 4.0, root / "burner.json"))
				return real_wait(monitor)

			def start_trace(monitor, process):
				marks["launch"] = time.monotonic()
				marks["client"] = process.pid
				real_start(monitor, process)

			with (
				scope.installed(),
				patch_monitor("wait", wait),
				patch_monitor("start_trace", start_trace),
			):
				result = run_test_run(
					exe, root / "run1", **host_load_test_options(bound=0.75),
				)
			self.assertEqual(burners[0].wait(HOST_LOAD_FIXTURE_TIMEOUT), 0)
			burner = read_burn_record(root / "burner.json")
			host = result["host_load"]
			threshold = host["threshold_percent"]
			series = host_load_series(result)
			self.assertLessEqual(
				{os.getpid(), burner["pid"], marks["client"]}, set(scope.seen),
			)
			self.assertGreaterEqual(burner["end"] - burner["start"], 4.0)
			self.assertGreater(burner["end"], marks["launch"])
			self.assertIs(host["wait"]["met"], False)
			self.assertGreaterEqual(host["wait"]["waited_seconds"], 0.75)
			trace = host["trace"]
			self.assertGreaterEqual(trace["samples"], 3)
			self.assertGreater(trace["mean_percent"], threshold)
			self.assertGreater(trace["max_percent"], threshold)
			self.assertGreater(trace["over_threshold"], 0)
			self.assertTrue(any(
				burner["pid"] in [entry["pid"] for entry in sample["top"]]
				for sample in series["trace"]
			), series["trace"])
			self.assertEqual(
				Path(host["samples_file"]),
				Path(result["run_dir"]) / workspace.HOST_LOAD_SAMPLES_FILE,
			)
			self.assertEqual(series["wait"], host["wait"]["last_samples"])
			values = [sample["others_percent"] for sample in series["trace"]]
			self.assertEqual(len(values), trace["samples"])
			self.assertEqual(max(values), trace["max_percent"])
			self.assertAlmostEqual(
				sum(values) / len(values), trace["mean_percent"], delta=0.01,
			)
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["verdict_hint"], "complete")

	@needs_host_load_reader
	def test_test_run_host_load_quiet_control_ignores_its_own_cpu(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			exe = write_python_client(
				debug / "Telegram", "-c", "import time; time.sleep(2)",
			)
			scope = ProcessScope()
			marks = {}
			data = bytes(8 << 20)
			burning = threading.Event()
			stop = threading.Event()
			self.addCleanup(stop.set)
			hashed = {}

			def hash_in_this_process():
				start, cpu = time.monotonic(), time.thread_time()
				burning.set()
				while not stop.is_set():
					hashlib.sha256(data).digest()
				hashed.update(
					start=start, end=time.monotonic(), cpu=time.thread_time() - cpu,
				)

			worker = threading.Thread(target=hash_in_this_process, daemon=True)
			real_start = workspace.HostLoadMonitor.start_trace
			real_stop = workspace.HostLoadMonitor.stop_trace

			def start_trace(monitor, process):
				marks["client"] = process.pid
				worker.start()
				self.assertTrue(burning.wait(HOST_LOAD_FIXTURE_TIMEOUT))
				real_start(monitor, process)
				marks["trace"] = monitor.trace_origin

			def stop_trace(monitor):
				stop.set()
				if worker.is_alive():
					worker.join(HOST_LOAD_FIXTURE_TIMEOUT)
				real_stop(monitor)

			with (
				scope.installed(),
				patch_monitor("start_trace", start_trace),
				patch_monitor("stop_trace", stop_trace),
			):
				result = run_test_run(exe, root / "run1", **host_load_test_options())
			self.assertFalse(worker.is_alive())
			host = result["host_load"]
			threshold = host["threshold_percent"]
			series = host_load_series(result)
			self.assertLessEqual({os.getpid(), marks["client"]}, set(scope.seen))
			self.assertIs(host["wait"]["met"], True)
			self.assertLessEqual(
				host["wait"]["waited_seconds"], 0.5 + 0.25 + 0.5,
				"hold plus one interval plus 0.5 s of scheduling slack",
			)
			trace = host["trace"]
			self.assertGreaterEqual(trace["samples"], 3)
			self.assertEqual(trace["over_threshold"], 0, series["trace"])
			self.assertLess(trace["max_percent"], threshold)
			self.assertIsNone(trace["error"])
			trace_end = marks["trace"] + series["trace"][-1]["seconds"]
			self.assertGreater(
				cpu_percent_within(hashed, marks["trace"], trace_end), threshold,
			)
			client_children = [
				entry for entry in host["excluded"]["client_processes"]
				if entry["pid"] != marks["client"]
			]
			self.assertTrue(client_children, host["excluded"])
			self.assertEqual(result["verdict_hint"], "complete")

	@needs_host_load_reader
	def test_test_run_host_load_waits_while_a_build_tool_runs(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			exe = write_complete_markers_exe(debug / "Telegram")
			if os.name == "nt":
				tool = root / "tools" / "cl.exe"
				tool.parent.mkdir()
				shutil.copyfile(
					Path(os.environ["SystemRoot"]) / "System32" / "PING.EXE", tool,
				)
				arguments = ["-n", "3", "127.0.0.1"]
			else:
				tool = compile_c_fixture(root / "tools" / "clang", SLEEPER_SOURCE)
				arguments = ["2"]
			scope = ProcessScope()
			tools = []
			marks = {}
			real_wait = workspace.HostLoadMonitor.wait
			real_start = workspace.HostLoadMonitor.start_trace

			def wait(monitor):
				tools.append(owned_process(self, [str(tool), *arguments]))
				return real_wait(monitor)

			def start_trace(monitor, process):
				marks["tool_exit"] = tools[0].poll()
				real_start(monitor, process)

			with (
				scope.installed(),
				patch_monitor("wait", wait),
				patch_monitor("start_trace", start_trace),
			):
				result = run_test_run(exe, root / "run1", **host_load_test_options())
			stand_in = {"name": tool.name, "pid": tools[0].pid}
			host = result["host_load"]
			series = host_load_series(result)
			self.assertIn(tools[0].pid, scope.seen)
			self.assertEqual(marks["tool_exit"], 0)
			self.assertIs(host["wait"]["met"], True)
			self.assertIn(stand_in, host["wait"]["build_tools_seen"])
			self.assertTrue(any(
				stand_in in sample["build_tools"]
				and sample["others_percent"] < host["threshold_percent"]
				for sample in series["wait"]
			), series["wait"])
			self.assertEqual(result["verdict_hint"], "complete")

	@needs_macos
	def test_test_run_host_load_excludes_a_background_client_and_its_helper(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			debug = make_portable_root(root)
			script = write_burn_script(root)
			exe = compile_background_client(debug / "Telegram.app")
			for outside in (False, True):
				with self.subTest(outside=outside):
					run = root / ("outside" if outside else "quiet")
					run.mkdir()
					announced = run / "client.json"
					helped = run / "helper.json"
					burned = run / "burner.json"
					scope = ProcessScope([announced, f"{helped}.ready"])
					burners = []
					marks = {}
					real_wait = workspace.HostLoadMonitor.wait
					real_start = workspace.HostLoadMonitor.start_trace

					def wait(monitor):
						waited = real_wait(monitor)
						if outside:
							burners.append(start_burner(self, script, 2.0, burned))
						return waited

					def start_trace(monitor, process):
						marks["launcher"] = process.pid
						real_start(monitor, process)
						marks["trace"] = monitor.trace_origin

					with (
						scope.installed(),
						patch_monitor("wait", wait),
						patch_monitor("start_trace", start_trace),
					):
						result = run_test_run(
							exe, run / "evidence",
							env=background_client_env(script, 1.5, helped, announced),
							**host_load_test_options(),
						)
					client = read_json(announced)["pid"]
					helper = read_burn_record(helped)
					host = result["host_load"]
					threshold = host["threshold_percent"]
					series = host_load_series(result)
					trace = host["trace"]
					excluded = host["excluded"]
					members = {
						(entry["name"], entry["pid"])
						for entry in excluded["client_processes"]
					}
					self.assertEqual(result["launch_method"], "background")
					self.assertEqual(
						result["launched_exe"],
						str(workspace.client_executables(exe)[1]),
					)
					self.assertLessEqual(
						{marks["launcher"], client, helper["pid"]}, set(scope.seen),
					)
					orphan = scope.seen[helper["pid"]]
					self.assertEqual(scope.seen[marks["launcher"]]["name"], "open")
					self.assertEqual(scope.seen[client]["name"], exe.name)
					self.assertEqual(orphan["parent_pid"], 1)
					self.assertNotEqual(orphan["name"], exe.name)
					self.assertEqual(excluded["client_pid"], marks["launcher"])
					self.assertEqual(excluded["test_run_pid"], os.getpid())
					self.assertLessEqual({
						("open", marks["launcher"]),
						(exe.name, client),
						(orphan["name"], helper["pid"]),
					}, members)
					self.assertEqual(set(host), {
						"excluded", "hold_seconds", "interval_seconds",
						"logical_processors", "max_seconds", "samples_file",
						"samples_file_error", "threshold_percent", "trace",
						"unsupported", "wait",
					})
					self.assertIsNone(host["unsupported"])
					self.assertEqual(host["logical_processors"], os.cpu_count())
					self.assertIsNone(host["samples_file_error"])
					self.assertEqual(
						Path(host["samples_file"]),
						Path(result["run_dir"]) / workspace.HOST_LOAD_SAMPLES_FILE,
					)
					self.assertIs(host["wait"]["met"], True)
					self.assertEqual(
						series["wait"][-workspace.HOST_LOAD_LAST_SAMPLES:],
						host["wait"]["last_samples"],
					)
					self.assertIsNone(trace["error"])
					self.assertGreaterEqual(trace["samples"], 3)
					values = [sample["others_percent"] for sample in series["trace"]]
					self.assertEqual(len(values), trace["samples"])
					self.assertEqual(max(values), trace["max_percent"])
					self.assertAlmostEqual(
						sum(values) / len(values), trace["mean_percent"], delta=0.01,
					)
					trace_end = marks["trace"] + series["trace"][-1]["seconds"]
					self.assertGreater(
						cpu_percent_within(helper, marks["trace"], trace_end), threshold,
					)
					if outside:
						self.assertEqual(burners[0].wait(HOST_LOAD_FIXTURE_TIMEOUT), 0)
						burner = read_burn_record(burned)
						self.assertIn(burner["pid"], scope.seen)
						self.assertNotIn(burner["pid"], {pid for _, pid in members})
						self.assertGreater(
							cpu_percent_within(burner, marks["trace"], trace_end),
							threshold,
						)
						self.assertGreater(trace["mean_percent"], threshold)
						self.assertGreater(trace["max_percent"], threshold)
						self.assertGreater(trace["over_threshold"], 0)
						self.assertTrue(any(
							burner["pid"] in [entry["pid"] for entry in sample["top"]]
							for sample in series["trace"]
						), series["trace"])
					else:
						self.assertEqual(trace["over_threshold"], 0, series["trace"])
						self.assertLess(trace["max_percent"], threshold)
					self.assertEqual(result["outcome"], "exited")
					self.assertIsNone(result["exit_code"])
					self.assertEqual(result["launcher_exit_code"], 0)
					self.assertEqual(result["verdict_hint"], "complete")

	@needs_windows
	def test_windows_process_snapshot_grows_and_reads_this_process(self):
		size, records = workspace.windows_process_snapshot(64)
		me = records[os.getpid()]
		self.assertGreater(size, 64)
		self.assertNotIn(0, records)
		self.assertEqual(me["parent_pid"], os.getppid())
		self.assertTrue(me["name"])
		self.assertGreater(me["cpu"], 0)
		self.assertGreater(me["created"], 0)

	@needs_macos
	def test_macos_process_snapshot_reads_processes_and_the_machine(self):
		with tempfile.TemporaryDirectory() as temporary:
			tool = compile_c_fixture(
				Path(temporary).resolve() / "host-load-sleeper", SLEEPER_SOURCE,
			)
			sleeper = owned_process(self, [str(tool), "1"])
			records, busy = workspace.macos_process_snapshot()
			mine = workspace.macos_process_details(os.getpid())
			child = workspace.macos_process_details(sleeper.pid)
			self.assertEqual(sleeper.wait(HOST_LOAD_FIXTURE_TIMEOUT), 0)
		me = records[os.getpid()]
		spawned = records[sleeper.pid]
		launchd = records[1]
		self.assertNotEqual(os.geteuid(), 0)
		self.assertNotIn(0, records)
		self.assertEqual(me["parent_pid"], os.getppid())
		self.assertEqual(me["name"], Path(mine["path"]).name[:15])
		self.assertGreater(me["cpu"], 0)
		self.assertEqual(me["created"], mine["created"])
		self.assertEqual(spawned["parent_pid"], os.getpid())
		self.assertEqual(spawned["name"], tool.name[:15])
		self.assertIsNotNone(spawned["cpu"])
		self.assertGreater(spawned["created"], me["created"])
		self.assertEqual(child["created"], spawned["created"])
		self.assertEqual(child["path"], str(tool))
		self.assertIsNotNone(mine["responsible"])
		self.assertEqual(child["responsible"], mine["responsible"])
		responsible, identity = mine["responsible"]
		self.assertEqual(records[responsible]["created"], identity)
		self.assertEqual(
			(launchd["name"], launchd["cpu"], launchd["parent_pid"]),
			("launchd", None, 0),
		)
		self.assertIsInstance(busy, int)
		self.assertGreater(busy, 0)

	@needs_macos
	def test_macos_process_snapshot_releases_its_host_port_and_cpu_array(self):
		library, task_self = workspace.macos_system_library()
		for inconsistent in (0, 1):
			with self.subTest(inconsistent=inconsistent):
				hosts = []
				arrays = []
				spy = mock.Mock(wraps=library)

				def host_self():
					hosts.append(library.mach_host_self())
					return hosts[-1]

				def processor_info(host, flavor, processors, array, words):
					status = library.host_processor_info(
						host, flavor, processors, array, words,
					)
					arrays.append((
						ctypes.cast(array._obj, ctypes.c_void_p).value,
						words._obj.value * ctypes.sizeof(ctypes.c_uint32),
					))
					processors._obj.value += inconsistent
					return status

				spy.mach_host_self.side_effect = host_self
				spy.host_processor_info.side_effect = processor_info
				with mock.patch.object(
					workspace, "macos_system_library", return_value=(spy, task_self),
				):
					if inconsistent:
						with self.assertRaisesRegex(
							OSError, "^host_processor_info returned ",
						):
							workspace.macos_process_snapshot()
					else:
						records, busy = workspace.macos_process_snapshot()
						self.assertIn(os.getpid(), records)
						self.assertGreater(busy, 0)
				self.assertEqual(len(hosts), 1)
				self.assertEqual(len(arrays), 1)
				address, size = arrays[0]
				self.assertTrue(address)
				self.assertGreater(size, 0)
				self.assertEqual(
					spy.vm_deallocate.call_args_list,
					[mock.call(task_self, address, size)],
				)
				self.assertEqual(
					spy.mach_port_deallocate.call_args_list,
					[mock.call(task_self, hosts[0])],
				)

	@needs_macos
	def test_host_load_reads_one_busy_thread_as_one_processor(self):
		monitor = workspace.HostLoadMonitor(workspace.host_load_parameters(
			SimpleNamespace(**host_load_test_options()),
		))
		scope = ProcessScope()
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			record = root / "burner.json"
			with scope.installed():
				baseline = monitor._observe(time.monotonic)
				burner = start_burner(
					self, write_burn_script(root), 1.0, record,
					linger=HOST_LOAD_FIXTURE_TIMEOUT,
				)
				# the burner writes its record just before it goes idle
				time.sleep(0.05)
				observed = monitor._observe(time.monotonic)
			work = read_json(record)
		elapsed = observed[0] - baseline[0]
		spent = work["process_cpu"]
		stated = (
			f"burner cpu {spent:.3f} s, {elapsed:.3f} s between the readings: "
			f"duty {spent / elapsed:.2f} over the readings, "
			f"{work['cpu'] / (work['end'] - work['start']):.2f} during the burn"
		)
		# under 50 ms the 10% allowance nears the two cpu clocks' skew
		if spent < 0.05:
			self.skipTest(f"{stated}: too little cpu to check the units")
		shares = {entry["pid"]: entry["percent"] for entry in observed[3]}
		expected = 100 * spent / (elapsed * os.cpu_count())
		self.assertIn(burner.pid, shares, observed)
		self.assertAlmostEqual(
			shares[burner.pid], expected, delta=expected * 0.1, msg=stated,
		)
		self.assertIsNone(observed[4])

	@needs_macos
	def test_host_load_counts_machine_cpu_no_process_explains(self):
		monitor = workspace.HostLoadMonitor(workspace.host_load_parameters(
			SimpleNamespace(**host_load_test_options()),
		))
		readings = []
		real = workspace.host_process_snapshot

		def snapshot(size):
			readings.append(real(size))
			return readings[-1]

		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary).resolve()
			script = write_burn_script(root)
			record = root / "burner.json"
			with mock.patch.object(
				workspace, "host_process_snapshot", side_effect=snapshot,
			):
				baseline = monitor._observe(time.monotonic)
				burner = owned_process(
					self, [sys.executable, "-I", str(script), "2.0", str(record)],
				)
				self.assertEqual(burner.wait(HOST_LOAD_FIXTURE_TIMEOUT), 0)
				observed = monitor._observe(time.monotonic)
			work = read_burn_record(record)
		count = monitor.processors
		scale = (observed[0] - baseline[0]) * 10**7 * count
		machine = readings[1][2] - readings[0][2]
		burned = work["cpu"] * 10**7
		allowance = count * 3 * 10**7 // os.sysconf("SC_CLK_TCK") + 10**5
		stated = (
			f"machine {machine / 10**7:.3f} s, burner {work['cpu']:.3f} s, "
			f"allowance {allowance / 10**7:.3f} s: one tick per logical "
			"processor and counted state, and 10 ms of read skew"
		)
		self.assertNotEqual(os.geteuid(), 0)
		self.assertEqual(len(readings), 2)
		for _, records, _ in readings:
			self.assertNotIn(burner.pid, records)
			self.assertEqual(
				(records[1]["name"], records[1]["cpu"]), ("launchd", None),
			)
		self.assertLess(baseline[0], work["start"])
		self.assertLess(work["end"], observed[0])
		self.assertGreaterEqual(machine, burned - allowance, stated)
		self.assertLessEqual(machine, scale + allowance, stated)
		self.assertGreaterEqual(observed[2] * scale / 100, burned - allowance, stated)
		self.assertTrue(0 <= observed[4] < float("inf"), observed)

	def test_host_load_wait_meets_its_hold_and_bound(self):
		other = os.getpid() + 1
		for name, hold, bound, loads, met, percents, sleeps in (
			(
				"busy then calm", 2.0, 30.0, [2, 2, 2, 0],
				True, [12.5, 12.5, 12.5, 0.0, 0.0], [1.0] * 5,
			),
			(
				"busy restarts the hold", 2.0, 30.0, [0, 2, 0],
				True, [0.0, 12.5, 0.0, 0.0], [1.0] * 4,
			),
			("quiet", 2.0, 30.0, [0], True, [0.0, 0.0], [1.0] * 2),
			("the threshold is busy", 2.0, 4.0, [1], False, [6.25] * 4, [1.0] * 4),
			("no wait", 2.0, 0.0, [0], False, [], []),
			("bound below an interval", 2.0, 0.5, [0], False, [0.0], [0.5]),
			("hold beyond the bound", 5.0, 3.0, [0], False, [0.0] * 3, [1.0] * 3),
		):
			with self.subTest(name):
				clock = FakeClock()
				monitor = fake_host_load_monitor(hold, bound)
				with mock.patch.object(
					workspace, "host_process_snapshot",
					side_effect=load_snapshots(other, loads),
				):
					result = monitor.wait(clock=clock, sleep=clock.sleep)
				self.assertIs(result["met"], met)
				self.assertIsNone(result["error"])
				self.assertEqual(
					[sample["others_percent"] for sample in result["last_samples"]],
					percents,
				)
				self.assertEqual(clock.sleeps, sleeps)
				self.assertEqual(result["waited_seconds"], sum(sleeps))

	def test_host_load_sample_math_and_process_identities(self):
		me = os.getpid()
		(
			other, client, child, grandchild, newcomer, adopted, tool, server,
			helper, orphan, outsider,
		) = range(me + 1, me + 12)

		def process(cpu, created, name, parent=1):
			return {
				"cpu": round(cpu * 10**7),
				"created": created,
				"name": name,
				"parent_pid": parent,
			}

		identities = [
			({
				me: process(0, 1, "python.exe"),
				other: process(0, 2, "other.exe"),
				client: process(0, 3, "cmd.exe", me),
				child: process(0, 4, "python.exe", client),
			}, None, [], []),
			({
				me: process(5, 1, "python.exe"),
				other: process(1, 2, "other.exe"),
				client: process(2, 3, "cmd.exe", me),
				child: process(3, 4, "python.exe", client),
			}, 6.25, [(other, 6.25)], []),
			({
				me: process(9, 1, "python.exe"),
				other: process(1, 2, "other.exe"),
				client: process(3, 3, "cmd.exe", me),
				grandchild: process(2, 5, "python.exe", child),
				newcomer: process(0.5, 6, "new.exe"),
			}, 3.125, [(newcomer, 3.125)], []),
			({
				me: process(12, 1, "python.exe"),
				other: process(0.25, 7, "reused.exe"),
				client: process(0.5, 8, "reused.exe"),
				grandchild: process(4, 5, "python.exe", child),
				newcomer: process(0.5, 6, "new.exe"),
				adopted: process(1, 9, "adopted.exe", client),
			}, 10.9375, [(adopted, 6.25), (client, 3.125), (other, 1.5625)], []),
			({
				me: process(12, 1, "python.exe"),
				grandchild: process(4, 5, "python.exe", child),
				tool: process(0, 10, "Cl.Exe"),
				server: process(1, 11, "MSPDBSRV.EXE"),
			}, 6.25, [(server, 6.25)], [{"name": "Cl.Exe", "pid": tool}]),
		]
		reused_parent = [
			({
				me: process(0, 1, "python.exe"),
				client: process(0, 3, "cmd.exe", me),
				helper: process(0, 20, "helper.exe", client),
			}, None, [], []),
			({
				me: process(0, 1, "python.exe"),
				client: process(0, 3, "cmd.exe", me),
				helper: process(0, 30, "other.exe"),
				orphan: process(1, 25, "python.exe", helper),
				outsider: process(1, 40, "burner.exe", helper),
			}, 6.25, [(outsider, 6.25)], []),
			({
				me: process(0, 1, "python.exe"),
				client: process(0, 3, "cmd.exe", me),
				helper: process(0, 50, "reused.exe"),
				orphan: process(2, 25, "python.exe", helper),
				outsider: process(2, 40, "burner.exe", helper),
			}, 6.25, [(outsider, 6.25)], []),
		]
		for name, steps, members in (
			("identities", identities, {(client, 3), (child, 4), (grandchild, 5)}),
			(
				"reused external parent", reused_parent,
				{(client, 3), (helper, 20), (orphan, 25)},
			),
		):
			clock = FakeClock()
			monitor = fake_host_load_monitor()
			monitor.build_tools = workspace.HOST_LOAD_BUILD_TOOLS
			monitor.client_pid = client
			with mock.patch.object(
				workspace, "host_process_snapshot",
				side_effect=[(64, records, None) for records, *_ in steps],
			):
				for index, (_, percent, top, tools) in enumerate(steps):
					with self.subTest(name, step=index):
						(
							_, seen_tools, seen_percent, seen_top, unattributed,
						) = monitor._observe(clock)
						self.assertIsNone(unattributed)
						self.assertEqual(seen_percent, percent)
						self.assertEqual(
							[(entry["pid"], entry["percent"]) for entry in seen_top or []],
							top,
						)
						self.assertEqual(seen_tools, tools)
					clock.sleep(1.0)
			with self.subTest(name, client=True):
				self.assertEqual(set(monitor.client), members)

	def test_host_load_machine_counter_math(self):
		me = os.getpid()
		other, client, newcomer, launchd = me + 1, me + 2, me + 3, 1

		def process(cpu, created, name, parent=1):
			return {
				"cpu": None if cpu is None else round(cpu * 10**7),
				"created": created,
				"name": name,
				"parent_pid": parent,
			}

		first = {
			me: process(0, 10, "Python"),
			other: process(0, 11, "other"),
			client: process(0, 12, "Telegram", me),
			launchd: process(None, 1, "launchd", 0),
		}
		second = {
			me: process(0.5, 10, "Python"),
			other: process(1, 11, "other"),
			client: process(1, 12, "Telegram", me),
			launchd: process(None, 1, "launchd", 0),
		}
		for name, steps in (
			("no machine counter", [
				("baseline", first, None, None, None, []),
				("readable others only", second, None, 6.25, None, [(other, 6.25)]),
			]),
			("machine counter", [
				("baseline", first, 100, None, None, []),
				(
					"busy above the readable sum less self and client",
					second, 104, 15.625, 9.375, [(other, 6.25)],
				),
				(
					"a newcomer's lifetime above the busy delta",
					{
						**second,
						other: process(3, 11, "other"),
						newcomer: process(3, 13, "clangd"),
					},
					106.5, 15.625, 0.0, [(newcomer, 18.75), (other, 12.5)],
				),
				(
					"readable to unreadable and unreadable to readable",
					{
						**second,
						other: process(None, 11, "other"),
						launchd: process(7, 1, "launchd", 0),
						newcomer: process(3, 13, "clangd"),
					},
					107.5, 6.25, 6.25, [],
				),
				(
					"excluded cpu above the busy delta",
					{
						**second,
						client: process(4, 12, "Telegram", me),
						launchd: process(7, 1, "launchd", 0),
						newcomer: process(3, 13, "clangd"),
					},
					108.5, 0.0, 0.0, [],
				),
				(
					"a reused client pid is other load",
					{
						**second,
						client: process(0.5, 14, "reused"),
						launchd: process(7, 1, "launchd", 0),
						newcomer: process(3, 13, "clangd"),
					},
					109.5, 6.25, 3.125, [(client, 3.125)],
				),
			]),
		):
			clock = FakeClock()
			monitor = fake_host_load_monitor()
			monitor.client_pid = client
			with mock.patch.object(
				workspace, "host_process_snapshot",
				side_effect=[
					(64, records, None if busy is None else round(busy * 10**7))
					for _, records, busy, *_ in steps
				],
			):
				for label, _, _, percent, unattributed, top in steps:
					with self.subTest(name, step=label):
						(
							_, _, seen_percent, seen_top, seen_unattributed,
						) = monitor._observe(clock)
						self.assertEqual(seen_percent, percent)
						self.assertEqual(seen_unattributed, unattributed)
						self.assertEqual(
							[(entry["pid"], entry["percent"]) for entry in seen_top or []],
							top,
						)
					clock.sleep(1.0)
		clock = FakeClock()
		monitor = fake_host_load_monitor()
		with mock.patch.object(
			workspace, "host_process_snapshot",
			side_effect=[(64, first, 10**9), (64, first, 10**9 - 1)],
		):
			result = monitor.wait(clock=clock, sleep=clock.sleep)
		self.assertIsNone(result["met"])
		self.assertRegex(result["error"], "^ValueError: .*backwards")
		self.assertEqual(result["last_samples"], [])

	def test_host_load_samples_add_unattributed_cpu_only_with_a_counter(self):
		me, other = os.getpid(), os.getpid() + 1

		def readings(counter):
			step = 0
			while True:
				yield 64, {
					me: {"cpu": 0, "created": 10, "name": "Python", "parent_pid": 1},
					other: {
						"cpu": step * 123456, "created": 11, "name": "other",
						"parent_pid": 1,
					},
				}, None if counter is None else step * counter
				step += 1

		for counter, others, extra in (
			(1234567, 0.77, {"unattributed_percent": 0.69}),
			(None, 0.08, {}),
		):
			with (
				self.subTest(counter=counter),
				tempfile.TemporaryDirectory() as temporary,
			):
				clock = FakeClock()
				monitor = fake_host_load_monitor()
				process = SimpleNamespace(
					pid=other + 1, poll=iter([None, None, 0]).__next__,
				)
				with mock.patch.object(
					workspace, "host_process_snapshot", side_effect=readings(counter),
				):
					wait = monitor.wait(clock=clock, sleep=clock.sleep)
					monitor.interval = 0.01
					monitor.start_trace(process)
					monitor.worker.join(HOST_LOAD_FIXTURE_TIMEOUT)
				report = monitor.report(Path(temporary))
				expected = [
					{
						"build_tools": [],
						"others_percent": others,
						"seconds": seconds,
						"top": [{"name": "other", "percent": 0.08, "pid": other}],
						**extra,
					}
					for seconds in (1.0, 2.0)
				]
				self.assertIs(wait["met"], True)
				self.assertEqual(wait["last_samples"], expected)
				self.assertIsNone(report["trace"]["error"])
				self.assertEqual(report["trace"]["samples"], 2)
				text = Path(report["samples_file"]).read_text(encoding="utf-8")
				lines = [json.loads(line) for line in text.splitlines()]
				self.assertEqual(
					[line.pop("phase") for line in lines],
					["wait", "wait", "trace", "trace"],
				)
				self.assertEqual(lines[:2], expected)
				for line in lines[2:]:
					self.assertEqual(
						set(line),
						{"build_tools", "others_percent", "seconds", "top", *extra},
					)

	def test_host_load_background_client_identities(self):
		me = os.getpid()
		exe = "/Applications/Telegram.app/Contents/MacOS/Telegram"
		(
			launcher, old, client, unrelated, helper, child, grandchild,
			wrong_responsible, wrong_id, newer, adopted, stale,
		) = range(me + 1, me + 13)

		def process(created, name, parent=1):
			return {"cpu": 0, "created": created, "name": name, "parent_pid": parent}

		def details(created=None, path=None, responsible=None):
			return {"created": created, "path": path, "responsible": responsible}

		started = {
			me: process(10, "Python"),
			old: process(5, "Telegram"),
			launcher: process(100, "open", me),
			client: process(101, "xpcproxy"),
			unrelated: process(102, "other"),
			helper: process(103, "Python"),
		}
		joined = {
			(launcher, 100), (client, 101), (helper, 103), (child, 104),
			(grandchild, 105),
		}
		steps = [
			(
				"the launcher is not read yet",
				{me: process(10, "Python"), old: process(5, "Telegram")},
				{old: details(5, exe, (old, 5))},
				[],
				set(),
			),
			(
				"the client before its exec and a missed helper lookup",
				started,
				{
					old: details(5, exe, (old, 5)),
					client: details(101, "/usr/libexec/xpcproxy", (client, 101)),
					unrelated: details(102, "/bin/other", (unrelated, 102)),
				},
				[client, unrelated, helper],
				{(launcher, 100)},
			),
			(
				"the client, its helper and their descendants join together",
				{
					**started,
					client: process(101, "Telegram"),
					child: process(104, "Telegram", client),
					grandchild: process(105, "sh", helper),
					wrong_responsible: process(106, "agent"),
					wrong_id: process(107, "Telegram"),
				},
				{
					old: details(5, exe, (old, 5)),
					client: details(101, exe, (client, 101)),
					unrelated: details(102, "/bin/other", (unrelated, 102)),
					helper: details(103, "/usr/bin/python3", (client, 101)),
					wrong_responsible: details(106, "/bin/agent", (client, 999)),
					wrong_id: details(555, exe, (client, 101)),
				},
				[client, unrelated, helper, wrong_responsible, wrong_id],
				joined,
			),
			(
				"reused launcher and client pids inherit nothing",
				{
					me: process(10, "Python"),
					old: process(5, "Telegram"),
					helper: process(103, "Python"),
					grandchild: process(105, "sh", helper),
					client: process(200, "reused"),
					newer: process(201, "newer"),
					adopted: process(202, "adopted"),
					launcher: process(203, "open"),
					stale: process(204, "stale"),
				},
				{
					old: details(5, exe, (old, 5)),
					client: details(200, "/bin/reused", (client, 200)),
					newer: details(201, "/bin/newer", (client, 200)),
					adopted: details(202, "/bin/adopted", (helper, 103)),
					launcher: details(203, "/usr/bin/open", (launcher, 203)),
					stale: details(204, "/bin/stale", (client, 101)),
				},
				[client, newer, adopted, launcher, stale],
				joined | {(adopted, 202)},
			),
		]
		clock = FakeClock()
		monitor = fake_host_load_monitor(background_exe=PurePosixPath(exe))
		monitor.client_pid = launcher
		self.assertEqual(monitor.background_exe, exe)
		lookups = []
		answers = {}

		def lookup(pid):
			lookups.append(pid)
			return answers.get(pid, details())

		with mock.patch.object(
			workspace, "macos_process_details", side_effect=lookup,
		):
			for label, records, replies, looked_up, members in steps:
				answers.clear()
				answers.update(replies)
				lookups.clear()
				with (
					self.subTest(label),
					mock.patch.object(
						workspace, "host_process_snapshot",
						return_value=(64, records, None),
					),
				):
					monitor._observe(clock)
					self.assertEqual(lookups, looked_up)
					self.assertEqual(set(monitor.client), members)
				clock.sleep(1.0)
		self.assertEqual(monitor.launcher_created, 100)
		for root, readings, members in (
			(launcher, [steps[0][1], steps[2][1]], set()),
			(client, [steps[2][1]], {(client, 101), (child, 104)}),
		):
			with (
				self.subTest("a direct launch", root=root),
				mock.patch.object(workspace, "macos_process_details") as never,
			):
				clock = FakeClock()
				direct = fake_host_load_monitor()
				direct.client_pid = root
				for records in readings:
					with mock.patch.object(
						workspace, "host_process_snapshot",
						return_value=(64, records, None),
					):
						direct._observe(clock)
					clock.sleep(1.0)
				never.assert_not_called()
				self.assertEqual(set(direct.client), members)

	def test_host_load_supports_windows_and_macos_with_their_own_tools(self):
		self.assertIsNone(workspace.host_load_unsupported_reason("win32"))
		self.assertIsNone(workspace.host_load_unsupported_reason("darwin"))
		self.assertEqual(
			workspace.host_load_unsupported_reason("linux"),
			"host-load sampling needs Windows or macOS, this host is linux",
		)
		self.assertEqual(
			workspace.host_load_unsupported_reason(),
			workspace.host_load_unsupported_reason(sys.platform),
		)
		windows = workspace.HOST_LOAD_BUILD_TOOLS
		macos = workspace.HOST_LOAD_MACOS_BUILD_TOOLS
		self.assertEqual(
			windows, workspace.BUILD_LOCK_PROCESS_NAMES - {"mspdbsrv.exe"},
		)
		self.assertTrue(all(name.endswith(".exe") for name in windows), windows)
		self.assertLessEqual({"clang", "cmake", "ld", "xcodebuild"}, macos)
		self.assertTrue(all(
			name == name.casefold() and len(name) <= 15 and not name.endswith(".exe")
			for name in macos
		), macos)
		me = os.getpid()
		records = {
			pid: {"cpu": cpu, "created": pid - me + 1, "name": name, "parent_pid": 1}
			for pid, cpu, name in (
				(me, 0, "Python"),
				(me + 1, None, "Clang"),
				(me + 2, 0, "clangd"),
				(me + 3, 0, "SWBBuildService"),
				(me + 4, None, "XCBBuildService"),
				(me + 5, 0, "CL.EXE"),
			)
		}
		for platform, tools, gating in (
			("darwin", macos, [{"name": "Clang", "pid": me + 1}]),
			("win32", windows, [{"name": "CL.EXE", "pid": me + 5}]),
		):
			with self.subTest(platform):
				with mock.patch.object(workspace.sys, "platform", platform):
					monitor = fake_host_load_monitor()
				self.assertIs(monitor.build_tools, tools)
				with mock.patch.object(
					workspace, "host_process_snapshot",
					return_value=(64, records, None),
				):
					self.assertEqual(monitor._observe(FakeClock())[1], gating)

	def test_test_run_host_load_stays_off_without_its_flag(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_complete_markers_exe(debug / "Telegram")
			plain = ["workspace.py", "test-run", "--exe", str(exe), "--run-dir"]
			with mock.patch("sys.argv", [*plain, str(root / "run0")]):
				args = workspace.parse_args()
			self.assertEqual(
				(
					args.host_load, args.host_load_threshold, args.host_load_hold,
					args.host_load_max, args.host_load_interval,
				),
				(False, 15.0, 5.0, 600.0, 1.0),
			)
			for index, extra in enumerate((
				[],
				["--host-load-threshold", "50", "--host-load-max", "0"],
			)):
				with (
					self.subTest(extra=extra),
					mock.patch("sys.argv", [*plain, str(root / f"run{index}"), *extra]),
				):
					options = dict(vars(workspace.parse_args()))
					with mock.patch.object(
						workspace, "HostLoadMonitor",
						side_effect=AssertionError("HostLoadMonitor constructed"),
					) as monitor:
						result = run_command(options.pop("handler"), **options)
					monitor.assert_not_called()
					self.assertIsNone(result["host_load"])
					self.assertEqual(result["outcome"], "exited")
					self.assertEqual(result["verdict_hint"], "complete")

	def test_test_run_host_load_records_an_unsupported_host(self):
		reason = workspace.host_load_unsupported_reason("linux")
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_complete_markers_exe(debug / "Telegram")
			sleeps = []
			real_wait = workspace.HostLoadMonitor.wait

			def wait(monitor):
				return real_wait(monitor, sleep=sleeps.append)

			with (
				mock.patch.object(
					workspace, "host_load_unsupported_reason", return_value=reason,
				),
				mock.patch.object(workspace, "host_process_snapshot") as snapshot,
				patch_monitor("wait", wait),
				patch_monitor("_trace") as trace,
			):
				result = run_test_run(exe, root / "run1", host_load=True)
			snapshot.assert_not_called()
			trace.assert_not_called()
			self.assertEqual(sleeps, [])
			self.assertEqual(result["host_load"], {
				"excluded": None,
				"hold_seconds": 5.0,
				"interval_seconds": 1.0,
				"logical_processors": None,
				"max_seconds": 600.0,
				"samples_file": None,
				"samples_file_error": None,
				"threshold_percent": 15.0,
				"trace": None,
				"unsupported": reason,
				"wait": None,
			})
			self.assertFalse(
				(root / "run1" / workspace.HOST_LOAD_SAMPLES_FILE).exists()
			)
			self.assertEqual(result["outcome"], "exited")
			self.assertEqual(result["verdict_hint"], "complete")

	def test_test_run_host_load_refuses_bad_values_before_setup(self):
		nan, inf = float("nan"), float("inf")
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_complete_markers_exe(debug / "Telegram")
			run_dir = root / "run1"
			for name, values in (
				("threshold", (0.0, -1.0, 100.5, nan, inf)),
				("hold", (0.0, -1.0, nan, inf)),
				("max", (-1.0, nan, inf)),
				("interval", (0.05, 0.0, -1.0, nan, inf)),
			):
				for value in values:
					with (
						self.subTest(option=name, value=value),
						mock.patch.object(workspace, "HostLoadMonitor") as monitor,
					):
						with self.assertRaisesRegex(
							workspace.WorkspaceError, f"^--host-load-{name} ",
						):
							run_test_run(
								exe, run_dir,
								host_load=True, **{f"host_load_{name}": value},
							)
						monitor.assert_not_called()
						self.assertFalse(run_dir.exists())
						self.assertFalse((debug / workspace.PORTABLE_LIVE).exists())

	def test_test_run_host_load_prerequisites_fail_before_any_reading(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = root / "out" / "Debug"
			exe = write_complete_markers_exe(debug / "Telegram")
			for name, launched, overrides, error in (
				("executable", root / "Telegram.exe", {}, "^Test executable"),
				(
					"portable root", exe, {"portable_root": str(root / "none")},
					"^Portable root",
				),
				("golden", exe, {}, "^Missing golden"),
			):
				with (
					self.subTest(name),
					mock.patch.object(workspace, "HostLoadMonitor") as monitor,
				):
					with self.assertRaisesRegex(workspace.WorkspaceError, error):
						run_test_run(
							launched, root / "run1", host_load=True, **overrides,
						)
					monitor.assert_not_called()
			self.assertFalse((debug / workspace.PORTABLE_LIVE).exists())

	def test_test_run_host_load_waits_after_the_idle_gate_and_setup(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			debug = make_portable_root(root)
			exe = write_complete_markers_exe(debug / "Telegram")
			live = debug / workspace.PORTABLE_LIVE
			events = []
			real_setup = workspace.setup_test_account
			real_kill = workspace.kill_processes_with_executable
			real_wait = workspace.HostLoadMonitor.wait
			real_start = workspace.HostLoadMonitor.start_trace

			def setup(portable):
				events.append("setup")
				return real_setup(portable)

			def kill(path):
				events.append("stragglers")
				return real_kill(path)

			def wait(monitor):
				events.append(("host wait", live.is_dir()))
				return real_wait(monitor)

			def start_trace(monitor, process):
				events.append("launch")
				real_start(monitor, process)

			console = FakeConsole(
				lambda now: now + 0.5,
				on_sleep=lambda seconds: events.append(("idle gate", live.exists())),
			)
			quiet = {os.getpid() + 1: {
				"cpu": 0, "created": 1, "name": "idle.exe", "parent_pid": 1,
			}}
			with (
				console.installed(),
				mock.patch.object(
					workspace, "setup_test_account", side_effect=setup,
				),
				mock.patch.object(
					workspace, "kill_processes_with_executable", side_effect=kill,
				),
				mock.patch.object(
					workspace, "host_load_unsupported_reason", return_value=None,
				),
				mock.patch.object(
					workspace, "host_process_snapshot", return_value=(64, quiet, None),
				),
				patch_monitor("wait", wait),
				patch_monitor("start_trace", start_trace),
			):
				result = run_test_run(
					exe, root / "run1", wait_idle=1.0, wait_idle_max=10.0,
					host_load=True, host_load_hold=2.0, host_load_interval=0.5,
				)
			self.assertEqual(events, [
				("idle gate", False),
				"setup",
				"stragglers",
				("host wait", True),
				"launch",
				"stragglers",
			])
			self.assertIs(result["wait_idle"]["met"], True)
			self.assertIs(result["host_load"]["wait"]["met"], True)
			self.assertLess(
				result["duration_seconds"],
				result["host_load"]["wait"]["waited_seconds"],
			)
			self.assertEqual(result["verdict_hint"], "complete")

	def test_test_run_host_load_keeps_readings_past_a_failed_one(self):
		refusal = "OSError: snapshot refused"
		quiet = {os.getpid() + 1: {
			"cpu": 0, "created": 1, "name": "idle.exe", "parent_pid": 1,
		}}
		for failing in (("wait", 1), ("trace", 3)):
			with (
				self.subTest(failing=failing),
				tempfile.TemporaryDirectory() as temporary,
			):
				root = Path(temporary)
				debug = make_portable_root(root)
				exe = write_python_client(
					debug / "Telegram", "-c", "import time; time.sleep(1)",
				)
				reads = []
				alive_at_report = []
				real_start = workspace.HostLoadMonitor.start_trace
				real_report = workspace.HostLoadMonitor.report

				def snapshot(size):
					reads.append("trace" if "launch" in reads else "wait")
					if (reads[-1], reads.count(reads[-1])) == failing:
						raise OSError("snapshot refused")
					return size, quiet, None

				def start_trace(monitor, process):
					reads.append("launch")
					real_start(monitor, process)

				def report(monitor, run_dir):
					alive_at_report.append(monitor.worker.is_alive())
					return real_report(monitor, run_dir)

				with (
					mock.patch.object(
						workspace, "host_load_unsupported_reason", return_value=None,
					),
					mock.patch.object(
						workspace, "host_process_snapshot", side_effect=snapshot,
					),
					patch_monitor("start_trace", start_trace),
					patch_monitor("report", report),
				):
					result = run_test_run(
						exe, root / "run1",
						host_load=True, host_load_hold=0.2, host_load_interval=0.1,
					)
				wait = result["host_load"]["wait"]
				trace = result["host_load"]["trace"]
				if failing[0] == "wait":
					self.assertIsNone(wait["met"])
					self.assertEqual(wait["error"], refusal)
					self.assertEqual(wait["last_samples"], [])
					self.assertIsNone(trace["error"])
				else:
					self.assertIs(wait["met"], True)
					self.assertIsNone(wait["error"])
					self.assertEqual(trace["samples"], 1)
					self.assertEqual(trace["error"], refusal)
				self.assertEqual(alive_at_report, [False])
				self.assertEqual(result["outcome"], "exited")
				self.assertEqual(result["verdict_hint"], "complete")

	def test_portable_root_for_prefers_app_bundle_parent(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			binary = (
				root / "out" / "Debug" / "Telegram.app"
				/ "Contents" / "MacOS" / "Telegram"
			)
			binary.parent.mkdir(parents=True)
			binary.write_text("", encoding="utf-8")
			self.assertEqual(
				workspace.portable_root_for(binary, None),
				root / "out" / "Debug",
			)
			plain = root / "out" / "Debug" / "Telegram.exe"
			plain.write_text("", encoding="utf-8")
			self.assertEqual(
				workspace.portable_root_for(plain, None),
				root / "out" / "Debug",
			)

	def test_unique_destination_avoids_an_existing_name(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			self.assertEqual(
				workspace.unique_destination(root, "working"),
				root / "working",
			)
			(root / "working").write_text("stale\n", encoding="utf-8")
			self.assertEqual(
				workspace.unique_destination(root, "working"),
				root / "working-02",
			)
			(root / "stale.dmp").write_text("dump\n", encoding="utf-8")
			self.assertEqual(
				workspace.unique_destination(root, "stale.dmp"),
				root / "stale-02.dmp",
			)

	def test_overlay_save_and_apply_roundtrip(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, slot, work, config = source_repo_with_task(root)
			git(
				source, "update-ref",
				workspace.source_task_ref(TASK_ID, "run"), "HEAD",
			)
			tracked = source / "tracked.txt"
			tracked.write_text("base\noverlay\n", encoding="utf-8")
			(work / workspace.OVERLAY_PATHS_FILE).write_text(
				"tracked.txt\n", encoding="utf-8",
			)
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				saved = run_command(
					workspace.command_overlay_save,
					task=TASK_ID,
					restore="run",
				)
			self.assertGreater(saved["patch_bytes"], 0)
			self.assertEqual(saved["restored"], ["tracked.txt"])
			self.assertEqual(
				tracked.read_text(encoding="utf-8"),
				"base\n",
			)
			self.assertEqual(workspace.changed_paths(source), [])

			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				applied = run_command(
					workspace.command_overlay_apply,
					task=TASK_ID,
				)
			self.assertTrue(applied["applied"])
			self.assertEqual(applied["conflicts"], [])
			self.assertEqual(
				tracked.read_text(encoding="utf-8"),
				"base\noverlay\n",
			)

	def test_overlay_apply_reports_a_non_ascii_conflict_literally(self):
		name = "\u00e9\u6587.txt"
		self.assertEqual(name.encode("utf-8"), b"\xc3\xa9\xe6\x96\x87.txt")
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, slot, work, config = source_repo_with_task(root)
			target = source / name
			target.write_text("base\n", encoding="utf-8")
			git(source, "add", "-A")
			git(source, "commit", "-m", "Add the non-ASCII sample")
			git(
				source, "update-ref",
				workspace.source_task_ref(TASK_ID, "run"), "HEAD",
			)
			(work / workspace.OVERLAY_PATHS_FILE).write_text(
				name + "\n", encoding="utf-8",
			)
			target.write_text("overlay\n", encoding="utf-8")
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				saved = run_command(
					workspace.command_overlay_save,
					task=TASK_ID,
					restore="run",
				)
			self.assertEqual(saved["restored"], [name])
			self.assertEqual(target.read_text(encoding="utf-8"), "base\n")
			target.write_text("diverged\n", encoding="utf-8")
			git(source, "add", "-A")
			git(source, "commit", "-m", "Diverge the non-ASCII sample")
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				applied = run_command(
					workspace.command_overlay_apply,
					task=TASK_ID,
				)
			self.assertEqual(applied["conflicts"], [name])
			self.assertFalse(applied["applied"])
			self.assertEqual(applied["outside_inventory"], [])
			self.assertEqual(
				git_bytes(
					source,
					"-c", "core.quotePath=false",
					"diff", "--name-only", "--diff-filter=U",
				).decode("utf-8").splitlines(),
				[name],
			)

	def test_overlay_save_rejects_uninventoried_and_untracked_paths(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, slot, work, config = source_repo_with_task(root)
			(work / workspace.OVERLAY_PATHS_FILE).write_text(
				"tracked.txt\n", encoding="utf-8",
			)
			(source / "tracked.txt").write_text("base\noverlay\n", encoding="utf-8")
			(source / "stray.txt").write_text("stray\n", encoding="utf-8")
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				with self.assertRaisesRegex(
					workspace.WorkspaceError,
					r"outside the overlay inventory: stray\.txt",
				):
					run_command(
						workspace.command_overlay_save,
						task=TASK_ID,
						restore="run",
					)
			(source / "stray.txt").unlink()
			other = source / "other.txt"
			other.write_text("tracked other\n", encoding="utf-8")
			git(source, "add", "other.txt")
			git(source, "commit", "-m", "Add other")
			other.write_text("dirty\n", encoding="utf-8")
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				with self.assertRaisesRegex(workspace.WorkspaceError, "outside"):
					run_command(
						workspace.command_overlay_save,
						task=TASK_ID,
						restore="run",
					)

	def test_overlay_save_preserves_bundle_when_repeat_save_is_empty(self):
		with tempfile.TemporaryDirectory() as temporary:
			source, slot, work, config, module = overlay_repo_with_nested_module(
				temporary,
			)
			(source / "tracked.txt").write_text(
				"base\nroot-overlay\n", encoding="utf-8",
			)
			(module / "tracked.txt").write_text(
				"module-base\nnested-overlay\n", encoding="utf-8",
			)
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				saved = run_command(
					workspace.command_overlay_save,
					task=TASK_ID,
					restore="run",
				)
			self.assertGreater(saved["patch_bytes"], 0)
			self.assertEqual(saved["submodules"], ["dep"])
			self.assertEqual(
				(source / "tracked.txt").read_text(encoding="utf-8"),
				"base\n",
			)
			self.assertEqual(
				(module / "tracked.txt").read_text(encoding="utf-8"),
				"module-base\n",
			)
			snapshot = overlay_bundle_bytes(work)
			self.assertIn(workspace.OVERLAY_PATCH_FILE, snapshot)
			self.assertIn(workspace.OVERLAY_SUBMODULES_FILE, snapshot)
			self.assertTrue(any(
				path.startswith(workspace.OVERLAY_SUBMODULES_DIR + "/")
				for path in snapshot
			))
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				with self.assertRaisesRegex(
					workspace.WorkspaceError,
					r"The overlay diff is empty; nothing to save",
				):
					run_command(
						workspace.command_overlay_save,
						task=TASK_ID,
						restore="run",
					)
			self.assertEqual(overlay_bundle_bytes(work), snapshot)
			self.assertEqual(
				(source / "tracked.txt").read_text(encoding="utf-8"),
				"base\n",
			)
			self.assertEqual(
				(module / "tracked.txt").read_text(encoding="utf-8"),
				"module-base\n",
			)

	def test_overlay_save_preserves_bundle_when_candidate_collection_fails(self):
		with tempfile.TemporaryDirectory() as temporary:
			source, slot, work, config, module = overlay_repo_with_nested_module(
				temporary,
			)
			(source / "tracked.txt").write_text(
				"base\nroot-overlay\n", encoding="utf-8",
			)
			(module / "tracked.txt").write_text(
				"module-base\nnested-overlay\n", encoding="utf-8",
			)
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				run_command(
					workspace.command_overlay_save,
					task=TASK_ID,
					restore="run",
				)
			snapshot = overlay_bundle_bytes(work)
			(source / "tracked.txt").write_text(
				"base\nroot-overlay\n", encoding="utf-8",
			)
			(module / "tracked.txt").write_text(
				"module-base\nnested-overlay\n", encoding="utf-8",
			)
			real = workspace.run_git_binary

			def fail_binary_diff(path, *args):
				if len(args) >= 2 and args[0] == "diff" and args[1] == "--binary":
					raise workspace.WorkspaceError("git failed")
				return real(path, *args)

			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			), mock.patch.object(
				workspace, "run_git_binary", side_effect=fail_binary_diff,
			):
				with self.assertRaisesRegex(workspace.WorkspaceError, "git failed"):
					run_command(
						workspace.command_overlay_save,
						task=TASK_ID,
						restore="run",
					)
			self.assertEqual(overlay_bundle_bytes(work), snapshot)
			self.assertEqual(
				(source / "tracked.txt").read_text(encoding="utf-8"),
				"base\nroot-overlay\n",
			)
			self.assertEqual(
				(module / "tracked.txt").read_text(encoding="utf-8"),
				"module-base\nnested-overlay\n",
			)

	def test_overlay_save_preserves_bundle_when_patch_does_not_verify(self):
		with tempfile.TemporaryDirectory() as temporary:
			source, slot, work, config, module = overlay_repo_with_nested_module(
				temporary,
			)
			(source / "tracked.txt").write_text(
				"base\nroot-overlay\n", encoding="utf-8",
			)
			(module / "tracked.txt").write_text(
				"module-base\nnested-overlay\n", encoding="utf-8",
			)
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				run_command(
					workspace.command_overlay_save,
					task=TASK_ID,
					restore="run",
				)
			snapshot = overlay_bundle_bytes(work)
			(source / "tracked.txt").write_text(
				"base\nroot-overlay\n", encoding="utf-8",
			)
			(module / "tracked.txt").write_text(
				"module-base\nnested-overlay\n", encoding="utf-8",
			)
			real_run = subprocess.run

			def fail_reverse_check(args, **kwargs):
				if (
					isinstance(args, (list, tuple))
					and "apply" in args
					and "--check" in args
					and "--reverse" in args
				):
					return subprocess.CompletedProcess(
						args, 1, stdout="", stderr="patch failed\n",
					)
				return real_run(args, **kwargs)

			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			), mock.patch.object(
				workspace.subprocess, "run", side_effect=fail_reverse_check,
			):
				with self.assertRaisesRegex(
					workspace.WorkspaceError,
					r"The saved overlay patch does not verify",
				):
					run_command(
						workspace.command_overlay_save,
						task=TASK_ID,
						restore="run",
					)
			self.assertEqual(overlay_bundle_bytes(work), snapshot)
			self.assertEqual(
				(source / "tracked.txt").read_text(encoding="utf-8"),
				"base\nroot-overlay\n",
			)
			self.assertEqual(
				(module / "tracked.txt").read_text(encoding="utf-8"),
				"module-base\nnested-overlay\n",
			)

	def test_overlay_save_replacement_removes_obsolete_nested_entries(self):
		with tempfile.TemporaryDirectory() as temporary:
			source, slot, work, config, module = overlay_repo_with_nested_module(
				temporary,
			)
			(source / "tracked.txt").write_text(
				"base\nroot-overlay\n", encoding="utf-8",
			)
			(module / "tracked.txt").write_text(
				"module-base\nnested-overlay\n", encoding="utf-8",
			)
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				first = run_command(
					workspace.command_overlay_save,
					task=TASK_ID,
					restore="run",
				)
			previous = overlay_bundle_bytes(work)
			self.assertEqual(first["submodules"], ["dep"])
			(source / "tracked.txt").write_text(
				"base\nroot-overlay-v2\n", encoding="utf-8",
			)
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				replaced = run_command(
					workspace.command_overlay_save,
					task=TASK_ID,
					restore="run",
				)
			self.assertGreater(replaced["patch_bytes"], 0)
			self.assertEqual(replaced["submodules"], [])
			self.assertIsNotNone(replaced["patch"])
			self.assertFalse((work / workspace.OVERLAY_SUBMODULES_FILE).exists())
			self.assertFalse((work / workspace.OVERLAY_SUBMODULES_DIR).exists())
			self.assertNotEqual(
				overlay_bundle_bytes(work)[workspace.OVERLAY_PATCH_FILE],
				previous[workspace.OVERLAY_PATCH_FILE],
			)
			self.assertEqual(
				(module / "tracked.txt").read_text(encoding="utf-8"),
				"module-base\n",
			)
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				applied = run_command(
					workspace.command_overlay_apply,
					task=TASK_ID,
				)
			self.assertTrue(applied["applied"])
			self.assertEqual(
				(source / "tracked.txt").read_text(encoding="utf-8"),
				"base\nroot-overlay-v2\n",
			)
			self.assertEqual(
				(module / "tracked.txt").read_text(encoding="utf-8"),
				"module-base\n",
			)

	def test_overlay_save_nested_only_replacement_unlinks_root_patch(self):
		with tempfile.TemporaryDirectory() as temporary:
			source, slot, work, config, module = overlay_repo_with_nested_module(
				temporary,
			)
			(source / "tracked.txt").write_text(
				"base\nroot-overlay\n", encoding="utf-8",
			)
			(module / "tracked.txt").write_text(
				"module-base\nnested-overlay\n", encoding="utf-8",
			)
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				run_command(
					workspace.command_overlay_save,
					task=TASK_ID,
					restore="run",
				)
			self.assertTrue((work / workspace.OVERLAY_PATCH_FILE).is_file())
			(module / "tracked.txt").write_text(
				"module-base\nnested-overlay-v2\n", encoding="utf-8",
			)
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				replaced = run_command(
					workspace.command_overlay_save,
					task=TASK_ID,
					restore="run",
				)
			self.assertIsNone(replaced["patch"])
			self.assertEqual(replaced["submodules"], ["dep"])
			self.assertFalse((work / workspace.OVERLAY_PATCH_FILE).exists())
			self.assertTrue((work / workspace.OVERLAY_SUBMODULES_FILE).is_file())
			self.assertEqual(
				(source / "tracked.txt").read_text(encoding="utf-8"),
				"base\n",
			)
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				applied = run_command(
					workspace.command_overlay_apply,
					task=TASK_ID,
				)
			self.assertTrue(applied["applied"])
			self.assertEqual(
				(source / "tracked.txt").read_text(encoding="utf-8"),
				"base\n",
			)
			self.assertEqual(
				(module / "tracked.txt").read_text(encoding="utf-8"),
				"module-base\nnested-overlay-v2\n",
			)

	def test_overlay_save_inventory_refusal_preserves_existing_bundle(self):
		with tempfile.TemporaryDirectory() as temporary:
			source, slot, work, config, module = overlay_repo_with_nested_module(
				temporary,
			)
			(source / "tracked.txt").write_text(
				"base\nroot-overlay\n", encoding="utf-8",
			)
			(module / "tracked.txt").write_text(
				"module-base\nnested-overlay\n", encoding="utf-8",
			)
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				run_command(
					workspace.command_overlay_save,
					task=TASK_ID,
					restore="run",
				)
			snapshot = overlay_bundle_bytes(work)
			(source / "stray.txt").write_text("stray\n", encoding="utf-8")
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				with self.assertRaisesRegex(
					workspace.WorkspaceError,
					r"outside the overlay inventory: stray\.txt",
				):
					run_command(
						workspace.command_overlay_save,
						task=TASK_ID,
						restore="run",
					)
			self.assertEqual(overlay_bundle_bytes(work), snapshot)
			self.assertEqual(
				(source / "tracked.txt").read_text(encoding="utf-8"),
				"base\n",
			)
			self.assertEqual(
				(module / "tracked.txt").read_text(encoding="utf-8"),
				"module-base\n",
			)

	def test_source_commit_stages_owned_paths_and_marks_green(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, slot, work, config = source_repo_with_task(root)
			git(
				source, "update-ref",
				workspace.source_task_ref(TASK_ID, "base"), "HEAD",
			)
			(work / "owned-paths.txt").write_text(
				"tracked.txt\n", encoding="utf-8",
			)
			(source / "tracked.txt").write_text("task\n", encoding="utf-8")
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				result = run_command(
					workspace.command_source_commit,
					task=TASK_ID,
					subject="Correct peer actions",
					mark_green=True,
				)
			self.assertEqual(result["committed"], ["tracked.txt"])
			self.assertTrue(result["marked_green"])
			message = git(source, "show", "-s", "--format=%B", "HEAD")
			self.assertEqual(
				message,
				f"Correct peer actions\n\nTask: {TASK_ID}",
			)
			head = git(source, "rev-parse", "HEAD")
			self.assertEqual(
				workspace.resolved_ref(
					source, workspace.source_task_ref(TASK_ID, "green"),
				),
				head,
			)
			self.assertEqual(
				workspace.resolved_ref(
					source, workspace.source_task_ref(TASK_ID, "run"),
				),
				head,
			)
			verified = run_command(
				workspace.command_source_verify_commit,
				source_root=str(source),
				task=TASK_ID,
				ref="HEAD",
			)
			self.assertTrue(verified["valid"])
			self.assertEqual(verified["subject"], "Correct peer actions")

	def test_source_commit_force_mirrors_head_to_the_checkout_branch(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, slot, work, config = source_repo_with_task(root)
			config["checkout_tag"] = "macbook-twork"
			mirror = root / "mirror.git"
			git(root, "init", "-q", "--bare", str(mirror))
			git(source, "remote", "add", "private", str(mirror))
			(work / "owned-paths.txt").write_text(
				"tracked.txt\n", encoding="utf-8",
			)
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				(source / "tracked.txt").write_text("first\n", encoding="utf-8")
				first = run_command(
					workspace.command_source_commit,
					task=TASK_ID,
					subject="Correct peer actions",
					mark_green=False,
				)
				self.assertEqual(first["mirror"], {
					"branch": "ai-macbook-twork",
					"pushed": True,
					"remote": "private",
				})
				self.assertEqual(
					git(mirror, "rev-parse", "refs/heads/ai-macbook-twork"),
					git(source, "rev-parse", "HEAD"),
				)
				git(source, "reset", "-q", "--hard", "HEAD~1")
				(source / "tracked.txt").write_text("second\n", encoding="utf-8")
				second = run_command(
					workspace.command_source_commit,
					task=TASK_ID,
					subject="Correct peer actions again",
					mark_green=False,
				)
			self.assertTrue(second["mirror"]["pushed"])
			self.assertEqual(
				git(mirror, "rev-parse", "refs/heads/ai-macbook-twork"),
				git(source, "rev-parse", "HEAD"),
			)
			self.assertEqual(
				git(mirror, "for-each-ref", "--format=%(refname)"),
				"refs/heads/ai-macbook-twork",
			)

	def test_source_commit_keeps_the_commit_when_the_mirror_is_unavailable(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, slot, work, config = source_repo_with_task(root)
			config["checkout_tag"] = "macbook-twork"
			(work / "owned-paths.txt").write_text(
				"tracked.txt\n", encoding="utf-8",
			)
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				(source / "tracked.txt").write_text("first\n", encoding="utf-8")
				skipped = run_command(
					workspace.command_source_commit,
					task=TASK_ID,
					subject="Correct peer actions",
					mark_green=False,
				)
				self.assertEqual(skipped["mirror"], {
					"pushed": False,
					"skipped": "no private remote",
				})
				git(source, "remote", "add", "private", str(root / "missing.git"))
				(source / "tracked.txt").write_text("second\n", encoding="utf-8")
				failed = run_command(
					workspace.command_source_commit,
					task=TASK_ID,
					subject="Correct peer actions again",
					mark_green=False,
				)
			self.assertFalse(failed["mirror"]["pushed"])
			self.assertEqual(failed["mirror"]["branch"], "ai-macbook-twork")
			self.assertTrue(failed["mirror"]["error"])
			self.assertEqual(git(source, "rev-list", "--count", "HEAD"), "3")
			self.assertEqual(git(source, "status", "--porcelain"), "")

	def test_source_commit_stages_a_removed_tracked_file(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, slot, work, config = source_repo_with_task(root)
			(work / "owned-paths.txt").write_text(
				"tracked.txt\n", encoding="utf-8",
			)
			git(source, "rm", "-q", "tracked.txt")
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				result = run_command(
					workspace.command_source_commit,
					task=TASK_ID,
					subject="Remove the orphaned tracked file",
					mark_green=False,
				)
			self.assertEqual(result["committed"], ["tracked.txt"])
			self.assertEqual(
				git(source, "show", "--name-status", "--format=", "HEAD"),
				"D\ttracked.txt",
			)
			self.assertEqual(
				git(source, "show", "-s", "--format=%B", "HEAD"),
				f"Remove the orphaned tracked file\n\nTask: {TASK_ID}",
			)
			self.assertFalse((source / "tracked.txt").exists())
			self.assertEqual(git(source, "status", "--porcelain"), "")
			self.assertEqual(git(source, "rev-list", "--count", "HEAD"), "2")

	def test_source_commit_stages_a_non_ascii_tracked_file(self):
		name = "\u00e9\u6587.txt"
		self.assertEqual(name.encode("utf-8"), b"\xc3\xa9\xe6\x96\x87.txt")
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, slot, work, config = source_repo_with_task(root)
			(source / name).write_text("base\n", encoding="utf-8")
			git(source, "add", "-A")
			git(source, "commit", "-m", "Add the non-ASCII sample")
			(work / "owned-paths.txt").write_text(
				name + "\n", encoding="utf-8",
			)
			(source / name).write_text("task\n", encoding="utf-8")
			covered = workspace.path_is_covered
			compared = []

			def record_covered(path, roots):
				compared.append(path)
				return covered(path, roots)

			with (
				mock.patch.object(
					workspace, "task_action_config", return_value=(config, slot),
				),
				mock.patch.object(
					workspace, "path_is_covered", side_effect=record_covered,
				),
			):
				result = run_command(
					workspace.command_source_commit,
					task=TASK_ID,
					subject="Correct the non-ASCII sample",
					mark_green=False,
				)
			self.assertEqual(compared, [name])
			self.assertEqual(result["committed"], [name])
			self.assertEqual(
				git_bytes(
					source,
					"-c", "core.quotePath=false",
					"show", "--name-status", "--format=", "HEAD",
				).decode("utf-8").strip(),
				"M\t" + name,
			)
			self.assertEqual(
				git(source, "show", "-s", "--format=%B", "HEAD"),
				f"Correct the non-ASCII sample\n\nTask: {TASK_ID}",
			)
			self.assertEqual(git(source, "status", "--porcelain"), "")
			self.assertEqual(git(source, "rev-list", "--count", "HEAD"), "3")

	def test_source_commit_rejects_paths_outside_owned_set(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, slot, work, config = source_repo_with_task(root)
			(work / "owned-paths.txt").write_text(
				"tracked.txt\n", encoding="utf-8",
			)
			(source / "tracked.txt").write_text("task\n", encoding="utf-8")
			(source / "extra.txt").write_text("extra\n", encoding="utf-8")
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				with self.assertRaisesRegex(workspace.WorkspaceError, "extra.txt"):
					run_command(
						workspace.command_source_commit,
						task=TASK_ID,
						subject="Correct peer actions",
						mark_green=False,
					)
				with self.assertRaisesRegex(workspace.WorkspaceError, "single"):
					run_command(
						workspace.command_source_commit,
						task=TASK_ID,
						subject="Bad\nsubject",
						mark_green=False,
					)
				with self.assertRaisesRegex(workspace.WorkspaceError, "too long"):
					run_command(
						workspace.command_source_commit,
						task=TASK_ID,
						subject="x" * 80,
						mark_green=False,
					)

	def test_source_commit_commits_a_moved_owned_submodule_pin(self):
		with (
			tempfile.TemporaryDirectory() as temporary,
			mock.patch.dict(os.environ, GIT_TEST_ENV),
		):
			root = Path(temporary)
			source, slot, work, config, module = overlay_repo_with_nested_module(
				root, PINNED_MODULE,
			)
			git(
				source, "update-ref",
				workspace.source_task_ref(TASK_ID, "base"), "HEAD",
			)
			config["checkout_tag"] = "macbook-twork"
			mirror = root / "mirror.git"
			git(root, "init", "-q", "--bare", str(mirror))
			git(source, "remote", "add", "private", str(mirror))
			git(source, "config", "push.recurseSubmodules", "check")
			(work / "owned-paths.txt").write_text(
				f"{PINNED_MODULE}\n{PINNED_MODULE}/tracked.txt\ntracked.txt\n",
				encoding="utf-8",
			)
			(module / "tracked.txt").write_text(
				"module-base\nfirst\n", encoding="utf-8",
			)
			git(module, "commit", "-q", "-am", "Change the module")
			git(source, "add", PINNED_MODULE)
			(module / "tracked.txt").write_text(
				"module-base\nfirst\nsecond\n", encoding="utf-8",
			)
			git(module, "commit", "-q", "-am", "Change the module again")
			(source / "tracked.txt").write_text("task\n", encoding="utf-8")
			pin = git(module, "rev-parse", "HEAD")
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				result = run_command(
					workspace.command_source_commit,
					task=TASK_ID,
					subject="Move the module pin",
					mark_green=True,
				)
			self.assertEqual(result["committed"], [PINNED_MODULE, "tracked.txt"])
			self.assertTrue(result["marked_green"])
			self.assertEqual(result["mirror"], {
				"branch": "ai-macbook-twork",
				"pushed": True,
				"remote": "private",
			})
			self.assertEqual(
				git(source, "show", "-s", "--format=%B", "HEAD"),
				f"Move the module pin\n\nTask: {TASK_ID}",
			)
			self.assertEqual(
				git(source, "show", "--name-status", "--format=", "HEAD"),
				f"M\t{PINNED_MODULE}\nM\ttracked.txt",
			)
			self.assertEqual(
				git(source, "rev-parse", f"HEAD:{PINNED_MODULE}"), pin,
			)
			head = git(source, "rev-parse", "HEAD")
			for name in ("green", "run"):
				self.assertEqual(
					workspace.resolved_ref(
						source, workspace.source_task_ref(TASK_ID, name),
					),
					head,
				)
			self.assertEqual(
				git(mirror, "rev-parse", "refs/heads/ai-macbook-twork"), head,
			)
			self.assertEqual(git(source, "status", "--porcelain"), "")

	def test_source_commit_refuses_an_unowned_or_dirty_submodule_pin(self):
		with (
			tempfile.TemporaryDirectory() as temporary,
			mock.patch.dict(os.environ, GIT_TEST_ENV),
		):
			source, slot, work, config, module = overlay_repo_with_nested_module(
				temporary, PINNED_MODULE,
			)
			git(
				source, "update-ref",
				workspace.source_task_ref(TASK_ID, "base"), "HEAD",
			)
			(module / "tracked.txt").write_text(
				"module-base\nfirst\n", encoding="utf-8",
			)
			git(module, "commit", "-q", "-am", "Change the module")
			(source / "tracked.txt").write_text("task\n", encoding="utf-8")
			head = git(source, "rev-parse", "HEAD")
			index = git(source, "ls-files", "-s")

			def refused(owned, pattern):
				(work / "owned-paths.txt").write_text(owned, encoding="utf-8")
				with mock.patch.object(
					workspace, "task_action_config", return_value=(config, slot),
				):
					with self.assertRaisesRegex(workspace.WorkspaceError, pattern):
						run_command(
							workspace.command_source_commit,
							task=TASK_ID,
							subject="Move the module pin",
							mark_green=True,
						)
				self.assertEqual(git(source, "rev-parse", "HEAD"), head)
				self.assertEqual(git(source, "ls-files", "-s"), index)
				self.assertIsNone(workspace.resolved_ref(
					source, workspace.source_task_ref(TASK_ID, "green"),
				))

			refused(
				f"Telegram/ThirdParty\n{PINNED_MODULE}/tracked.txt\ntracked.txt\n",
				"outside the owned write set: Telegram/ThirdParty/dep",
			)
			(module / "tracked.txt").write_text(
				"module-base\nfirst\nuncommitted\n", encoding="utf-8",
			)
			refused(f"{PINNED_MODULE}\ntracked.txt\n", "uncommitted changes")

	def test_already_satisfied_source_state_requires_baseline(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, _, _, config = source_repo_with_task(root)
			for name in ("base", "run"):
				git(source, "update-ref", workspace.source_task_ref(TASK_ID, name), "HEAD")
			workspace.validate_source_state(config, TASK_ID, False)

			(source / "tracked.txt").write_text("task\n", encoding="utf-8")
			git(source, "commit", "-am", "Correct peer actions", "-m", f"Task: {TASK_ID}")
			for name in ("green", "run"):
				git(source, "update-ref", workspace.source_task_ref(TASK_ID, name), "HEAD")
			with self.assertRaisesRegex(workspace.WorkspaceError, "already-satisfied"):
				workspace.validate_source_state(config, TASK_ID, False)
			workspace.validate_source_state(config, TASK_ID, True)

	def test_adaptive_outcome_result_contract(self):
		path = Path("work/result.md")
		workspace.validate_outcome_result([
			"Outcome: changed",
			"Touched: tracked.txt",
			"Test-Report: work/test.md",
		], path, True)
		workspace.validate_outcome_result([
			"Outcome: already-satisfied",
			"Touched: none",
			"Test-Report: work/test.md",
		], path, True)
		workspace.validate_outcome_result([
			"Outcome: blocked",
			"Touched: none",
		], path, False)

		with self.assertRaisesRegex(workspace.WorkspaceError, "adaptive evidence"):
			workspace.validate_outcome_result([
				"Outcome: changed",
				"Touched: tracked.txt",
			], path, True)
		with self.assertRaisesRegex(workspace.WorkspaceError, "touched paths"):
			workspace.validate_outcome_result([
				"Outcome: changed",
				"Touched: none",
				"Test-Report: work/test.md",
			], path, True)
		with self.assertRaisesRegex(workspace.WorkspaceError, "Touched: none"):
			workspace.validate_outcome_result([
				"Outcome: already-satisfied",
				"Touched: tracked.txt",
				"Test-Report: work/test.md",
			], path, True)
		with self.assertRaisesRegex(workspace.WorkspaceError, "Outcome must be"):
			workspace.validate_outcome_result([
				"Outcome: blocked",
				"Touched: none",
				"Test-Report: work/test.md",
			], path, True)


	def test_test_block_requires_real_recovery_exhaustion(self):
		with tempfile.TemporaryDirectory() as temporary:
			task = Path(temporary) / "task"
			work = task / "work"
			work.mkdir(parents=True)
			result = work / "result.md"

			def check(verdict, unverified="full presentation"):
				workspace.validate_blocked_result([
					f"Verdict: {verdict}",
					"Blocker-Type: test",
					f"Unverified: {unverified}",
				], result)

			(work / "test.md").write_text(
				"## Recovery exhaustion\n\n| Strategy | Evidence |\n",
				encoding="utf-8",
			)
			check("recovery-exhausted: fixture unavailable")

			for verdict in (
				"TEST_FLAW at MAX_TEST_RUNS",
				"blank-capture at run cap",
				"missing screenshot",
			):
				with self.assertRaisesRegex(
					workspace.WorkspaceError,
					"recoverable harness or evidence failure",
				):
					check(verdict)

			with self.assertRaisesRegex(
				workspace.WorkspaceError,
				"exact unverified behavior",
			):
				check("recovery-exhausted: fixture unavailable", "none")

			(work / "test.md").unlink()
			with self.assertRaisesRegex(
				workspace.WorkspaceError,
				"Recovery exhaustion",
			):
				check("recovery-exhausted: fixture unavailable")

			with self.assertRaisesRegex(
				workspace.WorkspaceError,
				"capability report",
			):
				check("computer-use-unavailable: exact app identity")
			(task / "computer-use-capability.md").write_text(
				"unavailable\n",
				encoding="utf-8",
			)
			check("computer-use-unavailable: exact app identity")

	def test_task_type_defaults_to_implementation(self):
		with tempfile.TemporaryDirectory() as temporary:
			slot = Path(temporary)
			directory = write_task(slot, status="todo", claimed_by=None)
			state = workspace.load_state(slot, directory / "state.yaml")
			self.assertEqual(state["type"], "implement")

			workspace.update_state(directory / "state.yaml", {"type": "verify"})
			with self.assertRaisesRegex(workspace.WorkspaceError, "Only type 'implement'"):
				workspace.load_state(slot, directory / "state.yaml")

			workspace.update_state(directory / "state.yaml", {"status": "approved"})
			state = workspace.load_state(slot, directory / "state.yaml")
			self.assertEqual(state["type"], "verify")
			text = (directory / "state.yaml").read_text(encoding="utf-8")
			self.assertEqual(
				text.splitlines()[:2],
				["status: approved", "type: verify"],
			)

			workspace.update_state(directory / "state.yaml", {"type": "guess"})
			with self.assertRaisesRegex(workspace.WorkspaceError, "Invalid task type"):
				workspace.load_state(slot, directory / "state.yaml")

	def test_fence_create_and_check_detects_changes(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			(root / "a.png").write_bytes(b"aaa")
			(root / "sub").mkdir()
			(root / "sub" / "b.png").write_bytes(b"bbb")
			baseline = root / "fence.txt"
			created = run_command(
				workspace.command_fence_create,
				file=str(baseline),
				root=str(root),
				paths=["a.png", "sub/b.png"],
			)
			self.assertEqual(created["paths"], 2)
			checked = run_command(
				workspace.command_fence_check,
				file=str(baseline),
				root=str(root),
			)
			self.assertTrue(checked["ok"])
			(root / "a.png").write_bytes(b"changed")
			(root / "sub" / "b.png").unlink()
			out = io.StringIO()
			with contextlib.redirect_stdout(out):
				with self.assertRaises(SystemExit):
					workspace.command_fence_check(SimpleNamespace(
						file=str(baseline),
						root=str(root),
					))
			result = json.loads(out.getvalue())
			self.assertFalse(result["ok"])
			self.assertEqual(result["mismatched"], ["a.png"])
			self.assertEqual(result["missing"], ["sub/b.png"])

	def test_source_preflight_reports_dirty_and_account_state(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, slot, work, config = source_repo_with_task(root)
			(work / "owned-paths.txt").write_text(
				"tracked.txt\n", encoding="utf-8",
			)
			(source / "tracked.txt").write_text("dirty\n", encoding="utf-8")
			(source / "unrelated.txt").write_text("stray\n", encoding="utf-8")
			debug = make_portable_root(root)
			exe = write_fake_exe(debug / "Telegram", "exit 0\n", "exit /b 0\n")
			with mock.patch.object(
				workspace, "task_action_config", return_value=(config, slot),
			):
				result = run_command(
					workspace.command_source_preflight,
					task=TASK_ID,
					exe=str(exe),
				)
			self.assertFalse(result["source_clean"])
			self.assertIn("tracked.txt", result["dirty"])
			self.assertEqual(result["dirty_outside_owned"], ["unrelated.txt"])
			self.assertTrue(result["owned_paths_present"])
			self.assertTrue(result["exe_present"])
			self.assertTrue(result["golden_account_present"])
			self.assertFalse(result["live_marker_present"])

	def test_finish_publishes_split_required_with_carried_work(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, slot, work, config = source_repo_with_task(root)
			config["slot_worktree"] = str(slot)
			for name in ("base", "run"):
				git(
					source,
					"update-ref",
					workspace.source_task_ref(TASK_ID, name),
					"HEAD",
				)
			(work / "owned-paths.txt").write_text(
				"tracked.txt\n", encoding="utf-8",
			)
			(work / "split-proposal.md").write_text(
				"# Split proposal\n\nTwo independent boundaries.\n",
				encoding="utf-8",
			)
			(work / "result.md").write_text(
				"""STATUS: SPLIT_REQUIRED
Outcome: split-required
Verdict: SPLIT_REQUIRED
Implementation: retained
Touched: tracked.txt
Split-Proposal: work/split-proposal.md
Checkout: source-state-retained
""",
				encoding="utf-8",
			)
			(source / "tracked.txt").write_text("carried\n", encoding="utf-8")
			with (
				mock.patch.object(
					workspace,
					"task_action_config",
					return_value=(config, slot),
				),
				mock.patch.object(workspace, "commit_paths", return_value=True),
			):
				result = run_command(
					workspace.command_finish,
					task=TASK_ID,
					status="split-required",
					model="gpt-5.6-sol",
				)

			state = workspace.load_state(slot, work.parent / "state.yaml")
			self.assertEqual(result["status"], "split-required")
			self.assertEqual(state["status"], "split-required")
			self.assertEqual(state["phase"], "split-required")
			carried = json.loads((work / "carried-work.json").read_text(
				encoding="utf-8-sig",
			))
			self.assertEqual(carried["implementation"], "retained")
			self.assertEqual(carried["owned_dirty_paths"], ["tracked.txt"])
			self.assertEqual((source / "tracked.txt").read_text(), "carried\n")

	def test_carried_work_snapshot_seals_owned_submodule_changes(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			source, slot, work, config = source_repo_with_task(root)
			nested = source / "nested"
			git_repo(nested)
			(nested / "owned.txt").write_text("base\n", encoding="utf-8")
			git(nested, "add", "owned.txt")
			git(nested, "commit", "-m", "Create nested baseline")
			nested_head = git(nested, "rev-parse", "HEAD")
			git(
				source,
				"update-index",
				"--add",
				"--cacheinfo",
				f"160000,{nested_head},nested",
			)
			git(source, "commit", "-m", "Track nested repository")
			(work / "owned-paths.txt").write_text(
				"nested/owned.txt\n", encoding="utf-8",
			)
			(nested / "owned.txt").write_text("carried\n", encoding="utf-8")

			snapshot = workspace.source_worktree_snapshot(
				config, slot, TASK_ID,
			)

			self.assertEqual(snapshot["owned_dirty_paths"], ["nested"])
			self.assertEqual(snapshot["outside_owned_paths"], [])
			self.assertNotEqual(snapshot["worktree_digest"], "0" * 64)

	def test_split_publish_routes_and_starts_implementation_carrier(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			config = inbox_worktrees(root)
			main = Path(config["ai_main"])
			slot = Path(config["slot_worktree"])
			source = root / "source"
			git_repo(source)
			(source / "Telegram" / "build").mkdir(parents=True)
			(source / "tracked.txt").write_text("base\n", encoding="utf-8")
			git(source, "add", "-A")
			git(source, "commit", "-m", "Create baseline")
			config["source_root"] = str(source)
			source_task = "2026/07/18/active-task"
			source_dir = main / "tasks" / source_task
			state_path = source_dir / "state.yaml"
			state_path.write_text(
				state_path.read_text(encoding="utf-8")
				.replace("status: todo", "status: split-required")
				.replace("claimed_by: null", "claimed_by: macbook-twork")
				.replace("claimed_at: null", "claimed_at: 2026-07-18T10:00:00+04:00")
				.replace("claim_order: null", "claim_order: 1")
				.replace("phase: null", "phase: split-required")
				.replace(
					"inbox_receipt:",
					"model: gpt-5.6-sol\ninbox_receipt:",
				),
				encoding="utf-8",
			)
			work = source_dir / "work"
			work.mkdir()
			(work / "owned-paths.txt").write_text(
				"tracked.txt\n", encoding="utf-8",
			)
			for name in ("base", "run"):
				git(
					source,
					"update-ref",
					workspace.source_task_ref(source_task, name),
					"HEAD",
				)
			(source / "tracked.txt").write_text("carried\n", encoding="utf-8")
			snapshot = workspace.source_worktree_snapshot(
				config, main, source_task,
			)
			(work / "carried-work.json").write_text(
				json.dumps({"implementation": "retained", **snapshot}) + "\n",
				encoding="utf-8",
			)
			git(main, "add", f"tasks/{source_task}")
			git(main, "commit", "-m", f"Split-required {source_task}")
			git(slot, "merge", "--ff-only", "master")

			replacements = [
				"2026/07/20/adopt-active-task-implementation",
				"2026/07/20/finish-active-task-integration",
			]
			receipt = "receipts/2026/07/20/split-active-task.md"
			integration = write_project(slot, "integration")
			(integration / "tasks.md").write_text(
				f"# Tasks\n\n- [Finish](../../tasks/{replacements[1]}/task.md)\n",
				encoding="utf-8",
			)
			for task_id in replacements:
				project = "null" if task_id == replacements[0] else "integration"
				directory = slot / "tasks" / task_id
				directory.mkdir(parents=True)
				(directory / "task.md").write_text(
					f"# {task_id.rsplit('/', 1)[-1]}\n",
					encoding="utf-8",
				)
				(directory / "state.yaml").write_text(
					f"""status: todo
type: implement
created: 2026-07-20
project: {project}
depends_on: []
claimed_by: null
claimed_at: null
claim_order: null
lease_until: null
phase: null
inbox_receipt: {receipt}
""",
					encoding="utf-8",
				)
			receipt_path = slot / receipt
			receipt_path.parent.mkdir(parents=True)
			receipt_path.write_text(
				"\n".join([source_task, *replacements]) + "\n",
				encoding="utf-8",
			)
			with mock.patch.object(
				workspace, "worktree_config", return_value=config,
			):
				result = run_command(
					workspace.command_split_publish,
					source_task=source_task,
					replacements=replacements,
					receipt=receipt,
					implementation_carrier=replacements[0],
					paths=[
						f"tasks/{source_task}",
						*(f"tasks/{task_id}" for task_id in replacements),
						"projects/integration",
						receipt,
					],
				)
			self.assertEqual(result["status"], "split")
			self.assertTrue((main / "tasks" / source_task / "split.yaml").is_file())
			self.assertFalse((main / "tasks" / source_task / "state.yaml").exists())
			resolved = workspace.resolve_task(
				main, workspace.load_states(main), source_task,
			)
			self.assertEqual(resolved["status"], "split")
			self.assertEqual(resolved["split_into"], replacements)
			carrier = workspace.load_states(main)[replacements[0]]
			self.assertEqual(carrier["claimed_by"], "macbook-twork")
			self.assertEqual(carrier["carried_from"], source_task)
			self.assertEqual((source / "tracked.txt").read_text(), "carried\n")

			with mock.patch.object(
				workspace, "worktree_config", return_value=config,
			):
				started = run_command(
					workspace.command_start,
					task=replacements[0],
					require=[],
				)
			self.assertEqual(started["status"], "in-progress")
			self.assertEqual(started["batch"], [replacements[0]])
			self.assertEqual(
				head_subject(main),
				f"Start {replacements[0]} on macbook-twork",
			)
			self.assertEqual(
				sorted(git(
					main, "show", "--name-only", "--format=", "HEAD",
				).splitlines()),
				[
					"batches/macbook-twork.yaml",
					f"tasks/{replacements[0]}/state.yaml",
				],
			)
			self.assertEqual(
				workspace.load_batch(main, "macbook-twork"),
				[replacements[0]],
			)
			self.assertIsNotNone(workspace.resolved_ref(
				source,
				workspace.source_task_ref(replacements[0], "base"),
			))
			self.assertIsNone(workspace.resolved_ref(
				source,
				workspace.source_task_ref(source_task, "base"),
			))

	def test_publish_recovers_approval_refs_after_fetch_failure(self):
		for outcome in ("changed", "already-satisfied"):
			with (
				self.subTest(outcome=outcome),
				tempfile.TemporaryDirectory() as temporary,
			):
				root = Path(temporary)
				fixture = approval_recovery_fixture(root, outcome)
				config = fixture["config"]
				main = fixture["main"]
				slot = fixture["slot"]
				origin = fixture["origin"]
				source = fixture["source"]
				approve = f"Approve {APPROVAL_TASK}"

				set_origin_url(main, root / "missing.git")
				with self.assertRaises(workspace.WorkspaceError):
					finish_approval(fixture)
				self.assertEqual(head_subject(slot), approve)
				self.assertEqual(workspace.unpublished_counts(config)["slot_only"], 1)
				self.assertEqual(workspace.load_state(
					main, workspace.state_path(main, APPROVAL_TASK),
				)["status"], "in-progress")
				self.assertEqual(
					head_subject(origin, "master"), f"Start {APPROVAL_TASK}",
				)
				self.assertEqual(task_refs(source, APPROVAL_TASK), fixture["refs"])

				with self.assertRaises(workspace.WorkspaceError):
					publish_approval(fixture)
				self.assertEqual(workspace.unpublished_counts(config)["slot_only"], 1)
				self.assertEqual(task_refs(source, APPROVAL_TASK), fixture["refs"])

				set_origin_url(main, origin)
				result = publish_approval(fixture)
				self.assertTrue(result["published"])
				self.assertEqual(result["approval_refs"], {
					"task": APPROVAL_TASK,
					"action": "deleted",
					"reason": None,
				})
				self.assertEqual(
					git(main, "rev-parse", "master"),
					git(origin, "rev-parse", "master"),
				)
				self.assertEqual(head_subject(main, "master"), approve)
				self.assertEqual(workspace.load_state(
					main, workspace.state_path(main, APPROVAL_TASK),
				)["status"], "approved")
				self.assertEqual(
					task_refs(source, APPROVAL_TASK),
					{"base": None, "green": None, "run": None},
				)
				self.assertEqual(
					task_refs(source, OTHER_APPROVAL_TASK), fixture["other_refs"],
				)
				self.assertEqual(git(source, "rev-parse", "HEAD"), fixture["head"])

				rerun = publish_approval(fixture)
				self.assertTrue(rerun["published"])
				self.assertEqual(rerun["approval_refs"]["action"], "absent")
				self.assertEqual(
					task_refs(source, OTHER_APPROVAL_TASK), fixture["other_refs"],
				)

	def test_publish_preserves_approval_refs_for_unsafe_source(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			fixture = approval_recovery_fixture(root)
			config = fixture["config"]
			main = fixture["main"]
			source = fixture["source"]
			set_origin_url(main, root / "missing.git")
			with self.assertRaises(workspace.WorkspaceError):
				finish_approval(fixture)
			set_origin_url(main, fixture["origin"])

			(source / "tracked.txt").write_text("dirty\n", encoding="utf-8")
			stderr = io.StringIO()
			result = publish_approval(fixture, stderr)
			self.assertTrue(result["published"])
			self.assertEqual(result["approval_refs"]["action"], "retained")
			self.assertIn("not clean", result["approval_refs"]["reason"])
			self.assertIn(APPROVAL_TASK, stderr.getvalue())
			self.assertEqual(workspace.unpublished_counts(config)["slot_only"], 0)
			self.assertEqual(task_refs(source, APPROVAL_TASK), fixture["refs"])

			(source / "tracked.txt").write_text("changed\n", encoding="utf-8")
			(source / "extra.txt").write_text("extra\n", encoding="utf-8")
			git(source, "add", "extra.txt")
			git(source, "commit", "-m", "Record unrelated change")
			result = publish_approval(fixture)
			self.assertEqual(result["approval_refs"]["action"], "retained")
			self.assertIn("run ref", result["approval_refs"]["reason"])
			self.assertEqual(task_refs(source, APPROVAL_TASK), fixture["refs"])

			git(source, "reset", "--hard", fixture["refs"]["run"])
			result = publish_approval(fixture)
			self.assertEqual(result["approval_refs"]["action"], "deleted")
			self.assertEqual(
				task_refs(source, APPROVAL_TASK),
				{"base": None, "green": None, "run": None},
			)
			self.assertEqual(
				task_refs(source, OTHER_APPROVAL_TASK), fixture["other_refs"],
			)

	def test_publish_cleans_refs_when_approval_landed_before_interruption(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			fixture = approval_recovery_fixture(root)
			config = fixture["config"]
			main = fixture["main"]
			slot = fixture["slot"]
			origin = fixture["origin"]
			source = fixture["source"]
			approve = f"Approve {APPROVAL_TASK}"
			with (
				mock.patch.object(
					workspace,
					"delete_source_refs",
					side_effect=workspace.WorkspaceError("interrupted"),
				),
				self.assertRaises(workspace.WorkspaceError),
			):
				finish_approval(fixture)
			self.assertEqual(task_refs(source, APPROVAL_TASK), fixture["refs"])
			self.assertEqual(workspace.unpublished_counts(config)["slot_only"], 0)
			self.assertEqual(head_subject(origin, "master"), approve)

			clone = root / "clone"
			git(root, "clone", str(origin), str(clone))
			git(clone, "config", "user.name", "Workflow Test")
			git(clone, "config", "user.email", "workflow@example.invalid")
			(clone / "unrelated.txt").write_text("later\n", encoding="utf-8")
			git(clone, "add", "unrelated.txt")
			git(clone, "commit", "-m", "Record unrelated change")
			git(clone, "push", "origin", "HEAD:master")

			result = publish_approval(fixture)
			self.assertTrue(result["published"])
			self.assertEqual(result["approval_refs"]["action"], "deleted")
			self.assertEqual(head_subject(slot), "Record unrelated change")
			self.assertEqual(
				git(main, "rev-parse", "master"),
				git(origin, "rev-parse", "master"),
			)
			self.assertEqual(
				task_refs(source, APPROVAL_TASK),
				{"base": None, "green": None, "run": None},
			)
			self.assertEqual(
				task_refs(source, OTHER_APPROVAL_TASK), fixture["other_refs"],
			)

			rerun = publish_approval(fixture)
			self.assertTrue(rerun["published"])
			self.assertNotIn("approval_refs", rerun)
			self.assertEqual(
				task_refs(source, OTHER_APPROVAL_TASK), fixture["other_refs"],
			)
			self.assertEqual(git(source, "rev-parse", "HEAD"), fixture["head"])

	def test_publish_never_cleans_refs_without_owned_approval(self):
		def replace_state(slot, *pairs):
			path = slot / "tasks" / APPROVAL_TASK / "state.yaml"
			text = path.read_text(encoding="utf-8")
			for old, new in pairs:
				text = text.replace(old, new)
			path.write_text(text, encoding="utf-8")

		cases = {
			"block": (
				f"Block {APPROVAL_TASK}",
				(("status: in-progress", "status: blocked"),
					("phase: setup", "phase: blocked")),
				None,
			),
			"split-required": (
				f"Split-required {APPROVAL_TASK}",
				(("status: in-progress", "status: split-required"),
					("phase: setup", "phase: split-required")),
				None,
			),
			"foreign-owner": (
				f"Approve {APPROVAL_TASK}",
				(("status: in-progress", "status: approved"),
					("phase: setup", "phase: complete"),
					("claimed_by: macbook-twork", "claimed_by: macbook-other")),
				(APPROVAL_TASK, "macbook-other"),
			),
			"not-approved": (
				f"Approve {APPROVAL_TASK}",
				(),
				(APPROVAL_TASK, "in-progress"),
			),
			"other-task": (
				f"Approve {OTHER_APPROVAL_TASK}",
				None,
				(OTHER_APPROVAL_TASK, "does not exist"),
			),
		}
		for name, (subject, pairs, candidate) in cases.items():
			with (
				self.subTest(case=name),
				tempfile.TemporaryDirectory() as temporary,
			):
				root = Path(temporary)
				fixture = approval_recovery_fixture(root)
				slot = fixture["slot"]
				source = fixture["source"]
				if pairs is None:
					(slot / "notes.txt").write_text("other\n", encoding="utf-8")
				else:
					replace_state(slot, *pairs)
				git(slot, "add", "-A")
				git(slot, "commit", "-m", subject)

				result = publish_approval(fixture)
				self.assertTrue(result["published"])
				self.assertEqual(head_subject(fixture["main"], "master"), subject)
				if candidate is None:
					self.assertNotIn("approval_refs", result)
				else:
					task_id, reason = candidate
					self.assertEqual(result["approval_refs"]["task"], task_id)
					self.assertEqual(
						result["approval_refs"]["action"], "retained",
					)
					self.assertIn(reason, result["approval_refs"]["reason"])
				self.assertEqual(task_refs(source, APPROVAL_TASK), fixture["refs"])
				self.assertEqual(
					task_refs(source, OTHER_APPROVAL_TASK), fixture["other_refs"],
				)


BATCH_FIRST = "2026/07/18/first-task"
BATCH_NEXT = "2026/07/20/next-task"
BATCH_LATER = "2026/07/21/later-task"
BATCH_DONE = "2026/07/17/done-task"
BATCH_MERGED = "2026/07/16/merged-task"
BATCH_DIVIDED = "2026/07/15/divided-task"
BATCH_RETRACTED = "2026/07/14/retracted-task"
BATCH_BLOCKED = "2026/07/13/blocked-task"
OUR_BATCH = "batches/macbook-twork.yaml"
THEIR_BATCH = "batches/macbook-tother.yaml"


class BatchMarkTest(unittest.TestCase):
	def setUp(self):
		temporary = tempfile.TemporaryDirectory()
		self.addCleanup(temporary.cleanup)
		self.root = Path(temporary.name)
		self.origin = self.root / "origin.git"
		git(self.root, "init", "--bare", "--initial-branch=master", str(self.origin))
		seed = self.root / "ai-a"
		seed.mkdir()
		git(seed, "init", "--initial-branch=master")
		self.identity(seed)
		(seed / ".gitignore").write_text("inbox/\n**/.local/\n", encoding="utf-8")
		for task_id in (BATCH_FIRST, BATCH_NEXT, BATCH_LATER):
			self.task(seed, task_id, "todo")
		self.task(seed, BATCH_DONE, "approved", "macbook-tother")
		self.task(seed, BATCH_BLOCKED, "blocked", "macbook-twork")
		self.task(seed, BATCH_MERGED).joinpath("superseded.yaml").write_text(
			f"superseded_by: {BATCH_LATER}\n"
			"receipt: receipts/2026/07/16/merge.md\n"
			"type: implement\n"
			"project: null\n"
			"content_sha256: " + "0" * 64 + "\n",
			encoding="utf-8",
		)
		self.task(seed, BATCH_DIVIDED).joinpath("split.yaml").write_text(
			f"split_into: [{BATCH_NEXT}, {BATCH_LATER}]\n",
			encoding="utf-8",
		)
		self.task(seed, BATCH_RETRACTED)
		git(seed, "add", "-A")
		git(seed, "commit", "-m", "Seed batch tasks")
		git(seed, "remote", "add", "origin", str(self.origin))
		git(seed, "push", "origin", "master")
		other = self.root / "ai-b"
		git(self.root, "clone", "--quiet", str(self.origin), str(other))
		self.identity(other)
		self.ours = self.machine("twork", seed)
		self.theirs = self.machine("tother", other)

	def identity(self, repo):
		git(repo, "config", "user.name", "Workflow Test")
		git(repo, "config", "user.email", "workflow@example.invalid")

	def task(self, repo, task_id, status=None, claimed_by=None):
		directory = repo / "tasks" / task_id
		directory.mkdir(parents=True)
		(directory / "task.md").write_text(
			f"# {task_id.rsplit('/', 1)[-1]}\n", encoding="utf-8",
		)
		if status is None:
			return directory
		claimed = claimed_by is not None
		(directory / "state.yaml").write_text(
			f"""status: {status}
type: implement
created: {task_id[:10].replace("/", "-")}
project: null
depends_on: []
claimed_by: {claimed_by if claimed else "null"}
claimed_at: {"2026-07-13T10:00:00+04:00" if claimed else "null"}
claim_order: {"1" if claimed else "null"}
lease_until: null
phase: {"null" if status == "todo" else status}
inbox_receipt: receipts/2026/07/13/test.md
""",
			encoding="utf-8",
		)
		return directory

	def machine(self, name, main):
		source = self.root / name
		build = source / "Telegram" / "build"
		build.mkdir(parents=True)
		git(source, "init", "--initial-branch=master")
		(build / "ai-machine-tag").write_text("macbook\n", encoding="utf-8")
		return SimpleNamespace(
			source_root=str(source),
			ai_main=str(main),
			worktrees_root=str(self.root / f"{name}-worktrees"),
			require=[],
			batch=None,
		)

	def run_json(self, handler, machine, **values):
		output = io.StringIO()
		with contextlib.redirect_stdout(output):
			handler(SimpleNamespace(**{**vars(machine), **values}))
		return json.loads(output.getvalue())

	def slot(self, machine):
		name = Path(machine.source_root).name
		return Path(machine.worktrees_root) / f"macbook-{name}"

	def published(self, path):
		return git(self.origin, "show", f"master:{path}")

	def head_paths(self, repo):
		return sorted(git(
			repo, "show", "--name-only", "--format=", "master",
		).splitlines())

	def test_start_writes_the_batch_into_its_start_commit(self):
		result = self.run_json(
			workspace.command_start,
			self.ours,
			task=BATCH_FIRST,
			batch=[
				BATCH_NEXT,
				BATCH_DONE,
				BATCH_FIRST,
				BATCH_MERGED,
				BATCH_NEXT,
				BATCH_DIVIDED,
				BATCH_RETRACTED,
				BATCH_LATER,
			],
		)

		self.assertTrue(result["published"])
		self.assertEqual(result["batch"], [BATCH_FIRST, BATCH_NEXT, BATCH_LATER])
		self.assertEqual(result["batch_dropped"], [
			{"id": BATCH_DONE, "status": "approved"},
			{"id": BATCH_MERGED, "status": "superseded"},
			{"id": BATCH_DIVIDED, "status": "split"},
			{"id": BATCH_RETRACTED, "status": "retired"},
		])
		self.assertEqual(
			head_subject(self.origin, "master"),
			f"Start {BATCH_FIRST} on macbook-twork",
		)
		self.assertEqual(self.head_paths(self.origin), [
			OUR_BATCH,
			f"tasks/{BATCH_FIRST}/state.yaml",
		])
		lines = self.published(OUR_BATCH).splitlines()
		self.assertEqual(lines[0], "checkout: macbook-twork")
		self.assertTrue(lines[1].startswith("updated: "))
		updated = datetime.datetime.fromisoformat(lines[1][len("updated: "):])
		self.assertIsNotNone(updated.tzinfo)
		self.assertEqual(lines[2:], [
			"tasks:",
			f"  - {BATCH_FIRST}",
			f"  - {BATCH_NEXT}",
			f"  - {BATCH_LATER}",
		])
		self.assertEqual(workspace.changed_paths(self.slot(self.ours)), [])

	def test_start_rejects_unknown_batch_ids_before_changing_anything(self):
		with self.assertRaisesRegex(
			workspace.WorkspaceError,
			"Unknown batch task ids: 2026/07/30/missing-task, not-a-task",
		):
			self.run_json(
				workspace.command_start,
				self.ours,
				task=BATCH_FIRST,
				batch=[BATCH_NEXT, "2026/07/30/missing-task", "not-a-task"],
			)

		slot = self.slot(self.ours)
		self.assertEqual(workspace.changed_paths(slot), [])
		self.assertFalse((slot / OUR_BATCH).exists())
		self.assertEqual(head_subject(self.origin, "master"), "Seed batch tasks")
		state = workspace.load_state(slot, workspace.state_path(slot, BATCH_FIRST))
		self.assertEqual(state["status"], "todo")

	def test_start_without_a_batch_marks_only_the_started_task(self):
		result = self.run_json(
			workspace.command_start, self.ours, task=BATCH_NEXT,
		)

		self.assertEqual(result["batch"], [BATCH_NEXT])
		self.assertEqual(result["batch_dropped"], [])
		self.assertEqual(
			workspace.load_batch(Path(self.ours.ai_main), "macbook-twork"),
			[BATCH_NEXT],
		)

	def test_a_batch_marks_tasks_without_claiming_them(self):
		self.run_json(
			workspace.command_start,
			self.ours,
			task=BATCH_FIRST,
			batch=[BATCH_NEXT, BATCH_LATER],
		)

		started = self.run_json(
			workspace.command_start,
			self.theirs,
			task=BATCH_NEXT,
		)

		self.assertTrue(started["published"])
		self.assertEqual(
			head_subject(self.origin, "master"),
			f"Start {BATCH_NEXT} on macbook-tother",
		)
		self.assertIn(f"  - {BATCH_NEXT}", self.published(OUR_BATCH))
		self.assertEqual(
			self.published(THEIR_BATCH).splitlines()[2:],
			["tasks:", f"  - {BATCH_NEXT}"],
		)
		queue = self.run_json(workspace.command_queue, self.ours)
		self.assertEqual(queue["own_batch"], [
			{
				"id": BATCH_FIRST,
				"status": "in-progress",
				"claimed_by": "macbook-twork",
			},
			{
				"id": BATCH_NEXT,
				"status": "in-progress",
				"claimed_by": "macbook-tother",
			},
			{"id": BATCH_LATER, "status": "todo", "claimed_by": None},
		])
		self.assertEqual(queue["own_todo"], [])
		self.assertEqual(
			[task["id"] for task in queue["unclaimed_todo"]],
			[BATCH_LATER],
		)
		self.assertEqual(queue["other_claimed_unfinished"], 1)
		self.assertEqual(queue["violations"], [])
		theirs = self.run_json(workspace.command_queue, self.theirs)
		self.assertEqual(
			[entry["id"] for entry in theirs["own_batch"]],
			[BATCH_NEXT],
		)
		self.assertEqual(
			[task["id"] for task in theirs["unclaimed_todo"]],
			[BATCH_LATER],
		)

	def test_a_lost_start_leaves_no_batch_published(self):
		self.run_json(workspace.command_start, self.theirs, task=BATCH_NEXT)

		with mock.patch.object(workspace, "sync_canonical"):
			with self.assertRaisesRegex(workspace.WorkspaceError, "Start lost"):
				self.run_json(
					workspace.command_start,
					self.ours,
					task=BATCH_NEXT,
					batch=[BATCH_NEXT, BATCH_LATER],
				)

		slot = self.slot(self.ours)
		self.assertEqual(workspace.changed_paths(slot), [])
		self.assertEqual(
			git(slot, "rev-parse", "HEAD"),
			git(slot, "rev-parse", "master"),
		)
		self.assertFalse((slot / OUR_BATCH).exists())
		missing = subprocess.run(
			["git", "-C", str(self.origin), "cat-file", "-e", f"master:{OUR_BATCH}"],
			stdout=subprocess.DEVNULL,
			stderr=subprocess.DEVNULL,
		)
		self.assertNotEqual(missing.returncode, 0)
		self.assertEqual(
			head_subject(self.origin, "master"),
			f"Start {BATCH_NEXT} on macbook-tother",
		)

	def test_queue_lists_an_absent_batch_as_empty(self):
		queue = self.run_json(workspace.command_queue, self.ours)

		self.assertEqual(queue["own_batch"], [])

	def test_batch_option_collects_every_id_in_order(self):
		with mock.patch("sys.argv", [
			"workspace.py", "start", "--task", BATCH_FIRST,
			"--batch", BATCH_NEXT, BATCH_LATER, "--batch", BATCH_DONE,
		]):
			args = workspace.parse_args()
		self.assertEqual(args.batch, [BATCH_NEXT, BATCH_LATER, BATCH_DONE])
		with mock.patch("sys.argv", [
			"workspace.py", "start", "--task", BATCH_FIRST,
		]):
			args = workspace.parse_args()
		self.assertIsNone(args.batch)
		with mock.patch("sys.argv", [
			"workspace.py", "retry", "--task", BATCH_BLOCKED,
		]):
			args = workspace.parse_args()
		self.assertFalse(hasattr(args, "batch"))

	def test_reading_a_batch_ignores_what_it_cannot_use(self):
		root = self.root / "loose"
		self.assertEqual(workspace.load_batch(root, "macbook-twork"), [])
		path = root / OUR_BATCH
		path.parent.mkdir(parents=True)
		path.write_bytes(b"\xff\xfe\x00tasks:\n")
		self.assertEqual(workspace.load_batch(root, "macbook-twork"), [])
		path.write_text(
			"# comment\n"
			"updated: soon\n"
			"tasks:\n"
			f"  - {BATCH_FIRST}\n"
			"  - not-a-task\n"
			"  - [nested]\n"
			f"  - '{BATCH_NEXT}'\n"
			f"  - {BATCH_FIRST}\n"
			"other:\n"
			f"  - {BATCH_LATER}\n",
			encoding="utf-8",
		)
		self.assertEqual(
			workspace.load_batch(root, "macbook-twork"),
			[BATCH_FIRST, BATCH_NEXT],
		)
		path.write_text(f"tasks:\n- {BATCH_LATER}\n", encoding="utf-8")
		self.assertEqual(
			workspace.load_batch(root, "macbook-twork"),
			[BATCH_LATER],
		)


class HealthWorktreeTest(unittest.TestCase):
	def setUp(self):
		temporary = tempfile.TemporaryDirectory()
		self.addCleanup(temporary.cleanup)
		self.root = Path(temporary.name)
		origin = self.root / "origin.git"
		git(self.root, "init", "--bare", "--initial-branch=master", str(origin))
		seed = self.root / "ai-a"
		seed.mkdir()
		git(seed, "init", "--initial-branch=master")
		(seed / ".gitignore").write_text("inbox/\n**/.local/\n", encoding="utf-8")
		(seed / "AGENTS.md").write_text("# AI tasks\n", encoding="utf-8")
		self.identity(seed)
		git(seed, "add", ".gitignore", "AGENTS.md")
		git(seed, "commit", "-m", "Create AI workspace")
		git(seed, "remote", "add", "origin", str(origin))
		git(seed, "push", "origin", "master")
		other = self.root / "ai-b"
		git(self.root, "clone", "--quiet", str(origin), str(other))
		self.identity(other)
		self.machines = [self.machine("twork", seed), self.machine("tother", other)]

	def identity(self, repo):
		git(repo, "config", "user.name", "Workflow Test")
		git(repo, "config", "user.email", "workflow@example.invalid")

	def machine(self, name, main):
		source = self.root / name
		build = source / "Telegram" / "build"
		build.mkdir(parents=True)
		git(source, "init", "--initial-branch=master")
		(build / "ai-machine-tag").write_text("macbook\n", encoding="utf-8")
		return SimpleNamespace(
			source_root=str(source),
			ai_main=str(main),
			worktrees_root=str(self.root / f"{name}-worktrees"),
			message=None,
			drop_on_conflict=False,
		)

	def run_json(self, handler, args):
		output = io.StringIO()
		with contextlib.redirect_stdout(output):
			handler(args)
		return json.loads(output.getvalue())

	def write(self, config, path, text):
		target = Path(config["health_worktree"]) / path
		target.parent.mkdir(parents=True, exist_ok=True)
		target.write_text(text, encoding="utf-8")

	def test_second_run_of_the_day_is_dropped(self):
		first, second = self.machines
		config_first = self.run_json(workspace.command_health_ensure, first)
		config_second = self.run_json(workspace.command_health_ensure, second)
		self.write(config_first, "code-health/ledger.json", "first\n")
		self.write(config_second, "code-health/ledger.json", "second\n")

		first.message = "Record code health scan"
		published = self.run_json(workspace.command_health_publish, first)
		self.assertTrue(published["published"])
		self.assertEqual(
			git(first.ai_main, "show", "master:code-health/ledger.json"),
			"first",
		)

		second.message = "Record code health scan"
		with self.assertRaises(workspace.RebaseConflict):
			self.run_json(workspace.command_health_publish, second)
		second.drop_on_conflict = True
		dropped = self.run_json(workspace.command_health_publish, second)
		self.assertFalse(dropped["published"])
		self.assertTrue(dropped["dropped"])
		state = Path(config_second["health_state"]) / "ledger.json"
		self.assertEqual(state.read_text(encoding="utf-8"), "first\n")

	def test_only_code_health_paths_are_published(self):
		config = self.run_json(workspace.command_health_ensure, self.machines[0])
		self.write(config, "tasks/stray.md", "stray\n")
		self.machines[0].message = "Record code health scan"
		with self.assertRaises(workspace.WorkspaceError):
			self.run_json(workspace.command_health_publish, self.machines[0])



PROJECT = "net"
TASK_A = "2026/10/28/route-requests-through-the-new-session"
TASK_B = "2026/10/28/retry-requests-after-a-reconnect"

GIT_TEST_ENV = {
	"GIT_CONFIG_COUNT": "3",
	"GIT_CONFIG_KEY_0": "protocol.file.allow",
	"GIT_CONFIG_VALUE_0": "always",
	"GIT_CONFIG_KEY_1": "user.name",
	"GIT_CONFIG_VALUE_1": "Workflow Test",
	"GIT_CONFIG_KEY_2": "user.email",
	"GIT_CONFIG_VALUE_2": "workflow@example.invalid",
}


def write_file(repo, name, text):
	path = Path(repo) / name
	path.parent.mkdir(parents=True, exist_ok=True)
	path.write_text(text, encoding="utf-8")


def project_slot(root, task_id, tag):
	slot = Path(root) / f"slot-{tag}"
	if not (slot / "projects" / PROJECT).exists():
		write_project(slot, PROJECT)
	directory = slot / "tasks" / task_id
	directory.mkdir(parents=True)
	(directory / "task.md").write_text("# Project task\n", encoding="utf-8")
	(directory / "state.yaml").write_text(
		f"""status: in-progress
created: 2026-10-28
project: {PROJECT}
depends_on: []
claimed_by: {tag}
claimed_at: 2026-10-28T10:00:00+04:00
claim_order: 1
lease_until: null
phase: implement
inbox_receipt: receipts/2026/10/28/test.md
""",
		encoding="utf-8",
	)
	return slot


def begin_task(source, task_id):
	for name in ("base", "run"):
		git(source, "update-ref", workspace.source_task_ref(task_id, name), "HEAD")


def commit_task(source, task_id, name, module_name=None):
	if module_name is not None:
		module = Path(source) / "dep"
		write_file(module, module_name, f"{module_name}\n")
		git(module, "add", module_name)
		git(module, "commit", "-m", f"Add {module_name}")
		git(source, "add", "dep")
	write_file(source, name, f"{name}\n")
	git(source, "add", name)
	git(source, "commit", "-m", f"Add {name}\n\nTask: {task_id}")
	for ref in ("green", "run"):
		git(source, "update-ref", workspace.source_task_ref(task_id, ref), "HEAD")


class ProjectBranchTest(unittest.TestCase):
	def setUp(self):
		patcher = mock.patch.dict(os.environ, GIT_TEST_ENV)
		patcher.start()
		self.addCleanup(patcher.stop)
		self.temp = tempfile.TemporaryDirectory()
		self.addCleanup(self.temp.cleanup)
		self.root = Path(self.temp.name).resolve()
		self.private = self.root / "private.git"
		self.dep = self.root / "dep.git"
		for bare in (self.private, self.dep):
			subprocess.run(
				[
					"git", "init", "--quiet", "--bare",
					"--initial-branch=master", str(bare),
				],
				check=True,
			)
		seed_dep = self.root / "seed-dep"
		git_repo(seed_dep)
		write_file(seed_dep, "module.txt", "module\n")
		git(seed_dep, "add", "module.txt")
		git(seed_dep, "commit", "-m", "Create module")
		git(seed_dep, "push", "--quiet", str(self.dep), "HEAD:refs/heads/master")
		seed = self.root / "seed"
		git_repo(seed)
		write_file(seed, "Telegram/build/marker.txt", "build\n")
		git(seed, "add", "Telegram")
		git(seed, "commit", "-m", "Create baseline")
		git(seed, "submodule", "add", "--quiet", str(self.dep), "dep")
		git(seed, "commit", "-m", "Record dependency")
		for branch in ("alpha", PROJECT):
			git(seed, "push", "--quiet", str(self.private), f"HEAD:refs/heads/{branch}")

	def clone(self, name):
		path = self.root / name
		subprocess.run(
			[
				"git", "clone", "--quiet", "--origin", "private",
				"--branch", PROJECT, str(self.private), str(path),
			],
			check=True,
		)
		git(path, "submodule", "update", "--quiet", "--init")
		return path

	ON_DEMAND_FETCHES = {
		"GIT_CONFIG_COUNT": "4",
		"GIT_CONFIG_KEY_3": "fetch.recurseSubmodules",
		"GIT_CONFIG_VALUE_3": "on-demand",
	}

	def make_nested_module(self, name):
		module = self.root / f"{name}.git"
		nested = self.root / f"{name}-nested.git"
		for bare in (module, nested):
			git(
				self.root, "init", "--quiet", "--bare",
				"--initial-branch=master", str(bare),
			)
		seed_nested = self.root / f"seed-{name}-nested"
		git_repo(seed_nested)
		write_file(seed_nested, "nested.txt", "nested\n")
		git(seed_nested, "add", "nested.txt")
		git(seed_nested, "commit", "-m", "Create nested module")
		git(seed_nested, "push", "--quiet", str(nested), "HEAD:refs/heads/master")
		seed = self.root / f"seed-{name}"
		git_repo(seed)
		git(seed, "submodule", "add", "--quiet", str(nested), "packages/x/N")
		git(seed, "commit", "-m", "Record nested module")
		git(seed, "push", "--quiet", str(module), "HEAD:refs/heads/master")
		return module, nested

	def publish_nested_module(self, branch, path, name):
		work = self.root / f"publish-{branch}"
		git(
			self.root, "clone", "--quiet", "--branch", PROJECT,
			str(self.private), str(work),
		)
		git(work, "submodule", "add", "--quiet", str(self.root / f"{name}.git"), path)
		git(work, "commit", "-m", f"Record {path}")
		git(work, "push", "--quiet", "origin", f"HEAD:refs/heads/{branch}")

	def move_nested_module(self, branch, path):
		work = Path(tempfile.mkdtemp(prefix="move-", dir=self.root))
		git(
			self.root, "clone", "--quiet", "--recurse-submodules", "--branch", branch,
			str(self.private), str(work),
		)
		module = work / path
		nested = module / "packages/x/N"
		git(nested, "checkout", "--quiet", "--detach", "origin/master")
		write_file(nested, f"{work.name}.txt", "advance\n")
		git(nested, "add", f"{work.name}.txt")
		git(nested, "commit", "-m", "Advance nested module")
		git(nested, "push", "--quiet", "origin", "HEAD:refs/heads/master")
		git(module, "add", "packages/x/N")
		git(module, "commit", "-m", "Move nested module")
		git(module, "push", "--quiet", "origin", "HEAD:refs/heads/master")
		git(work, "add", path)
		git(work, "commit", "-m", f"Move {path}")
		git(work, "push", "--quiet", "origin", f"HEAD:refs/heads/{branch}")
		return tuple(git(repo, "rev-parse", "HEAD") for repo in (work, module, nested))

	def run_task(self, handler, source, slot, tag, **arguments):
		config = {
			"source_root": str(source),
			"slot_worktree": str(slot),
			"checkout_tag": tag,
		}
		with mock.patch.object(
			workspace, "task_action_config", return_value=(config, slot),
		):
			return run_command(handler, **arguments)

	def two_checkouts(self):
		first = self.clone("first")
		second = self.clone("second")
		first_slot = project_slot(self.root, TASK_A, "xps-first")
		second_slot = project_slot(self.root, TASK_B, "xps-second")
		begin_task(first, TASK_A)
		begin_task(second, TASK_B)
		commit_task(first, TASK_A, "first.txt", "first-module.txt")
		commit_task(second, TASK_B, "second.txt", "second-module.txt")
		return first, first_slot, second, second_slot

	def sync(self, source, slot, tag, task, onto=None, base_fix=None):
		return self.run_task(
			workspace.command_project_sync, source, slot, tag,
			task=task, onto=onto, base_fix=base_fix,
		)

	def push(self, source, slot, tag, task, rewritten=False, base_fix=None, base=None):
		return self.run_task(
			workspace.command_project_push, source, slot, tag,
			task=task, rewritten=rewritten, base_fix=base_fix, base=base,
		)

	def test_parallel_checkouts_replay_their_own_work_onto_the_shared_branch(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		result = self.sync(first, first_slot, "xps-first", TASK_A)
		self.assertFalse(result["build_required"])
		self.push(first, first_slot, "xps-first", TASK_A)
		shared = git(self.private, "rev-parse", f"refs/heads/{PROJECT}")
		first_pin = git(first, "rev-parse", "HEAD:dep")
		self.assertEqual(
			git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), first_pin,
		)

		result = self.sync(second, second_slot, "xps-second", TASK_B)
		self.assertTrue(result["synced"])
		self.assertTrue(result["build_required"])
		self.assertEqual(git(second, "rev-parse", "HEAD^"), shared)
		self.assertEqual(git(second, "branch", "--show-current"), PROJECT)
		pin = git(second, "rev-parse", "HEAD:dep")
		self.assertEqual(git(second / "dep", "rev-parse", f"{pin}^"), first_pin)
		self.assertEqual(git(second / "dep", "rev-parse", "HEAD"), pin)
		self.assertEqual(task_refs(second, TASK_B), {
			"base": shared,
			"green": git(second, "rev-parse", "HEAD"),
			"run": git(second, "rev-parse", "HEAD"),
		})
		self.assertEqual(workspace.source_changed_paths(second), [])

		pushed = self.push(second, second_slot, "xps-second", TASK_B)
		self.assertEqual(pushed["submodules"], ["dep"])
		self.assertEqual(
			git(self.private, "rev-parse", f"refs/heads/{PROJECT}"),
			git(second, "rev-parse", "HEAD"),
		)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), pin)

	def test_push_refuses_a_branch_that_moved_since_the_sync(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		self.push(first, first_slot, "xps-first", TASK_A)
		with self.assertRaises(workspace.WorkspaceError):
			self.push(second, second_slot, "xps-second", TASK_B)

	def advance_base(self, name="base-module.txt", text="base\n"):
		base = self.root / "base"
		subprocess.run(
			[
				"git", "clone", "--quiet", "--branch", "alpha",
				str(self.private), str(base),
			],
			check=True,
		)
		git(base, "submodule", "update", "--quiet", "--init")
		module = base / "dep"
		write_file(module, name, text)
		git(module, "add", name)
		git(module, "commit", "-m", "Advance module")
		git(module, "push", "--quiet", "origin", "HEAD:refs/heads/master")
		write_file(base, "base.txt", "base\n")
		git(base, "add", "base.txt", "dep")
		git(base, "commit", "-m", "Advance base")
		git(base, "push", "--quiet", "origin", "HEAD:refs/heads/alpha")
		return git(base, "rev-parse", "HEAD"), git(module, "rev-parse", "HEAD")

	def test_rebase_onto_a_base_moves_submodule_work_onto_its_pin(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		self.push(first, first_slot, "xps-first", TASK_A)
		self.sync(second, second_slot, "xps-second", TASK_B)
		self.push(second, second_slot, "xps-second", TASK_B)
		base_tip, base_pin = self.advance_base()

		result = self.sync(
			second, second_slot, "xps-second", TASK_B, onto="private/alpha",
		)
		self.assertTrue(result["rebased_onto_base"])
		self.assertEqual(git(second, "rev-parse", "HEAD~2"), base_tip)
		module = second / "dep"
		pin = git(second, "rev-parse", "HEAD:dep")
		self.assertEqual(git(module, "rev-parse", f"{pin}~2"), base_pin)
		for name in ("base-module.txt", "first-module.txt", "second-module.txt"):
			self.assertTrue((module / name).is_file(), name)

		with self.assertRaises(workspace.WorkspaceError):
			self.push(second, second_slot, "xps-second", TASK_B)
		self.push(second, second_slot, "xps-second", TASK_B, rewritten=True)
		self.assertEqual(
			git(self.private, "rev-parse", f"refs/heads/{PROJECT}"),
			git(second, "rev-parse", "HEAD"),
		)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), pin)

	def test_a_base_fix_goes_first_and_reaches_the_base_branch(self):
		first, first_slot, _, _ = self.two_checkouts()
		base_tip, _ = self.advance_base()
		write_file(first, "fix.txt", "fix\n")
		git(first, "add", "fix.txt")
		git(first, "commit", "-m", "Fix build.")
		fix = git(first, "rev-parse", "HEAD")
		git(first, "update-ref", workspace.source_task_ref(TASK_A, "run"), "HEAD")

		result = self.sync(
			first, first_slot, "xps-first", TASK_A,
			onto="private/alpha", base_fix=fix,
		)
		moved = result["base_fix"]
		self.assertEqual(git(first, "rev-parse", f"{moved}^"), base_tip)
		self.assertEqual(git(first, "log", "-1", "--format=%s", moved), "Fix build.")
		self.assertEqual(git(first, "rev-parse", "HEAD^"), moved)
		self.assertEqual(
			task_refs(first, TASK_A)["green"], git(first, "rev-parse", "HEAD"),
		)

		self.push(
			first, first_slot, "xps-first", TASK_A,
			rewritten=True, base_fix=moved, base="private/alpha",
		)
		self.assertEqual(git(self.private, "rev-parse", "refs/heads/alpha"), moved)
		self.push(
			first, first_slot, "xps-first", TASK_A,
			rewritten=True, base_fix=moved, base="private/alpha",
		)

	def test_a_base_fix_must_not_touch_project_files(self):
		first, first_slot, _, _ = self.two_checkouts()
		self.advance_base()
		write_file(first, "first.txt", "fixed\n")
		git(first, "commit", "-am", "Fix build.")
		git(first, "update-ref", workspace.source_task_ref(TASK_A, "run"), "HEAD")
		with self.assertRaises(workspace.WorkspaceError):
			self.sync(
				first, first_slot, "xps-first", TASK_A,
				onto="private/alpha", base_fix="HEAD",
			)

	def test_tasks_start_only_on_their_project_branch(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		config = {"source_root": str(first)}
		project_task = {"id": TASK_A, "project": PROJECT}
		standalone = {"id": TASK_B, "project": None}
		workspace.ensure_task_branch(config, slot, project_task)
		with self.assertRaisesRegex(workspace.WorkspaceError, "non-project branch"):
			workspace.ensure_task_branch(config, slot, standalone)
		git(first, "switch", "--quiet", "-c", "alpha", "private/alpha")
		workspace.ensure_task_branch(config, slot, standalone)
		with self.assertRaisesRegex(
				workspace.WorkspaceError, "project-switch --project net"):
			workspace.ensure_task_branch(config, slot, project_task)

	def switch_slot(self):
		slot = self.root / "switch-slot"
		if not slot.exists():
			for slug in (PROJECT, "ui"):
				write_project(slot, slug)
		return slot

	def switch(
			self, source, slot, project, tag="xps-first", task=None, landed=()):
		config = {
			"source_root": str(source),
			"slot_worktree": str(slot),
			"ai_main": str(slot),
			"checkout_tag": tag,
		}
		with mock.patch.object(workspace, "worktree_config", return_value=config):
			return run_command(
				workspace.command_project_switch,
				project=project, task=task, require=[], landed=list(landed),
			)

	def public_init(self):
		"""Start a public dev branch at alpha's current commit, tagged v1.0.0."""
		public = self.root / "public.git"
		base = self.root / "public-work"
		if not public.exists():
			subprocess.run(
				[
					"git", "init", "--quiet", "--bare", "--initial-branch=dev",
					str(public),
				],
				check=True,
			)
			subprocess.run(
				[
					"git", "clone", "--quiet", "--branch", "alpha",
					str(self.private), str(base),
				],
				check=True,
			)
			git(base, "tag", "v1.0.0")
			git(base, "push", "--quiet", str(public), "HEAD:refs/heads/dev", "v1.0.0")
		return public, base

	def public_release(self, *clones, version="v1.0.1", alpha=True):
		"""Release on the public dev branch and put alpha's private work on it."""
		public, base = self.public_init()
		write_file(base, f"{version}.txt", f"{version}\n")
		git(base, "add", f"{version}.txt")
		git(base, "commit", "--quiet", "-m", f"Version {version}.")
		git(base, "tag", version)
		git(base, "push", "--quiet", str(public), "HEAD:refs/heads/dev", version)
		release = git(base, "rev-parse", "HEAD")
		if alpha:
			write_file(base, "private.txt", "private\n")
			git(base, "add", "private.txt")
			git(base, "commit", "--quiet", "-m", "Private alpha work")
			git(base, "push", "--quiet", str(self.private), "HEAD:refs/heads/alpha")
			git(base, "reset", "--quiet", "--hard", release)
		for clone in clones:
			git(clone, "remote", "add", "origin", str(public))
		return release

	def stage_module_release(self, parent, change=None):
		"""Stage a new dep commit on parent, also put on dep master, for public_release().

		The commit is empty, or a cherry-pick of change.
		"""
		_, work = self.public_init()
		module = work / "dep"
		git(work, "submodule", "update", "--quiet", "--init")
		git(module, "fetch", "--quiet", "origin")
		git(module, "checkout", "--quiet", "--detach", parent)
		if change is None:
			git(module, "commit", "--quiet", "--allow-empty", "-m", "Release the module")
		else:
			git(module, "cherry-pick", change)
		git(module, "push", "--quiet", "origin", "HEAD:refs/heads/master")
		git(work, "add", "dep")
		return git(module, "rev-parse", "HEAD")

	def hand_module_commit(self, parent, text="hand\n", branch=PROJECT):
		"""Push a commit made by hand on parent, adding hand.txt, to a dep branch."""
		work = self.root / f"hand-{branch}"
		git(self.root, "clone", "--quiet", str(self.dep), str(work))
		git(work, "checkout", "--quiet", "--detach", parent)
		write_file(work, "hand.txt", text)
		git(work, "add", "hand.txt")
		git(work, "commit", "--quiet", "-m", "Add hand.txt")
		git(work, "push", "--quiet", "origin", f"HEAD:refs/heads/{branch}")
		return git(work, "rev-parse", "HEAD")

	def test_switch_moves_a_project_that_skipped_a_release_onto_dev(self):
		first = self.clone("first")
		slot = self.switch_slot()
		write_project_task(slot, TASK_A, PROJECT, "approved", "2026-10-28")
		commit_task(first, TASK_A, "first.txt", "first-module.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		release = self.public_release(first)

		refresh = self.switch(first, slot, PROJECT)["base_refresh"]
		self.assertEqual(refresh["onto"], "origin/dev")
		self.assertEqual(refresh["skipped_release"], "v1.0.1")
		self.assertEqual(refresh["replayed"], 1)
		self.assertEqual(refresh["submodules"], ["dep"])
		self.assertEqual(git(first, "rev-parse", "HEAD^"), release)
		self.assertEqual(git(first, "log", "-1", "--format=%s"), "Add first.txt")
		self.assertEqual(self.shared_tip(), git(first, "rev-parse", "HEAD"))
		self.assertEqual(
			git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"),
			git(first, "rev-parse", "HEAD:dep"),
		)
		self.assertFalse((first / "private.txt").exists())
		self.assertEqual(workspace.source_changed_paths(first), [])
		self.assertIsNone(self.switch(first, slot, PROJECT)["base_refresh"])

	def test_switch_recreates_a_deleted_project_branch_for_its_base_refresh(self):
		first = self.clone("first")
		slot = self.switch_slot()
		write_project_task(slot, TASK_A, PROJECT, "approved", "2026-10-28")
		commit_task(first, TASK_A, "first.txt", "first-module.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		release = self.public_release(first, alpha=False)
		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")
		git(first, "config", "remote.private.prune", "false")

		refresh = self.switch(first, slot, PROJECT)["base_refresh"]
		self.assertNotIn("error", refresh)
		self.assertEqual(refresh["onto"], "origin/dev")
		self.assertEqual(git(first, "rev-parse", "HEAD^"), release)
		self.assertEqual(self.shared_tip(), git(first, "rev-parse", "HEAD"))

	def test_switch_refreshes_a_deleted_project_branch_that_left_alpha(self):
		first = self.clone("first")
		slot = self.switch_slot()
		write_project_task(slot, TASK_A, PROJECT, "approved", "2026-10-28")
		commit_task(first, TASK_A, "first.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		self.public_release(first, alpha=False)
		self.assertEqual(
			self.switch(first, slot, PROJECT)["base_refresh"]["onto"], "origin/dev",
		)
		release = self.public_release(version="v1.0.2")
		second = self.clone("second")
		git(second, "remote", "add", "origin", str(self.root / "public.git"))
		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")
		git(second, "config", "remote.private.prune", "false")

		refresh = self.switch(second, slot, PROJECT)["base_refresh"]
		self.assertNotIn("error", refresh)
		self.assertEqual(refresh["onto"], "origin/dev")
		self.assertEqual(git(second, "rev-parse", "HEAD^"), release)
		self.assertEqual(git(second, "log", "-1", "--format=%s"), "Add first.txt")
		self.assertEqual(self.shared_tip(), git(second, "rev-parse", "HEAD"))

	def test_switch_enters_a_deleted_project_branch_after_a_late_module_push_failure(self):
		first = self.clone("first")
		slot = self.switch_slot()
		write_project_task(slot, TASK_A, PROJECT, "approved", "2026-10-28")
		commit_task(first, TASK_A, "first.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		self.public_release(first, alpha=False)
		self.switch(first, slot, PROJECT)
		release = self.public_release(version="v1.0.2")
		second = self.clone("second")
		git(second, "remote", "add", "origin", str(self.root / "public.git"))
		commit_task(second, TASK_A, "second.txt", "second-module.txt")
		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")
		git(second, "config", "remote.private.prune", "false")
		push = workspace.push_branch

		def rejected(repo, remote, revision, branch, **options):
			if remote == "origin" and branch == PROJECT:
				raise workspace.WorkspaceError("Pushing dep net was rejected")
			return push(repo, remote, revision, branch, **options)

		with mock.patch.object(workspace, "push_branch", side_effect=rejected):
			with self.assertRaisesRegex(workspace.WorkspaceError, "Pushing dep net was rejected"):
				self.switch(second, slot, PROJECT)
		self.assertEqual(self.shared_tip(), git(second, "rev-parse", "HEAD"))
		self.assertEqual(
			git(self.dep, "rev-parse", f"refs/heads/_staging/{PROJECT}/xps-first"),
			git(second, "rev-parse", "HEAD:dep"),
		)
		self.assertIsNone(self.switch(second, slot, PROJECT)["base_refresh"])
		self.assertEqual(git(second, "rev-parse", "HEAD~2"), release)
		self.assertEqual(self.shared_tip(), git(second, "rev-parse", "HEAD"))

		tip = git(second, "rev-parse", "HEAD:dep")
		git(self.dep, "branch", PROJECT, tip)
		self.stage_module_release(tip)
		release = self.public_release(version="v1.0.3", alpha=False)
		git(first / "dep", "fetch", "--quiet", "origin")
		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")
		git(first, "switch", "--quiet", "--detach", "private/alpha")
		git(first, "branch", "--quiet", "-D", PROJECT)
		with mock.patch.object(workspace, "push_branch", side_effect=rejected):
			with self.assertRaisesRegex(workspace.WorkspaceError, "Pushing dep net was rejected"):
				self.switch(first, slot, PROJECT)
		self.assertEqual(git(first, "rev-parse", "HEAD"), release)
		self.assertEqual(self.shared_tip(), release)
		self.assertIsNone(self.switch(first, slot, PROJECT)["base_refresh"])
		self.assertEqual(git(first, "rev-parse", "HEAD"), release)
		self.assertEqual(self.shared_tip(), release)

	def test_switch_restores_the_branch_when_a_module_push_fails_after_the_parent(self):
		first = self.clone("first")
		slot = self.switch_slot()
		write_project_task(slot, TASK_A, PROJECT, "approved", "2026-10-28")
		commit_task(first, TASK_A, "first.txt", "first-module.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		self.public_release(first)
		head = git(first, "rev-parse", "HEAD")
		push = workspace.push_branch

		def rejected(repo, remote, revision, branch, **options):
			if remote == "origin" and branch == PROJECT:
				raise workspace.WorkspaceError("Pushing dep net was rejected")
			return push(repo, remote, revision, branch, **options)

		with mock.patch.object(workspace, "push_branch", side_effect=rejected):
			refresh = self.switch(first, slot, PROJECT)["base_refresh"]
		self.assertIn("Pushing dep net was rejected", refresh["error"])
		self.assertIsNone(refresh["onto"])
		self.assertNotIn("previous_tip", refresh)
		self.assertNotEqual(self.shared_tip(), head)
		self.assertEqual(git(first, "rev-parse", "HEAD"), head)

	def test_switch_refresh_keeps_module_commits_the_new_pin_lacks(self):
		first = self.clone("first")
		slot = self.switch_slot()
		write_project_task(slot, TASK_A, PROJECT, "approved", "2026-10-28")
		commit_task(first, TASK_A, "first.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		pin = git(first, "rev-parse", "HEAD:dep")
		hand = self.hand_module_commit(pin)
		git(first / "dep", "fetch", "--quiet", "origin")
		self.public_release(first)

		refresh = self.switch(first, slot, PROJECT)["base_refresh"]
		self.assertEqual(refresh["onto"], "origin/dev")
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), hand)
		self.assertEqual(refresh["submodules"], [])
		self.assertEqual(git(first, "rev-parse", "HEAD:dep"), pin)
		refreshed = git(first, "rev-parse", "HEAD")
		self.assertEqual(self.shared_tip(), refreshed)

		# git cherry takes this one for the hand commit, as it ignores spaces.
		spaced = self.hand_module_commit(pin, "ha nd\n", "spaced")
		release_pin = self.stage_module_release(pin, spaced)
		self.public_release(version="v1.0.2", alpha=False)
		git(first / "dep", "fetch", "--quiet", "origin")
		refresh = self.switch(first, slot, PROJECT)["base_refresh"]
		self.assertIn("dep branch net has commits the rebased pin lacks", refresh["error"])
		self.assertIn(f"dep: tip {hand}, pin {release_pin}", refresh["error"])
		self.assertIsNone(refresh["onto"])
		self.assertEqual(git(first, "rev-parse", "HEAD"), refreshed)
		self.assertEqual(self.shared_tip(), refreshed)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), hand)

		release_module = self.root / "public-work" / "dep"
		git(release_module, "revert", "--no-edit", "HEAD")
		release_pin = self.stage_module_release(
			git(release_module, "rev-parse", "HEAD"), hand,
		)
		self.public_release(version="v1.0.3", alpha=False)
		git(first / "dep", "fetch", "--quiet", "origin")
		refresh = self.switch(first, slot, PROJECT)["base_refresh"]
		self.assertNotIn("error", refresh)
		self.assertEqual(refresh["submodules"], ["dep"])
		self.assertEqual(git(first, "rev-parse", "HEAD:dep"), release_pin)
		self.assertEqual(self.shared_tip(), git(first, "rev-parse", "HEAD"))
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), release_pin)

	def test_switch_refresh_fetches_a_new_module_pin_it_replays_onto(self):
		first = self.clone("first")
		slot = self.switch_slot()
		write_project_task(slot, TASK_A, PROJECT, "approved", "2026-10-28")
		start = git(first, "rev-parse", "HEAD:dep")
		commit_task(first, TASK_A, "first.txt", "first-module.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		release_pin = self.stage_module_release(start)
		release = self.public_release(first, alpha=False)
		# The release moves dep to a commit this checkout has not fetched.
		self.assertIsNone(workspace.resolved_ref(first / "dep", release_pin))

		refresh = self.switch(first, slot, PROJECT)["base_refresh"]
		self.assertNotIn("error", refresh)
		self.assertEqual(refresh["onto"], "origin/dev")
		self.assertEqual(git(first, "rev-parse", "HEAD^"), release)
		self.assertEqual(self.shared_tip(), git(first, "rev-parse", "HEAD"))
		pin = git(first, "rev-parse", "HEAD:dep")
		self.assertEqual(git(first / "dep", "rev-parse", f"{pin}^"), release_pin)

	def test_switch_moves_a_project_onto_alpha_when_its_task_needs_it(self):
		first = self.clone("first")
		slot = self.switch_slot()
		prerequisite = "2026/10/27/add-the-shared-helper"
		write_project_task(slot, prerequisite, "null", "approved", "2026-10-27")
		write_project_task(slot, TASK_A, PROJECT, "approved", "2026-10-28")
		follow_up = write_project_task(slot, TASK_B, PROJECT, "todo", "2026-10-28")
		state = follow_up / "state.yaml"
		state.write_text(
			state.read_text(encoding="utf-8").replace(
				"depends_on: []", f"depends_on: [{prerequisite}]",
			),
			encoding="utf-8",
		)
		commit_task(first, TASK_A, "first.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		git(first, "switch", "--quiet", "--no-track", "-c", "work", "private/alpha")
		write_file(first, "shared.txt", "shared\n")
		git(first, "add", "shared.txt")
		git(first, "commit", "--quiet", "-m", f"Add the shared helper\n\nTask: {prerequisite}")
		write_file(first, "first.txt", "first, adapted\n")
		git(first, "add", "first.txt")
		git(first, "commit", "--quiet", "-m", f"Add first.txt\n\nTask: {TASK_A}")
		git(first, "push", "--quiet", "private", "HEAD:refs/heads/alpha")
		git(first, "switch", "--quiet", PROJECT)
		alpha = self.shared_tip("alpha")

		refresh = self.switch(first, slot, PROJECT, task=TASK_B)["base_refresh"]
		self.assertEqual(refresh["missing_source_tasks"], [prerequisite])
		self.assertEqual(refresh["onto"], "private/alpha")
		self.assertEqual(refresh["replayed"], 0)
		self.assertEqual(refresh["already_in_base"], 1)
		self.assertEqual(git(first, "rev-parse", "HEAD"), alpha)
		self.assertEqual(self.shared_tip(), alpha)
		self.assertEqual((first / "first.txt").read_text(), "first, adapted\n")
		self.assertIsNone(
			self.switch(first, slot, PROJECT, task=TASK_B)["base_refresh"],
		)

	def alpha_commits(self, source, *commits):
		"""Push commits on top of private/alpha, each (file, message)."""
		git(source, "switch", "--quiet", "--no-track", "-c", "work", "private/alpha")
		for name, message in commits:
			write_file(source, name, f"{name}\n")
			git(source, "add", name)
			git(source, "commit", "--quiet", "-m", message)
		git(source, "push", "--quiet", "private", "HEAD:refs/heads/alpha")
		git(source, "switch", "--quiet", PROJECT)
		git(source, "fetch", "--quiet", "private")

	def test_switch_moves_only_the_projects_commits_onto_dev(self):
		first = self.clone("first")
		slot = self.switch_slot()
		self.public_init()
		other = "2026/10/27/do-other-project-work"
		write_project_task(slot, TASK_A, PROJECT, "approved", "2026-10-28")
		write_project_task(slot, TASK_B, PROJECT, "approved", "2026-10-28")
		write_project_task(slot, other, "ui", "approved", "2026-10-27")
		self.alpha_commits(
			first,
			("first.txt", f"Add first.txt\n\nTask: {TASK_A}"),
			("other.txt", f"Other project work\n\nTask: {other}"),
			("private.txt", "Owner private work"),
		)
		git(first, "reset", "--quiet", "--hard", "private/alpha")
		commit_task(first, TASK_B, "second.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		release = self.public_release(first, alpha=False)

		refresh = self.switch(first, slot, PROJECT)["base_refresh"]
		self.assertEqual(refresh["onto"], "origin/dev")
		self.assertEqual(refresh["replayed"], 2)
		self.assertEqual(refresh["old_base_replaced"], 2)
		self.assertEqual(git(first, "rev-parse", "HEAD~2"), release)
		self.assertEqual(
			git(first, "log", "--format=%s", "-2").splitlines(),
			["Add second.txt", "Add first.txt"],
		)
		for name in ("other.txt", "private.txt"):
			self.assertFalse((first / name).exists(), name)

	def test_switch_keeps_the_base_a_carried_task_builds_on(self):
		first = self.clone("first")
		slot = self.switch_slot()
		self.public_init()
		helper = "2026/10/27/add-the-shared-helper"
		write_project_task(slot, helper, "null", "approved", "2026-10-27")
		built = write_project_task(slot, TASK_A, PROJECT, "approved", "2026-10-28")
		state = built / "state.yaml"
		state.write_text(
			state.read_text(encoding="utf-8").replace(
				"depends_on: []", f"depends_on: [{helper}]",
			),
			encoding="utf-8",
		)
		write_project_task(slot, TASK_B, PROJECT, "todo", "2026-10-28")
		self.alpha_commits(first, ("shared.txt", f"Add the shared helper\n\nTask: {helper}"))
		git(first, "reset", "--quiet", "--hard", "private/alpha")
		commit_task(first, TASK_A, "first.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		self.public_release(first, alpha=False)
		shared = self.shared_tip()

		for _ in range(2):
			refresh = self.switch(first, slot, PROJECT, task=TASK_B)["base_refresh"]
			self.assertEqual(refresh["skipped_release"], "v1.0.1")
			self.assertIsNone(refresh["onto"])
			self.assertEqual(self.shared_tip(), shared)
		self.assertTrue((first / "shared.txt").is_file())

	def test_switch_restores_the_branch_when_the_rebased_push_fails(self):
		first = self.clone("first")
		slot = self.switch_slot()
		write_project_task(slot, TASK_A, PROJECT, "approved", "2026-10-28")
		commit_task(first, TASK_A, "first.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		self.public_release(first)
		head = git(first, "rev-parse", "HEAD")
		push = workspace.push_branch

		def rejected(repo, remote, revision, branch, **options):
			if remote == "private" and branch == PROJECT and revision != head:
				raise workspace.WorkspaceError("Pushing net was rejected")
			return push(repo, remote, revision, branch, **options)

		with mock.patch.object(workspace, "push_branch", side_effect=rejected):
			refresh = self.switch(first, slot, PROJECT)["base_refresh"]
		self.assertIn("rejected", refresh["error"])
		self.assertIsNone(refresh["onto"])
		self.assertEqual(git(first, "rev-parse", "HEAD"), head)
		self.assertEqual(git(first, "branch", "--show-current"), PROJECT)
		self.assertEqual(self.shared_tip(), head)
		self.assertEqual(self.switch(first, slot, PROJECT)["base_refresh"]["onto"], "origin/dev")

	def test_switch_waits_with_a_release_move_while_the_project_runs_elsewhere(self):
		first = self.clone("first")
		slot = self.switch_slot()
		write_project_task(slot, TASK_B, PROJECT, "in-progress", "2026-10-28")
		head = git(first, "rev-parse", "HEAD")
		self.public_release(first)

		refresh = self.switch(first, slot, PROJECT)["base_refresh"]
		self.assertEqual(refresh["deferred_for"], [TASK_B])
		self.assertIsNone(refresh["onto"])
		self.assertEqual(git(first, "rev-parse", "HEAD"), head)
		self.assertEqual(self.shared_tip(), head)

	def shared_tip(self, branch=PROJECT):
		return git(self.private, "rev-parse", f"refs/heads/{branch}")

	def test_switch_publishes_the_branch_it_leaves_and_starts_a_new_one_on_alpha(self):
		first = self.clone("first")
		slot = self.switch_slot()
		commit_task(first, TASK_A, "first.txt", "first-module.txt")
		local = git(first, "rev-parse", "HEAD")
		pin = git(first, "rev-parse", "HEAD:dep")

		result = self.switch(first, slot, "ui")
		self.assertEqual(result["previous_branch"], PROJECT)
		self.assertTrue(result["left"]["pushed"])
		self.assertEqual(result["left"]["submodules"], ["dep"])
		self.assertEqual(self.shared_tip(), local)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), pin)
		self.assertTrue(result["created"])
		self.assertEqual(result["onto"], "private/alpha")
		self.assertFalse(result["pushed"])
		self.assertEqual(git(first, "branch", "--show-current"), "ui")
		self.assertEqual(git(first, "rev-parse", "HEAD"), self.shared_tip("alpha"))
		self.assertEqual(
			git(first / "dep", "rev-parse", "HEAD"), git(first, "rev-parse", "HEAD:dep"),
		)
		self.assertEqual(workspace.source_changed_paths(first), [])

	def test_switch_replays_the_left_branch_onto_newer_shared_work(self):
		first = self.clone("first")
		second = self.clone("second")
		slot = self.switch_slot()
		commit_task(first, TASK_A, "first.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		commit_task(second, TASK_B, "second.txt")

		result = self.switch(second, slot, "ui")
		self.assertEqual(result["left"]["replayed"], 1)
		shared = self.shared_tip()
		self.assertEqual(git(self.private, "rev-parse", f"{shared}^"), git(first, "rev-parse", "HEAD"))
		self.assertEqual(
			git(self.private, "log", "-1", "--format=%s", shared), "Add second.txt",
		)

	def test_switch_moves_a_stale_project_branch_to_the_shared_tip(self):
		first = self.clone("first")
		second = self.clone("second")
		slot = self.switch_slot()
		self.switch(second, slot, "ui")
		commit_task(first, TASK_A, "first.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")

		result = self.switch(second, slot, PROJECT)
		self.assertFalse(result["left"]["pushed"])
		self.assertFalse(result["created"])
		self.assertTrue(result["reset"])
		self.assertFalse(result["pushed"])
		self.assertEqual(git(second, "branch", "--show-current"), PROJECT)
		self.assertEqual(git(second, "rev-parse", "HEAD"), self.shared_tip())

	def test_switch_drops_a_rewritten_history_it_never_added_to(self):
		first = self.clone("first")
		second = self.clone("second")
		slot = self.switch_slot()
		git(first, "reset", "--quiet", "--hard", "HEAD^")
		write_file(first, "rewritten.txt", "rewritten\n")
		git(first, "add", "rewritten.txt")
		git(first, "commit", "--quiet", "-m", "Rewrite the project")
		git(first, "push", "--quiet", "--force", "private", f"HEAD:refs/heads/{PROJECT}")

		result = self.switch(second, slot, PROJECT)
		self.assertTrue(result["reset"])
		self.assertEqual(result["replayed"], 0)
		self.assertEqual(git(second, "rev-parse", "HEAD"), self.shared_tip())

	def test_switch_replays_local_project_work_that_never_landed(self):
		first = self.clone("first")
		second = self.clone("second")
		slot = self.switch_slot()
		commit_task(second, TASK_B, "second.txt")
		git(second, "switch", "--quiet", "--no-track", "-c", "alpha", "private/alpha")
		commit_task(first, TASK_A, "first.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")

		result = self.switch(second, slot, PROJECT)
		self.assertFalse(result["left"]["pushed"])
		self.assertEqual(result["replayed"], 1)
		self.assertTrue(result["pushed"])
		shared = self.shared_tip()
		self.assertEqual(git(second, "rev-parse", "HEAD"), shared)
		self.assertEqual(git(second, "rev-parse", "HEAD^"), git(first, "rev-parse", "HEAD"))
		self.assertEqual(git(second, "log", "-1", "--format=%s"), "Add second.txt")

	def test_switch_stops_on_uncommitted_changes(self):
		first = self.clone("first")
		slot = self.switch_slot()
		write_file(first, "stray.txt", "stray\n")
		with self.assertRaisesRegex(workspace.WorkspaceError, "unknown origin"):
			self.switch(first, slot, "ui")
		self.assertEqual(git(first, "branch", "--show-current"), PROJECT)

	def test_switch_keeps_the_branch_of_this_checkouts_active_task(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		write_project(slot, "ui")
		commit_task(first, TASK_A, "first.txt")
		write_file(first, "draft.txt", "draft\n")
		head = git(first, "rev-parse", "HEAD")
		shared = self.shared_tip()

		result = self.switch(first, slot, PROJECT)
		self.assertTrue(result["kept_active_work"])
		self.assertEqual(git(first, "rev-parse", "HEAD"), head)
		self.assertEqual(self.shared_tip(), shared)
		with self.assertRaisesRegex(workspace.WorkspaceError, "finish it before switching"):
			self.switch(first, slot, "ui")

	def test_switch_refuses_a_branch_checked_out_elsewhere(self):
		first = self.clone("first")
		slot = self.switch_slot()
		git(
			first, "worktree", "add", "--quiet", "-b", "ui",
			str(self.root / "elsewhere"), "private/alpha",
		)
		with self.assertRaisesRegex(workspace.WorkspaceError, "checked out in"):
			self.switch(first, slot, "ui")

	def test_switch_stops_on_a_submodule_commit_no_remote_has(self):
		first = self.clone("first")
		slot = self.switch_slot()
		module = first / "dep"
		write_file(module, "loose.txt", "loose\n")
		git(module, "add", "loose.txt")
		git(module, "commit", "--quiet", "-m", "Loose module work")
		loose = git(module, "rev-parse", "HEAD")
		with self.assertRaisesRegex(workspace.WorkspaceError, "no remote branch"):
			self.switch(first, slot, "ui")
		self.assertEqual(git(module, "rev-parse", "HEAD"), loose)
		self.assertEqual(git(first, "branch", "--show-current"), PROJECT)

	def test_switch_drops_commits_a_rewound_branch_removed(self):
		first = self.clone("first")
		second = self.clone("second")
		slot = self.switch_slot()
		start = git(first, "rev-parse", "HEAD")
		commit_task(first, TASK_A, "dropped.txt")
		dropped = git(first, "rev-parse", "HEAD")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		git(second, "fetch", "--quiet", "private")
		git(second, "merge", "--quiet", "--ff-only", f"private/{PROJECT}")
		commit_task(second, TASK_B, "second.txt")
		git(first, "push", "--quiet", "--force", "private", f"{start}:refs/heads/{PROJECT}")

		result = self.switch(second, slot, "ui")
		self.assertEqual(result["left"]["replayed"], 1)
		shared = self.shared_tip()
		self.assertEqual(git(self.private, "rev-parse", f"{shared}^"), start)
		self.assertEqual(
			git(self.private, "log", "-1", "--format=%s", shared), "Add second.txt",
		)
		check = subprocess.run(
			["git", "-C", str(self.private), "merge-base", "--is-ancestor", dropped, shared],
		)
		self.assertNotEqual(check.returncode, 0)

	def test_switch_publishes_the_branch_it_leaves_for_an_active_task(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		git(first, "switch", "--quiet", "--no-track", "-c", "alpha", "private/alpha")
		write_file(first, "alpha.txt", "alpha\n")
		git(first, "add", "alpha.txt")
		git(first, "commit", "--quiet", "-m", "Work on alpha")
		local = git(first, "rev-parse", "HEAD")

		result = self.switch(first, slot, PROJECT)
		self.assertTrue(result["kept_active_work"])
		self.assertTrue(result["left"]["pushed"])
		self.assertEqual(self.shared_tip("alpha"), local)
		self.assertEqual(git(first, "branch", "--show-current"), PROJECT)

	def test_switch_falls_back_to_the_alpha_reflog_for_a_project_branch(self):
		first = self.clone("first")
		second = self.clone("second")
		slot = self.switch_slot()
		git(first, "commit", "--quiet", "--allow-empty", "-m", "Advance alpha")
		git(first, "push", "--quiet", "private", "HEAD:refs/heads/alpha")
		git(first, "reset", "--quiet", "--hard", "HEAD^")
		commit_task(second, TASK_B, "second.txt")
		git(first, "reset", "--quiet", "--hard", "HEAD^")
		write_file(first, "rewritten.txt", "rewritten\n")
		git(first, "add", "rewritten.txt")
		git(first, "commit", "--quiet", "-m", "Rewrite the project")
		git(first, "push", "--quiet", "--force", "private", f"HEAD:refs/heads/{PROJECT}")
		git(second, "fetch", "--quiet", "private")
		git(
			second, "reflog", "expire", "--expire=now", "--expire-unreachable=now",
			f"refs/remotes/private/{PROJECT}",
		)

		result = self.switch(second, slot, "ui")
		self.assertEqual(result["left"]["replayed"], 1)
		shared = self.shared_tip()
		self.assertEqual(git(self.private, "rev-parse", f"{shared}^"), git(first, "rev-parse", "HEAD"))

	def test_switch_refuses_to_guess_local_work_on_a_rewritten_alpha(self):
		first = self.clone("first")
		second = self.clone("second")
		slot = self.switch_slot()
		git(first, "switch", "--quiet", "--no-track", "-c", "alpha", "private/alpha")
		write_file(first, "dropped.txt", "dropped\n")
		git(first, "add", "dropped.txt")
		git(first, "commit", "--quiet", "-m", "Later dropped")
		git(first, "push", "--quiet", "private", "HEAD:refs/heads/alpha")
		git(second, "fetch", "--quiet", "private")
		git(second, "switch", "--quiet", "--no-track", "-c", "alpha", "private/alpha")
		write_file(second, "local.txt", "local\n")
		git(second, "add", "local.txt")
		git(second, "commit", "--quiet", "-m", "Local work")
		git(first, "reset", "--quiet", "--hard", "HEAD^")
		write_file(first, "rewritten.txt", "rewritten\n")
		git(first, "add", "rewritten.txt")
		git(first, "commit", "--quiet", "-m", "Rewrite alpha")
		git(first, "push", "--quiet", "--force", "private", "HEAD:refs/heads/alpha")
		rewritten = self.shared_tip("alpha")
		git(second, "fetch", "--quiet", "private")
		git(
			second, "reflog", "expire", "--expire=now", "--expire-unreachable=now",
			"--all",
		)
		head = git(second, "rev-parse", "HEAD")
		with self.assertRaisesRegex(workspace.WorkspaceError, "Cannot tell"):
			self.switch(second, slot, "ui")
		self.assertEqual(git(second, "rev-parse", "HEAD"), head)
		self.assertEqual(git(second, "branch", "--show-current"), "alpha")
		self.assertEqual(self.shared_tip("alpha"), rewritten)

	def test_switch_resets_a_local_branch_whose_work_landed_under_new_hashes(self):
		first = self.clone("first")
		second = self.clone("second")
		slot = self.switch_slot()
		commit_task(second, TASK_A, "first.txt")
		local = git(second, "rev-parse", "HEAD")
		git(second, "switch", "--quiet", "--no-track", "-c", "alpha", "private/alpha")
		git(first, "commit", "--quiet", "--allow-empty", "-m", "Advance alpha")
		git(first, "push", "--quiet", "private", "HEAD:refs/heads/alpha")
		git(first, "reset", "--quiet", "--hard", "HEAD^")
		write_file(first, "rewritten.txt", "rewritten\n")
		git(first, "add", "rewritten.txt")
		git(first, "commit", "--quiet", "-m", "Rewrite the project")
		commit_task(first, TASK_A, "first.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		git(second, "fetch", "--quiet", "private")
		git(
			second, "reflog", "expire", "--expire=now", "--expire-unreachable=now",
			"--all",
		)

		result = self.switch(second, slot, PROJECT)
		self.assertTrue(result["reset"])
		self.assertEqual(result["replayed"], 0)
		self.assertFalse(result["pushed"])
		self.assertEqual(git(second, "rev-parse", "HEAD"), self.shared_tip())
		self.assertNotEqual(self.shared_tip(), local)

	def diverging_checkouts(self, changes):
		"""Two clones with the same lines.txt on the published project branch.

		The second one commits changes, (before, after) edits of that file,
		there and then leaves for alpha. Returns both and these commits.
		"""
		first = self.clone("first")
		second = self.clone("second")
		write_file(first, "lines.txt", "one\ntwo\nthree\nfour\nfive\n")
		git(first, "add", "lines.txt")
		git(first, "commit", "--quiet", "-m", "Add lines")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		git(second, "fetch", "--quiet", "private")
		git(second, "reset", "--quiet", "--hard", f"private/{PROJECT}")
		commits = [self.edit_line(second, *change) for change in changes]
		git(second, "switch", "--quiet", "--no-track", "-c", "alpha", "private/alpha")
		return first, second, commits

	def edit_line(self, source, before, after):
		path = Path(source) / "lines.txt"
		write_file(source, "lines.txt", path.read_text().replace(before, after))
		git(source, "add", "lines.txt")
		git(source, "commit", "--quiet", "-m", f"Change {before}")
		return git(source, "rev-parse", "HEAD")

	def publish_unrecorded(self, first, second):
		"""Publish first's project branch; second's reflogs forget the fork."""
		git(first, "push", "--quiet", "--force", "private", f"HEAD:refs/heads/{PROJECT}")
		git(first, "switch", "--quiet", "--detach", "private/alpha")
		git(first, "commit", "--quiet", "--allow-empty", "-m", "Advance alpha")
		git(first, "push", "--quiet", "private", "HEAD:refs/heads/alpha")
		git(second, "fetch", "--quiet", "private")
		git(
			second, "reflog", "expire", "--expire=now", "--expire-unreachable=now",
			"--all",
		)

	def test_switch_resets_a_local_branch_whose_work_landed_in_newer_surroundings(self):
		first, second, _ = self.diverging_checkouts([("three", "3")])
		self.edit_line(first, "two", "2")
		self.edit_line(first, "three", "3")
		self.publish_unrecorded(first, second)

		result = self.switch(second, self.switch_slot(), PROJECT)
		self.assertTrue(result["reset"])
		self.assertFalse(result["pushed"])
		self.assertEqual(git(second, "rev-parse", "HEAD"), self.shared_tip())

	def test_switch_never_replays_work_that_landed_in_newer_surroundings(self):
		first, second, _ = self.diverging_checkouts([("three", "3")])
		self.edit_line(first, "two", "2")
		self.edit_line(first, "three", "3")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")

		result = self.switch(second, self.switch_slot(), PROJECT)
		self.assertTrue(result["reset"])
		self.assertEqual(result["replayed"], 0)
		self.assertEqual(git(second, "rev-parse", "HEAD"), self.shared_tip())

	def test_switch_replays_only_the_local_commits_that_never_landed(self):
		first, second, commits = self.diverging_checkouts(
			[("one", "1"), ("three", "3"), ("five", "5")],
		)
		slot = self.switch_slot()
		self.edit_line(first, "one\ntwo\nthree", "1\n2\n3")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		shared = self.shared_tip()
		local = git(second, "rev-parse", PROJECT)
		with self.assertRaisesRegex(workspace.WorkspaceError, "conflicts in: lines.txt"):
			self.switch(second, slot, PROJECT)
		self.assertEqual(git(second, "rev-parse", PROJECT), local)

		result = self.switch(second, slot, PROJECT, landed=commits[:2])
		self.assertEqual(result["replayed"], 1)
		self.assertTrue(result["pushed"])
		self.assertEqual(git(self.private, "rev-parse", f"{PROJECT}^"), shared)
		self.assertEqual(
			(second / "lines.txt").read_text(), "1\n2\n3\nfour\n5\n",
		)

	def test_switch_resets_a_local_branch_whose_work_landed_on_alpha(self):
		first, second, _ = self.diverging_checkouts([("three", "3")])
		fork = git(first, "rev-parse", "HEAD")
		self.edit_line(first, "three", "3")
		git(first, "push", "--quiet", "private", "HEAD:refs/heads/alpha")
		git(first, "reset", "--quiet", "--hard", fork)
		self.edit_line(first, "five", "5")
		self.publish_unrecorded(first, second)

		result = self.switch(second, self.switch_slot(), PROJECT)
		self.assertTrue(result["reset"])
		self.assertEqual(git(second, "rev-parse", "HEAD"), self.shared_tip())

	def test_switch_names_the_local_commits_it_cannot_find_on_the_remotes(self):
		first, second, commits = self.diverging_checkouts(
			[("one", "1"), ("three", "3"), ("five", "5")],
		)
		slot = self.switch_slot()
		self.edit_line(first, "one", "1")
		self.edit_line(first, "three\nfour\nfive", "3\nfour\n5")
		self.publish_unrecorded(first, second)
		local = git(second, "rev-parse", PROJECT)

		with self.assertRaisesRegex(workspace.WorkspaceError, "Cannot tell") as caught:
			self.switch(second, slot, PROJECT)
		self.assertNotIn(commits[0], str(caught.exception).split("superseded:")[1])
		self.assertIn(f"{commits[1]} Change three", str(caught.exception))
		self.assertIn(f"{commits[2]} Change five", str(caught.exception))
		with self.assertRaisesRegex(workspace.WorkspaceError, "Cannot tell") as caught:
			self.switch(second, slot, PROJECT, landed=[commits[1]])
		self.assertNotIn(commits[1], str(caught.exception))
		self.assertEqual(git(second, "rev-parse", PROJECT), local)
		self.assertEqual(git(second, "branch", "--show-current"), "alpha")

		result = self.switch(second, slot, PROJECT, landed=commits[1:])
		self.assertTrue(result["reset"])
		self.assertEqual(result["replayed"], 0)
		self.assertEqual(git(second, "rev-parse", "HEAD"), self.shared_tip())

	def test_switch_keeps_submodule_commits_of_other_branches_off_their_remotes(self):
		first = self.clone("first")
		slot = self.switch_slot()
		git(first, "switch", "--quiet", "--no-track", "-c", "alpha", "private/alpha")
		git(first, "submodule", "update", "--quiet")
		commit_task(first, TASK_A, "alpha.txt", "alpha-module.txt")
		with self.assertRaisesRegex(workspace.WorkspaceError, "ask the owner"):
			self.switch(first, slot, "ui")
		self.assertIsNone(workspace.remote_branch_tip(first / "dep", "origin", "alpha"))
		self.assertEqual(
			git(self.dep, "branch", "--list", "alpha"), "",
		)
		self.assertEqual(git(first, "branch", "--show-current"), "alpha")

	def test_new_tasks_need_a_live_project(self):
		ai = self.root / "ai"
		git_repo(ai)
		write_file(ai, "README.md", "AI\n")
		git(ai, "add", "README.md")
		git(ai, "commit", "--quiet", "-m", "Create")
		git(ai, "branch", "-M", "master")
		git(ai, "switch", "--quiet", "-c", "work")
		task = ai / "tasks" / "2026" / "11" / "10" / "label-a-task"
		write_file(task, "task.md", "# Label a task\n")
		state = task / "state.yaml"
		for project in ("null", "ui"):
			write_file(task, "state.yaml", "\n".join([
				"status: todo", "created: 2026-11-10", f"project: {project}",
				"depends_on: []", "claimed_by: null", "",
			]))
			git(ai, "add", "tasks")
			git(ai, "commit", "--quiet", "-m", f"Route with {project}")
			with self.assertRaisesRegex(workspace.WorkspaceError, "live project"):
				workspace.ensure_new_tasks_have_projects(ai)
		self.assertTrue(state.is_file())
		write_project(ai, "ui")
		git(ai, "add", "projects")
		git(ai, "commit", "--quiet", "-m", "Add the project")
		workspace.ensure_new_tasks_have_projects(ai)

		carrier = ai / "tasks" / "2026" / "11" / "10" / "carry-legacy-work"
		write_file(carrier, "task.md", "# Carry legacy work\n")
		write_file(carrier, "state.yaml", "\n".join([
			"status: todo", "created: 2026-11-10", "project: null",
			"depends_on: []", "claimed_by: macbook-twork",
			"carried_from: 2026/11/09/split-legacy-work", "",
		]))
		git(ai, "add", "tasks")
		git(ai, "commit", "--quiet", "-m", "Route a legacy carrier")
		workspace.ensure_new_tasks_have_projects(ai)

	def test_source_prepare_brings_a_project_branch_to_its_shared_tip(self):
		first, first_slot, second, _ = self.two_checkouts()
		self.push(first, first_slot, "xps-first", TASK_A)
		third = self.clone("third")
		git(first, "commit", "--allow-empty", "-m", f"Later\n\nTask: {TASK_A}")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		with mock.patch.object(
			workspace, "repository_config",
			return_value={"ai_main": str(first_slot)},
		):
			self.assertTrue(workspace.update_project_branch(None, third))
			self.assertEqual(
				git(third, "rev-parse", "HEAD"), git(first, "rev-parse", "HEAD"),
			)
			self.assertFalse(workspace.update_project_branch(None, third))
			with self.assertRaisesRegex(workspace.WorkspaceError, "lacks"):
				workspace.update_project_branch(None, second)

	def wip_save(self, source, second):
		config = {"source_root": str(source), "checkout_tag": "xps-first"}
		moment = datetime.datetime(2026, 10, 28, 17, 0, second)
		clock = mock.Mock(wraps=datetime.datetime)
		clock.now.return_value = moment
		with mock.patch.object(workspace, "worktree_config", return_value=config), \
				mock.patch.object(workspace.datetime, "datetime", clock):
			return run_command(workspace.command_wip_save, reason="Unknown edits")

	def test_wip_save_keeps_unexplained_changes_on_a_side_branch(self):
		first = self.clone("first")
		head = git(first, "rev-parse", "HEAD")
		write_file(first, "stray.txt", "stray\n")
		write_file(first / "dep", "module.txt", "edited\n")
		result = self.wip_save(first, 1)
		self.assertEqual(result["branch"], "wip/net/xps-first/20261028-170001")
		self.assertEqual(result["repositories"], ["dep", "."])
		self.assertEqual(git(first, "rev-parse", "HEAD"), head)
		self.assertEqual(git(first, "branch", "--show-current"), PROJECT)
		self.assertEqual(workspace.source_changed_paths(first), [])
		saved = "refs/heads/" + result["branch"]
		self.assertEqual(git(self.private, "show", f"{saved}:stray.txt"), "stray")
		pin = git(self.private, "rev-parse", f"{saved}:dep")
		self.assertEqual(git(self.dep, "show", f"{pin}:module.txt"), "edited")

		write_file(first, "later.txt", "later\n")
		second = self.wip_save(first, 2)
		self.assertNotEqual(second["branch"], result["branch"])
		self.assertEqual(git(self.private, "show", f"{saved}:stray.txt"), "stray")

	def test_a_failed_wip_push_keeps_the_changes_in_place(self):
		first = self.clone("first")
		head = git(first, "rev-parse", "HEAD")
		write_file(first, "stray.txt", "stray\n")
		git(first, "remote", "set-url", "private", str(self.root / "missing.git"))
		with self.assertRaises(workspace.WorkspaceError):
			self.wip_save(first, 1)
		self.assertEqual(git(first, "rev-parse", "HEAD"), head)
		self.assertEqual(git(first, "branch", "--show-current"), PROJECT)
		self.assertEqual(workspace.source_changed_paths(first), ["stray.txt"])

	def test_a_rewritten_push_never_drops_work_it_did_not_incorporate(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		self.push(first, first_slot, "xps-first", TASK_A)
		self.advance_base()
		self.sync(second, second_slot, "xps-second", TASK_B, onto="private/alpha")
		third = self.clone("third")
		write_file(third, "third.txt", "third\n")
		git(third, "add", "third.txt")
		git(third, "commit", "-m", f"Third\n\nTask: {TASK_A}")
		git(third, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		published = git(third, "rev-parse", "HEAD")
		with self.assertRaises(workspace.WorkspaceError):
			self.push(second, second_slot, "xps-second", TASK_B, rewritten=True)
		self.assertEqual(
			git(self.private, "rev-parse", f"refs/heads/{PROJECT}"), published,
		)

		result = self.sync(
			second, second_slot, "xps-second", TASK_B, onto="private/alpha",
		)
		self.assertTrue(result["rewrite_discarded"])
		self.assertTrue(result["build_required"])
		self.assertEqual(git(second, "show", "HEAD:third.txt"), "third")
		self.push(second, second_slot, "xps-second", TASK_B, rewritten=True)
		self.assertEqual(
			git(self.private, "show", f"refs/heads/{PROJECT}:third.txt"), "third",
		)

	def test_a_rewritten_push_creates_a_deleted_project_branch(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		base_tip, _ = self.advance_base()
		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")
		git(first, "config", "remote.private.prune", "false")

		self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		self.assertEqual(git(first, "rev-parse", "HEAD^"), base_tip)
		self.assertEqual(self.shared_tip(), git(first, "rev-parse", "HEAD"))

	def move_shared_branch(self):
		third = self.clone("third")
		write_file(third, "third.txt", "third\n")
		git(third, "add", "third.txt")
		git(third, "commit", "-m", f"Third\n\nTask: {TASK_A}")
		git(third, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")

	def test_a_discard_keeps_task_commits_made_after_the_rebase(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		self.push(first, first_slot, "xps-first", TASK_A)
		self.advance_base()
		self.sync(second, second_slot, "xps-second", TASK_B, onto="private/alpha")
		commit_task(second, TASK_B, "base.txt", "later-module.txt")
		self.move_shared_branch()

		result = self.sync(
			second, second_slot, "xps-second", TASK_B, onto="private/alpha",
		)
		self.assertTrue(result["rewrite_discarded"])
		self.assertEqual(git(second, "show", "HEAD:third.txt"), "third")
		green = workspace.task_ref(second, TASK_B, "green")
		for revision in ("HEAD", green):
			self.assertEqual(git(second, "show", f"{revision}:base.txt"), "base.txt")
		pin = git(second, "rev-parse", "HEAD:dep")
		self.assertEqual(
			git(second / "dep", "show", f"{pin}:later-module.txt"), "later-module.txt",
		)
		self.push(second, second_slot, "xps-second", TASK_B, rewritten=True)
		self.assertEqual(self.shared_tip(), git(second, "rev-parse", "HEAD"))
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), pin)

	def test_a_discard_keeps_later_commits_through_build_fixes(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		self.push(first, first_slot, "xps-first", TASK_A)
		self.advance_base()
		self.sync(second, second_slot, "xps-second", TASK_B, onto="private/alpha")
		commit_task(second, TASK_B, "later.txt")
		write_file(second, "fix.txt", "fix\n")
		git(second, "add", "fix.txt")
		git(second, "commit", "-m", "Fix build.")
		fix = git(second, "rev-parse", "HEAD")
		self.run_task(
			workspace.command_source_begin, second, second_slot, "xps-second",
			task=TASK_B,
		)
		self.sync(
			second, second_slot, "xps-second", TASK_B,
			onto="private/alpha", base_fix=fix,
		)
		target = git(second, "log", "-1", "--format=%H", "--", "second.txt")
		write_file(second, "second.txt", "second.txt, fixed\n")
		git(second, "add", "second.txt")
		git(second, "commit", "--quiet", f"--fixup={target}")
		git(
			second, "-c", "sequence.editor=:", "rebase", "--quiet", "--interactive",
			"--autosquash", "--empty=keep", f"{target}^",
		)
		self.run_task(
			workspace.command_source_begin, second, second_slot, "xps-second",
			task=TASK_B,
		)
		self.move_shared_branch()

		result = self.sync(
			second, second_slot, "xps-second", TASK_B, onto="private/alpha",
		)
		self.assertTrue(result["rewrite_discarded"])
		green = workspace.task_ref(second, TASK_B, "green")
		for revision in ("HEAD", green):
			self.assertEqual(git(second, "show", f"{revision}:later.txt"), "later.txt")
		self.assertEqual(git(second, "show", "HEAD:third.txt"), "third")
		self.assertEqual(git(second, "ls-tree", "--name-only", "HEAD", "--", "fix.txt"), "")

	def test_a_discard_that_cannot_replay_a_later_commit_changes_nothing(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		self.push(first, first_slot, "xps-first", TASK_A)
		self.advance_base()
		self.sync(second, second_slot, "xps-second", TASK_B, onto="private/alpha")
		commit_task(second, TASK_B, "third.txt")
		self.move_shared_branch()
		head = git(second, "rev-parse", "HEAD")
		module_head = git(second / "dep", "rev-parse", "HEAD")
		refs = [
			(second, "base"), (second, "green"), (second, "run"), (second, "shared"),
			(second, "rewrite-from"), (second, "rewrite-to"),
			(second / "dep", "shared"), (second / "dep", "rewrite-from"),
		]
		before = [workspace.task_ref(repo, TASK_B, name) for repo, name in refs]

		with self.assertRaisesRegex(workspace.WorkspaceError, "conflicts in: third.txt"):
			self.sync(second, second_slot, "xps-second", TASK_B, onto="private/alpha")
		self.assertEqual(git(second, "rev-parse", "HEAD"), head)
		self.assertEqual(git(second, "branch", "--show-current"), PROJECT)
		self.assertEqual(git(second / "dep", "rev-parse", "HEAD"), module_head)
		self.assertEqual(workspace.source_changed_paths(second), [])
		self.assertEqual(
			[workspace.task_ref(repo, TASK_B, name) for repo, name in refs], before,
		)

	def test_a_discard_builds_later_module_work_on_the_live_module_branch(self):
		first = self.clone("first")
		second = self.clone("second")
		first_slot = project_slot(self.root, TASK_A, "xps-first")
		second_slot = project_slot(self.root, TASK_B, "xps-second")
		begin_task(first, TASK_A)
		begin_task(second, TASK_B)
		commit_task(first, TASK_A, "first.txt")
		commit_task(second, TASK_B, "second.txt")
		self.push(first, first_slot, "xps-first", TASK_A)
		self.public_release(second, alpha=False)
		self.sync(second, second_slot, "xps-second", TASK_B, onto="origin/dev")
		commit_task(second, TASK_B, "later.txt", "later-module.txt")
		peer = self.root / "peer-dep"
		git(self.root, "clone", "--quiet", str(self.dep), str(peer))
		write_file(peer, "peer-module.txt", "peer\n")
		git(peer, "add", "peer-module.txt")
		git(peer, "commit", "-m", "Add peer-module.txt")
		git(peer, "push", "--quiet", "origin", f"HEAD:refs/heads/{PROJECT}")
		peer_tip = git(peer, "rev-parse", "HEAD")
		self.move_shared_branch()

		result = self.sync(second, second_slot, "xps-second", TASK_B, onto="origin/dev")
		self.assertTrue(result["rewrite_discarded"])
		green = workspace.task_ref(second, TASK_B, "green")
		for revision in ("HEAD", green):
			self.assertEqual(git(second, "show", f"{revision}:later.txt"), "later.txt")
		self.assertEqual(git(second, "show", "HEAD:third.txt"), "third")
		pin = git(second, "rev-parse", "HEAD:dep")
		self.assertEqual(git(second / "dep", "rev-parse", f"{pin}^"), peer_tip)
		retry = self.sync(second, second_slot, "xps-second", TASK_B, onto="origin/dev")
		self.assertFalse(retry["rewrite_discarded"])
		self.assertFalse(retry["build_required"])
		self.push(second, second_slot, "xps-second", TASK_B, rewritten=True)
		self.assertEqual(self.shared_tip(), git(second, "rev-parse", "HEAD"))
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), pin)

	def test_a_discard_stops_on_a_module_branch_its_later_work_cannot_build_on(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt")
		peer = self.root / "peer-dep"
		git(self.root, "clone", "--quiet", str(self.dep), str(peer))
		self.advance_base()
		self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		commit_task(first, TASK_A, "later.txt", "later-module.txt")
		write_file(peer, "peer-module.txt", "peer\n")
		git(peer, "add", "peer-module.txt")
		git(peer, "commit", "-m", "Add peer-module.txt")
		git(peer, "push", "--quiet", "origin", f"HEAD:refs/heads/{PROJECT}")
		peer_tip = git(peer, "rev-parse", "HEAD")
		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")
		head = git(first, "rev-parse", "HEAD")
		refs = [
			(first, "base"), (first, "green"), (first, "run"), (first, "shared"),
			(first, "rewrite-from"), (first, "rewrite-to"),
			(first / "dep", "shared"), (first / "dep", "rewrite-from"),
		]
		before = [workspace.task_ref(repo, TASK_A, name) for repo, name in refs]

		with self.assertRaisesRegex(workspace.WorkspaceError, "dep branch net has commits"):
			self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertEqual(git(first, "rev-parse", "HEAD"), head)
		self.assertEqual(workspace.source_changed_paths(first), [])
		self.assertEqual(
			[workspace.task_ref(repo, TASK_A, name) for repo, name in refs], before,
		)
		with self.assertRaises(workspace.WorkspaceError):
			self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), peer_tip)

	def test_a_discard_replays_a_module_branch_its_later_work_builds_on(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt")
		peer = self.root / "peer-dep"
		git(self.root, "clone", "--quiet", str(self.dep), str(peer))
		write_file(peer, "peer-module.txt", "peer\n")
		git(peer, "add", "peer-module.txt")
		git(peer, "commit", "-m", "Add peer-module.txt")
		git(peer, "push", "--quiet", "origin", f"HEAD:refs/heads/{PROJECT}")
		peer_tip = git(peer, "rev-parse", "HEAD")
		self.public_release(first)
		self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		git(first / "dep", "fetch", "--quiet", "origin")
		git(first / "dep", "checkout", "--quiet", "--detach", peer_tip)
		commit_task(first, TASK_A, "later.txt", "later-module.txt")
		_, base_pin = self.advance_base()
		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")

		result = self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertTrue(result["rewrite_discarded"])
		green = workspace.task_ref(first, TASK_A, "green")
		for revision in ("HEAD", green):
			self.assertEqual(git(first, "show", f"{revision}:later.txt"), "later.txt")
		pin = git(first, "rev-parse", "HEAD:dep")
		self.assertEqual(git(first / "dep", "rev-parse", f"{pin}~2"), base_pin)
		self.assertEqual(git(first / "dep", "show", f"{pin}:peer-module.txt"), "peer")
		self.assertEqual(
			git(first / "dep", "show", f"{pin}:later-module.txt"), "later-module.txt",
		)

	def test_a_submodule_branch_ahead_of_its_parent_is_synced(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		orphan = git(first, "rev-parse", "HEAD:dep")
		git(first / "dep", "push", "--quiet", "origin", f"{orphan}:refs/heads/{PROJECT}")
		result = self.sync(second, second_slot, "xps-second", TASK_B)
		self.assertTrue(result["synced"])
		pin = git(second, "rev-parse", "HEAD:dep")
		self.assertEqual(git(second / "dep", "rev-parse", f"{pin}^"), orphan)
		self.push(second, second_slot, "xps-second", TASK_B)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), pin)

	def leave_absorbed_module_branch(self, genuine=False, resolved=False, spaced=False):
		"""An earlier cycle's dep project branch the base took in under new hashes.

		With resolved, the base's copy of the earlier fix wraps its line, as a
		hand-resolved conflict leaves it, so its patch differs. With spaced,
		that copy differs from the fix only by a space.
		"""
		work = self.root / "leftover"
		git(self.root, "clone", "--quiet", str(self.dep), str(work))
		write_file(work, "earlier.txt", "earlier\n")
		git(work, "add", "earlier.txt")
		git(work, "commit", "-m", "Earlier cycle fix")
		earlier = git(work, "rev-parse", "HEAD")
		if genuine:
			write_file(work, "unpublished.txt", "unpublished\n")
			git(work, "add", "unpublished.txt")
			git(work, "commit", "-m", "Unpublished work")
		git(work, "push", "--quiet", "origin", f"HEAD:refs/heads/{PROJECT}")
		leftover = git(work, "rev-parse", "HEAD")
		git(work, "checkout", "--quiet", "--detach", "origin/master")
		write_file(work, "master.txt", "master\n")
		git(work, "add", "master.txt")
		git(work, "commit", "-m", "Advance module master")
		if resolved or spaced:
			copy = "ear lier\n" if spaced else "if (resolved) {\n\tearlier\n}\n"
			write_file(work, "earlier.txt", copy)
			git(work, "add", "earlier.txt")
			git(work, "commit", "-C", earlier)
		else:
			git(work, "cherry-pick", earlier)
		git(work, "push", "--quiet", "origin", "HEAD:refs/heads/master")
		absorbed = git(work, "rev-parse", "HEAD")
		base = self.clone("absorb")
		git(base / "dep", "fetch", "--quiet", "origin")
		git(base / "dep", "checkout", "--quiet", "--detach", absorbed)
		git(base, "add", "dep")
		git(base, "commit", "-m", "Absorb the earlier cycle")
		for branch in ("alpha", PROJECT):
			git(base, "push", "--quiet", "private", f"HEAD:refs/heads/{branch}")
		return leftover, absorbed

	def test_push_rebases_an_absorbed_module_branch_onto_the_pin(self):
		leftover, absorbed = self.leave_absorbed_module_branch()
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt")
		self.sync(first, slot, "xps-first", TASK_A)
		pushed = self.push(first, slot, "xps-first", TASK_A)
		self.assertEqual(pushed["submodules"], ["dep"])
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), absorbed)
		self.assertEqual(
			git(self.private, "rev-parse", f"refs/heads/{PROJECT}"),
			git(first, "rev-parse", "HEAD"),
		)

	def test_push_moves_a_verified_resolved_module_branch(self):
		leftover, absorbed = self.leave_absorbed_module_branch(resolved=True)
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt", "first-module.txt")
		self.sync(first, slot, "xps-first", TASK_A)
		pin = git(first, "rev-parse", "HEAD:dep")
		self.assertEqual(git(first / "dep", "rev-parse", f"{pin}^"), absorbed)
		with self.assertRaisesRegex(workspace.WorkspaceError, "moved since project-sync"):
			self.push(first, slot, "xps-first", TASK_A)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), leftover)
		write_file(slot / "tasks" / TASK_A, ".local/absorbed", f"{leftover} {pin} dep\n")
		with mock.patch.object(
			workspace, "push_branch", wraps=workspace.push_branch,
		) as push_branch:
			pushed = self.push(first, slot, "xps-first", TASK_A)
		push_branch.assert_any_call(first / "dep", "origin", pin, PROJECT, lease=leftover)
		self.assertEqual(pushed["submodules"], ["dep"])
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), pin)
		self.assertEqual(
			git(self.private, "rev-parse", f"refs/heads/{PROJECT}"),
			git(first, "rev-parse", "HEAD"),
		)

	def test_push_keeps_a_module_branch_with_work_the_pin_lacks(self):
		leftover, _ = self.leave_absorbed_module_branch(genuine=True)
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt")
		self.sync(first, slot, "xps-first", TASK_A)
		with self.assertRaisesRegex(workspace.WorkspaceError, "moved since project-sync"):
			self.push(first, slot, "xps-first", TASK_A)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), leftover)

	def test_push_keeps_a_module_commit_that_differs_from_the_pin_only_in_spaces(self):
		leftover, _ = self.leave_absorbed_module_branch(spaced=True)
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt", "first-module.txt")
		pin = git(first, "rev-parse", "HEAD:dep")
		# git cherry takes the leftover for the pin's copy, as it ignores spaces.
		self.assertEqual(git(first / "dep", "cherry", pin, leftover), f"- {leftover}")
		result = self.sync(first, slot, "xps-first", TASK_A)
		pin = git(first, "rev-parse", "HEAD:dep")
		published = self.shared_tip()
		refusal = None
		try:
			self.push(first, slot, "xps-first", TASK_A)
		except workspace.WorkspaceError as error:
			refusal = str(error)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), leftover)
		self.assertEqual(self.shared_tip(), published)
		self.assertTrue(result["synced"])
		self.assertIsNotNone(refusal)
		self.assertIn("dep branch net moved since project-sync", refusal)
		self.assertIn(f"dep: tip {leftover}, pin {pin}", refusal)

	def test_a_rewritten_push_keeps_a_module_commit_the_rebased_pin_lacks(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt", "first-module.txt")
		self.sync(first, slot, "xps-first", TASK_A)
		self.push(first, slot, "xps-first", TASK_A)
		published = self.shared_tip()
		hand = self.hand_module_commit(git(first, "rev-parse", "HEAD:dep"))
		self.advance_base()
		result = self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertTrue(result["rebased_onto_base"])
		self.assertEqual(workspace.task_ref(first / "dep", TASK_A, "shared"), hand)
		pin = git(first, "rev-parse", "HEAD:dep")
		lacks = "dep branch net has commits the rebased pin lacks"
		with self.assertRaisesRegex(workspace.WorkspaceError, lacks) as refusal:
			self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		self.assertIn(f"dep: tip {hand}, pin {pin}", str(refusal.exception))
		self.assertEqual(self.shared_tip(), published)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), hand)

		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")
		with self.assertRaisesRegex(workspace.WorkspaceError, lacks) as refusal:
			self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		self.assertIn(f"dep: tip {hand}, pin {pin}", str(refusal.exception))
		self.assertEqual(git(self.private, "for-each-ref", f"refs/heads/{PROJECT}"), "")
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), hand)

		module = first / "dep"
		write_file(module, "hand.txt", "hand, resolved\n")
		git(module, "add", "hand.txt")
		git(module, "commit", "--quiet", "-m", "Bring in hand.txt")
		git(first, "add", "dep")
		commit_task(first, TASK_A, "resolved.txt")
		resolved = git(first, "rev-parse", "HEAD:dep")
		self.assertIn(f"+ {hand}", git(module, "cherry", resolved, hand).splitlines())
		write_file(slot / "tasks" / TASK_A, ".local/absorbed", f"{hand} {resolved} dep\n")
		self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		self.assertEqual(self.shared_tip(), git(first, "rev-parse", "HEAD"))
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), resolved)

	def test_a_rewritten_push_checks_the_module_tip_a_base_only_pin_change_read(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt")
		git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		published = self.shared_tip()
		older = git(self.dep, "rev-parse", "master")
		git(self.dep, "branch", PROJECT, older)
		# A sync while the task changes dep records the dep tip as shared;
		# the task then drops that change.
		commit_task(first, TASK_A, "second.txt", "second-module.txt")
		self.sync(first, slot, "xps-first", TASK_A)
		git(first, "reset", "--quiet", "--hard", "HEAD^")
		git(first, "submodule", "update", "--quiet")
		commit_task(first, TASK_A, "second.txt")
		hand = self.hand_module_commit(older)
		self.advance_base()
		self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertEqual(workspace.task_ref(first / "dep", TASK_A, "shared"), older)
		self.assertEqual(workspace.task_ref(first / "dep", TASK_A, "rewrite-from"), hand)
		pin = git(first, "rev-parse", "HEAD:dep")
		lacks = "dep branch net has commits the rebased pin lacks"
		with self.assertRaisesRegex(workspace.WorkspaceError, lacks) as refusal:
			self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		self.assertIn(f"dep: tip {hand}, pin {pin}", str(refusal.exception))
		self.assertEqual(self.shared_tip(), published)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), hand)

	def test_push_refuses_a_record_for_an_earlier_module_tip(self):
		leftover, absorbed = self.leave_absorbed_module_branch(genuine=True, resolved=True)
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt")
		self.sync(first, slot, "xps-first", TASK_A)
		earlier = git(self.dep, "rev-parse", f"{leftover}^")
		write_file(slot / "tasks" / TASK_A, ".local/absorbed", f"{earlier} {absorbed} dep\n")
		with self.assertRaisesRegex(workspace.WorkspaceError, "moved since project-sync"):
			self.push(first, slot, "xps-first", TASK_A)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), leftover)

	def test_push_refuses_a_record_for_a_different_publication_pin(self):
		leftover, absorbed = self.leave_absorbed_module_branch(resolved=True)
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt")
		self.sync(first, slot, "xps-first", TASK_A)
		write_file(slot / "tasks" / TASK_A, ".local/absorbed", f"{leftover} {absorbed} dep\n")
		commit_task(first, TASK_A, "second.txt", "second-module.txt")
		newer = git(first, "rev-parse", "HEAD:dep")
		git(first / "dep", "checkout", "--quiet", "--detach", absorbed)
		git(first, "add", "dep")
		commit_task(first, TASK_A, "third.txt")
		self.assertEqual(git(first, "rev-parse", "HEAD:dep"), absorbed)
		with self.assertRaisesRegex(
			workspace.WorkspaceError, "moved since project-sync",
		) as refusal:
			self.push(first, slot, "xps-first", TASK_A)
		self.assertIn(f"dep: tip {leftover}, pin {newer}", str(refusal.exception))
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), leftover)

	def test_sync_builds_module_work_on_the_pin_not_an_absorbed_branch(self):
		_, absorbed = self.leave_absorbed_module_branch()
		first = self.clone("first")
		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")
		git(first, "fetch", "--quiet", "--prune", "private")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt", "first-module.txt")
		pin = git(first, "rev-parse", "HEAD:dep")
		result = self.sync(first, slot, "xps-first", TASK_A)
		self.assertFalse(result["synced"])
		self.assertEqual(git(first, "rev-parse", "HEAD:dep"), pin)
		self.assertEqual(git(first / "dep", "rev-parse", f"{pin}^"), absorbed)
		self.push(first, slot, "xps-first", TASK_A)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), pin)

	def test_sync_uses_a_verified_resolved_module_pin(self):
		leftover, absorbed = self.leave_absorbed_module_branch(resolved=True)
		first = self.clone("first")
		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")
		git(first, "fetch", "--quiet", "--prune", "private")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt", "first-module.txt")
		pin = git(first, "rev-parse", "HEAD:dep")
		write_file(slot / "tasks" / TASK_A, ".local/absorbed", f"{leftover} {pin} dep\n")
		result = self.sync(first, slot, "xps-first", TASK_A)
		self.assertFalse(result["synced"])
		self.assertEqual(git(first, "rev-parse", "HEAD:dep"), pin)
		self.assertEqual(git(first / "dep", "rev-parse", f"{pin}^"), absorbed)
		self.push(first, slot, "xps-first", TASK_A)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), pin)

	def test_a_base_fix_survives_an_incoming_sync(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		self.push(first, first_slot, "xps-first", TASK_A)
		base_tip, _ = self.advance_base()
		write_file(second, "fix.txt", "fix\n")
		git(second, "add", "fix.txt")
		git(second, "commit", "-m", "Fix build.")
		fix = git(second, "rev-parse", "HEAD")
		git(second, "update-ref", workspace.source_task_ref(TASK_B, "run"), "HEAD")
		result = self.sync(
			second, second_slot, "xps-second", TASK_B,
			onto="private/alpha", base_fix=fix,
		)
		self.assertTrue(result["synced"])
		self.assertEqual(git(second, "rev-parse", f"{result['base_fix']}^"), base_tip)
		self.assertEqual(
			git(second, "log", "-1", "--format=%s", result["base_fix"]), "Fix build.",
		)

	def test_a_submodule_conflict_restores_every_repository(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		write_file(first / "dep", "second-module.txt", "conflicting\n")
		git(first / "dep", "add", "second-module.txt")
		git(first / "dep", "commit", "--amend", "--no-edit")
		git(first, "add", "dep")
		git(first, "commit", "--amend", "--no-edit")
		git(first, "update-ref", workspace.source_task_ref(TASK_A, "run"), "HEAD")
		self.push(first, first_slot, "xps-first", TASK_A)
		head = git(second, "rev-parse", "HEAD")
		module_head = git(second / "dep", "rev-parse", "HEAD")
		with self.assertRaisesRegex(workspace.WorkspaceError, "conflicts"):
			self.sync(second, second_slot, "xps-second", TASK_B)
		self.assertEqual(git(second, "rev-parse", "HEAD"), head)
		self.assertEqual(git(second, "branch", "--show-current"), PROJECT)
		self.assertEqual(git(second / "dep", "rev-parse", "HEAD"), module_head)
		self.assertEqual(workspace.source_changed_paths(second), [])

	def test_a_submodule_race_discards_the_pending_rebase(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		self.push(first, first_slot, "xps-first", TASK_A)
		_, base_pin = self.advance_base()
		self.sync(second, second_slot, "xps-second", TASK_B, onto="private/alpha")
		other = self.clone("other")
		module = other / "dep"
		git(module, "checkout", "--quiet", "--detach", f"origin/{PROJECT}")
		write_file(module, "other-module.txt", "other\n")
		git(module, "add", "other-module.txt")
		git(module, "commit", "-m", "Add other module work")
		git(module, "push", "--quiet", "origin", f"HEAD:refs/heads/{PROJECT}")

		result = self.sync(
			second, second_slot, "xps-second", TASK_B, onto="private/alpha",
		)
		self.assertTrue(result["rewrite_discarded"])
		self.assertTrue(result["rebased_onto_base"])
		pin = git(second, "rev-parse", "HEAD:dep")
		self.assertTrue(workspace.is_ancestor(second / "dep", base_pin, pin))
		self.push(second, second_slot, "xps-second", TASK_B, rewritten=True)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), pin)

	def test_wip_save_pushes_a_clean_submodule_at_a_new_commit(self):
		first = self.clone("first")
		module = first / "dep"
		write_file(module, "committed.txt", "committed\n")
		git(module, "add", "committed.txt")
		git(module, "commit", "-m", "Local module commit")
		local = git(module, "rev-parse", "HEAD")
		result = self.wip_save(first, 3)
		self.assertEqual(result["repositories"], ["dep", "."])
		saved = "refs/heads/" + result["branch"]
		self.assertEqual(git(self.private, "rev-parse", f"{saved}:dep"), local)
		self.assertEqual(git(self.dep, "rev-parse", saved), local)
		self.assertEqual(workspace.source_changed_paths(first), [])

	def test_a_submodule_branch_created_after_a_rebase_discards_it(self):
		first, first_slot, _, _ = self.two_checkouts()
		_, base_pin = self.advance_base()
		self.sync(first, first_slot, "xps-first", TASK_A, onto="private/alpha")
		other = self.clone("other")
		module = other / "dep"
		write_file(module, "other-module.txt", "other\n")
		git(module, "add", "other-module.txt")
		git(module, "commit", "-m", "Add other module work")
		git(module, "push", "--quiet", "origin", f"HEAD:refs/heads/{PROJECT}")
		result = self.sync(first, first_slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertTrue(result["rewrite_discarded"])
		pin = git(first, "rev-parse", "HEAD:dep")
		self.assertTrue(workspace.is_ancestor(first / "dep", base_pin, pin))

	def test_a_base_rebase_skips_commits_the_base_already_has(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		commit_task(first, TASK_B, "first.txt")
		commit_task(first, TASK_B, "extra.txt")
		begin_task(first, TASK_A)
		self.advance_base()
		base = self.root / "base"
		git(base, "fetch", "--quiet", str(first), PROJECT)
		git(base, "cherry-pick", f"origin/{PROJECT}..FETCH_HEAD")
		write_file(base, "first.txt", "first, edited\n")
		git(base, "add", "first.txt")
		git(base, "commit", "--quiet", "-m", "Edit first.txt")
		git(base, "push", "--quiet", "origin", "HEAD:refs/heads/alpha")
		alpha = git(base, "rev-parse", "HEAD")
		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")
		git(first, "fetch", "--quiet", "--prune", "private")

		result = self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertTrue(result["rebased_onto_base"])
		self.assertEqual(git(first, "rev-parse", "HEAD"), alpha)
		self.assertEqual(
			task_refs(first, TASK_A), {"base": alpha, "green": None, "run": alpha},
		)

	def test_a_base_rebase_skips_a_carried_pin_the_base_edited_again(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		commit_task(first, TASK_B, "first.txt", "first-module.txt")
		git(first / "dep", "push", "--quiet", "origin", "HEAD:refs/heads/master")
		begin_task(first, TASK_A)
		base = self.clone("base")
		git(base, "fetch", "--quiet", str(first), PROJECT)
		git(base, "cherry-pick", "-x", "FETCH_HEAD")
		module = base / "dep"
		git(module, "fetch", "--quiet", "origin")
		git(module, "checkout", "--quiet", "--detach", "origin/master")
		write_file(module, "first-module.txt", "first-module.txt, edited\n")
		git(module, "commit", "--quiet", "-am", "Edit first-module.txt")
		git(module, "push", "--quiet", "origin", "HEAD:refs/heads/master")
		write_file(base, "first.txt", "first, edited\n")
		git(base, "add", "first.txt", "dep")
		git(base, "commit", "--quiet", "-m", "Edit first.txt")
		git(base, "push", "--quiet", "private", "HEAD:refs/heads/alpha")
		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")
		git(first, "fetch", "--quiet", "--prune", "private")

		result = self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertTrue(result["rebased_onto_base"])
		self.assertEqual(git(first, "rev-parse", "HEAD"), git(base, "rev-parse", "HEAD"))
		self.assertEqual(
			git(first, "rev-parse", "HEAD:dep"), git(module, "rev-parse", "HEAD"),
		)

	def test_a_base_rebase_skips_a_carried_module_removal(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		commit_task(first, TASK_B, "first.txt", "first-module.txt")
		git(first / "dep", "push", "--quiet", "origin", "HEAD:refs/heads/master")
		git(first, "rm", "--quiet", "dep")
		git(first, "commit", "--quiet", "-m", f"Remove dep\n\nTask: {TASK_B}")
		begin_task(first, TASK_A)
		base = self.clone("base")
		git(base, "fetch", "--quiet", str(first), PROJECT)
		git(base, "cherry-pick", "-x", f"private/{PROJECT}..FETCH_HEAD")
		write_file(base, "first.txt", "first, edited\n")
		git(base, "add", "first.txt")
		git(base, "commit", "--quiet", "-m", "Edit first.txt")
		git(base, "push", "--quiet", "private", "HEAD:refs/heads/alpha")
		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")
		git(first, "fetch", "--quiet", "--prune", "private")

		result = self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertTrue(result["rebased_onto_base"])
		self.assertEqual(git(first, "rev-parse", "HEAD"), git(base, "rev-parse", "HEAD"))

	def test_a_refused_base_rebase_leaves_no_rewrite_from(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		self.advance_base()
		before = git(second, "rev-parse", "HEAD")
		self.sync(second, second_slot, "xps-second", TASK_B, onto="private/alpha")
		rebased = git(second, "rev-parse", "HEAD")
		base = self.root / "base"
		write_file(base, "first.txt", "conflicting\n")
		git(base, "add", "first.txt")
		git(base, "commit", "--quiet", "-m", f"Add first.txt\n\nTask: {TASK_A}")
		write_file(base, "second.txt", "conflicting\n")
		git(base, "add", "second.txt")
		git(base, "commit", "--quiet", "-m", "Add a conflicting second.txt")
		git(base, "push", "--quiet", "origin", "HEAD:refs/heads/alpha")
		head = git(first, "rev-parse", "HEAD")
		module_head = git(first / "dep", "rev-parse", "HEAD")
		with self.assertRaisesRegex(workspace.WorkspaceError, "conflicts in: first.txt"):
			self.sync(first, first_slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertEqual(git(first, "rev-parse", "HEAD"), head)
		self.assertEqual(git(first, "branch", "--show-current"), PROJECT)
		self.assertEqual(git(first / "dep", "rev-parse", "HEAD"), module_head)
		self.assertEqual(workspace.source_changed_paths(first), [])
		self.assertIsNone(workspace.task_ref(first, TASK_A, "rewrite-from"))

		with self.assertRaisesRegex(workspace.WorkspaceError, "conflicts in: second.txt"):
			self.sync(second, second_slot, "xps-second", TASK_B, onto="private/alpha")
		self.assertEqual(git(second, "rev-parse", "HEAD"), rebased)
		self.assertEqual(workspace.task_ref(second, TASK_B, "rewrite-from"), before)

	def test_a_base_rebase_takes_a_recorded_conflict_resolution(self):
		first = self.clone("first")
		git(first, "config", "rerere.autoupdate", "false")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt")
		head = git(first, "rev-parse", "HEAD")
		_, base_pin = self.advance_base()
		base = self.root / "base"
		write_file(base, "first.txt", "base\n")
		git(base, "add", "first.txt")
		git(base, "commit", "--quiet", "-m", "Add a conflicting first.txt")
		git(base, "push", "--quiet", "origin", "HEAD:refs/heads/alpha")
		alpha = git(base, "rev-parse", "HEAD")
		with self.assertRaisesRegex(
			workspace.WorkspaceError, f"Replaying {head} in .* conflicts in: first.txt",
		) as refused:
			self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")

		scratch = self.root / "resolve"
		git(first, "worktree", "add", "--quiet", "--detach", str(scratch), head)
		with self.assertRaises(subprocess.CalledProcessError):
			git(
				scratch, "-c", "rerere.enabled=true", "-c", "rerere.autoupdate=false",
				"rebase", "private/alpha",
			)
		write_file(scratch, "first.txt", "base\nfirst.txt\n")
		git(scratch, "-c", "rerere.enabled=true", "rerere")
		git(scratch, "add", "first.txt")
		git(
			scratch, "-c", "rerere.enabled=true", "-c", "core.editor=true",
			"rebase", "--continue",
		)
		git(first, "worktree", "remove", str(scratch))

		with self.assertRaises(workspace.WorkspaceError) as default:
			workspace.rewrite_project_history(first, [head], alpha, {}, {})
		self.assertEqual(
			str(default.exception), f"Replaying {head} in {first} conflicts in: first.txt",
		)
		self.assertEqual(git(first, "rev-parse", "HEAD"), head)

		stderr = io.StringIO()
		with contextlib.redirect_stderr(stderr):
			result = self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertTrue(result["rebased_onto_base"])
		tip = git(first, "rev-parse", "HEAD")
		self.assertIn(
			f"Replaying {head} in {first} took recorded resolutions,"
			f" {alpha} -> {tip}: first.txt\n",
			stderr.getvalue(),
		)
		self.assertEqual(git(first, "rev-parse", "HEAD^"), alpha)
		self.assertEqual(git(first, "show", "HEAD:first.txt"), "base\nfirst.txt")
		self.assertEqual(git(first, "rev-parse", "HEAD:dep"), base_pin)
		self.assertEqual(workspace.source_changed_paths(first), [])
		self.assertEqual(
			task_refs(first, TASK_A), {"base": alpha, "green": tip, "run": tip},
		)
		self.assertEqual(
			workspace.task_ref(first, TASK_A, "shared"),
			git(self.private, "rev-parse", f"refs/heads/{PROJECT}"),
		)
		self.assertEqual(workspace.task_ref(first, TASK_A, "rewrite-from"), head)
		self.assertEqual(workspace.task_ref(first, TASK_A, "rewrite-to"), tip)
		self.assertIn(
			f"\n{first}: first pick {head}, onto {alpha}", str(refused.exception),
		)

	def test_a_base_rebase_survives_an_unmoved_module_branch_from_before(self):
		leftover, _ = self.leave_absorbed_module_branch(genuine=True)
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt")
		git(self.private, "update-ref", "-d", f"refs/heads/{PROJECT}")
		git(first, "fetch", "--quiet", "--prune", "private")
		base_tip, _ = self.advance_base()
		result = self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertTrue(result["rebased_onto_base"])
		self.assertEqual(git(first, "rev-parse", "HEAD^"), base_tip)
		self.assertEqual(git(first, "show", "HEAD:first.txt"), "first.txt")
		rebased = git(first, "rev-parse", "HEAD")

		result = self.sync(first, slot, "xps-first", TASK_A)
		self.assertFalse(result["rewrite_discarded"])
		self.assertFalse(result["build_required"])
		self.assertEqual(git(first, "rev-parse", "HEAD"), rebased)
		with self.assertRaisesRegex(workspace.WorkspaceError, "moved since project-sync"):
			self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), leftover)

		work = self.root / "leftover"
		git(work, "checkout", "--quiet", "--detach", leftover)
		git(work, "commit", "--quiet", "--allow-empty", "-m", "Move the module branch")
		git(work, "push", "--quiet", "origin", f"HEAD:refs/heads/{PROJECT}")
		result = self.sync(first, slot, "xps-first", TASK_A)
		self.assertTrue(result["rewrite_discarded"])

	def test_a_module_branch_created_after_a_base_only_pin_change_discards_it(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt")
		self.advance_base()
		self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		other = self.clone("other")
		module = other / "dep"
		git(module, "commit", "--quiet", "--allow-empty", "-m", "Add other module work")
		git(module, "push", "--quiet", "origin", f"HEAD:refs/heads/{PROJECT}")
		result = self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertTrue(result["rewrite_discarded"])

	def test_a_base_rebase_maps_a_pin_moved_back_from_a_carried_commit(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		start = git(first, "rev-parse", "HEAD:dep")
		commit_task(first, TASK_B, "earlier.txt", "earlier-module.txt")
		earlier = git(first, "rev-parse", "HEAD")
		git(first / "dep", "push", "--quiet", "origin", "HEAD:refs/heads/master")
		begin_task(first, TASK_A)
		git(first / "dep", "checkout", "--quiet", "--detach", start)
		git(first, "add", "dep")
		commit_task(first, TASK_A, "first.txt")
		base = self.clone("base")
		git(base, "fetch", "--quiet", str(first), PROJECT)
		git(base, "cherry-pick", "-x", earlier)
		module = base / "dep"
		git(module, "fetch", "--quiet", "origin")
		git(module, "checkout", "--quiet", "--detach", "origin/master")
		git(module, "commit", "--quiet", "--allow-empty", "-m", "Advance module")
		git(module, "push", "--quiet", "origin", "HEAD:refs/heads/master")
		git(base, "add", "dep")
		git(base, "commit", "--quiet", "-m", "Advance base")
		git(base, "push", "--quiet", "private", "HEAD:refs/heads/alpha")

		result = self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertTrue(result["rebased_onto_base"])
		self.assertEqual(git(first, "rev-parse", "HEAD^"), git(base, "rev-parse", "HEAD"))
		self.assertEqual(git(first, "show", "HEAD:first.txt"), "first.txt")
		self.assertEqual(
			git(first, "rev-parse", "HEAD:dep"), git(module, "rev-parse", "HEAD"),
		)

	def test_a_base_rebase_that_restores_a_pin_stops_watching_its_module(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt")
		start = git(first, "rev-parse", "HEAD:dep")
		git(first / "dep", "push", "--quiet", "origin", f"HEAD:refs/heads/{PROJECT}")
		self.advance_base()
		self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		base = self.root / "base"
		git(base / "dep", "checkout", "--quiet", "--detach", start)
		git(base, "add", "dep")
		git(base, "commit", "--quiet", "-m", "Restore the module")
		git(base, "push", "--quiet", "origin", "HEAD:refs/heads/alpha")
		result = self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertTrue(result["rebased_onto_base"])
		rebased = git(first, "rev-parse", "HEAD")

		module = self.clone("other") / "dep"
		git(module, "commit", "--quiet", "--allow-empty", "-m", "Move the module branch")
		git(module, "push", "--quiet", "origin", f"HEAD:refs/heads/{PROJECT}")
		result = self.sync(first, slot, "xps-first", TASK_A)
		self.assertFalse(result["rewrite_discarded"])
		self.assertFalse(result["build_required"])
		self.assertEqual(git(first, "rev-parse", "HEAD"), rebased)

	@unittest.skipIf(os.name == "nt", "Requires unprivileged directory symlinks")
	def test_a_base_rebase_leaves_a_checkout_at_a_former_module_path_alone(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt")
		external = self.root / "external"
		git(self.root, "clone", "--quiet", str(self.dep), str(external))
		git(first / "dep", "push", "--quiet", "origin", f"HEAD:refs/heads/{PROJECT}")
		self.advance_base()
		self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		git(first, "rm", "--quiet", "dep")
		(first / "dep").symlink_to(external, target_is_directory=True)
		git(first, "add", "dep")
		git(first, "commit", "--quiet", "-m", f"Track another checkout\n\nTask: {TASK_A}")
		for ref in ("green", "run"):
			git(first, "update-ref", workspace.source_task_ref(TASK_A, ref), "HEAD")
		base = self.root / "base"
		write_file(base, "later.txt", "later\n")
		git(base, "add", "later.txt")
		git(base, "commit", "--quiet", "-m", "Advance base again")
		git(base, "push", "--quiet", "origin", "HEAD:refs/heads/alpha")
		refs = git(external, "for-each-ref")

		result = self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertTrue(result["rebased_onto_base"])
		self.assertEqual(git(external, "for-each-ref"), refs)

	def test_wip_save_keeps_staged_and_working_versions_apart(self):
		first = self.clone("first")
		write_file(first, "staged.txt", "staged\n")
		git(first, "add", "staged.txt")
		write_file(first, "staged.txt", "working\n")
		result = self.wip_save(first, 4)
		saved = "refs/heads/" + result["branch"]
		self.assertEqual(git(self.private, "show", f"{saved}^:staged.txt"), "staged")
		self.assertEqual(git(self.private, "show", f"{saved}:staged.txt"), "working")

	def test_a_failed_wip_push_restores_the_staged_version(self):
		first = self.clone("first")
		write_file(first, "staged.txt", "staged\n")
		git(first, "add", "staged.txt")
		write_file(first, "staged.txt", "working\n")
		git(first, "remote", "set-url", "private", str(self.root / "missing.git"))
		with self.assertRaises(workspace.WorkspaceError):
			self.wip_save(first, 5)
		self.assertEqual(git(first, "show", ":staged.txt"), "staged")
		self.assertEqual((first / "staged.txt").read_text(encoding="utf-8"), "working\n")

	def test_wip_save_pushes_a_submodule_whose_new_pin_is_staged(self):
		first = self.clone("first")
		module = first / "dep"
		write_file(module, "committed.txt", "committed\n")
		git(module, "add", "committed.txt")
		git(module, "commit", "-m", "Local module commit")
		local = git(module, "rev-parse", "HEAD")
		git(first, "add", "dep")
		result = self.wip_save(first, 6)
		self.assertEqual(result["repositories"], ["dep", "."])
		self.assertEqual(git(self.dep, "rev-parse", "refs/heads/" + result["branch"]), local)

	def test_a_split_carrier_keeps_its_inherited_commits(self):
		first = self.clone("first")
		begin_task(first, TASK_B)
		commit_task(first, TASK_A, "inherited.txt")
		commit_task(first, TASK_B, "carrier.txt")
		start = git(first, "rev-parse", "HEAD~2")
		workspace.reconcile_task_refs(first, TASK_B, TASK_A)
		self.assertEqual(task_refs(first, TASK_B)["base"], start)

	def test_a_failed_staged_commit_keeps_the_original_index(self):
		first = self.clone("first")
		write_file(first, "staged.txt", "staged\n")
		git(first, "add", "staged.txt")
		write_file(first, "staged.txt", "working\n")
		hook = first / ".git" / "hooks" / "pre-commit"
		hook.write_text("#!/bin/sh\nexit 1\n", encoding="utf-8")
		hook.chmod(0o755)
		with self.assertRaises(workspace.WorkspaceError):
			self.wip_save(first, 7)
		self.assertEqual(git(first, "show", ":staged.txt"), "staged")
		self.assertEqual(git(first, "branch", "--show-current"), PROJECT)

	def test_wip_save_pushes_a_staged_pin_the_submodule_left(self):
		first = self.clone("first")
		module = first / "dep"
		committed = git(module, "rev-parse", "HEAD")
		write_file(module, "staged-module.txt", "staged\n")
		git(module, "add", "staged-module.txt")
		git(module, "commit", "-m", "Staged module commit")
		staged = git(module, "rev-parse", "HEAD")
		git(first, "add", "dep")
		git(module, "checkout", "--quiet", "--detach", committed)
		result = self.wip_save(first, 8)
		self.assertEqual(
			git(self.dep, "rev-parse", "refs/heads/" + result["branch"] + "-staged"),
			staged,
		)

	def test_a_clean_peer_follows_a_published_base_rebase(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		self.push(first, first_slot, "xps-first", TASK_A)
		self.sync(second, second_slot, "xps-second", TASK_B)
		self.push(second, second_slot, "xps-second", TASK_B)
		peer = self.clone("peer")
		self.advance_base()
		self.sync(second, second_slot, "xps-second", TASK_B, onto="private/alpha")
		self.push(second, second_slot, "xps-second", TASK_B, rewritten=True)
		with mock.patch.object(
			workspace, "repository_config",
			return_value={"ai_main": str(first_slot)},
		):
			self.assertTrue(workspace.update_project_branch(None, peer))
		self.assertEqual(
			git(peer, "rev-parse", "HEAD"), git(second, "rev-parse", "HEAD"),
		)

	def test_a_local_merge_is_never_reset_away(self):
		first, first_slot, second, _ = self.two_checkouts()
		self.push(first, first_slot, "xps-first", TASK_A)
		git(second, "switch", "--quiet", "-c", "side", "HEAD~1")
		git(second, "commit", "--allow-empty", "-m", "Side")
		git(second, "switch", "--quiet", PROJECT)
		git(second, "merge", "--quiet", "--no-ff", "--no-edit", "side")
		with mock.patch.object(
			workspace, "repository_config",
			return_value={"ai_main": str(first_slot)},
		):
			git(first, "commit", "--allow-empty", "-m", "Later")
			git(first, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
			with self.assertRaisesRegex(workspace.WorkspaceError, "merge"):
				workspace.update_project_branch(None, second)

	def test_a_rejected_rewrite_leaves_submodule_branches_alone(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		self.push(first, first_slot, "xps-first", TASK_A)
		self.sync(second, second_slot, "xps-second", TASK_B)
		self.push(second, second_slot, "xps-second", TASK_B)
		self.advance_base()
		third = self.clone("third")
		module = third / "dep"
		write_file(module, "third-module.txt", "third\n")
		git(module, "add", "third-module.txt")
		git(module, "commit", "-m", "Add third module work")
		git(module, "push", "--quiet", "origin", f"HEAD:refs/heads/{PROJECT}")
		self.sync(second, second_slot, "xps-second", TASK_B, onto="private/alpha")
		git(third, "add", "dep")
		git(third, "commit", "-m", f"Third\n\nTask: {TASK_A}")
		git(third, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		published = git(module, "rev-parse", "HEAD")
		with self.assertRaises(workspace.WorkspaceError):
			self.push(second, second_slot, "xps-second", TASK_B, rewritten=True)
		self.assertEqual(
			git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), published,
		)

	def test_a_cancelled_wip_save_restores_the_checkout(self):
		first = self.clone("first")
		head = git(first, "rev-parse", "HEAD")
		write_file(first, "stray.txt", "stray\n")
		with mock.patch.object(
			workspace, "push_branch", side_effect=KeyboardInterrupt,
		):
			with self.assertRaises(KeyboardInterrupt):
				self.wip_save(first, 9)
		self.assertEqual(git(first, "rev-parse", "HEAD"), head)
		self.assertEqual(git(first, "branch", "--show-current"), PROJECT)
		self.assertEqual(workspace.source_changed_paths(first), ["stray.txt"])

	def test_wip_save_keeps_the_copy_of_a_staged_deletion(self):
		first = self.clone("first")
		write_file(first, "kept.txt", "kept\n")
		git(first, "add", "kept.txt")
		git(first, "commit", "-m", "Track kept")
		git(first, "rm", "--quiet", "--cached", "kept.txt")
		write_file(first, ".gitignore", "kept.txt\n")
		git(first, "add", ".gitignore")
		write_file(first, "kept.txt", "local copy\n")
		result = self.wip_save(first, 10)
		saved = "refs/heads/" + result["branch"]
		self.assertEqual(git(self.private, "show", f"{saved}:.gitignore"), "kept.txt")
		self.assertNotIn("kept.txt", git(self.private, "ls-tree", "--name-only", saved))
		[copy] = result["local_copies"]
		self.assertEqual(Path(copy).read_text(encoding="utf-8"), "local copy\n")
		self.assertEqual(workspace.source_changed_paths(first), [])

	def test_a_rewritten_push_stages_submodule_commits_first(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		self.push(first, first_slot, "xps-first", TASK_A)
		self.sync(second, second_slot, "xps-second", TASK_B)
		self.push(second, second_slot, "xps-second", TASK_B)
		self.advance_base()
		self.sync(second, second_slot, "xps-second", TASK_B, onto="private/alpha")
		self.push(second, second_slot, "xps-second", TASK_B, rewritten=True)
		pin = git(second, "rev-parse", "HEAD:dep")
		self.assertEqual(
			git(self.dep, "rev-parse", f"refs/heads/_staging/{PROJECT}/xps-second"),
			pin,
		)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), pin)

	def test_a_rewritten_push_stages_a_pin_whose_staging_branch_was_deleted(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt", "first-module.txt")
		self.push(first, slot, "xps-first", TASK_A)
		commit_task(first, TASK_A, "later.txt", "later-module.txt")
		staging = f"refs/heads/_staging/{PROJECT}/xps-first"
		git(first / "dep", "push", "--quiet", "origin", f"HEAD:{staging}")
		pin = git(first, "rev-parse", "HEAD:dep")
		self.public_release(first, alpha=False)
		self.sync(first, slot, "xps-first", TASK_A, onto="origin/dev")
		self.assertEqual(git(first, "rev-parse", "HEAD:dep"), pin)
		for ref in (f"refs/heads/{PROJECT}", staging):
			git(self.dep, "update-ref", "-d", ref)
		git(first / "dep", "config", "remote.origin.prune", "false")

		self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		self.assertEqual(self.shared_tip(), git(first, "rev-parse", "HEAD"))
		self.assertEqual(git(self.dep, "rev-parse", staging), pin)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), pin)

	def test_source_prepare_refuses_local_commits_above_the_shared_tip(self):
		first, first_slot, _, _ = self.two_checkouts()
		peer = self.clone("peer")
		git(peer, "commit", "--allow-empty", "-m", "Unexplained")
		with mock.patch.object(
			workspace, "repository_config",
			return_value={"ai_main": str(first_slot)},
		):
			with self.assertRaisesRegex(workspace.WorkspaceError, "lacks"):
				workspace.update_project_branch(None, peer)

	def test_a_base_rebase_follows_pins_that_move_back(self):
		first, first_slot, _, _ = self.two_checkouts()
		module = first / "dep"
		start = git(module, "rev-parse", "HEAD")
		write_file(module, "later-module.txt", "later\n")
		git(module, "add", "later-module.txt")
		git(module, "commit", "-m", "Later module")
		git(first, "add", "dep")
		git(first, "commit", "-m", f"Move ahead\n\nTask: {TASK_A}")
		git(module, "checkout", "--quiet", "--detach", start)
		git(first, "add", "dep")
		git(first, "commit", "-m", f"Move back\n\nTask: {TASK_A}")
		for ref in ("green", "run"):
			git(first, "update-ref", workspace.source_task_ref(TASK_A, ref), "HEAD")
		_, base_pin = self.advance_base()
		result = self.sync(first, first_slot, "xps-first", TASK_A, onto="private/alpha")
		self.assertTrue(result["rebased_onto_base"])
		pin = git(first, "rev-parse", "HEAD:dep")
		self.assertEqual(git(module, "rev-parse", f"{pin}^"), base_pin)
		self.assertTrue((module / "first-module.txt").is_file())
		self.assertFalse((module / "later-module.txt").exists())
		self.push(first, first_slot, "xps-first", TASK_A)
		self.assertEqual(
			git(self.dep, "show", f"refs/heads/{PROJECT}:later-module.txt"), "later",
		)
		self.assertTrue(workspace.is_ancestor(self.dep, pin, f"refs/heads/{PROJECT}"))

	def move_a_published_pin_back(self, publish_back):
		"""Publish a dep edit, move the pin back, and rebase onto a base editing nearby.

		The dep project branch keeps the published edit, whose replay gets
		another patch. Returns the checkout and its slot.
		"""
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		module = first / "dep"
		start = git(module, "rev-parse", "HEAD")
		write_file(module, "module.txt", "first\nmodule\n")
		git(module, "commit", "--quiet", "-am", "Edit module.txt")
		git(first, "add", "dep")
		commit_task(first, TASK_A, "first.txt")
		self.push(first, slot, "xps-first", TASK_A)
		git(module, "checkout", "--quiet", "--detach", start)
		git(first, "add", "dep")
		commit_task(first, TASK_A, "back.txt")
		if publish_back:
			self.push(first, slot, "xps-first", TASK_A)
		self.advance_base("module.txt", "module\nbase\n")
		self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		tip = git(self.dep, "rev-parse", f"refs/heads/{PROJECT}")
		replayed = git(first, "rev-parse", "HEAD~1:dep")
		self.assertIn(f"+ {tip}", git(module, "cherry", replayed, tip).splitlines())
		return first, slot

	def test_a_rewritten_push_moves_a_module_branch_past_a_published_move_back(self):
		first, slot = self.move_a_published_pin_back(True)
		self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		self.assertEqual(self.shared_tip(), git(first, "rev-parse", "HEAD"))
		self.assertEqual(
			git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"),
			git(first, "rev-parse", "HEAD~1:dep"),
		)

	def test_a_rewritten_push_finishes_after_a_late_module_push_failure(self):
		first, slot = self.move_a_published_pin_back(False)
		tip = git(self.dep, "rev-parse", f"refs/heads/{PROJECT}")
		push = workspace.push_branch

		def rejected(repo, remote, revision, branch, **options):
			if remote == "origin" and branch == PROJECT:
				retry = options.get("retry", "project-sync")
				raise workspace.WorkspaceError(f"Pushing dep net was rejected; rerun {retry}")
			return push(repo, remote, revision, branch, **options)

		with mock.patch.object(workspace, "push_branch", side_effect=rejected):
			with self.assertRaisesRegex(
					workspace.WorkspaceError, "Pushing dep net was rejected") as failure:
				self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		head = git(first, "rev-parse", "HEAD")
		self.assertEqual(self.shared_tip(), head)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), tip)
		self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		self.assertEqual(self.shared_tip(), head)
		self.assertEqual(
			git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"),
			git(first, "rev-parse", "HEAD:dep"),
		)
		self.assertIn("rerun project-push", str(failure.exception))

	def test_a_rewritten_push_retry_refuses_an_older_pin_until_the_work_is_pinned(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "first.txt", "first-module.txt")
		self.push(first, slot, "xps-first", TASK_A)
		hand = self.hand_module_commit(git(first, "rev-parse", "HEAD:dep"))
		self.advance_base()
		self.sync(first, slot, "xps-first", TASK_A, onto="private/alpha")
		module = first / "dep"
		back = git(first, "rev-parse", "HEAD:dep")
		write_file(module, "hand.txt", "hand, resolved\n")
		git(module, "add", "hand.txt")
		git(module, "commit", "--quiet", "-m", "Bring in hand.txt")
		resolved = git(module, "rev-parse", "HEAD")
		git(first, "add", "dep")
		commit_task(first, TASK_A, "resolved.txt")
		git(module, "checkout", "--quiet", "--detach", back)
		git(first, "add", "dep")
		commit_task(first, TASK_A, "back.txt")
		write_file(slot / "tasks" / TASK_A, ".local/absorbed", f"{hand} {resolved} dep\n")
		push = workspace.push_branch

		def rejected(repo, remote, revision, branch, **options):
			if remote == "origin" and branch == PROJECT:
				raise workspace.WorkspaceError("Pushing dep net was rejected")
			return push(repo, remote, revision, branch, **options)

		with mock.patch.object(workspace, "push_branch", side_effect=rejected):
			with self.assertRaisesRegex(workspace.WorkspaceError, "Pushing dep net was rejected"):
				self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		staging = f"refs/heads/_staging/{PROJECT}/xps-first"
		self.assertEqual(self.shared_tip(), git(first, "rev-parse", "HEAD"))
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), hand)
		self.assertEqual(git(self.dep, "rev-parse", staging), resolved)
		with self.assertRaisesRegex(workspace.WorkspaceError, "rebased pin lacks") as refusal:
			self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		self.assertIn(f"dep: tip {hand}, pin {back}", str(refusal.exception))
		self.assertEqual(self.shared_tip(), git(first, "rev-parse", "HEAD"))
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), hand)
		self.assertEqual(git(self.dep, "rev-parse", staging), resolved)
		git(module, "checkout", "--quiet", "--detach", resolved)
		git(first, "add", "dep")
		commit_task(first, TASK_A, "again.txt")
		self.push(first, slot, "xps-first", TASK_A, rewritten=True)
		self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), resolved)

	def test_a_split_carrier_inherits_the_sync_state(self):
		first, first_slot, second, second_slot = self.two_checkouts()
		self.push(second, second_slot, "xps-second", TASK_B)
		self.advance_base()
		self.sync(first, first_slot, "xps-first", TASK_A, onto="private/alpha")
		config = {"source_root": str(first)}
		workspace.transfer_source_refs(config, TASK_A, TASK_B)
		for name in ("shared", "rewrite-from", "base", "green", "run"):
			self.assertIsNotNone(workspace.task_ref(first, TASK_B, name), name)
		self.assertIsNotNone(workspace.task_ref(first / "dep", TASK_B, "shared"))
		self.assertIsNone(workspace.task_ref(first / "dep", TASK_A, "shared"))

	def test_wip_save_refuses_ignored_files_where_head_tracks_a_file(self):
		first = self.clone("first")
		head = git(first, "rev-parse", "HEAD")
		git(first, "rm", "--quiet", "Telegram/build/marker.txt")
		write_file(first, "Telegram/build/marker.txt/new.txt", "new\n")
		write_file(first, "Telegram/build/marker.txt/.env", "secret\n")
		write_file(first, ".gitignore", ".env\n")
		with self.assertRaisesRegex(workspace.WorkspaceError, "tracks the file"):
			self.wip_save(first, 11)
		self.assertEqual(git(first, "rev-parse", "HEAD"), head)
		self.assertTrue((first / "Telegram/build/marker.txt/.env").is_file())

	def test_a_termination_signal_waits_for_the_running_git_command(self):
		first = self.clone("first")
		finished = []
		real = subprocess.run

		def slow_git(arguments, **options):
			workspace._TERMINATION["pending"] = signal.SIGTERM
			workspace.raise_pending_termination()
			finished.append(arguments)
			return real(arguments, **options)

		with mock.patch.object(workspace.subprocess, "run", side_effect=slow_git):
			with self.assertRaises(SystemExit):
				workspace.run_git(first, "status", "--porcelain")
		self.assertEqual(len(finished), 1)
		self.assertIsNone(workspace._TERMINATION["pending"])

	def test_lineage_never_offers_a_project_branch_switch(self):
		first = self.clone("first")
		slot = project_slot(self.root, TASK_A, "xps-first")
		config = {"source_root": str(first)}
		report = workspace.source_lineage_report(config, slot, TASK_A)
		self.assertEqual(report["compatible_local_branches"], [])

	def test_another_branchs_nested_submodule_does_not_stop_a_sync(self):
		for mode in ("on-demand", "true"):
			with self.subTest(recursion=mode):
				other = f"other-{mode}"
				tag = f"xps-{mode}"
				module_remote, _ = self.make_nested_module(other)
				self.publish_nested_module(other, "a/S", other)
				module_head = git(module_remote, "rev-parse", "refs/heads/master")
				source = self.clone(tag)
				slot = project_slot(self.root, TASK_A, tag)
				git(source, "checkout", "--quiet", "--detach", f"private/{other}")
				git(source, "submodule", "update", "--quiet", "--init", "--recursive")
				git(source, "checkout", "--quiet", PROJECT)
				shutil.rmtree(source / "a/S")
				retained = source / ".git/modules/a/S"
				self.assertIsNone(workspace.gitlink_at(source, "HEAD", "a/S"))
				self.assertTrue((retained / "modules/packages/x/N").is_dir())
				self.assertEqual(workspace.source_changed_paths(source), [])

				def retained_commit(revision):
					return workspace.run_git(
						self.root, f"--git-dir={retained}", "--work-tree=.",
						"rev-parse", "--verify", "--quiet", f"{revision}^{{commit}}",
						check=False,
					).stdout.strip()

				begin_task(source, TASK_A)
				commit_task(source, TASK_A, f"{tag}.txt")
				head = git(source, "rev-parse", "HEAD")
				preference = {**self.ON_DEMAND_FETCHES, "GIT_CONFIG_VALUE_3": mode}
				for command in (self.sync, self.push):
					other_tip, module_tip, _ = self.move_nested_module(other, "a/S")
					with mock.patch.dict(os.environ, preference):
						command(source, slot, tag, TASK_A)
					self.assertEqual(
						git(source, "rev-parse", f"refs/remotes/private/{other}"),
						other_tip,
					)
					self.assertEqual(git(source, "rev-parse", "HEAD"), head)
					self.assertEqual(retained_commit("HEAD"), module_head)
					self.assertEqual(retained_commit(module_tip), "")
					self.assertFalse((source / "a/S").exists())
				self.assertEqual(
					git(self.private, "rev-parse", f"refs/heads/{PROJECT}"), head,
				)

	def test_moved_pins_arrive_without_recursive_fetches(self):
		self.make_nested_module("S")
		self.publish_nested_module(PROJECT, "lib/S", "S")
		first = self.clone("first")
		second = self.clone("second")
		for checkout in (first, second):
			git(checkout, "submodule", "update", "--quiet", "--init", "--recursive")
		slot = project_slot(self.root, TASK_A, "xps-first")
		begin_task(first, TASK_A)
		commit_task(first, TASK_A, "own.txt")
		self.assertEqual(workspace.submodule_ranges(
			first, git(first, "rev-parse", "HEAD^"), [git(first, "rev-parse", "HEAD")],
		), {})
		source_tip, module_tip, nested_tip = self.move_nested_module(PROJECT, "lib/S")

		with mock.patch.dict(os.environ, self.ON_DEMAND_FETCHES):
			workspace.fetch_remote(first, "private")
		self.assertIsNone(workspace.resolved_ref(first / "lib/S", module_tip))
		with mock.patch.dict(os.environ, self.ON_DEMAND_FETCHES):
			result = self.sync(first, slot, "xps-first", TASK_A)
		self.assertTrue(result["synced"])
		self.assertEqual((first / "own.txt").read_text(encoding="utf-8"), "own.txt\n")
		self.assertEqual(git(first, "rev-parse", "HEAD^"), source_tip)
		self.assertEqual(
			git(first, "rev-parse", f"refs/remotes/private/{PROJECT}"), source_tip,
		)

		self.assertIsNone(workspace.resolved_ref(second / "lib/S", module_tip))
		with mock.patch.dict(os.environ, self.ON_DEMAND_FETCHES), mock.patch.object(
			workspace, "repository_config", return_value={"ai_main": str(slot)},
		):
			self.assertTrue(workspace.update_project_branch(None, second))
		self.assertEqual(git(second, "rev-parse", "HEAD"), source_tip)

		for checkout in (first, second):
			self.assertEqual(git(checkout / "lib/S", "rev-parse", "HEAD"), module_tip)
			self.assertEqual(
				git(checkout / "lib/S/packages/x/N", "rev-parse", "HEAD"), nested_tip,
			)
			self.assertEqual(workspace.mismatched_submodules(checkout), [])
			self.assertEqual(workspace.source_changed_paths(checkout), [])

	def test_worktree_protection_fetches_a_target_without_recursion(self):
		module_remote, nested_remote = self.make_nested_module("S")
		self.publish_nested_module(PROJECT, "lib/S", "S")
		source = self.clone("source")
		git(source, "submodule", "update", "--quiet", "--init", "--recursive")
		module = source / "lib/S"
		nested = module / "packages/x/N"
		module_head = git(module, "rev-parse", "HEAD")
		nested_head = git(nested, "rev-parse", "HEAD")
		scratch = module / "scratch"
		git(nested_remote, "worktree", "add", "--quiet", "--detach", str(scratch), nested_head)
		self.assertEqual(workspace.registered_nested_worktrees(module), ["scratch"])

		self.move_nested_module(PROJECT, "lib/S")
		target = git(module_remote, "rev-parse", "refs/heads/master")
		nested_target = git(nested_remote, "rev-parse", "refs/heads/master")
		self.assertIsNone(workspace.resolved_ref(module, target))
		self.assertIsNone(workspace.resolved_ref(nested, nested_target))

		with mock.patch.dict(os.environ, self.ON_DEMAND_FETCHES):
			workspace.protect_worktrees_from_submodule_target(module, target)
		self.assertEqual(workspace.resolved_ref(module, target), target)
		self.assertIsNone(workspace.resolved_ref(nested, nested_target))
		self.assertEqual(git(module, "rev-parse", "HEAD"), module_head)
		self.assertEqual(git(nested, "rev-parse", "HEAD"), nested_head)
		self.assertEqual(git(scratch, "rev-parse", "HEAD"), nested_head)
		self.assertEqual((scratch / "nested.txt").read_text(encoding="utf-8"), "nested\n")

	def test_nested_pins_remain_mergeable_during_project_sync(self):
		module_remote, nested_remote = self.make_nested_module("S")
		self.publish_nested_module(PROJECT, "lib/S", "S")
		source = self.clone("source")
		git(source, "submodule", "update", "--quiet", "--init", "--recursive")
		slot = project_slot(self.root, TASK_A, "xps-source")
		begin_task(source, TASK_A)
		module = source / "lib/S"
		nested = module / "packages/x/N"
		write_file(nested, "task-nested.txt", "task\n")
		git(nested, "add", "task-nested.txt")
		git(nested, "commit", "-m", "Advance nested module in the task")
		git(nested, "push", "--quiet", "origin", "HEAD:refs/heads/master")
		published_nested = git(nested, "rev-parse", "HEAD")
		write_file(module, "own-module.txt", "own module\n")
		git(module, "add", "own-module.txt", "packages/x/N")
		git(module, "commit", "-m", "Record the nested advance")
		git(source, "add", "lib/S")
		commit_task(source, TASK_A, "own.txt")

		source_tip, module_tip, nested_tip = self.move_nested_module(PROJECT, "lib/S")
		self.assertEqual(git(nested_remote, "rev-parse", f"{nested_tip}^"), published_nested)
		self.assertIsNone(workspace.resolved_ref(nested, nested_tip))

		with mock.patch.dict(os.environ, self.ON_DEMAND_FETCHES):
			result = self.sync(source, slot, "xps-source", TASK_A)
		self.assertTrue(result["synced"])
		head = git(source, "rev-parse", "HEAD")
		pin = git(source, "rev-parse", "HEAD:lib/S")
		self.assertEqual(git(source, "rev-parse", "HEAD^"), source_tip)
		self.assertEqual(git(source, "show", "HEAD:own.txt"), "own.txt")
		self.assertEqual(git(module, "rev-parse", f"{pin}^"), module_tip)
		self.assertEqual(git(module, "show", f"{pin}:own-module.txt"), "own module")
		self.assertEqual(git(module, "rev-parse", f"{pin}:packages/x/N"), nested_tip)
		self.assertEqual(git(module, "rev-parse", "HEAD"), pin)
		self.assertEqual(git(nested, "rev-parse", "HEAD"), nested_tip)
		self.assertEqual(workspace.mismatched_submodules(source), [])
		self.assertEqual(workspace.source_changed_paths(source), [])

		with mock.patch.dict(os.environ, self.ON_DEMAND_FETCHES):
			pushed = self.push(source, slot, "xps-source", TASK_A)
		self.assertEqual(pushed["submodules"], ["lib/S"])
		self.assertEqual(git(self.private, "rev-parse", f"refs/heads/{PROJECT}"), head)
		self.assertEqual(git(module_remote, "rev-parse", f"refs/heads/{PROJECT}"), pin)

	def test_syncing_a_removed_submodule_leaves_the_checkout_clean(self):
		source = self.clone("source")
		slot = project_slot(self.root, TASK_A, "xps-source")
		begin_task(source, TASK_A)
		git(source, "rm", "--quiet", "dep")
		commit_task(source, TASK_A, "own.txt")
		self.assertEqual(workspace.source_changed_paths(source), [])

		peer = self.clone("peer")
		write_file(peer, "incoming.txt", "incoming\n")
		git(peer, "add", "incoming.txt")
		git(peer, "commit", "-m", "Advance source")
		git(peer, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
		incoming = git(peer, "rev-parse", "HEAD")

		result = self.sync(source, slot, "xps-source", TASK_A)
		self.assertTrue(result["synced"])
		self.assertEqual(git(source, "rev-parse", "HEAD^"), incoming)
		self.assertTrue((source / "own.txt").is_file())
		self.assertIsNone(workspace.gitlink_at(source, "HEAD", "dep"))
		self.assertEqual(workspace.source_changed_paths(source), [])
		self.assertFalse((source / "dep").exists())

		self.push(source, slot, "xps-source", TASK_A)
		self.assertEqual(
			git(self.private, "rev-parse", f"refs/heads/{PROJECT}"),
			git(source, "rev-parse", "HEAD"),
		)

	def test_syncing_a_removed_nested_submodule_leaves_the_checkout_clean(self):
		module_remote, _ = self.make_nested_module("S")
		self.publish_nested_module(PROJECT, "lib/S", "S")
		source = self.clone("source")
		git(source, "submodule", "update", "--quiet", "--init", "--recursive")
		slot = project_slot(self.root, TASK_A, "xps-source")
		begin_task(source, TASK_A)
		module = source / "lib/S"
		git(module, "rm", "--quiet", "packages/x/N")
		git(module, "commit", "-m", "Remove nested module")
		git(source, "add", "lib/S")
		commit_task(source, TASK_A, "own.txt")
		self.assertEqual(workspace.source_changed_paths(source), [])

		peer = self.clone("peer")
		peer_module = peer / "lib/S"
		write_file(peer_module, "incoming-module.txt", "incoming\n")
		git(peer_module, "add", "incoming-module.txt")
		git(peer_module, "commit", "-m", "Advance module")
		git(peer_module, "push", "--quiet", "origin", "HEAD:refs/heads/master")
		incoming = git(peer_module, "rev-parse", "HEAD")
		git(peer, "add", "lib/S")
		git(peer, "commit", "-m", "Advance source")
		git(peer, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")

		result = self.sync(source, slot, "xps-source", TASK_A)
		self.assertTrue(result["synced"])
		pin = git(source, "rev-parse", "HEAD:lib/S")
		self.assertEqual(git(module, "rev-parse", f"{pin}^"), incoming)
		self.assertEqual(git(module, "rev-parse", "HEAD"), pin)
		self.assertIsNone(workspace.gitlink_at(module, pin, "packages/x/N"))
		self.assertTrue((source / "own.txt").is_file())
		self.assertTrue((module / "incoming-module.txt").is_file())
		self.assertEqual(workspace.source_changed_paths(module), [])
		self.assertEqual(workspace.source_changed_paths(source), [])
		self.assertFalse((module / "packages/x/N").exists())

		pushed = self.push(source, slot, "xps-source", TASK_A)
		self.assertEqual(pushed["submodules"], ["lib/S"])
		self.assertEqual(
			git(self.private, "rev-parse", f"refs/heads/{PROJECT}"),
			git(source, "rev-parse", "HEAD"),
		)
		self.assertEqual(git(module_remote, "rev-parse", f"refs/heads/{PROJECT}"), pin)

	@unittest.skipIf(os.name == "nt", "Requires unprivileged directory symlinks")
	def test_a_symlink_replaced_by_a_nested_submodule_keeps_other_checkouts_untouched(self):
		for has_origin in (True, False):
			with self.subTest(external_origin=has_origin):
				self.setUp()
				seed_external = self.root / "seed-external"
				git_repo(seed_external)
				write_file(seed_external, "external.txt", "external\n")
				git(seed_external, "add", "external.txt")
				git(seed_external, "commit", "-m", "Create external checkout")
				external_remote = self.root / "external.git"
				git(self.root, "clone", "--quiet", "--bare", str(seed_external), str(external_remote))
				external = self.root / "external"
				git(self.root, "clone", "--quiet", str(external_remote), str(external))

				baseline = self.clone("baseline")
				(baseline / "dep/nested").symlink_to(external, target_is_directory=True)
				git(baseline / "dep", "add", "nested")
				git(baseline / "dep", "commit", "-m", "Track the external checkout")
				git(baseline / "dep", "push", "--quiet", "origin", "HEAD:refs/heads/master")
				git(baseline, "add", "dep")
				git(baseline, "commit", "-m", "Advance module baseline")
				git(baseline, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")

				source = self.clone("source")
				module = source / "dep"
				slot = project_slot(self.root, TASK_A, "xps-source")
				begin_task(source, TASK_A)
				commit_task(source, TASK_A, "own.txt", "own-module.txt")
				self.assertTrue((module / "nested").is_symlink())
				self.assertEqual(workspace.source_changed_paths(source), [])

				_, nested_remote = self.make_nested_module("new")
				nested_pin = git(nested_remote, "rev-parse", "refs/heads/master")
				peer = self.clone("peer")
				git(peer / "dep", "rm", "--quiet", "nested")
				git(peer / "dep", "submodule", "add", "--quiet", str(nested_remote), "nested")
				git(peer / "dep", "commit", "-m", "Replace the symlink with a nested module")
				git(peer / "dep", "push", "--quiet", "origin", "HEAD:refs/heads/master")
				git(peer, "add", "dep")
				git(peer, "commit", "-m", "Advance module")
				git(peer, "push", "--quiet", "private", f"HEAD:refs/heads/{PROJECT}")
				module_tip = git(peer / "dep", "rev-parse", "HEAD")
				source_tip = git(peer, "rev-parse", "HEAD")

				newer = None
				if has_origin:
					write_file(seed_external, "newer.txt", "newer\n")
					git(seed_external, "add", "newer.txt")
					git(seed_external, "commit", "-m", "Advance external origin")
					git(seed_external, "push", "--quiet", str(external_remote), "HEAD")
					newer = git(seed_external, "rev-parse", "HEAD")
					self.assertIsNone(workspace.resolved_ref(external, newer))
				else:
					git(external, "remote", "remove", "origin")
				self.assertIsNone(workspace.resolved_ref(external, nested_pin))

				def external_state():
					return git(external, "rev-parse", "HEAD"), git(external, "for-each-ref")

				external_before = external_state()

				result = self.sync(source, slot, "xps-source", TASK_A)
				self.assertTrue(result["synced"])
				pin = git(source, "rev-parse", "HEAD:dep")
				self.assertEqual(git(source, "rev-parse", "HEAD^"), source_tip)
				self.assertEqual(git(module, "rev-parse", f"{pin}^"), module_tip)
				self.assertEqual(git(module, "show", f"{pin}:own-module.txt"), "own-module.txt")
				self.assertEqual(workspace.gitlink_at(module, pin, "nested"), nested_pin)
				self.assertTrue((module / "nested").is_dir())
				self.assertFalse((module / "nested").is_symlink())
				self.assertEqual(git(module / "nested", "rev-parse", "HEAD"), nested_pin)
				self.assertEqual(workspace.source_changed_paths(module), [])
				self.assertEqual(workspace.source_changed_paths(source), [])
				self.assertEqual(workspace.mismatched_submodules(source), [])
				self.assertEqual(external_state(), external_before)
				if newer is not None:
					self.assertIsNone(workspace.resolved_ref(external, newer))

				pushed = self.push(source, slot, "xps-source", TASK_A)
				self.assertEqual(pushed["submodules"], ["dep"])
				self.assertEqual(
					git(self.private, "rev-parse", f"refs/heads/{PROJECT}"),
					git(source, "rev-parse", "HEAD"),
				)
				self.assertEqual(git(self.dep, "rev-parse", f"refs/heads/{PROJECT}"), pin)


class RoutingRevisionTest(unittest.TestCase):
	def test_routing_never_revises_a_started_task(self):
		with tempfile.TemporaryDirectory() as temp:
			repo = Path(temp)
			git(repo, "init", "--quiet", "--initial-branch=master")
			git(repo, "config", "user.name", "Workflow Test")
			git(repo, "config", "user.email", "workflow@example.invalid")
			ready = "2026/10/28/ready-task"
			started = "2026/10/28/started-task"
			source = "2026/10/28/source-task"
			for task_id, status, owner in (
				(ready, "todo", "null"),
				(started, "in-progress", "xps-other"),
				(source, "approved", "xps-first"),
			):
				write_file(repo, f"tasks/{task_id}/task.md", "# Task\n")
				write_file(
					repo, f"tasks/{task_id}/state.yaml",
					f"status: {status}\nclaimed_by: {owner}\n",
				)
			git(repo, "add", ".")
			git(repo, "commit", "--quiet", "-m", "Seed")
			git(repo, "switch", "--quiet", "-c", "routing")
			write_file(repo, f"tasks/{ready}/task.md", "# Revised\n")
			write_file(repo, f"tasks/{source}/work/discovered-routed.md", "done\n")
			write_file(repo, "tasks/2026/10/28/new-task/state.yaml", "status: todo\n")
			git(repo, "add", ".")
			git(repo, "commit", "--quiet", "-m", "Route")
			workspace.ensure_revisions_unclaimed(repo)
			write_file(repo, f"tasks/{started}/task.md", "# Revised\n")
			git(repo, "commit", "--quiet", "-am", "Revise started")
			with self.assertRaisesRegex(workspace.RebaseConflict, started):
				workspace.ensure_revisions_unclaimed(repo)
			git(repo, "reset", "--quiet", "--hard", "HEAD~1")
			write_file(repo, f"tasks/{source}/task.md", "# Revised\n")
			git(repo, "commit", "--quiet", "-am", "Revise source")
			with self.assertRaisesRegex(workspace.RebaseConflict, source):
				workspace.ensure_revisions_unclaimed(repo)
			git(repo, "reset", "--quiet", "--hard", "HEAD~1")
			git(repo, "config", "diff.renames", "true")
			git(
				repo, "mv", f"tasks/{started}",
				"tasks/2026/10/28/moved-task",
			)
			git(repo, "commit", "--quiet", "-m", "Move started")
			with self.assertRaisesRegex(workspace.RebaseConflict, started):
				workspace.ensure_revisions_unclaimed(repo)
			git(repo, "reset", "--quiet", "--hard", "HEAD~1")
			git(repo, "switch", "--quiet", "master")
			git(repo, "rm", "--quiet", f"tasks/{ready}/state.yaml")
			git(repo, "commit", "--quiet", "-m", "Retire ready")
			git(repo, "switch", "--quiet", "routing")
			git(repo, "rebase", "--quiet", "master")
			with self.assertRaisesRegex(workspace.RebaseConflict, "retired"):
				workspace.ensure_revisions_unclaimed(repo)


BUILD_RESERVATION_TIMEOUT = 30.0
RESERVATION_STEP = """\
import pathlib
import sys

wsl, marker, helper, *arguments = sys.argv[1:]
sys.path.insert(0, str(pathlib.Path(helper).parent))
import workspace

workspace.running_under_wsl = lambda: wsl == "wsl"
sys.argv = [helper, *arguments]
code = workspace.main()
if code == 0 and marker:
	pathlib.Path(marker).write_text("built", encoding="utf-8")
sys.exit(code)
"""


def reservation_checkout(parent, name):
	root = parent / name
	script = (
		root / ".agents" / "skills" / "process-inbox" / "scripts" / "workspace.py"
	)
	script.parent.mkdir(parents=True)
	shutil.copy2(workspace.__file__, script)
	return root, script


def reservation_child(script, cwd, *arguments, root=None, shim=None, marker=""):
	environment = dict(os.environ)
	environment.pop("AI_TDESKTOP_ROOT", None)
	environment.pop("TDESKTOP_WINDOWS_BUILD_WAIT", None)
	if root is not None:
		environment["AI_TDESKTOP_ROOT"] = str(root)
	if shim is not None:
		environment["TDESKTOP_WINDOWS_BUILD_WAIT"] = str(shim)
	return {
		"args": [
			sys.executable, "-B", "-c", RESERVATION_STEP,
			"local" if shim is None else "wsl", marker, str(script), *arguments,
		],
		"cwd": str(cwd),
		"env": environment,
	}


def run_child(child):
	return subprocess.run(
		**child,
		stdout=subprocess.PIPE,
		stderr=subprocess.PIPE,
		text=True,
		timeout=BUILD_RESERVATION_TIMEOUT,
	)


def run_reservation(script, cwd, *arguments, root=None):
	return run_child(reservation_child(script, cwd, *arguments, root=root))


def start_build_wait(test, child, scratch):
	output = scratch / "build-wait.out"
	errors = scratch / "build-wait.err"
	with output.open("wb") as stdout, errors.open("wb") as stderr:
		process = subprocess.Popen(**child, stdout=stdout, stderr=stderr)

	def close():
		if process.poll() is None:
			process.kill()
		process.wait()

	test.addCleanup(close)
	return process, output, errors


def wait_for_stderr(test, process, errors, text, timeout=10.0):
	deadline = time.monotonic() + timeout
	while True:
		exited = process.poll()
		if text in errors.read_text(encoding="utf-8", errors="replace"):
			return
		if exited is not None or time.monotonic() > deadline:
			test.fail(f"build-wait {process.pid} never wrote {text!r}: {exited}")
		time.sleep(0.02)


class FakeBoot:
	def __init__(self, elapsed):
		self.boot = "test:boot-a"
		self.elapsed = elapsed
		self.failing = None
		self.on_sleep = None
		self.sleeps = []

	def read(self, source):
		if self.failing == source:
			raise PermissionError(f"the {source} source is denied")
		return getattr(self, source)

	def sleep(self, seconds):
		self.sleeps.append(seconds)
		self.elapsed += round(seconds * 1e9)
		if self.on_sleep is not None:
			self.on_sleep(len(self.sleeps))


class BuildReservationTest(unittest.TestCase):
	def setUp(self):
		self.state = workspace.build_reservation_path()
		if ISOLATED_AI_MAIN is None or ISOLATED_AI_MAIN not in self.state.parents:
			self.fail(f"Build reservation {self.state} is not isolated")
		self.addCleanup(shutil.rmtree, self.state.parent, ignore_errors=True)
		self.assertFalse(self.state.parent.exists())

	def checkouts(self):
		parent = Path(tempfile.mkdtemp(prefix="build-reservation-")).resolve()
		self.addCleanup(shutil.rmtree, parent, ignore_errors=True)
		state = parent / "ai-tdesktop" / ".local" / workspace.BUILD_RESERVATION_FILE
		state.parent.parent.mkdir()
		return (
			parent,
			state,
			reservation_checkout(parent, "checkout-a"),
			reservation_checkout(parent, "checkout-b"),
		)

	def fake_boot(self, elapsed):
		fake = FakeBoot(elapsed)
		for source, supplier in (
			("boot", "build_reservation_boot_id"),
			("elapsed", "build_reservation_elapsed_ns"),
		):
			patcher = mock.patch.object(
				workspace, supplier, lambda source=source: fake.read(source),
			)
			patcher.start()
			self.addCleanup(patcher.stop)
		return fake

	def fake_wait(self, fake):
		fake.sleeps = []
		errors = io.StringIO()
		with contextlib.redirect_stderr(errors):
			workspace.wait_for_build_reservation(sleep=fake.sleep)
		return fake.sleeps, errors.getvalue()

	def decide(self, fake, contents, boot, elapsed):
		def present():
			self.state.write_bytes(contents)
			fake.boot, fake.elapsed = boot, elapsed

		present()
		waited = self.fake_wait(fake)
		present()
		snapshot = workspace.build_reservation_snapshot()
		released = run_command(workspace.command_build_release)
		kept = self.state.read_bytes() if self.state.exists() else None
		present()
		try:
			run_command(workspace.command_build_reserve, seconds=30.0)
		except workspace.WorkspaceError:
			taken = None
		else:
			taken = read_json(self.state)
		return waited, snapshot, released, kept, taken

	def run_launch(self, root, host_load=True, on_wait=None, on_spawn=None):
		reason = workspace.host_load_unsupported_reason("linux")
		debug = make_portable_root(root)
		exe = write_complete_markers_exe(debug / "Telegram")
		real_wait = workspace.HostLoadMonitor.wait
		real_popen = subprocess.Popen

		def wait(monitor):
			if on_wait is not None:
				on_wait()
			return real_wait(monitor)

		def popen(*args, **kwargs):
			process = real_popen(*args, **kwargs)
			launch = args[0] if args else None
			client = isinstance(launch, list) and launch[:1] == [str(exe.resolve())]
			if on_spawn is not None and client:
				on_spawn()
			return process

		with (
			mock.patch.object(
				workspace, "host_load_unsupported_reason", return_value=reason,
			),
			patch_monitor("wait", wait),
			mock.patch.object(workspace.subprocess, "Popen", popen),
		):
			result = run_test_run(exe, root / "run1", host_load=host_load)
		self.assertEqual(result["outcome"], "exited")
		self.assertEqual(result["verdict_hint"], "complete")
		return result

	def test_build_wait_holds_another_checkout_until_the_holder_releases(self):
		parent, state, (first, first_script), (second, second_script) = (
			self.checkouts()
		)
		elsewhere = parent / "elsewhere"
		elsewhere.mkdir()
		quiet = run_reservation(second_script, elsewhere, "build-wait")
		self.assertEqual((quiet.returncode, quiet.stdout, quiet.stderr), (0, "", ""))
		self.assertFalse(state.parent.exists())

		taken = run_reservation(
			first_script, first, "build-reserve", "--seconds", "60",
		)
		self.assertEqual(taken.returncode, 0, taken.stderr)
		reservation = json.loads(taken.stdout)["reservation"]
		self.assertEqual(
			(reservation["holder"], reservation["seconds"]), (str(first), 60.0),
		)
		self.assertEqual(sorted(parent.rglob("build-reservation.json*")), [state])
		self.assertFalse(self.state.parent.exists())
		held = state.read_bytes()

		waiter, output, errors = start_build_wait(
			self, reservation_child(second_script, second, "build-wait"), parent,
		)
		wait_for_stderr(self, waiter, errors, f"held by {first};")
		time.sleep(0.5)
		self.assertIsNone(waiter.poll())
		for arguments in (("build-reserve", "--seconds", "30"), ("build-release",)):
			with self.subTest(command=arguments[0]):
				refused = run_reservation(second_script, second, *arguments)
				self.assertNotEqual(refused.returncode, 0)
				self.assertIn(str(first), refused.stderr)
				self.assertEqual(state.read_bytes(), held)
		self.assertIsNone(waiter.poll())

		released = run_reservation(first_script, second, "build-release")
		released_at = time.monotonic()
		self.assertEqual(released.returncode, 0, released.stderr)
		self.assertIs(json.loads(released.stdout)["released"], True)
		self.assertEqual(waiter.wait(timeout=5.0), 0)
		self.assertLess(time.monotonic() - released_at, 5.0)
		self.assertEqual(output.read_bytes(), b"")
		self.assertIn(
			"build reservation released after",
			errors.read_text(encoding="utf-8"),
		)
		self.assertFalse(state.exists())

	def test_build_wait_ends_at_the_expiry_of_an_abandoned_reservation(self):
		parent, state, (first, first_script), (second, second_script) = (
			self.checkouts()
		)
		taken = run_reservation(
			first_script, first, "build-reserve", "--seconds", "5",
		)
		self.assertEqual(taken.returncode, 0, taken.stderr)
		record = read_json(state)
		self.assertEqual(record["boot_id"], workspace.build_reservation_boot_id())
		expires = record["taken_elapsed_ns"] + int(record["seconds"] * 1e9)

		waiter, output, errors = start_build_wait(
			self, reservation_child(second_script, second, "build-wait"), parent,
		)
		wait_for_stderr(self, waiter, errors, f"held by {first};")
		left = (expires - workspace.build_reservation_elapsed_ns()) / 1e9
		self.assertEqual(waiter.wait(timeout=max(0.0, left) + 2.0), 0)
		self.assertGreaterEqual(workspace.build_reservation_elapsed_ns(), expires)
		self.assertEqual(output.read_bytes(), b"")
		self.assertIn(
			"build reservation expired after",
			errors.read_text(encoding="utf-8"),
		)

		stale = state.read_bytes()
		again = run_reservation(second_script, second, "build-wait")
		self.assertEqual((again.returncode, again.stdout, again.stderr), (0, "", ""))
		self.assertEqual(state.read_bytes(), stale)

	def test_build_reserve_caps_a_long_request_and_refuses_a_bad_one(self):
		maximum = workspace.BUILD_RESERVATION_MAX_SECONDS
		for seconds in (0.0, -1.0, float("nan"), float("inf")):
			with self.subTest(seconds=seconds):
				with self.assertRaisesRegex(workspace.WorkspaceError, "^--seconds "):
					run_command(workspace.command_build_reserve, seconds=seconds)
				self.assertEqual(list(ISOLATED_AI_MAIN.iterdir()), [])
		for requested, capped in ((maximum + 600, True), (maximum, False)):
			with self.subTest(requested=requested):
				report = run_command(
					workspace.command_build_reserve, seconds=requested,
				)
				self.assertEqual(
					(
						report["capped"], report["requested_seconds"],
						report["max_seconds"], report["reservation"]["seconds"],
					),
					(capped, requested, maximum, maximum),
				)
				record = read_json(self.state)
				self.assertEqual(
					sorted(record),
					["boot_id", "holder", "seconds", "taken_elapsed_ns", "taken_epoch"],
				)
				self.assertEqual(
					workspace.build_reservation_report(record), report["reservation"],
				)
				released = run_command(workspace.command_build_release)
				self.assertIs(released["released"], True)
				self.assertFalse(self.state.exists())

	def test_build_wait_sleeps_at_most_the_remaining_time_it_observed(self):
		second = 10**9
		fake = self.fake_boot(7 * 10**12)
		started = fake.elapsed
		held = {
			"boot_id": fake.boot,
			"holder": "/checkouts/holder",
			"seconds": 30.5,
			"taken_elapsed_ns": started - 10 * second,
			"taken_epoch": 1000000.0,
		}
		replacement = {
			**held,
			"holder": "/checkouts/other",
			"seconds": 60.0,
			"taken_elapsed_ns": started + 2 * second,
		}

		self.assertEqual(self.fake_wait(fake), ([], ""))
		self.assertFalse(self.state.parent.exists())

		self.state.parent.mkdir()
		self.state.write_text(json.dumps(held), encoding="utf-8")
		sleeps, errors = self.fake_wait(fake)
		self.assertEqual(sleeps, [1.0] * 20 + [0.5])
		self.assertEqual(fake.elapsed - started, 20500000000)
		self.assertIn("waiting up to 20.5 s", errors)
		self.assertIn("build reservation expired after 20.5 s", errors)

		def replace(count):
			if count == 2:
				self.state.write_text(json.dumps(replacement), encoding="utf-8")

		fake.elapsed, fake.on_sleep = started, replace
		self.state.write_text(json.dumps(held), encoding="utf-8")
		sleeps, errors = self.fake_wait(fake)
		fake.on_sleep = None
		self.assertEqual(sleeps, [1.0, 1.0])
		self.assertEqual(errors.count("held by"), 1)
		self.assertIn("build reservation replaced by another record", errors)
		self.assertEqual(read_json(self.state), replacement)

		self.state.write_text('{"holder": "/checkouts/holder"}', encoding="utf-8")
		malformed = self.fake_wait(fake)
		self.state.unlink()
		self.state.mkdir()
		for sleeps, errors in (malformed, self.fake_wait(fake)):
			self.assertEqual(sleeps, [])
			self.assertRegex(
				errors,
				r"^build-wait: ignoring an unreadable build reservation "
				r"\(\w+Error: .+\); proceeding\n$",
			)

	def test_build_reservation_paths_agree_on_the_boot_and_elapsed_clock(self):
		second = 10**9
		taken_at = 7 * 10**12
		wall = 1700000000.0
		fake = self.fake_boot(taken_at)
		with mock.patch.object(workspace.time, "time", return_value=wall):
			run_command(workspace.command_build_reserve, seconds=30.0)
		live = self.state.read_bytes()
		record = read_json(self.state)
		self.assertEqual(
			(record["boot_id"], record["taken_elapsed_ns"], record["taken_epoch"]),
			(fake.boot, taken_at, wall),
		)
		public = workspace.build_reservation_report(record)
		wall_only = json.dumps(public).encode("utf-8")
		for case, contents, boot, offset, shift, remaining in (
			("exact expiry, wall frozen", live, fake.boot, 30, 0.0, None),
			("exact expiry, wall moved back", live, fake.boot, 30, -3600.0, None),
			("forward wall step past the grant", live, fake.boot, 10, 3600.0, 20.0),
			("new boot overlapping the grant", live, "test:boot-b", 10, 10.0, None),
			("negative elapsed delta", live, fake.boot, -1, 0.0, None),
			("old wall-only record", wall_only, fake.boot, 10, 10.0, None),
		):
			elapsed = taken_at + offset * second
			with (
				self.subTest(case),
				mock.patch.object(workspace.time, "time", return_value=wall + shift),
			):
				(sleeps, errors), snapshot, released, kept, taken = self.decide(
					fake, contents, boot, elapsed,
				)
				decisions = {
					"wait": bool(sleeps),
					"snapshot": snapshot["held"],
					"release": released["released"],
					"take refused": taken is None,
				}
				held = remaining is not None
				self.assertEqual(decisions, dict.fromkeys(decisions, held))
				self.assertIsNone(snapshot["error"])
				if held:
					self.assertEqual(sum(sleeps), remaining)
					self.assertIn(f"expired after {remaining:.1f} s", errors)
					self.assertEqual(
						(
							snapshot["remaining_seconds"], snapshot["reservation"],
							released["reservation"], kept,
						),
						(remaining, public, public, None),
					)
					self.assertEqual(self.state.read_bytes(), contents)
				else:
					self.assertEqual((sleeps, errors, kept), ([], "", contents))
					self.assertEqual(
						(
							taken["boot_id"], taken["taken_elapsed_ns"],
							taken["taken_epoch"],
						),
						(boot, elapsed, wall + shift),
					)

	def test_build_reservation_source_failure_holds_nothing_and_changes_nothing(self):
		fake = self.fake_boot(7 * 10**12)
		run_command(workspace.command_build_reserve, seconds=30.0)
		live = self.state.read_bytes()
		fake.elapsed += 10**10
		for source in ("boot", "elapsed"):
			denied = f"\\(PermissionError: the {source} source is denied\\)"
			with self.subTest(source=source):
				fake.failing = source
				sleeps, errors = self.fake_wait(fake)
				self.assertEqual(sleeps, [])
				self.assertRegex(
					errors,
					r"^build-wait: ignoring an unreadable build reservation "
					rf"\(WorkspaceError: Cannot read .+{denied}\); proceeding\n$",
				)
				snapshot = workspace.build_reservation_snapshot()
				self.assertEqual(
					(
						snapshot["held"], snapshot["remaining_seconds"],
						snapshot["reservation"],
					),
					(False, None, None),
				)
				self.assertRegex(snapshot["error"], f"^WorkspaceError: .+{denied}$")
				for handler in (
					workspace.command_build_release, workspace.command_build_reserve,
				):
					with self.assertRaisesRegex(workspace.WorkspaceError, denied):
						run_command(handler, seconds=30.0)
					self.assertEqual(self.state.read_bytes(), live)

		self.state.unlink()
		self.assertEqual(self.fake_wait(fake), ([], ""))
		self.assertEqual(workspace.build_reservation_snapshot(), {
			"error": None,
			"held": False,
			"remaining_seconds": None,
			"reservation": None,
		})
		with self.assertRaisesRegex(workspace.WorkspaceError, "source is denied"):
			run_command(workspace.command_build_reserve, seconds=30.0)
		self.assertEqual(list(self.state.parent.iterdir()), [])

	def test_build_release_accepts_a_case_alias_of_the_holder(self):
		parent, state, (first, first_script), _ = self.checkouts()
		alias = parent / first.name.upper()
		if not (alias.is_dir() and alias.samefile(first)):
			self.skipTest("the temporary filesystem is case sensitive")
		taken = run_reservation(
			first_script, first, "build-reserve", "--seconds", "60",
		)
		self.assertEqual(taken.returncode, 0, taken.stderr)
		released = run_reservation(
			alias / first_script.relative_to(first), alias, "build-release",
		)
		self.assertEqual(released.returncode, 0, released.stderr)
		self.assertEqual(json.loads(released.stdout)["path"], str(state))
		self.assertIs(json.loads(released.stdout)["released"], True)
		self.assertFalse(state.exists())

	@unittest.skipIf(os.name == "nt", "the WSL dispatch runs a POSIX shell shim")
	def test_build_wait_under_wsl_waits_on_the_windows_reservation(self):
		parent = Path(tempfile.mkdtemp(prefix="build-reservation-")).resolve()
		self.addCleanup(shutil.rmtree, parent, ignore_errors=True)
		native, native_script = reservation_checkout(parent / "windows", "checkout")
		native_root = parent / "windows queue"
		native_root.mkdir()
		caller, caller_script = reservation_checkout(parent / "wsl", "checkout")
		caller_root = parent / "wsl" / "ai-tdesktop"
		caller_root.mkdir()
		shims = parent / "windows build wait"
		shims.mkdir()
		shim, sentinel, missing, plain, failing = (
			shims / name
			for name in ("native wait", "profile wait", "missing", "plain", "failing")
		)
		calls = parent / "windows waits"
		native_wait = reservation_child(native_script, native, "build-wait")
		shim.write_text(
			"#!/bin/sh\n"
			f"echo native >> {shlex.quote(str(calls))}\n"
			"unset TDESKTOP_WINDOWS_BUILD_WAIT\n"
			f"AI_TDESKTOP_ROOT={shlex.quote(str(native_root))}\n"
			"export AI_TDESKTOP_ROOT\n"
			f"exec {shlex.join(native_wait['args'])}\n",
			encoding="utf-8",
		)
		sentinel.write_text(
			f"#!/bin/sh\necho profile >> {shlex.quote(str(calls))}\n",
			encoding="utf-8",
		)
		plain.write_text("#!/bin/sh\n", encoding="utf-8")
		failing.write_text("#!/bin/sh\nexit 3\n", encoding="utf-8")
		for executable in (shim, sentinel, failing):
			executable.chmod(0o755)
		for patcher in (
			mock.patch.dict(os.environ, {
				"TDESKTOP_WINDOWS_BUILD_WAIT": str(sentinel),
				"WSL_INTEROP": str(parent / "interop"),
			}),
			mock.patch.object(workspace, "running_under_wsl", return_value=True),
		):
			patcher.start()
			self.addCleanup(patcher.stop)
		marker = parent / "built"
		step = reservation_child(
			caller_script, caller, "build-wait", shim=shim, marker=str(marker),
		)

		ordinary = run_reservation(caller_script, caller, "build-wait")
		self.assertEqual(
			(ordinary.returncode, ordinary.stdout, ordinary.stderr), (0, "", ""),
		)
		self.assertFalse(calls.exists())
		quiet = run_child(step)
		self.assertEqual((quiet.returncode, quiet.stdout, quiet.stderr), (0, "", ""))
		self.assertTrue(marker.is_file())
		self.assertEqual(calls.read_text(encoding="utf-8").split(), ["native"])
		marker.unlink()

		taken = run_reservation(
			native_script, native, "build-reserve", "--seconds", "60",
			root=native_root,
		)
		self.assertEqual(taken.returncode, 0, taken.stderr)
		waiter, output, errors = start_build_wait(self, step, parent)
		wait_for_stderr(self, waiter, errors, f"held by {native};")
		time.sleep(0.5)
		self.assertIsNone(waiter.poll())
		self.assertFalse(marker.exists())

		for wsl, setting, diagnostic in (
			(True, None, True),
			(True, str(missing), True),
			(True, shim.name, True),
			(True, str(plain), True),
			(True, str(failing), True),
			(False, str(shim), False),
		):
			with (
				self.subTest(wsl=wsl, setting=setting),
				mock.patch.dict(os.environ),
				mock.patch.object(workspace, "running_under_wsl", return_value=wsl),
			):
				os.environ.pop("TDESKTOP_WINDOWS_BUILD_WAIT", None)
				if setting is not None:
					os.environ["TDESKTOP_WINDOWS_BUILD_WAIT"] = setting
				started = time.monotonic()
				stderr = io.StringIO()
				with contextlib.redirect_stderr(stderr):
					workspace.command_build_wait(SimpleNamespace())
				self.assertLess(time.monotonic() - started, 5.0)
				if diagnostic:
					self.assertRegex(
						stderr.getvalue(),
						r"^build-wait: skipping the Windows build reservation "
						r"\(.+\); proceeding\n$",
					)
				else:
					self.assertEqual(stderr.getvalue(), "")
		self.assertIsNone(waiter.poll())

		released = run_reservation(
			native_script, native, "build-release", root=native_root,
		)
		released_at = time.monotonic()
		self.assertEqual(released.returncode, 0, released.stderr)
		self.assertIs(json.loads(released.stdout)["released"], True)
		self.assertEqual(waiter.wait(timeout=5.0), 0)
		self.assertLess(time.monotonic() - released_at, 5.0)
		self.assertTrue(marker.is_file())
		self.assertEqual(output.read_bytes(), b"")
		log = errors.read_text(encoding="utf-8")
		self.assertIn("build reservation released after", log)
		self.assertNotIn("skipping", log)
		self.assertEqual(list(caller_root.iterdir()), [])
		self.assertEqual(
			calls.read_text(encoding="utf-8").split(), ["native", "native"],
		)

	def test_test_run_host_load_reports_a_reservation_held_at_launch(self):
		reports = []
		persisted = []

		def take():
			reports.append(run_command(workspace.command_build_reserve, seconds=60.0))
			persisted.append(read_json(self.state))

		def release():
			reports.append(run_command(workspace.command_build_release))

		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			holder = root / "holder"
			holder.mkdir()
			with mock.patch.object(
				workspace, "build_reservation_checkout", return_value=holder,
			):
				result = self.run_launch(root, on_wait=take, on_spawn=release)
		finished = workspace.build_reservation_elapsed_ns()
		taken, released = reports
		reservation = taken["reservation"]
		snapshot = result["build_reservation"]
		self.assertEqual(
			(reservation["holder"], reservation["seconds"]), (str(holder), 60.0),
		)
		self.assertEqual(
			(snapshot["held"], snapshot["reservation"], snapshot["error"]),
			(True, reservation, None),
		)
		remaining = snapshot["remaining_seconds"]
		self.assertGreater(remaining, 0)
		self.assertLessEqual(remaining, reservation["seconds"])
		self.assertGreater(
			remaining,
			(persisted[0]["taken_elapsed_ns"] + 60 * 10**9 - finished) / 1e9 - 0.001,
		)
		self.assertEqual(
			(released["released"], released["reservation"]), (True, reservation),
		)
		self.assertFalse(self.state.exists())

	def test_test_run_reports_an_empty_reservation_only_with_host_load(self):
		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			flagged = self.run_launch(root / "flagged")
			with (
				mock.patch.object(
					workspace, "build_reservation_snapshot",
					side_effect=AssertionError("build reservation snapshot"),
				) as snapshot,
				mock.patch.object(
					workspace, "read_build_reservation",
					side_effect=AssertionError("build reservation read"),
				) as reader,
			):
				plain = self.run_launch(root / "plain", host_load=False)
		snapshot.assert_not_called()
		reader.assert_not_called()
		self.assertEqual(flagged["build_reservation"], {
			"error": None,
			"held": False,
			"remaining_seconds": None,
			"reservation": None,
		})
		self.assertNotIn("build_reservation", plain)
		self.assertEqual(set(flagged), set(plain) | {"build_reservation"})
		self.assertFalse(self.state.parent.exists())

	def test_test_run_host_load_launches_past_a_malformed_reservation(self):
		self.state.parent.mkdir()
		self.state.write_text('{"holder": "", "seconds": 60}', encoding="utf-8")
		with tempfile.TemporaryDirectory() as temporary:
			result = self.run_launch(Path(temporary))
		snapshot = result["build_reservation"]
		self.assertEqual(
			(
				snapshot["held"], snapshot["remaining_seconds"],
				snapshot["reservation"],
			),
			(False, None, None),
		)
		self.assertRegex(
			snapshot["error"], "^ValueError: Malformed build reservation: ",
		)


ACCOUNT_KEY_NAMES = ("D877F783D5D3EF8Cs", "A7FDF864FBC10B77s", "F8806DD0C461824Fs")
HOLD_CLIENT_SCRIPT = """\
import os, sys, time
record, seconds = sys.argv[1], float(sys.argv[2])
releases = [path for path in sys.argv[3].split(os.pathsep) if path]
def mark(suffix):
	with open(record + suffix + ".tmp", "w") as file:
		file.write(repr(time.time()))
	os.replace(record + suffix + ".tmp", record + suffix)
mark(".start")
deadline = time.monotonic() + seconds
while time.monotonic() < deadline and not any(map(os.path.exists, releases)):
	time.sleep(0.05)
mark(".end")
"""
TEST_RUN_TURN = "a test-run with the turn uses the same account keys"
NEXT_TURN = "a waiting test-run with the next turn uses the same account keys"
CLIENT_KEYS = "a client uses the same account keys"
UNREAD = "a client uses a folder that cannot be read safely"


def keep_accounts(tdata, accounts):
	for index, name in enumerate(ACCOUNT_KEY_NAMES):
		if index not in accounts:
			(tdata / name).unlink()


def make_keys_root(root):
	tdata = root / workspace.PORTABLE_GOLDEN / "tdata"
	tdata.mkdir(parents=True)
	(tdata / "usertag").write_bytes(b"\x01" + os.urandom(7))
	for name in ACCOUNT_KEY_NAMES:
		(tdata / name).write_bytes(b"key")
	return root


def copy_keys_root(source, root, accounts=(0, 1, 2)):
	golden = root / workspace.PORTABLE_GOLDEN
	shutil.copytree(source / workspace.PORTABLE_GOLDEN, golden)
	keep_accounts(golden / "tdata", accounts)
	return root


def mark_live_copy(root, accounts=(0, 1, 2), tag=None):
	live = root / workspace.PORTABLE_LIVE
	shutil.copytree(root / workspace.PORTABLE_GOLDEN, live)
	(live / workspace.PORTABLE_MARKER).write_text("1\n", encoding="utf-8")
	keep_accounts(live / "tdata", accounts)
	if tag is not None:
		(live / "tdata" / "usertag").write_bytes(tag)
	return live


def write_hold_client(path, script, record, seconds, *releases):
	return write_python_client(
		path, str(script), str(record), str(seconds),
		os.pathsep.join(str(release) for release in releases),
	)


def read_time(record, suffix):
	return float(Path(f"{record}{suffix}").read_text(encoding="utf-8"))


def wait_until(test, ready, what):
	deadline = time.monotonic() + HOST_LOAD_FIXTURE_TIMEOUT
	while not ready():
		if time.monotonic() > deadline:
			test.fail(f"{what} never happened")
		time.sleep(0.02)


def start_test_run(test, exe, run_dir, ai_root, portable_root=None):
	ai_root.mkdir(parents=True, exist_ok=True)
	argv = [
		sys.executable, "-B", workspace.__file__, "test-run",
		"--exe", str(exe), "--run-dir", str(run_dir),
		"--deadline", "60", "--quiet", "30",
	]
	if portable_root is not None:
		argv += ["--portable-root", str(portable_root)]
	output = Path(f"{run_dir}.out")
	errors = Path(f"{run_dir}.err")
	environment = dict(os.environ, AI_TDESKTOP_ROOT=str(ai_root), PYTHONUTF8="1")
	with output.open("wb") as stdout, errors.open("wb") as stderr:
		process = subprocess.Popen(
			argv, stdout=stdout, stderr=stderr, env=environment,
		)

	def close():
		if process.poll() is None:
			process.kill()
		process.wait()

	test.addCleanup(close)
	return SimpleNamespace(process=process, output=output, errors=errors)


def run_errors(run):
	return run.errors.read_text(encoding="utf-8", errors="replace")


def finish_test_run(test, run):
	code = run.process.wait(timeout=180)
	test.assertEqual(code, 0, run_errors(run))
	output = run.output.read_text(encoding="utf-8")
	test.assertTrue(output.startswith("{"), output)
	return json.loads(output), run_errors(run)


def process_row(pid, executable, *arguments, command_line=None):
	return {
		"arguments": list(arguments),
		"command_line": (
			subprocess.list2cmdline(arguments) if command_line is None else command_line
		),
		"executable": str(executable),
		"pid": pid,
	}


class AccountKeysTest(unittest.TestCase):
	def setUp(self):
		self.root = Path(tempfile.mkdtemp(prefix="account-keys-")).resolve()
		self.addCleanup(shutil.rmtree, self.root, ignore_errors=True)
		home = self.root / "home"
		home.mkdir()
		patcher = mock.patch.dict(
			os.environ, {"HOME": str(home), "LOCALAPPDATA": str(home)},
		)
		patcher.start()
		self.addCleanup(patcher.stop)
		self.script = self.root / "hold.py"
		self.script.write_text(HOLD_CLIENT_SCRIPT, encoding="utf-8")

	def test_copies_of_one_golden_take_turns(self):
		first = make_keys_root(self.root / "first")
		second = copy_keys_root(first, self.root / "second")
		third = copy_keys_root(first, self.root / "third")
		rec_a, rec_b, rec_c = (self.root / name for name in "abc")
		release = self.root / "release"
		exe_a = write_hold_client(
			first / "Telegram", self.script, rec_a, 60, f"{rec_b}.start", release,
		)
		exe_b = write_hold_client(
			self.root / "b-bin" / "Telegram", self.script, rec_b, 1,
		)
		exe_c = write_hold_client(third / "Telegram", self.script, rec_c, 0)
		run_a = start_test_run(self, exe_a, self.root / "run-a", self.root / "ai-a")
		wait_until(self, Path(f"{rec_a}.start").exists, "client A's start")
		run_b = start_test_run(
			self, exe_b, self.root / "run-b", self.root / "ai-b", second,
		)
		wait_until(
			self,
			lambda: Path(f"{rec_b}.start").exists()
			or "test-run: waiting for pid" in run_errors(run_b),
			"test-run B's launch or wait",
		)
		run_c = start_test_run(self, exe_c, self.root / "run-c", self.root / "ai-c")
		wait_until(
			self,
			lambda: Path(f"{rec_c}.start").exists()
			or "test-run: waiting for pid" in run_errors(run_c),
			"test-run C's launch or wait",
		)
		release.write_text("", encoding="utf-8")
		report_a, _ = finish_test_run(self, run_a)
		report_b, errors_b = finish_test_run(self, run_b)
		report_c, _ = finish_test_run(self, run_c)
		self.assertGreaterEqual(
			read_time(rec_b, ".start"), read_time(rec_a, ".end"),
		)
		self.assertGreaterEqual(
			read_time(rec_c, ".start"), read_time(rec_b, ".end"),
		)
		self.assertIsNone(report_a["account_keys_wait"])
		self.assertEqual(report_b["account_keys_wait"]["waited_for"], [{
			"exe": str(exe_a),
			"folder": str(first / workspace.PORTABLE_GOLDEN),
			"pid": run_a.process.pid,
			"reason": TEST_RUN_TURN,
		}])
		self.assertIsNone(report_b["account_keys_wait"]["refused"])
		self.assertIs(report_b["test_complete"], True)
		self.assertIn(f"test-run: waiting for pid {run_a.process.pid}", errors_b)
		waited = report_c["account_keys_wait"]["waited_for"]
		self.assertIn(
			(run_b.process.pid, NEXT_TURN),
			[(holder["pid"], holder["reason"]) for holder in waited],
		)
		self.assertEqual(
			{holder["pid"] for holder in waited},
			{run_a.process.pid, run_b.process.pid},
		)
		self.assertIs(report_c["test_complete"], True)
		self.assertIsNone(workspace.held_record(
			workspace.account_keys_state() / "next-turn.json"
		))

	def test_a_waiting_runs_next_turn_alone_holds_the_keys(self):
		own = make_keys_root(self.root / "own")
		other = copy_keys_root(own, self.root / "other")
		exe = own / "Telegram"
		ticket = {
			"exe": str(other / "Telegram"),
			"folder": str(other / workspace.PORTABLE_GOLDEN),
			"pid": 424242,
		}
		next_turn = workspace.hold_record(
			workspace.account_keys_state() / "next-turn.json", ticket,
		)
		self.addCleanup(next_turn.close)
		table = [process_row(os.getpid(), sys.executable, "python")]
		with (
			mock.patch.object(workspace, "process_records", return_value=table),
			mock.patch.object(workspace, "ACCOUNT_KEYS_WAIT_MAX", 0.3),
			mock.patch.object(workspace, "ACCOUNT_KEYS_POLL_INTERVAL", 0.1),
			contextlib.redirect_stderr(io.StringIO()),
		):
			claim, wait = workspace.account_keys_turn(own, exe)
			self.assertIsNone(claim)
			self.assertEqual(wait["waited_for"], [{**ticket, "reason": NEXT_TURN}])
			next_turn.close()
			claim, wait = workspace.account_keys_turn(own, exe)
		claim.close()
		self.assertIsNone(wait)

	def test_a_claim_holds_the_keys_before_its_client_starts(self):
		first = make_keys_root(self.root / "first")
		second = copy_keys_root(first, self.root / "second")
		rec_a, rec_b = self.root / "a", self.root / "b"
		exe_a = write_hold_client(first / "Telegram", self.script, rec_a, 1)
		exe_b = write_hold_client(
			self.root / "b-bin" / "Telegram", self.script, rec_b, 0,
		)
		real_setup = workspace.setup_test_account
		seen = {}

		def setup(portable):
			seen["run"] = start_test_run(
				self, exe_b, self.root / "run-b", self.root / "ai-b", second,
			)
			wait_until(
				self,
				lambda: "test-run: waiting for pid" in run_errors(seen["run"]),
				"test-run B's wait",
			)
			seen["client"] = Path(f"{rec_a}.start").exists()
			return real_setup(portable)

		with mock.patch.object(workspace, "setup_test_account", side_effect=setup):
			report_a = run_test_run(exe_a, self.root / "run-a")
		report_b, _ = finish_test_run(self, seen["run"])
		self.assertIs(seen["client"], False)
		self.assertGreaterEqual(
			read_time(rec_b, ".start"), read_time(rec_a, ".end"),
		)
		self.assertEqual(
			[
				(holder["pid"], holder["reason"])
				for holder in report_b["account_keys_wait"]["waited_for"]
			],
			[(os.getpid(), TEST_RUN_TURN)],
		)
		self.assertIsNone(report_a["account_keys_wait"])
		self.assertIs(report_b["test_complete"], True)

	def test_other_account_keys_run_together(self):
		source = make_keys_root(self.root / "source")
		marked = copy_keys_root(source, self.root / "marked")
		mark_live_copy(marked, accounts=(0,))
		for name, first, second in (
			(
				"separate golden",
				make_keys_root(self.root / "one"),
				make_keys_root(self.root / "two"),
			),
			(
				"pruned to another account",
				copy_keys_root(source, self.root / "zero", (0,)),
				copy_keys_root(source, self.root / "first", (1,)),
			),
			(
				"marked pruned live beside a full golden",
				marked,
				copy_keys_root(source, self.root / "second", (1,)),
			),
		):
			with self.subTest(name):
				base = self.root / name
				base.mkdir()
				rec_a, rec_b = base / "a", base / "b"
				exe_a = write_hold_client(
					first / "Telegram", self.script, rec_a, 20, f"{rec_b}.start",
				)
				exe_b = write_hold_client(
					base / "b-bin" / "Telegram", self.script, rec_b, 0,
				)
				run_a = start_test_run(self, exe_a, base / "run-a", base / "ai-a")
				wait_until(self, Path(f"{rec_a}.start").exists, "client A's start")
				run_b = start_test_run(
					self, exe_b, base / "run-b", base / "ai-b", second,
				)
				report_a, _ = finish_test_run(self, run_a)
				report_b, _ = finish_test_run(self, run_b)
				self.assertLess(read_time(rec_b, ".start"), read_time(rec_a, ".end"))
				self.assertIsNone(report_a["account_keys_wait"])
				self.assertIsNone(report_b["account_keys_wait"])

	def test_waits_out_a_client_it_did_not_start_past_a_killed_waiter(self):
		source = make_keys_root(self.root / "source")
		own = copy_keys_root(source, self.root / "own")
		other = copy_keys_root(source, self.root / "other root")
		live = mark_live_copy(other, tag=b"\x02" + os.urandom(7))
		rec_x, rec_o = self.root / "x", self.root / "o"
		release = self.root / "release"
		foreign = owned_process(self, [
			sys.executable, "-I", str(self.script), str(rec_x), "60",
			str(release), "-workdir", str(live),
		])
		wait_until(self, Path(f"{rec_x}.start").exists, "the foreign client's start")
		exe = write_hold_client(own / "Telegram", self.script, rec_o, 0)
		waiter = start_test_run(
			self, exe, self.root / "run-waiter", self.root / "ai-waiter",
		)
		wait_until(
			self,
			lambda: f"waiting for pid {foreign.pid}" in run_errors(waiter),
			"the waiter's wait",
		)
		next_turn = workspace.account_keys_state() / "next-turn.json"
		self.assertEqual(
			workspace.held_record(next_turn)["pid"], waiter.process.pid,
		)
		waiter.process.kill()
		waiter.process.wait()
		real_records = workspace.process_records

		def records():
			table = real_records()
			release.write_text("", encoding="utf-8")
			return table

		errors = io.StringIO()
		with (
			mock.patch.object(workspace, "process_records", side_effect=records),
			mock.patch.object(workspace, "ACCOUNT_KEYS_POLL_INTERVAL", 0.2),
			contextlib.redirect_stderr(errors),
		):
			report = run_test_run(exe, self.root / "run")
		self.assertEqual(foreign.wait(timeout=60), 0)
		self.assertGreaterEqual(
			read_time(rec_o, ".start"), read_time(rec_x, ".end"),
		)
		self.assertEqual(
			[
				(holder["pid"], holder["folder"], holder["reason"])
				for holder in report["account_keys_wait"]["waited_for"]
			],
			[(foreign.pid, str(live), CLIENT_KEYS)],
		)
		self.assertIn(f"test-run: waiting for pid {foreign.pid}", errors.getvalue())
		self.assertIs(report["test_complete"], True)

	def test_refuses_before_setup_and_names_the_holders(self):
		own = make_keys_root(self.root / "own")
		holder_live = self.root / "holder" / workspace.PORTABLE_LIVE
		shutil.copytree(own / workspace.PORTABLE_GOLDEN, holder_live)
		batch_live = self.root / "batch" / workspace.PORTABLE_LIVE
		shutil.copytree(own / workspace.PORTABLE_GOLDEN, batch_live)
		batch = batch_live.parent / "Telegram.cmd"
		rec = self.root / "o"
		exe = write_hold_client(own / "Telegram", self.script, rec, 0)
		live = own / workspace.PORTABLE_LIVE
		other = self.root / "other" / "Telegram.exe"
		table = [
			process_row(os.getpid(), sys.executable, "python"),
			process_row(424242, "", "Telegram.exe", "-workdir", str(holder_live)),
			process_row(434343, exe, str(exe), "-workdir", str(holder_live)),
			process_row(
				444444, other, str(other), "-workdir", str(live), "--", "tg://resolve",
			),
			process_row(454545, other, str(other), "-workdir", "tdata-copy"),
			process_row(
				464646, self.root / "cmd.exe", str(batch), "-testagent", "-noupdate",
			),
		]
		for name, records, expected in (
			("held past the bound", table, [
				(424242, None, str(holder_live), CLIENT_KEYS),
				(444444, str(other), str(live), "a client uses this run's live folder"),
				(454545, str(other), "tdata-copy", UNREAD),
				(464646, str(batch), str(batch_live), CLIENT_KEYS),
			]),
			("unreadable table", [], []),
		):
			with self.subTest(name):
				errors = io.StringIO()
				with (
					mock.patch.object(
						workspace, "process_records", return_value=records,
					),
					mock.patch.object(workspace, "setup_test_account") as setup,
					mock.patch.object(
						workspace, "kill_processes_with_executable",
					) as kill,
					mock.patch.object(workspace.subprocess, "Popen") as popen,
					mock.patch.object(workspace, "ACCOUNT_KEYS_WAIT_MAX", 0.5),
					mock.patch.object(workspace, "ACCOUNT_KEYS_POLL_INTERVAL", 0.1),
					contextlib.redirect_stderr(errors),
				):
					report = run_test_run(exe, self.root / name / "run")
				setup.assert_not_called()
				kill.assert_not_called()
				popen.assert_not_called()
				self.assertFalse(live.exists())
				self.assertFalse(Path(f"{rec}.start").exists())
				self.assertEqual(
					(report["outcome"], report["verdict_hint"], report["test_complete"]),
					("not-launched", "not-launched", False),
				)
				wait = report["account_keys_wait"]
				self.assertEqual(
					[
						(holder["pid"], holder["exe"], holder["folder"], holder["reason"])
						for holder in wait["waited_for"]
					],
					expected,
				)
				for pid, client, folder, _ in expected:
					self.assertIn(
						f"test-run: waiting for pid {pid} ({client} on {folder})",
						errors.getvalue(),
					)
				self.assertIn(
					"process table" if not records else "still held",
					wait["refused"],
				)
				self.assertIsNone(workspace.held_record(
					workspace.account_keys_state() / "next-turn.json"
				))

	@needs_macos
	def test_ends_a_client_left_running_from_the_hidden_copy(self):
		bundle, exe = make_signed_bundle(make_keys_root(self.root / "own"))
		copy = workspace.hidden_launch_bundle(bundle)
		launcher = write_argv_recording_exe(self.root / "open")
		sleeper = owned_process(
			self, [str(copy / "Contents" / "MacOS" / "Telegram"), "60"],
		)
		with (
			mock.patch.object(workspace, "MACOS_OPEN_TOOL", str(launcher)),
			mock.patch.object(workspace, "ACCOUNT_KEYS_WAIT_MAX", 0.5),
			mock.patch.object(workspace, "ACCOUNT_KEYS_POLL_INTERVAL", 0.1),
			contextlib.redirect_stderr(io.StringIO()),
		):
			report = run_test_run(exe, self.root / "run")
		self.assertIsNone(report["account_keys_wait"])
		self.assertEqual(report["stragglers_killed"], [sleeper.pid])
		self.assertEqual(sleeper.wait(timeout=60), -signal.SIGKILL)
		self.assertEqual(report["verdict_hint"], "complete")

	def test_names_only_clients_it_cannot_read_and_sees_macos_launches(self):
		source = make_keys_root(self.root / "source")
		ours = workspace.account_keys(source / workspace.PORTABLE_GOLDEN)
		other = copy_keys_root(source, self.root / "slot.app checkout")
		other_live = mark_live_copy(other)
		side_live = mark_live_copy(copy_keys_root(source, other / "side - calls"))
		args_live = mark_live_copy(
			copy_keys_root(source, other / "side --args -testagent -noupdate"),
		)
		bundle = self.root / "own" / "Telegram.app"
		exe = bundle / "Contents" / "MacOS" / "Telegram"
		launched = workspace.client_executables(exe)[-1]
		ambiguous = self.root / "ambiguous"
		telegram = self.root / "bin" / "Telegram"
		network = Path("//server/share") / workspace.PORTABLE_LIVE
		dotted = other / ".." / other.name / workspace.PORTABLE_LIVE
		editor = (
			f"{workspace.MACOS_OPEN_TOOL} -g -n -W -a"
			f" {Path(self.root.anchor, 'System', 'Applications', 'TextEdit.app')}"
			" --stdout /tmp/editor.stdout --stderr /tmp/editor.stderr"
		)
		ordinary = Path(workspace.MACOS_OPEN_TOOL).parent / workspace.PORTABLE_LIVE

		def opened(pid, app, run="/r", tail=""):
			command_line = (
				f"{workspace.MACOS_OPEN_TOOL} -g -n -W -a {app}"
				f" --stdout {run}/app_stdout.txt --stderr {run}/app_stderr.txt"
				f" --args -testagent -noupdate{tail}"
			)
			workdir = workspace.WORKDIR_IN_PS.search(
				command_line.removeprefix(workspace.MACOS_OPEN_TOOL)
			)
			return process_row(
				pid, workspace.MACOS_OPEN_TOOL, "",
				*(("-workdir", workdir[1]) if workdir else ()),
				command_line=command_line,
			)

		table = [
			process_row(os.getpid(), sys.executable, "python"),
			*(
				process_row(pid, telegram, str(telegram), "-workdir", str(folder))
				for pid, folder in ((424242, network), (434343, "copy"), (444444, dotted))
			),
			*(
				process_row(pid, sys.executable, "python", "-workdir", str(folder))
				for pid, folder in ((454545, network), (464646, dotted))
			),
			process_row(474747, r"\\?\C:\Windows\system32\svchost.exe", "svchost.exe"),
			process_row(484848, "//server/share/Telegram.exe", "Telegram"),
			opened(494949, bundle),
			opened(494950, workspace.app_bundle_of(launched)),
			process_row(494951, launched, str(launched), "-testagent", "-noupdate"),
			opened(505050, other / "Telegram.app"),
			opened(505051, workspace.hidden_copy_of(other / "Telegram.app")),
			opened(
				525252, other / "Telegram.app", "/runs/capture -workdir /logs/job",
				f" -workdir {other_live}",
			),
			opened(535353, other / "Telegram.app", tail=f" -workdir {side_live}"),
			opened(545454, other / "Telegram.app", tail=f" -workdir {args_live}"),
			opened(
				555555, ambiguous / "Telegram.app",
				"/runs/plain/app_stdout.txt --stderr /runs/plain/app_stderr.txt"
				f" --args -testagent -noupdate -workdir {ambiguous / 'decoy'}",
				f" -workdir {ambiguous / workspace.PORTABLE_LIVE}",
			),
			process_row(565656, workspace.MACOS_OPEN_TOOL, "", command_line=editor),
		]
		touched = []
		real_lstat = os.lstat

		def lstat(path):
			touched.append(Path(path))
			return real_lstat(path)

		with (
			mock.patch.object(workspace, "process_records", return_value=table),
			mock.patch.object(workspace.os, "lstat", side_effect=lstat),
		):
			holders = workspace.account_keys_clients(
				ours, exe, bundle.parent / workspace.PORTABLE_LIVE,
			)
		self.assertIn(other_live / "tdata", touched)
		for path in touched:
			self.assertTrue(
				path in (other, *other.parents, ordinary, *ordinary.parents)
				or other in path.parents,
				path,
			)
		self.assertEqual(
			[(holder["pid"], holder["folder"], holder["reason"]) for holder in holders],
			[
				(424242, str(network), UNREAD),
				(434343, "copy", UNREAD),
				(444444, str(dotted), UNREAD),
				(505050, str(other_live), CLIENT_KEYS),
				(505051, str(other_live), CLIENT_KEYS),
				(525252, str(other_live), CLIENT_KEYS),
				(535353, str(side_live), CLIENT_KEYS),
				(545454, str(args_live), CLIENT_KEYS),
				(555555, None, "a client launch's workdir cannot be read"),
			],
		)
		self.assertEqual(holders[-1]["exe"], str(ambiguous / "Telegram.app"))
		for command_line in (
			f"{workspace.MACOS_OPEN_TOOL} -W -a ./Editor.app",
			f"{workspace.MACOS_OPEN_TOOL} -g -n -W -a Telegram.app --stdout /r/out.txt",
			editor,
		):
			self.assertIsNone(workspace.launcher_bundle(process_row(
				515151, workspace.MACOS_OPEN_TOOL, command_line=command_line,
			)))

	@needs_windows
	def test_never_reads_through_a_remote_drive_or_a_link(self):
		source = make_keys_root(self.root / "source")
		own = copy_keys_root(source, self.root / "own", (0,))
		ours = workspace.account_keys(own / workspace.PORTABLE_GOLDEN)
		other_tag = b"\x02" + os.urandom(7)
		linked_tdata = mark_live_copy(copy_keys_root(source, self.root / "linked tdata"))
		linked_golden = mark_live_copy(
			copy_keys_root(source, self.root / "linked golden"), tag=other_tag,
		)
		disjoint = mark_live_copy(
			copy_keys_root(source, self.root / "disjoint"), (1,), other_tag,
		)
		denied = mark_live_copy(
			copy_keys_root(source, self.root / "denied"), tag=other_tag,
		)
		batch = mark_live_copy(copy_keys_root(source, self.root / "batch root"))
		leaf = self.root / "leaf"
		leaf.mkdir()
		alias = self.root / "alias"
		mapped = Path("Z:/share")
		live = workspace.PORTABLE_LIVE
		links = {
			linked_tdata / "tdata",
			linked_golden.parent / workspace.PORTABLE_GOLDEN,
			disjoint.parent / workspace.PORTABLE_GOLDEN,
			leaf / live,
			alias,
		}
		real_lstat = os.lstat

		def lstat(path):
			path = Path(path)
			self.assertNotEqual(path.drive, mapped.drive)
			self.assertFalse(links.intersection(path.parents), path)
			if path in links:
				return SimpleNamespace(
					st_file_attributes=stat.FILE_ATTRIBUTE_REPARSE_POINT,
				)
			return real_lstat(path)

		real_open = Path.open

		def open_file(path, *args, **kwargs):
			if path == denied.parent / workspace.PORTABLE_GOLDEN / "tdata" / "usertag":
				raise PermissionError(path)
			return real_open(path, *args, **kwargs)

		client = self.root / "bin" / "Telegram.exe"
		cmd = r"C:\WINDOWS\system32\cmd.exe"
		wrapper = rf'{cmd} /c ""{batch.parent / "Telegram.cmd"}" -testagent -noupdate"'

		def named(pid, folder, executable=client):
			return process_row(
				pid, executable, str(executable), "-workdir", str(folder),
			)

		table = [
			process_row(os.getpid(), sys.executable, "python"),
			named(424242, linked_tdata),
			named(434343, linked_golden),
			named(444444, disjoint),
			named(454545, linked_tdata, sys.executable),
			process_row(464646, leaf / "Telegram.exe", "Telegram.exe"),
			process_row(474747, alias / "bin" / "Telegram.exe", "Telegram.exe"),
			named(484848, alias / "bin" / live),
			named(494949, mapped / live),
			process_row(505050, mapped / "Telegram.exe", "Telegram.exe"),
			named(515151, denied),
			process_row(
				525252, leaf / "CopiedClient.exe", "CopiedClient.exe", "-testagent",
				"-noupdate",
			),
			process_row(
				535353, cmd, *workspace.windows_arguments(wrapper), command_line=wrapper,
			),
		]
		with (
			mock.patch.object(workspace, "process_records", return_value=table),
			mock.patch.object(
				ctypes.windll.kernel32, "GetDriveTypeW",
				side_effect=lambda root: 4 if root == mapped.anchor else 3,
			),
			mock.patch.object(workspace.os, "lstat", side_effect=lstat),
			mock.patch.object(
				workspace.Path, "open", autospec=True, side_effect=open_file,
			),
			mock.patch.object(workspace.os, "listdir", wraps=os.listdir) as listdir,
			mock.patch.object(
				workspace, "installation_tag", wraps=workspace.installation_tag,
			) as tags,
		):
			holders = workspace.account_keys_clients(
				ours, own / "Telegram.exe", own / live,
			)
		self.assertEqual(listdir.call_args_list, [
			mock.call(folder / "tdata")
			for folder in (linked_golden, disjoint, denied, batch)
		])
		self.assertEqual(tags.call_args_list, [
			mock.call(folder)
			for folder in (
				linked_golden, denied, denied.parent / workspace.PORTABLE_GOLDEN, batch,
			)
		])
		self.assertEqual(
			[(holder["pid"], holder["folder"], holder["reason"]) for holder in holders],
			[
				(424242, str(linked_tdata), UNREAD),
				(434343, str(linked_golden), UNREAD),
				(464646, str(leaf / live), UNREAD),
				(484848, str(alias / "bin" / live), UNREAD),
				(494949, str(mapped / live), UNREAD),
				(515151, str(denied), UNREAD),
				(525252, str(leaf / live), UNREAD),
				(535353, str(batch), CLIENT_KEYS),
			],
		)
		self.assertEqual(holders[-1]["exe"], str(batch.parent / "Telegram.cmd"))

	@needs_windows
	def test_splits_windows_command_lines_as_the_client_does(self):
		batch = r"C:\WINDOWS\system32\cmd.exe /c "
		for command_line, workdir in (
			(
				r'"C:\T\bin -- edition\Telegram.exe" -testagent -workdir C:\T\a'
				r" -workdir C:\T\b -- -workdir C:\T\x",
				r"C:\T\b",
			),
			(r"C:\T\Telegram.exe -testagent -- -workdir C:\T\x", None),
			(r'C:\T\Telegram.exe -key -workdir -workdir "C:\T\a b"', r"C:\T\a b"),
			(
				batch + r'""C:\T\bin -- edition\Telegram.cmd" -testagent -noupdate'
				r' -workdir "C:\T\root x\TelegramForcePortable""',
				r"C:\T\root x\TelegramForcePortable",
			),
			(
				batch + r'"C:\T\Telegram.cmd -testagent'
				r' -workdir C:\T\root\TelegramForcePortable"',
				r"C:\T\root\TelegramForcePortable",
			),
			(r"workspace.py test-run --portable-root C:/r --workdir C:/x", None),
		):
			with self.subTest(command_line):
				self.assertEqual(
					workspace.effective_workdir(
						workspace.windows_arguments(command_line)
					),
					workdir,
				)

	@needs_windows
	def test_windows_process_records_keep_a_non_ascii_workdir(self):
		workdir = self.root / "caf\u00e9 \u0436" / workspace.PORTABLE_LIVE
		code = (
			"import json, os, sys; sys.path.insert(0, sys.argv[1]); "
			"import workspace; print(json.dumps([sys.flags.utf8_mode, ["
			"workspace.effective_workdir(record['arguments']) "
			"for record in workspace.process_records() "
			"if record['pid'] == os.getpid()]]))"
		)
		result = subprocess.run(
			[
				sys.executable, "-X", "utf8=0", "-B", "-c", code,
				str(Path(workspace.__file__).parent), "-workdir", str(workdir),
			],
			stdout=subprocess.PIPE,
			stderr=subprocess.PIPE,
			text=True,
			timeout=HOST_LOAD_FIXTURE_TIMEOUT,
		)
		self.assertEqual(result.returncode, 0, result.stderr)
		self.assertEqual(json.loads(result.stdout), [0, [str(workdir)]])

	def test_reads_account_keys_and_client_arguments(self):
		def stem(name):
			value = int.from_bytes(hashlib.md5(name.encode()).digest()[:8], "little")
			return "".join(
				"0123456789ABCDEF"[value >> shift & 15] for shift in range(0, 64, 4)
			)

		names = ("data", *(f"data#{index}" for index in range(2, 7)))
		self.assertEqual(workspace.ACCOUNT_KEY_STEMS, tuple(map(stem, names)))
		self.assertEqual(
			tuple(name[:-1] for name in ACCOUNT_KEY_NAMES),
			workspace.ACCOUNT_KEY_STEMS[:3],
		)

		source = make_keys_root(self.root / "source")
		golden = source / workspace.PORTABLE_GOLDEN
		ours = workspace.account_keys(golden)

		def legacy_names(tdata):
			for index, name in enumerate(ACCOUNT_KEY_NAMES):
				(tdata / name).rename(tdata / (name[:-1] + "01"[index % 2]))

		for name, change, shared in (
			("copy", lambda tdata: None, True),
			("no tag", lambda tdata: (tdata / "usertag").unlink(), True),
			("zero tag", lambda tdata: (tdata / "usertag").write_bytes(bytes(8)), True),
			("short tag", lambda tdata: (tdata / "usertag").write_bytes(b"\x01"), True),
			("legacy names", legacy_names, True),
			("other tag", lambda tdata: (tdata / "usertag").write_bytes(b"\x03" * 8), False),
			("no account", lambda tdata: keep_accounts(tdata, ()), False),
		):
			with self.subTest(name):
				folder = self.root / name / workspace.PORTABLE_GOLDEN
				shutil.copytree(golden, folder)
				change(folder / "tdata")
				self.assertIs(
					workspace.account_keys_shared(ours, workspace.account_keys(folder)),
					shared,
				)
		self.assertIsNone(
			workspace.account_keys(self.root / "no account" / workspace.PORTABLE_GOLDEN)
		)

		def keys(name, accounts):
			root = copy_keys_root(source, self.root / name, accounts)
			return workspace.account_keys(root / workspace.PORTABLE_GOLDEN)

		self.assertFalse(workspace.account_keys_shared(keys("zero", (0,)), keys("one", (1,))))
		self.assertTrue(workspace.account_keys_shared(
			keys("zero only", (0,)), keys("zero and one", (0, 1)),
		))
		live = mark_live_copy(
			copy_keys_root(source, self.root / "regenerated"),
			tag=b"\x02" + os.urandom(7),
		)
		self.assertTrue(
			workspace.account_keys_shared(ours, workspace.account_keys(live))
		)
		(live / workspace.PORTABLE_MARKER).unlink()
		self.assertFalse(
			workspace.account_keys_shared(ours, workspace.account_keys(live))
		)

		self.assertEqual(workspace.effective_workdir([
			"Telegram", "-workdir", "/a", "-testagent", "-workdir", "/b",
			"-key", "-workdir", "--", "-workdir", "/c",
		]), "/b")
		self.assertIsNone(
			workspace.effective_workdir(["Telegram", "--", "-workdir", "/c"])
		)

		telegram = "/Apps/Tele -workdir gram.app/Contents/MacOS/Telegram"
		launch = (
			f"{workspace.MACOS_OPEN_TOOL} -g -n -W -a /Apps/slot.app x/Telegram.app"
			" --stdout /r/out.txt --stderr /r/err.txt --args -testagent"
			" -workdir /p/TelegramForcePortable"
		)
		outputs = {
			"comm=": f"   10 {telegram}\n   11 zsh\n   12 {workspace.MACOS_OPEN_TOOL}\n",
			"args=": (
				f"   10 {telegram} -testagent -workdir /r/TelegramForcePortable\n"
				f"   11 -zsh\n   12 {launch}\n"
			),
		}
		linux = {
			"/proc/10/exe": "/opt/t/Telegram",
			"/proc/10/cmdline": (
				b"/opt/t/Telegram\0-workdir\0/r/a\0-workdir\0/r/b -- c\0"
				b"--\0-workdir\0/r/d\0"
			),
		}
		failing = set()

		def run(argv, **kwargs):
			return SimpleNamespace(
				returncode=int(argv[-1] in failing),
				stdout=outputs[argv[-1]],
				stderr="",
			)

		def proc(path):
			name = str(path).replace("\\", "/")
			if name not in linux:
				raise PermissionError(name)
			return linux[name]

		def workdirs(platform):
			with (
				mock.patch.object(workspace.sys, "platform", platform),
				mock.patch.object(workspace.subprocess, "run", side_effect=run),
				mock.patch.object(workspace.os, "readlink", side_effect=proc),
				mock.patch.object(
					workspace.Path, "read_bytes", autospec=True, side_effect=proc,
				),
			):
				return {
					record["pid"]: (
						record["executable"],
						workspace.effective_workdir(record["arguments"]),
					)
					for record in workspace.process_records()
				}

		self.assertEqual(workdirs("darwin"), {
			10: (telegram, "/r/TelegramForcePortable"),
			11: ("", None),
			12: (workspace.MACOS_OPEN_TOOL, "/p/TelegramForcePortable"),
		})
		self.assertEqual(workdirs("linux"), {
			10: ("/opt/t/Telegram", "/r/b -- c"),
			11: ("", None),
			12: (workspace.MACOS_OPEN_TOOL, "/p/TelegramForcePortable"),
		})
		failing.add("args=")
		self.assertEqual(workdirs("darwin"), {})


if __name__ == "__main__":
	unittest.main()
