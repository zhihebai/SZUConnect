#!/usr/bin/env python3
"""Validate a single-file Windows ZIP against external build evidence."""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import stat
import struct
import zipfile


README_RESOURCE_ID = 401
MAX_INSTALL_DOCUMENT_BYTES = 2 * 1024 * 1024
MAX_LICENSE_BYTES = 1024 * 1024
EMBEDDED_DOCUMENTS = {
    README_RESOURCE_ID: "docs/PACKAGE-WINDOWS.md",
    402: "LICENSE",
    403: "docs/DISTRIBUTION-NOTICES.txt",
    404: "docs/licenses/curl-COPYING.txt",
}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def pe_resources(data):
    """Read numeric PE resources without loading or executing the program."""
    def read(fmt, offset):
        if offset < 0 or offset + struct.calcsize(fmt) > len(data):
            raise ValueError("Truncated PE resource data")
        return struct.unpack_from(fmt, data, offset)

    if data[:2] != b"MZ":
        raise ValueError("Executable has no DOS header")
    pe, = read("<I", 0x3c)
    signature, machine, sections = read("<IHH", pe)
    optional_size, = read("<H", pe + 20)
    optional = pe + 24
    if signature != 0x4550 or machine != 0x8664 or read("<H", optional)[0] != 0x20b:
        raise ValueError("The package requires a Windows x64 PE32+ executable")
    if optional_size < 136 or read("<I", optional + 108)[0] < 3:
        raise ValueError("Missing PE resource directory")
    resource_rva, resource_size = read("<II", optional + 128)
    section_table = optional + optional_size

    def rva_offset(rva, size):
        for index in range(sections):
            virtual_size, address, raw_size, raw = read("<IIII", section_table + index * 40 + 8)
            delta = rva - address
            if 0 <= delta and delta + size <= min(max(virtual_size, raw_size), raw_size):
                offset = raw + delta
                if offset + size <= len(data):
                    return offset
        raise ValueError("PE resource lies outside file-backed sections")

    base = rva_offset(resource_rva, resource_size)

    def directory(relative):
        if relative < 0 or relative + 16 > resource_size:
            raise ValueError("Invalid PE resource directory offset")
        named, numbered = read("<HH", base + relative + 12)
        count = named + numbered
        if relative + 16 + count * 8 > resource_size:
            raise ValueError("Invalid PE resource entry count")
        return [read("<II", base + relative + 16 + index * 8) for index in range(count)]

    result = {}
    for kind, type_offset in directory(0):
        if kind & 0x80000000 or kind not in (10, 16):
            continue
        if not type_offset & 0x80000000:
            raise ValueError("Invalid PE resource type")
        for identifier, name_offset in directory(type_offset & 0x7fffffff):
            if identifier & 0x80000000:
                continue
            if not name_offset & 0x80000000:
                raise ValueError("Invalid PE resource identifier")
            versions = []
            for language, entry in directory(name_offset & 0x7fffffff):
                if language & 0x80000000 or entry & 0x80000000 or entry + 16 > resource_size:
                    raise ValueError("Invalid PE resource data entry")
                address, size, _, reserved = read("<IIII", base + entry)
                if reserved:
                    raise ValueError("Invalid PE resource reserved field")
                offset = rva_offset(address, size)
                versions.append(data[offset:offset + size])
            if not versions or any(value != versions[0] for value in versions):
                raise ValueError("Missing or inconsistent localized PE resources")
            if (kind, identifier) in result:
                raise ValueError("Duplicate PE resource identifier")
            result[kind, identifier] = versions[0]
    return result


def executable_version(resources):
    resource = resources.get((16, 1), b"")
    signature = struct.pack("<II", 0xfeef04bd, 0x10000)
    offset = resource.find(signature)
    if offset < 0 or offset + 52 > len(resource):
        raise ValueError("Missing executable fixed version resource")
    file_ms, file_ls, product_ms, product_ls = struct.unpack_from("<IIII", resource, offset + 8)
    if (file_ms, file_ls) != (product_ms, product_ls):
        raise ValueError("Executable file and product versions differ")
    return f"{file_ms >> 16}.{file_ms & 0xffff}.{file_ls >> 16}", str(file_ls & 0xffff)


def verify_version(resources, version, build):
    if executable_version(resources) != (version, build):
        raise ValueError("Executable version differs from the tested manifest version")


