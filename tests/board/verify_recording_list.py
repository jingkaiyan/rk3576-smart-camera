"""Independently decode saved media and verify the bounded Qt catalog contract."""
import json
from pathlib import Path
import sqlite3
import sys

from verify_catalog_recordings import decode, Gst


def main():
    root = Path(sys.argv[1]).resolve()
    gui = json.loads((root / "gui-final/result.json").read_text())
    catalog = json.loads((root / "catalog-regression/result.json").read_text())
    budget = json.loads((root / "budget-regression/result.json").read_text())
    assert all(item["passed"] for item in (gui, catalog, budget))
    assert gui["session"]["passed"] and gui["session"]["source_instances"] == 1
    assert not gui["camera_opened"] and not gui["microphone_opened"]
    valid = gui["valid"]["catalog"]
    assert valid["ready"] == 2 and valid["recent_limit"] == 20
    rows = valid["recent"]
    assert len(rows) == 2 and all(row["status"] == "Ready" for row in rows)
    assert rows[0]["artifact"] == gui["completed"][1]["artifact"]
    changed = gui["changed"]["catalog"]
    assert changed["ready"] == 0 and changed["missing"] == changed["changed"] == 1
    assert [row["status"] for row in changed["recent"]] == ["Changed", "Missing"]
    assert all(row["status"] == "Ready" for row in gui["restored"]["catalog"]["recent"])
    failed = gui["failed_catalog"]["catalog"]
    assert failed["phase"] == "Error" and not failed["recent"]
    assert (root / "gui-final/broken-index/.recordings.sqlite3").read_text() == "invalid sqlite"

    media = root / "gui-final/media"
    with sqlite3.connect((media / ".recordings.sqlite3").as_uri() + "?mode=ro", uri=True) as db:
        indexed = db.execute("SELECT name,dev,ino,size,sec,nsec FROM recordings").fetchall()
    assert len(indexed) == 2
    for name, device, inode, size, seconds, nanos in indexed:
        actual = (media / name).stat()
        assert (device, inode, size, seconds, nanos) == (
            actual.st_dev, actual.st_ino, actual.st_size, *divmod(actual.st_mtime_ns, 10**9))
        row = next(row for row in rows if row["artifact"] == name)
        assert row["bytes"] == size and row["savedMs"] > 0
    Gst.init(None)
    files = []
    for item in gui["completed"]:
        files.append(decode(media / item["artifact"], item))
    for key, folder in [("valid", "valid"), ("broken_index", "broken-index"),
                        ("resumed", "broken-index")]:
        item = catalog[key]
        files.append(decode(root / "catalog-regression" / folder / item["artifact"], item))
    item = budget["recovered"]
    files.append(decode(root / "budget-regression" / item["artifact"], item))
    assert budget["quota_rejection"]["failure_reason"] == "storage_quota"
    assert budget["session"]["passed"] and budget["session"]["source_instances"] == 1
    assert not list((root / "gui-final").rglob("*.partial"))
    report = {"passed": True, "files": files, "sqlite_identity_restored": True,
              "failed_catalog_cleared_rows": True, "same_preview_source": True,
              "gui_rendered_frames": gui["session"]["rendered_frames"]}
    (root / "media-integrity.json").write_text(json.dumps(report, indent=2))
    print(json.dumps(report))


if __name__ == "__main__":
    main()
