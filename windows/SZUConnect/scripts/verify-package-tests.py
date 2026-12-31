#!/usr/bin/env python3
"""Package verifier regression tests; fixtures never execute a program."""
import copy
import importlib.util
import json
from pathlib import Path
import struct
import tempfile
import unittest
import zipfile


spec = importlib.util.spec_from_file_location("package_verifier", Path(__file__).with_name("verify-package.py"))
verifier = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verifier)


def smoke_v3():
    labels = ("home home-dark home-large details details-dark history history-search split-560 split-680 login "
              "detection general login-large help help-search about licenses proxy network-short home-125 home-150 "
              "home-175 home-200 login-max").split()
    frames = []
    for label in labels:
        dpi = {"home-125": 120, "home-150": 144, "home-175": 168, "home-200": 192}.get(label, 96)
        frames.append({"page": label, "file": f"receipt.json.ui-{label}.bmp", "width": 300, "height": 180,
                       "dpi": dpi, "textScale": 2 if label == "login-max" else 1.5 if label.endswith("-large") else 1,
                       "dark": label.endswith("-dark"), "bytes": 54 + 300 * 180 * 4, "inkPixels": 42})
    return {"schemaVersion": 3, "version": "1.0.0", "build": "33", "mode": "offlineSmoke",
            "passed": True, "fakeAuthPassed": True, "failure": "", "formalServicesCreated": 0,
            "nativePaintedPages": ["about", "settings", "records", "help", "connection"],
            "isolation": {"passed": True, **dict.fromkeys(("productionStorageAccesses", "vaultAccesses",
                           "networkCalls", "wifiCalls", "watchersStarted", "autostartWrites"), 0)},
            "checks": {"windowCreated": True, "canvasInitialized": True, "cleanShutdown": True,
                       "renderFrames": 5, "sceneWidgets": 1, "fakeProbeCalls": 1, "fakeAuthSubmissions": 1, "pressCycles": 200,
                       "interactionChecks": 30, "nativeEditChecks": 6, "hiddenFramesPrepared": 4,
                       "checkedLayouts": 24, "windowPresentationsChecked": 6, "toolWindowsChecked": 3,
                       "backgroundChangeMessages": 40, "backgroundChangeRebuilds": 0, "backgroundModelUpdates": 4,
                       "backgroundLatestPresentations": 4, "backgroundUiaBlocks": 4, "backgroundUiaVisibleInvocations": 4},
            "visualQA": {"available": True, "renderer": "direct2d-wic", "expectedFrames": 24, "frames": frames}}


def executable_fixture(documents):
    section = bytearray()

    def reserve(size):
        start = len(section)
        section.extend(bytes(size))
        return start

    def directory(children):
        offset = reserve(16 + 8 * len(children))
        struct.pack_into("<HH", section, offset + 12, 0, len(children))
        for index, (identifier, child) in enumerate(children.items()):
            if isinstance(child, dict):
                target = directory(child) | 0x80000000
            else:
                target = reserve(16)
                data_offset = reserve(len(child))
                section[data_offset:data_offset + len(child)] = child
                struct.pack_into("<IIII", section, target, 0x1000 + data_offset, len(child), 0, 0)
            struct.pack_into("<II", section, offset + 16 + 8 * index, identifier, target)
        return offset

    version = struct.pack("<13I", 0xfeef04bd, 0x10000, 0x10000, 33, 0x10000, 33, *([0] * 7))
    directory({10: {identifier: {1033: data} for identifier, data in documents.items()}, 16: {1: {1033: version}}})
    header = bytearray(512)
    header[:2] = b"MZ"
    struct.pack_into("<I", header, 0x3c, 0x80)
    struct.pack_into("<IHH", header, 0x80, 0x4550, 0x8664, 1)
    struct.pack_into("<H", header, 0x80 + 20, 240)
    optional = 0x80 + 24
    struct.pack_into("<H", header, optional, 0x20b)
    struct.pack_into("<I", header, optional + 108, 16)
    struct.pack_into("<II", header, optional + 128, 0x1000, len(section))
    struct.pack_into("<IIII", header, optional + 240 + 8, len(section), 0x1000, len(section), 512)
    return bytes(header + section)


class PackageVerificationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="szu-package-verification-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.documents = {identifier: (source + "\ncomplete license fixture\n").encode()
                          for identifier, source in verifier.EMBEDDED_DOCUMENTS.items()}
        for identifier, source in verifier.EMBEDDED_DOCUMENTS.items():
            path = self.root / "source" / source
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(self.documents[identifier])
        self.exe = self.root / "expected.exe"
        self.data = executable_fixture(self.documents)
        self.exe.write_bytes(self.data)
        self.package_root = "SZUConnect-1.0.0-win-x64"
        self.archive = self.root / "package.zip"
        self.write_zip()
        self.smoke = smoke_v3()
        self.manifest = {"schemaVersion": 2, "version": "1.0.0", "build": "33", "architecture": "x64",
                         "configuration": "Release", "packageRoot": self.package_root,
                         "files": [{"name": "SZUConnect.exe", "size": len(self.data), "sha256": verifier.digest(self.data)}],
                         "embeddedDocuments": [{"resourceId": identifier, "source": source, "size": len(self.documents[identifier]),
                                                "sha256": verifier.digest(self.documents[identifier])}
                                               for identifier, source in verifier.EMBEDDED_DOCUMENTS.items()]}
        self.manifest_path = self.root / "package.manifest.json"
        self.save_manifest()

    def write_zip(self, extra=None, filename=None, data=None):
        with zipfile.ZipFile(self.archive, "w", compression=zipfile.ZIP_STORED) as archive:
            entry = zipfile.ZipInfo()
            entry.filename = filename or self.package_root + "/SZUConnect.exe"
            archive.writestr(entry, data if data is not None else self.data)
            if extra:
                archive.writestr(*extra)

    def save_manifest(self):
        data = json.dumps(self.smoke).encode()
        (self.root / "package.smoke.json").write_bytes(data)
        self.manifest["nativeOfflineSmoke"] = {"name": "package.smoke.json", "size": len(data),
                                                "sha256": verifier.digest(data), "executableSha256": verifier.digest(self.data)}
        self.manifest_path.write_text(json.dumps(self.manifest), encoding="utf-8")

    def verify(self):
        return verifier.verify_package(self.archive, self.package_root, self.manifest_path, self.exe, self.root / "source")

    def test_complete_external_evidence_passes(self):
        self.assertEqual(self.verify(), 1)

    def test_expected_executable_alone_passes(self):
        self.assertEqual(verifier.verify_package(self.archive, self.package_root, expected_exe=self.exe), 1)

    def test_embedded_document_size_matches_the_install_and_license_readers(self):
        for resource_id in self.documents:
            limit = (2 if resource_id == 401 else 1) * 1024 * 1024
            for size in (0, 1, limit, limit + 1):
                with self.subTest(resource=resource_id, size=size):
                    data = executable_fixture({**self.documents, resource_id: b"x" * size})
                    self.write_zip(data=data)
                    self.exe.write_bytes(data)
                    if size in (1, limit):
                        self.assertEqual(verifier.verify_package(self.archive, self.package_root, expected_exe=self.exe), 1)
                    else:
                        with self.assertRaisesRegex(ValueError, "Invalid embedded document size"):
                            verifier.verify_package(self.archive, self.package_root, expected_exe=self.exe)
                        with self.assertRaisesRegex(ValueError, "Invalid embedded document size"):
                            self.verify()

    def test_expected_executable_cannot_attest_a_mislabeled_root(self):
        for root in ("SZUConnect-1.2.0-win-x64", "SZUConnect-1.0.1-win-x64",
                     "SZUConnect-1.0.0-win-arm64", "SZUConnect-1.00.0-win-x64"):
            with self.subTest(root=root):
                self.write_zip(filename=root + "/SZUConnect.exe")
                with self.assertRaisesRegex(ValueError, "package root"):
                    verifier.verify_package(self.archive, root, expected_exe=self.exe)

    def test_expected_executable_requires_consistent_fixed_versions(self):
        offset = self.data.index(struct.pack("<II", 0xfeef04bd, 0x10000))
        for delta, replacement, error in ((0, 0, "Missing executable fixed version"),
                                          (16, 0x20000, "file and product versions"),
                                          (20, 34, "file and product versions")):
            with self.subTest(delta=delta):
                data = bytearray(self.data)
                struct.pack_into("<I", data, offset + delta, replacement)
                self.write_zip(data=data)
                self.exe.write_bytes(data)
                with self.assertRaisesRegex(ValueError, error):
                    verifier.verify_package(self.archive, self.package_root, expected_exe=self.exe)

    def test_manifest_build_must_be_the_canonical_executable_build(self):
        for build in ("033", " 33", "+33", 33, 33.0):
            with self.subTest(build=build):
                self.manifest["build"] = self.smoke["build"] = build
                self.save_manifest()
                with self.assertRaisesRegex(ValueError, "Executable version"):
                    self.verify()

    def test_missing_external_evidence_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "external manifest or expected executable"):
            verifier.verify_package(self.archive, self.package_root)

    def test_extra_user_visible_file_is_rejected(self):
        self.write_zip(extra=(self.package_root + "/LICENSE", b"license"))
        with self.assertRaisesRegex(ValueError, "only SZUConnect.exe"):
            self.verify()

    def test_wrong_or_unsafe_zip_paths_are_rejected(self):
        for filename in ("other/SZUConnect.exe", self.package_root + "/../SZUConnect.exe", self.package_root + "\\SZUConnect.exe"):
            with self.subTest(filename=filename):
                self.write_zip(filename=filename)
                with self.assertRaises(ValueError):
                    self.verify()

    def test_standalone_difference_is_rejected(self):
        self.exe.write_bytes(self.data + b"changed")
        with self.assertRaisesRegex(ValueError, "standalone"):
            self.verify()

    def test_manifest_byte_hash_difference_is_rejected(self):
        self.manifest["files"][0]["sha256"] = "0" * 64
        self.save_manifest()
        with self.assertRaisesRegex(ValueError, "executable bytes"):
            self.verify()

    def test_manifest_version_cannot_attest_a_different_executable(self):
        self.manifest["build"] = "34"
        self.save_manifest()
        with self.assertRaisesRegex(ValueError, "Executable version"):
            self.verify()

    def test_receipt_version_and_isolation_are_enforced(self):
        baseline = copy.deepcopy(self.smoke)
        for field, value in (("version", "1.1.0"), ("passed", False), ("formalServicesCreated", 1)):
            with self.subTest(field=field):
                self.smoke = {**baseline, field: value}
                self.save_manifest()
                with self.assertRaisesRegex(ValueError, "Native smoke receipt"):
                    self.verify()
        self.smoke = copy.deepcopy(baseline)
        self.smoke["isolation"]["networkCalls"] = 1
        self.save_manifest()
        with self.assertRaisesRegex(ValueError, "formal-service isolation"):
            self.verify()

    def test_receipt_bytes_and_tested_hash_are_enforced(self):
        (self.root / "package.smoke.json").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "receipt or tested executable"):
            self.verify()
        self.save_manifest()
        self.manifest["nativeOfflineSmoke"]["executableSha256"] = "0" * 64
        self.manifest_path.write_text(json.dumps(self.manifest), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "receipt or tested executable"):
            self.verify()

    def test_manifest_and_receipt_schema_are_independent(self):
        self.manifest["schemaVersion"] = 3
        self.save_manifest()
        with self.assertRaisesRegex(ValueError, "package manifest"):
            self.verify()
        self.manifest["schemaVersion"] = 2
        for field, value in (("schemaVersion", 2), ("schemaVersion", 3.0), ("build", 33),
                             ("passed", 1), ("fakeAuthPassed", 1), ("formalServicesCreated", False),
                             ("nativePaintedPages", ["connection", "records", "settings", "help", "help"])):
            with self.subTest(field=field, value=value):
                self.smoke = {**smoke_v3(), field: value}
                self.save_manifest()
                with self.assertRaises(ValueError):
                    self.verify()

    def test_receipt_checks_reject_missing_wrong_and_coerced_types(self):
        for group in ("checks", "isolation"):
            for key, value in smoke_v3()[group].items():
                invalid = (None, 1, False) if type(value) is bool else (None, value - 1, str(value), float(value), bool(value))
                for wrong in invalid:
                    with self.subTest(group=group, field=key, wrong=wrong):
                        self.smoke = smoke_v3()
                        if wrong is None:
                            del self.smoke[group][key]
                        else:
                            self.smoke[group][key] = wrong
                        self.save_manifest()
                        with self.assertRaises(ValueError):
                            self.verify()

    def test_receipt_scene_order_metadata_and_pixels_are_enforced(self):
        for field, value in (("expectedFrames", 23), ("expectedFrames", 24.0), ("available", 1),
                             ("renderer", "screen"), ("frames", []), ("frames", {})):
            with self.subTest(field=field):
                self.smoke = smoke_v3()
                self.smoke["visualQA"][field] = value
                self.save_manifest()
                with self.assertRaises(ValueError):
                    self.verify()
        for index, key, value in ((0, "page", "home-dark"), (0, "file", "../other.bmp"), (0, "width", 63),
                                  (0, "height", 2049), (0, "dark", 0), (1, "dark", False), (4, "dark", False),
                                  (2, "textScale", 1), (12, "textScale", "1.5"), (23, "textScale", 1.5),
                                  (19, "dpi", 96), (20, "dpi", 120), (21, "dpi", 192), (22, "dpi", 168),
                                  (0, "bytes", 0), (0, "inkPixels", 15), (0, "inkPixels", 300 * 180),
                                  (0, "textScale", True), (0, "width", 300.0)):
            with self.subTest(index=index, key=key, value=value):
                self.smoke = smoke_v3()
                self.smoke["visualQA"]["frames"][index][key] = value
                self.save_manifest()
                with self.assertRaises(ValueError):
                    self.verify()
        self.smoke = smoke_v3()
        self.smoke["visualQA"]["frames"].reverse()
        self.save_manifest()
        with self.assertRaises(ValueError):
            self.verify()

    def test_verified_bytes_cannot_hide_duplicate_fields_or_oversized_bitmap_budget(self):
        data = json.dumps(self.smoke).replace('"networkCalls": 0', '"networkCalls": 1, "networkCalls": 0').encode()
        (self.root / "package.smoke.json").write_bytes(data)
        self.manifest["nativeOfflineSmoke"].update(size=len(data), sha256=verifier.digest(data))
        self.manifest_path.write_text(json.dumps(self.manifest), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Duplicate field"):
            self.verify()
        for frame in self.smoke["visualQA"]["frames"][:3]:
            frame.update(width=2048, height=2048, bytes=54 + 4 * 2048 * 2048)
        self.save_manifest()
        with self.assertRaisesRegex(ValueError, "bitmap budget"):
            self.verify()

    def test_changed_source_notice_is_rejected(self):
        (self.root / "source" / "LICENSE").write_bytes(b"changed")
        with self.assertRaisesRegex(ValueError, "Embedded document differs from source"):
            self.verify()

    def test_missing_embedded_notice_is_rejected(self):
        documents = dict(self.documents)
        del documents[404]
        data = executable_fixture(documents)
        self.write_zip(data=data)
        self.exe.write_bytes(data)
        with self.assertRaisesRegex(ValueError, "missing complete embedded"):
            self.verify()

    def test_zip_crc_corruption_is_rejected(self):
        data = bytearray(self.archive.read_bytes())
        offset = data.index(self.data)
        data[offset + len(self.data) - 1] ^= 1
        self.archive.write_bytes(data)
        with self.assertRaisesRegex(ValueError, "CRC"):
            self.verify()


if __name__ == "__main__":
    unittest.main()
