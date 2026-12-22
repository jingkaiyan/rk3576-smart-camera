"""Extend the existing UI/media acceptance with keyset-page and copied-fixture checks."""
import hashlib
import json
from pathlib import Path
import sys

from verify_catalog_recordings import decode
from verify_recording_list import main as verify_existing_contracts


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    # Reuse all six full-decode, original identity, quota-recovery and UI checks.
    # Keep that report separate: pages-integrity.json only exists after the
    # additional pagination and seventh recording assertions pass below.
    verify_existing_contracts()
    root = Path(sys.argv[1]).resolve()
    gui = json.loads((root / "gui-final/result.json").read_text())
    pages = gui["pages"]
    names = [f"recording-history-{i:02d}-1.mp4" for i in range(45)]
    expected_pages = {"first": names[44:24:-1], "middle": names[24:4:-1],
                      "last": names[4::-1]}
    for number, key in enumerate(["first", "middle", "last"], start=1):
        catalog = pages[key]["catalog"]
        assert catalog["page_number"] == number and catalog["phase"] == "Ready"
        assert [row["artifact"] for row in catalog["recent"]] == expected_pages[key]
        assert all(row["status"] == "Ready" for row in catalog["recent"])
        assert catalog["ready"] == (45 if number < 3 else 46)
    assert pages["first"]["catalog"]["page_after"] == ""
    assert pages["middle"]["catalog"]["page_after"] == names[25]
    assert pages["last"]["catalog"]["page_after"] == names[5]
    assert not pages["last"]["catalog"]["next_page_after"]
    failure = pages["failed_navigation"]["catalog"]
    recovery = pages["recovered_navigation"]["catalog"]
    assert failure["phase"] == "Error" and failure["worker_available"]
    assert failure["page_number"] == 2 and not failure["recent"]
    assert recovery["phase"] == "Ready" and recovery["page_number"] == 2
    assert recovery["page_after"] == names[25] and recovery["ready"] == 46
    assert pages["new_recording"]["catalog"]["page_number"] == 2
    assert pages["new_recording"]["catalog"]["recent"][0]["artifact"] == names[24]
    latest = pages["latest"]["catalog"]
    assert latest["page_number"] == 1 and latest["ready"] == 46
    assert latest["recent"][0]["artifact"] == pages["new_recording"]["artifact"]
    assert pages["scroll_reset"] and pages["copied_fixture_count"] == 45
    source = root / "gui-final/media" / gui["completed"][0]["artifact"]
    seed_digest = digest(source)
    for name in names:
        assert digest(root / "gui-final/history" / name) == seed_digest
    new_recording = pages["new_recording"]
    assert new_recording["phase"] == "Completed" and not new_recording["failure_reason"]
    assert new_recording["pcm_missing_samples"] == 0
    result = json.loads((root / "media-integrity.json").read_text())
    result["files"].append(decode(root / "gui-final/history" / new_recording["artifact"],
                                  new_recording))
    result.update({"pagination_passed": True, "page_sizes": [20, 20, 5],
                   "copied_fixture_files_verified": 45, "seed_sha256": seed_digest,
                   "failed_navigation_preserved_position": True,
                   "recorded_while_browsing_history": True, "scroll_reset": True})
    (root / "pages-integrity.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(result))


if __name__ == "__main__":
    main()
