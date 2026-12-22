"""Verify durable deletion independently of UI status; decode the preserved test evidence."""
import json
from pathlib import Path
import sqlite3
import sys

from verify_catalog_recordings import decode
from verify_recording_playback import main as verify_prior_contracts


def main():
    verify_prior_contracts()
    root = Path(sys.argv[1]).resolve()
    deleted = json.loads((root / "delete-final/result.json").read_text())
    assert deleted["passed"] and deleted["session"]["passed"]
    assert deleted["session"]["source_instances"] == 1
    assert deleted["cancel_preserved_file"] and deleted["playback_protected"]
    assert deleted["stale_confirmation_cleared"] and deleted["restart_ready"] == 1
    assert not deleted["camera_opened"] and not deleted["microphone_opened"]
    first, second = deleted["deleted_sample"], deleted["retained_sample"]
    media = root / "delete-final/media"
    assert not (media / first["artifact"]).exists()
    assert (media / second["artifact"]).is_file()
    changed = deleted["changed_rejection"]["catalog"]
    assert changed["delete_phase"] == "Rejected" and changed["delete_reason"] == "identity_changed"
    assert deleted["locked_rejection"]["catalog"]["delete_phase"] == "Rejected"
    completed = deleted["completed"]["catalog"]
    assert completed["delete_phase"] == "Completed" and completed["deleted"] == 1
    assert completed["ready"] == 1 and completed["pending_deletions"] == 0
    assert not list(media.glob(".delete-*"))
    assert not list(media.glob("*.partial"))
    with sqlite3.connect((media / ".recordings.sqlite3").as_uri() + "?mode=ro", uri=True) as db:
        assert db.execute("PRAGMA user_version").fetchone()[0] == 2
        assert db.execute("SELECT name FROM recordings").fetchall() == [(second["artifact"],)]
        assert db.execute("SELECT count(*) FROM recording_deletions").fetchone()[0] == 0
        identity = db.execute("SELECT dev,ino,size,sec,nsec FROM recordings").fetchone()
    actual = (media / second["artifact"]).stat()
    assert identity == (actual.st_dev, actual.st_ino, actual.st_size,
                         *divmod(actual.st_mtime_ns, 10**9))
    probe = json.loads((root / "probe.json").read_text())
    assert probe["ready"] == 1 and probe["pending_deletions"] == 0
    assert probe["latest_artifact"] == second["artifact"]
    result = json.loads((root / "playback-integrity.json").read_text())
    result["files"].append(decode(root / "delete-final/deleted-sample-proof.mp4", first))
    result["files"].append(decode(media / second["artifact"], second))
    result.update({"deletion_passed": True, "schema_version": 2, "deleted_index_absent": True,
                   "pending_journal_rows": 0, "retained_file_identity_matches": True,
                   "deleted_media_proof": "test-only copy made before confirmation; not product recovery"})
    (root / "deletion-integrity.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(result))


if __name__ == "__main__":
    main()
