"""Check playback outcomes against the independent full-decode recording contract."""
import json
from pathlib import Path
import sys

from verify_catalog_recordings import decode
from verify_recording_pages import main as verify_prior_contracts


def main():
    verify_prior_contracts()
    root = Path(sys.argv[1]).resolve()
    replay = json.loads((root / "playback-final/result.json").read_text())
    assert replay["passed"] and replay["session"]["passed"]
    assert replay["session"]["source_instances"] == 1
    assert replay["saturated_pixels"] > 100 and replay["remaining_movie_fds"] == 0
    assert not replay["camera_opened"] and not replay["microphone_opened"]
    cases = {item["case"]: item["playback"] for item in replay["cases"]}
    expected = {"natural-eos": "Completed", "active-stop": "Stopped",
                "opening-cancel": "Stopped", "missing-file": "Error",
                "changed-file": "Error", "invalid-container": "Error",
                "recovered-eos": "Completed"}
    assert set(cases) == set(expected)
    sample = replay["sample"]
    for name, phase in expected.items():
        item = cases[name]
        assert item["phase"] == phase and not item["active"] and not item["file_open"]
    for name in ["opening-cancel", "missing-file", "changed-file", "invalid-container"]:
        assert cases[name]["video_buffers"] == cases[name]["audio_buffers"] == 0
    for name in ["natural-eos", "recovered-eos"]:
        item = cases[name]
        assert item["video_buffers"] == sample["encoded_video_buffers"]
        assert abs(item["audio_buffers"] - sample["encoded_audio_buffers"]) <= 2
        assert item["duration_ms"] > 1000 and item["position_ms"] >= item["duration_ms"] - 50
    result = json.loads((root / "pages-integrity.json").read_text())
    decoded = decode(root / "playback-final/media" / sample["artifact"], sample)
    result["files"].append(decoded)
    result.update({"playback_passed": True, "playback_cases": expected,
                   "remaining_movie_fds": 0, "playback_gpu_saturated_pixels": replay["saturated_pixels"],
                   "playback_preview_source_instances": 1, "repeat_stop_cycles": 5,
                   "audio_output": "silent synthetic AAC to pulsesink; not a human audibility test"})
    (root / "playback-integrity.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(result))


if __name__ == "__main__":
    main()
