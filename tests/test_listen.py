"""End-to-end tests for sorting, listening, and learned file moves."""

import os
import stat
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager
from datetime import datetime
from pathlib import Path
from xml.etree import ElementTree


def run(executable, directory, *args, answer=""):
    result = subprocess.run(
        [str(executable), *args],
        cwd=directory,
        input=answer,
        encoding="utf-8",
        capture_output=True,
        check=False,
        timeout=15,
    )
    return result


@contextmanager
def review_prompt(executable, root):
    log = root / "review.log"
    with log.open("wb") as output:
        review = subprocess.Popen([str(executable), "execute"], cwd=root,
                                  stdin=subprocess.PIPE, stdout=output, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 5
            while b"[y/n/q]" not in log.read_bytes():
                assert review.poll() is None and time.monotonic() < deadline, log.read_bytes()
                time.sleep(0.02)
            yield review, log
        finally:
            if review.poll() is None:
                review.kill()
            review.communicate()


def train_for_review(executable, root, inbox_name, archive_name, prefix):
    inbox = root / inbox_name
    archive = root / archive_name
    inbox.mkdir()
    archive.mkdir()
    for i in (1, 2):
        (inbox / f"{prefix}-{i}.txt").write_text("x" * i)
    result = run(executable, root, "listen", "--once")
    assert result.returncode == 0, result.stdout + result.stderr
    for file in inbox.iterdir():
        file.rename(archive / file.name)
    result = run(executable, root, "listen", "--once")
    assert result.returncode == 0 and "Learned 2 moves." in result.stdout, result.stdout + result.stderr
    source = inbox / f"{prefix}-3.txt"
    source.write_text("third")
    return source, archive / source.name


def main():
    executable = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        inbox = root / "Inbox"
        docs = root / "Documents"
        inbox.mkdir()
        docs.mkdir()
        (root / "root.txt").write_text("ignored")
        for name in ("one.txt", "two.txt"):
            (inbox / name).write_text(name)
        (docs / "change.txt").write_text("before")
        (docs / "delete.txt").write_text("remove")

        result = run(executable, root, "listen", "--once")
        assert result.returncode == 0, result.stderr + result.stdout
        state = (root / ".clean" / "state.txt").read_text()
        assert "Inbox/one.txt" in state
        assert "root.txt" not in state

        for name in ("one.txt", "two.txt"):
            (inbox / name).rename(docs / name)
        (docs / "change.txt").write_text("after modification")
        (docs / "delete.txt").unlink()
        (docs / "added.bin").write_text("new")
        result = run(executable, root, "listen", "--once")
        assert result.returncode == 0, result.stderr + result.stdout
        assert "Learned 2 moves" in result.stdout

        assert run(executable, root, "execute", "--auto").returncode != 0

        (inbox / "reject.txt").write_text("reject")
        result = run(executable, root, "execute", answer="n\n")
        assert result.returncode == 0, result.stderr + result.stdout
        assert (inbox / "reject.txt").exists()

        for name in ("approve1.txt", "approve2.txt", "approve3.txt"):
            (inbox / name).write_text(name)
        result = run(executable, root, "execute", answer="y\ny\ny\n")
        assert result.returncode == 0, result.stderr + result.stdout
        for name in ("approve1.txt", "approve2.txt", "approve3.txt"):
            assert (docs / name).exists()
        assert (inbox / "reject.txt").exists()

        (inbox / "auto.txt").write_text("auto")
        result = run(executable, root, "execute", "--auto")
        assert result.returncode == 0, result.stderr + result.stdout
        assert (docs / "auto.txt").exists()
        assert "Accepted: 3, rejected: 1." in result.stdout
        assert 'A "Inbox/auto.txt"' not in (root / ".clean" / "state.txt").read_text()

        (inbox / "collision.txt").write_text("source")
        (docs / "collision.txt").write_text("target")
        result = run(executable, root, "execute", "--auto")
        assert result.returncode == 0, result.stderr + result.stdout
        assert (inbox / "collision.txt").read_text() == "source"
        assert (docs / "collision.txt").read_text() == "target"

        graph = (root / ".clean" / "graph.svg").read_text()
        assert "<svg" in graph and "Documents" in graph
        for change in ("moved:", "modified:", "deleted:", "added:"):
            assert change in graph
        assert run(executable, root, "sort", "--help").returncode == 0
        assert run(executable, root, "listen", "--interval", "0").returncode != 0

    print("Listener integration test passed")


def test_filename_suggestions(executable):
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        inbox = root / "Inbox"
        inbox.mkdir()
        accounting = root / "Accounting"
        coursework = root / "Coursework"
        accounting.mkdir()
        coursework.mkdir()

        examples = {
            "INVOICE.March,2025.PDF": accounting,
            "invoice_April-2025.pdf": accounting,
            "Lesson Plan (Spring).pdf": coursework,
            "lesson-plan.winter.pdf": coursework,
        }
        for i, name in enumerate(examples):
            (inbox / name).write_text("sample\n" * (i + 1))
        result = run(executable, root, "listen", "--once")
        assert result.returncode == 0, result.stdout + result.stderr
        state = root / ".clean" / "state.txt"
        # The original snapshot format can still be loaded and updated.
        state.write_text(state.read_text().replace("CLEAN2", "CLEAN1", 1))
        for name, folder in examples.items():
            (inbox / name).rename(folder / name)
        result = run(executable, root, "listen", "--once")
        assert "Learned 4 moves." in result.stdout, result.stdout + result.stderr
        assert state.read_text().startswith("CLEAN2")
        state.write_text(state.read_text().replace("CLEAN2", "CLEAN1", 1))

        approvals = {
            "Invoice May2026.PdF": accounting,
            "Invoice June_2026.pdf": accounting,
            "Lesson Plan,Fall.pdf": coursework,
            "Lesson.Plan Summer.pdf": coursework,
        }
        for name in (*approvals, "Unrelated.pdf", "Invoice May.txt"):
            (inbox / name).write_text("new file")
        result = run(executable, root, "execute", answer="y\n" * len(approvals))
        assert result.returncode == 0, result.stdout + result.stderr
        assert result.stdout.count("Reason: Similar filenames") == len(approvals), result.stdout
        for name, folder in approvals.items():
            assert (folder / name).is_file(), result.stdout
        assert (inbox / "Unrelated.pdf").is_file()
        assert (inbox / "Invoice May.txt").is_file()
        assert state.read_text().startswith("CLEAN2")
        assert sum(line.startswith("A ") for line in state.read_text().splitlines()) == 4

        (inbox / "Invoice,July 2026.pdf").write_text("new file")
        (inbox / "Lesson_Plan,Autumn.pdf").write_text("new file")
        result = run(executable, root, "execute", answer="n\nn\n")
        assert result.returncode == 0, result.stdout + result.stderr
        assert result.stdout.count("Reason: Matches approved filename patterns") == 2, result.stdout
        assert 'to "Accounting"? [y/n/q]' in result.stdout
        assert 'to "Coursework"? [y/n/q]' in result.stdout
        assert (inbox / "Invoice,July 2026.pdf").is_file()
        assert (inbox / "Lesson_Plan,Autumn.pdf").is_file()
        assert sum(line.startswith("A ") for line in state.read_text().splitlines()) == 4

        svg = ElementTree.parse(root / ".clean" / "suggestions.svg").getroot()
        labels = list(svg.itertext())
        assert "Cluster 2" in labels
        assert any("Invoice,July 2026.pdf to Accounting: Matches approved" in label for label in labels)
        assert any("Lesson_Plan,Autumn.pdf to Coursework: Matches approved" in label for label in labels)
        result = run(executable, root, "execute")
        assert "Suggested 0, moved 0." in result.stdout, result.stdout

    print("Filename suggestion integration test passed")


def test_concurrent_sort_collisions(executable):
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        payloads = [bytes([i]) for i in range(8)]
        for action in ((), ("--move",)):
            for attempt in range(6):
                source = root / f"source-{len(action)}-{attempt}"
                destination = root / f"destination-{len(action)}-{attempt}"
                for i, payload in enumerate(payloads):
                    folder = source / str(i)
                    folder.mkdir(parents=True)
                    file = folder / "duplicate.txt"
                    file.write_bytes(payload)
                    if os.name == "nt" and not action and attempt % 2:
                        file.chmod(stat.S_IREAD)
                result = run(executable, root, "sort", str(source), str(destination),
                             "--by-type", "--threads", "8", *action)
                assert result.returncode == 0, result.stdout + result.stderr
                assert result.stdout.count("Skipping existing file") == 7, result.stdout
                target = destination / "Documents" / "duplicate.txt"
                remaining = [file.read_bytes() for file in source.rglob("duplicate.txt")]
                if action:
                    assert sorted([*remaining, target.read_bytes()]) == payloads
                else:
                    assert sorted(remaining) == payloads and target.read_bytes() in payloads
                assert list(target.parent.iterdir()) == [target]

    print("Concurrent sort collision tests passed")


def test_sort_options_and_failures(executable):
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        source = root / "受信箱"
        source.mkdir()
        document = source / "請求書.txt"
        document.write_text("example")
        modified = datetime(2001, 5, 15, 12).timestamp()
        os.utime(document, (modified, modified))

        for args in (
            ("missing", "output", "--by-type"),
            (source.name, "output", "--by-type", "--mov"),
            (source.name, "output", "--by-type", "1", "--by-date", "1"),
            (source.name, "output", "--threads", "4typo", "--by-type"),
        ):
            result = run(executable, root, "sort", *args)
            assert result.returncode != 0, result.stdout
            assert document.is_file() and not (root / "output").exists()

        result = run(executable, root, "sort", source.name, "整理済み",
                     "--by-size", "3", "--by-type", "2", "--by-date", "1")
        assert result.returncode == 0, result.stdout + result.stderr
        years = list((root / "整理済み").iterdir())
        assert len(years) == 1
        if hasattr(document.stat(), "st_birthtime"):
            year = datetime.fromtimestamp(document.stat().st_birthtime).year
            assert years[0].name == str(year)
        assert (years[0] / "Documents" / "Small" / document.name).is_file()

        destination = root / "output"
        destination.mkdir()
        category = destination / "Documents"
        category.write_text("blocks category creation")
        result = run(executable, root, "sort", source.name, destination.name, "--by-type", "--move")
        assert result.returncode != 0 and "Error processing" in result.stderr, result.stdout + result.stderr
        assert "completed successfully" not in result.stdout
        assert document.is_file()

        category.unlink()
        (category / document.name).mkdir(parents=True)
        result = run(executable, root, "sort", source.name, destination.name,
                     "--by-type", "--move", "--overwrite")
        assert result.returncode != 0 and "completed successfully" not in result.stdout
        assert document.is_file() and (category / document.name).is_dir()

        result = run(executable, root, "sort", source.name, "links", "--by-type", "--no-copy")
        assert result.returncode == 0, result.stdout + result.stderr
        link = root / "links" / "Documents" / document.name
        if os.name == "nt":
            assert not link.exists()
            # The 76-byte header starts every Windows Shell Link file.
            assert link.with_suffix(".txt.lnk").read_bytes().startswith(b"L\x00\x00\x00")
        else:
            assert link.is_symlink() and link.resolve() == document.resolve()

    print("Sort option, Unicode path, and failure tests passed")


def test_in_place_sort_preserves_metadata(executable):
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        (root / ".git").mkdir()
        head = root / ".git" / "HEAD"
        head.write_bytes(b"ref: refs/heads/main\n")
        (root / "Inbox").mkdir()
        document = root / "Inbox" / "example.txt"
        document.write_text("example")
        git_link = document.parent / ".git"
        git_link.write_text("gitdir: ../.git/worktrees/example")
        result = run(executable, root, "listen", "--once")
        assert result.returncode == 0, result.stdout + result.stderr
        state = root / ".clean" / "state.txt"
        original_state = state.read_bytes()

        result = run(executable, root, "sort", ".", ".", "--by-type", "--move")
        assert result.returncode == 0, result.stdout + result.stderr
        assert (root / "Documents" / document.name).is_file() and not document.exists()
        assert state.read_bytes() == original_state
        assert head.read_bytes() == b"ref: refs/heads/main\n"
        assert git_link.read_text() == "gitdir: ../.git/worktrees/example"

    print("In-place sort metadata test passed")


def test_move_matching_with_shared_metadata(executable):
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        inbox = root / "Inbox"
        archive = root / "Archive"
        inbox.mkdir()
        archive.mkdir()
        for name in ("deleted.txt", "moved.txt", "before.txt", "another.txt"):
            file = inbox / name
            file.write_text("fixture")
            os.utime(file, (1_700_000_000, 1_700_000_000))
        result = run(executable, root, "listen", "--once")
        assert result.returncode == 0, result.stdout + result.stderr
        (inbox / "deleted.txt").unlink()
        (inbox / "another.txt").unlink()
        (inbox / "moved.txt").rename(archive / "moved.txt")
        (inbox / "before.txt").rename(archive / "after.txt")
        result = run(executable, root, "listen", "--once")
        assert result.returncode == 0, result.stdout + result.stderr
        state = (root / ".clean" / "state.txt").read_text(encoding="utf-8")
        observations = [line for line in state.splitlines() if line.startswith("O ")]
        assert len(observations) == 1 and 'O "Inbox/moved.txt"' in observations[0], state
        assert '"deleted" ""' in state and 'C "Archive/after.txt"' in state

    print("Ambiguous move matching test passed")


def test_approval_state_failure_and_retry(executable):
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        source, target = train_for_review(executable, root, "受信箱", "整理済み", "請求書")
        state = root / ".clean" / "state.txt"
        original_state = state.read_bytes()
        temporary_state = state.with_name("state.tmp")

        with review_prompt(executable, root) as (review, log):
            result = run(executable, root, "listen", "--once")
            assert result.returncode != 0 and "Another Clean command" in result.stdout
            review.communicate(input=b"q\n", timeout=5)
            assert review.returncode == 0, log.read_bytes()

        assert source.is_file() and not target.exists() and state.read_bytes() == original_state
        temporary_state.mkdir()

        result = run(executable, root, "execute", answer="y\n")
        assert result.returncode != 0 and "[y/n/q]" in result.stdout, result.stdout + result.stderr
        assert source.is_file() and not target.exists()
        assert state.read_bytes() == original_state
        temporary_state.rmdir()

        if os.name == "nt":
            # This read handle permits loading the state but blocks its replacement.
            with state.open("rb"):
                result = run(executable, root, "execute", answer="y\n")
            assert result.returncode != 0 and "[y/n/q]" in result.stdout, result.stdout + result.stderr
            assert source.is_file() and not target.exists()
            assert state.read_bytes() == original_state and not temporary_state.exists()
            assert not state.with_name("move.pending").exists()

        result = run(executable, root, "execute", answer="y\n")
        assert result.returncode == 0, result.stdout + result.stderr
        assert target.read_text() == "third" and not source.exists()
        assert 'A "受信箱/請求書-3.txt"' in state.read_text(encoding="utf-8")
        ElementTree.parse(state.with_name("graph.svg"))
        ElementTree.parse(state.with_name("suggestions.svg"))

    print("Approval state failure and retry test passed")


def test_stale_approval(executable):
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        source, target = train_for_review(executable, root, "Inbox", "Archive", "invoice")
        state = root / ".clean" / "state.txt"
        original_state = state.read_bytes()
        with review_prompt(executable, root) as (review, log):
            original = source.stat()
            backup = source.rename(root / "original.txt")
            source.write_text("other")
            os.utime(source, ns=(original.st_atime_ns, original.st_mtime_ns))
            review.communicate(input=b"y\n", timeout=5)
            assert review.returncode == 0 and b"Skipped changed file" in log.read_bytes(), log.read_bytes()
        assert source.read_text() == "other" and backup.read_text() == "third"
        assert not target.exists() and state.read_bytes() == original_state

    print("Stale approval test passed")


def test_interrupted_move_recovery(executable):
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        source, target = train_for_review(executable, root, "Inbox", "Archive", "invoice")
        state = root / ".clean" / "state.txt"
        staged = state.with_name("state.tmp")
        pending = state.with_name("move.pending")
        previous_state = state.read_bytes()
        result = run(executable, root, "execute", answer="y\n")
        assert result.returncode == 0 and "moved 1" in result.stdout, result.stdout + result.stderr
        committed_state = state.read_bytes()
        file_info = target.stat()
        # Windows reports a 32-bit volume serial through the file handle used by Clean.
        device = file_info.st_dev & 0xFFFFFFFF if os.name == "nt" else file_info.st_dev
        journal = (f'CLEAN_MOVE1 "{source.relative_to(root).as_posix()}" '
                   f'"{target.relative_to(root).as_posix()}" {device} {file_info.st_ino}\n')

        for interrupted_after_commit in (False, True):
            pending.write_text(journal, encoding="utf-8")
            if not interrupted_after_commit:
                state.write_bytes(previous_state)
                staged.write_bytes(committed_state)
            result = run(executable, root, "listen", "--once")
            assert result.returncode == 0, result.stdout + result.stderr
            assert not source.exists() and target.read_text() == "third"
            assert state.read_bytes() == committed_state
            assert not pending.exists() and not staged.exists()

        # The staged approval must be discarded if the move itself did not happen.
        target.rename(source)
        state.write_bytes(previous_state)
        staged.write_bytes(committed_state)
        pending.write_text(journal, encoding="utf-8")
        result = run(executable, root, "listen", "--once")
        assert result.returncode == 0, result.stdout + result.stderr
        assert source.read_text() == "third" and not target.exists()
        assert 'A "Inbox/invoice-3.txt"' not in state.read_text(encoding="utf-8")
        assert not pending.exists() and not staged.exists()

    print("Interrupted move recovery tests passed")


def test_idle_poll(executable):
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        (root / "Inbox").mkdir()
        (root / "Inbox" / "example.txt").write_text("example")
        result = run(executable, root, "listen", "--once")
        assert result.returncode == 0, result.stdout + result.stderr
        artifacts = [root / ".clean" / name for name in ("state.txt", "graph.svg", "suggestions.svg")]
        timestamp = 1_700_000_000_000_000_000
        for file in artifacts:
            os.utime(file, ns=(timestamp, timestamp))
        result = run(executable, root, "listen", "--once")
        assert result.returncode == 0, result.stdout + result.stderr
        assert all(file.stat().st_mtime_ns == timestamp for file in artifacts)

        artifacts[1].unlink()
        result = run(executable, root, "listen", "--once")
        assert result.returncode == 0, result.stdout + result.stderr
        assert artifacts[0].stat().st_mtime_ns == timestamp
        for graph in artifacts[1:]:
            ElementTree.parse(graph)

    print("Idle poll and missing graph recovery tests passed")


def test_legacy_windows_state_encoding(executable):
    if os.name != "nt":
        return
    name = "café.txt"
    try:
        legacy_name = name.encode("mbcs")
    except UnicodeEncodeError:
        return
    if legacy_name == name.encode("utf-8") or legacy_name.decode("mbcs") != name:
        return
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        inbox = root / "Inbox"
        inbox.mkdir()
        (inbox / name).write_text("example")
        result = run(executable, root, "listen", "--once")
        assert result.returncode == 0, result.stdout + result.stderr
        state = root / ".clean" / "state.txt"
        original = state.read_bytes()
        state.write_bytes(original.replace(name.encode("utf-8"), legacy_name))
        result = run(executable, root, "listen", "--once")
        assert result.returncode == 0, result.stdout + result.stderr
        assert state.read_bytes() == original

    print("Legacy Windows state encoding test passed")


if __name__ == "__main__":
    main()
    executable = Path(sys.argv[1]).resolve()
    test_filename_suggestions(executable)
    test_concurrent_sort_collisions(executable)
    test_sort_options_and_failures(executable)
    test_in_place_sort_preserves_metadata(executable)
    test_move_matching_with_shared_metadata(executable)
    test_approval_state_failure_and_retry(executable)
    test_stale_approval(executable)
    test_interrupted_move_recovery(executable)
    test_idle_poll(executable)
    test_legacy_windows_state_encoding(executable)