SMOKE_FRAMES = (
    "home", "home-dark", "home-large", "details", "details-dark", "history", "history-search",
    "split-560", "split-680", "login", "detection", "general", "login-large", "help", "help-search",
    "about", "licenses", "proxy", "network-short", "home-125", "home-150", "home-175", "home-200", "login-max",
)
SMOKE_DPI = {"home-125": 120, "home-150": 144, "home-175": 168, "home-200": 192}


def unique_fields(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("Duplicate field in build evidence")
        result[key] = value
    return result


def count(value, minimum, maximum=None):
    return type(value) is int and minimum <= value <= (minimum if maximum is None else maximum)


def verify_visual(qa):
    if (not isinstance(qa, dict) or qa.get("available") is not True or qa.get("renderer") != "direct2d-wic"
            or not count(qa.get("expectedFrames"), len(SMOKE_FRAMES))
            or not isinstance(qa.get("frames"), list) or len(qa["frames"]) != len(SMOKE_FRAMES)):
        raise ValueError("Native visual evidence is incomplete")
    total = 0
    for label, frame in zip(SMOKE_FRAMES, qa["frames"]):
        scale = 2 if label == "login-max" else 1.5 if label.endswith("-large") else 1
        if (not isinstance(frame, dict) or frame.get("page") != label
                or frame.get("file") != f"receipt.json.ui-{label}.bmp"
                or frame.get("dark") is not label.endswith("-dark")
                or type(frame.get("textScale")) not in (int, float) or frame["textScale"] != scale
                or not count(frame.get("dpi"), SMOKE_DPI.get(label, 96))
                or not count(frame.get("width"), 64, 2048) or not count(frame.get("height"), 64, 2048)):
            raise ValueError(f"Invalid native visual frame for {label}")
        pixels = frame["width"] * frame["height"]
        if not count(frame.get("bytes"), 54 + 4 * pixels) or not count(frame.get("inkPixels"), 16, pixels - 1):
            raise ValueError(f"Invalid bitmap size or pixel count for {label}")
        total += frame["bytes"]
    if total > 48 * 1024 * 1024:
        raise ValueError("Native smoke bitmap budget exceeded")


def verify_smoke(manifest, manifest_path, executable):
    item = manifest["nativeOfflineSmoke"]
    name = item["name"]
    if (not isinstance(name, str) or Path(name).name != name or "\\" in name or "/" in name
            or ":" in name or name in ("", ".", "..")):
        raise ValueError("Invalid external smoke receipt filename")
    data = (manifest_path.parent / name).read_bytes()
    if not count(item["size"], len(data)) or digest(data) != item["sha256"] or item["executableSha256"] != digest(executable):
        raise ValueError("Smoke receipt or tested executable hash differs from the manifest")
    receipt = json.loads(data.decode("utf-8"), object_pairs_hook=unique_fields)
    if (not isinstance(receipt, dict) or not count(receipt.get("schemaVersion"), 3)
            or not isinstance(receipt.get("version"), str) or not isinstance(receipt.get("build"), str)
            or receipt["version"] != manifest["version"]
            or receipt.get("build") != manifest["build"] or receipt.get("mode") != "offlineSmoke"
            or receipt.get("passed") is not True or receipt.get("fakeAuthPassed") is not True
            or receipt.get("failure") != "" or not count(receipt.get("formalServicesCreated"), 0)):
        raise ValueError("Native smoke receipt does not attest this application version")
    isolation = receipt.get("isolation", {})
    if not isinstance(isolation, dict) or isolation.get("passed") is not True or any(not count(isolation.get(key), 0) for key in (
            "productionStorageAccesses", "vaultAccesses", "networkCalls", "wifiCalls",
            "watchersStarted", "autostartWrites")):
        raise ValueError("Native smoke receipt does not attest formal-service isolation")
    pages = receipt.get("nativePaintedPages")
    if (not isinstance(pages, list) or not all(isinstance(page, str) for page in pages)
            or sorted(pages) != ["about", "connection", "help", "records", "settings"]):
        raise ValueError("Missing native-painted pages")
    checks = receipt.get("checks")
    minimum = {"renderFrames": 5, "sceneWidgets": 1, "fakeProbeCalls": 1,
               "interactionChecks": 30, "nativeEditChecks": 6, "hiddenFramesPrepared": 4}
    exact = {"fakeAuthSubmissions": 1, "pressCycles": 200, "toolWindowsChecked": 3, "checkedLayouts": len(SMOKE_FRAMES),
             "windowPresentationsChecked": 6, "backgroundChangeMessages": 40, "backgroundChangeRebuilds": 0,
             "backgroundModelUpdates": 4, "backgroundLatestPresentations": 4, "backgroundUiaBlocks": 4,
             "backgroundUiaVisibleInvocations": 4}
    if (not isinstance(checks, dict)
            or any(checks.get(key) is not True for key in ("windowCreated", "canvasInitialized", "cleanShutdown"))
            or any(not count(checks.get(key), value, 2147483647) for key, value in minimum.items())
            or any(not count(checks.get(key), value) for key, value in exact.items())):
        raise ValueError("Incomplete native smoke checks")
    verify_visual(receipt.get("visualQA"))


def verify_package(path, expected_root, manifest_path=None, expected_exe=None, source_root=None):
    root = PurePosixPath(expected_root)
    if (root.name != expected_root or expected_root in ("", ".", "..")
            or "\\" in expected_root or "\x00" in expected_root):
        raise ValueError("Invalid package root")
    if manifest_path is None and expected_exe is None:
        raise ValueError("An external manifest or expected executable is required")
    with zipfile.ZipFile(path) as archive:
        entries = archive.infolist()
        expected_name = expected_root + "/SZUConnect.exe"
        if (len(entries) != 1 or entries[0].filename != expected_name
                or entries[0].orig_filename != expected_name):
            raise ValueError("ZIP must contain only SZUConnect.exe inside the product folder")
        entry = entries[0]
        if entry.is_dir() or stat.S_IFMT(entry.external_attr >> 16) not in (0, stat.S_IFREG):
            raise ValueError("ZIP entry must be a regular file")
        if archive.testzip() is not None:
            raise ValueError("ZIP CRC verification failed")
        executable = archive.read(entry)
    if expected_exe is not None and executable != Path(expected_exe).read_bytes():
        raise ValueError("ZIP executable differs from the expected standalone executable")
    resources = pe_resources(executable)
    for resource_id, source in EMBEDDED_DOCUMENTS.items():
        document = resources.get((10, resource_id))
        if document is None:
            raise ValueError(f"Executable is missing complete embedded documents: {source}")
        limit = MAX_INSTALL_DOCUMENT_BYTES if resource_id == README_RESOURCE_ID else MAX_LICENSE_BYTES
        if not 0 < len(document) <= limit:
            raise ValueError(f"Invalid embedded document size for {source}: expected 1 to {limit} bytes")
    if manifest_path is None:
        version, _ = executable_version(resources)
        if expected_root != f"SZUConnect-{version}-win-x64":
            raise ValueError("Executable version differs from the package root")
    else:
        manifest_path = Path(manifest_path)
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"), object_pairs_hook=unique_fields)
        if (not isinstance(manifest, dict) or not count(manifest.get("schemaVersion"), 2) or manifest.get("architecture") != "x64"
                or manifest.get("configuration") != "Release" or manifest.get("packageRoot") != expected_root
                or expected_root != f"SZUConnect-{manifest['version']}-win-x64"):
            raise ValueError("Invalid external package manifest")
        verify_version(resources, manifest["version"], manifest["build"])
        if manifest.get("files") != [{"name": "SZUConnect.exe", "size": len(executable), "sha256": digest(executable)}]:
            raise ValueError("ZIP inventory or executable bytes differ from the external manifest")
        documents = [{"resourceId": resource_id, "source": source, "size": len(resources[10, resource_id]),
                      "sha256": digest(resources[10, resource_id])}
                     for resource_id, source in EMBEDDED_DOCUMENTS.items()]
        if manifest.get("embeddedDocuments") != documents:
            raise ValueError("Embedded documents differ from the external manifest")
        verify_smoke(manifest, manifest_path, executable)
    if source_root is not None:
        for resource_id, source in EMBEDDED_DOCUMENTS.items():
            if resources[10, resource_id] != (Path(source_root) / source).read_bytes():
                raise ValueError("Embedded document differs from source: " + source)
    return len(entries)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", required=True)
    parser.add_argument("--expected-root", required=True)
    parser.add_argument("--manifest", type=Path)
    parser.add_argument("--expected-exe", type=Path)
    parser.add_argument("--source-root", type=Path)
    args = parser.parse_args()
    try:
        count = verify_package(args.archive, args.expected_root, args.manifest, args.expected_exe, args.source_root)
    except (OSError, ValueError, KeyError, TypeError, struct.error, zipfile.BadZipFile) as error:
        parser.exit(1, "Windows package verification failed: " + str(error) + "\n")
    print(f"Windows package verified: {count} file; inventory, CRC, SHA-256 and embedded documents passed")


if __name__ == "__main__":
    main()
