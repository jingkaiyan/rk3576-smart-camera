"""Download the pinned Android build tools into this project's build directory."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
from pathlib import Path
import shutil
import tempfile
import urllib.request
import xml.etree.ElementTree as ET
import zipfile

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ROOT / "build/android/toolchain"
SDK = TOOLS / "sdk"
REPOSITORY = "https://dl.google.com/android/repository/"

def fetch(url, target, digest=None, algorithm="sha256"):
    if target.exists() and (digest is None or hashlib.new(algorithm, target.read_bytes()).hexdigest() == digest):
        return
    print("Downloading", target.name, flush=True)
    temporary = target.with_suffix(target.suffix + ".partial")
    with urllib.request.urlopen(url, timeout=60) as response, temporary.open("wb") as output:
        shutil.copyfileobj(response, output)
    if digest and hashlib.new(algorithm, temporary.read_bytes()).hexdigest() != digest:
        raise RuntimeError("Checksum mismatch for " + target.name)
    temporary.replace(target)

def install_package(package, destination):
    path = package.attrib["path"]
    archive = next(a for a in package.findall("archives/archive")
                   if a.findtext("host-os") in (None, "linux"))
    url = archive.findtext("complete/url")
    checksum = archive.find("complete/checksum")
    compressed = TOOLS / url
    fetch(REPOSITORY + url, compressed, checksum.text, checksum.attrib.get("type", "sha1"))
    if destination.exists():
        return
    with tempfile.TemporaryDirectory(dir=TOOLS) as temporary:
        with zipfile.ZipFile(compressed) as bundle:
            bundle.extractall(temporary)
        folder = next(p for p in Path(temporary).iterdir() if p.is_dir())
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.move(str(folder), destination)
    print("Installed", path, flush=True)

def install_gradle():
    url = "https://downloads.gradle.org/distributions/gradle-7.6.4-bin.zip"
    digest = urllib.request.urlopen(url + ".sha256", timeout=20).read().decode().strip()
    compressed = TOOLS / "gradle-7.6.4-bin.zip"
    fetch(url, compressed, digest)
    if not (TOOLS / "gradle-7.6.4").exists():
        with zipfile.ZipFile(compressed) as bundle:
            bundle.extractall(TOOLS)
    for executable in (TOOLS / "gradle-7.6.4/bin").iterdir():
        executable.chmod(0o755)

def main():
    TOOLS.mkdir(parents=True, exist_ok=True)
    xml = TOOLS / "repository2-1.xml"
    fetch(REPOSITORY + "repository2-1.xml", xml)
    root = ET.parse(xml).getroot()
    for node in root.iter():
        node.tag = node.tag.split("}")[-1]
    wanted = {"platforms;android-33": SDK / "platforms/android-33",
              "build-tools;33.0.2": SDK / "build-tools/33.0.2"}
    packages = []
    for path in wanted:
        candidates = [p for p in root.findall("remotePackage")
                      if p.attrib["path"] == path]
        packages.append(max(candidates, key=lambda p: tuple(
            int(p.findtext("revision/" + part, "0")) for part in ("major", "minor", "micro"))))
    if len(packages) != len(wanted):
        raise RuntimeError("Pinned SDK package missing from Google's repository")
    licenses = SDK / "licenses"
    licenses.mkdir(parents=True, exist_ok=True)
    for package in packages:
        license_id = package.find("uses-license").attrib["ref"]
        text = next(node.text for node in root.findall("license") if node.attrib["id"] == license_id)
        (licenses / license_id).write_text(hashlib.sha1(text.strip().encode()).hexdigest() + "\n")
    with ThreadPoolExecutor(max_workers=3) as pool:
        jobs = [pool.submit(install_package, p, wanted[p.attrib["path"]]) for p in packages]
        jobs.append(pool.submit(install_gradle))
        for job in jobs:
            job.result()
    for tool in (SDK / "build-tools/33.0.2").iterdir():
        if tool.is_file() and tool.suffix in ("", ".sh"):
            tool.chmod(0o755)
    print("Android toolchain ready", flush=True)

if __name__ == "__main__":
    main()
