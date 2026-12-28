"""Synthetic fixtures only; no PC storefront client, game or GPU required."""

from contextlib import redirect_stdout
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch
import zlib

from tools import StorefrontCheck as sc


def program(tag):
    # Only the structure walked by the offline identifier, not executable SPIR-V.
    header = struct.pack("<5I", 0x07230203, 0x10000, tag, 8, 0)
    entry = struct.pack("<4I", 4 << 16 | 15, 0, 1, 0)
    fn = struct.pack("<6I", 5 << 16 | 54, 2, 1, 0, 3, 1 << 16 | 56)
    return header + entry + fn + fn


def record(tag, level=6):
    data = zlib.compress(b"QDIF" + struct.pack("<I", 8) + program(tag), level)
    return struct.pack("<I", len(data)) + data


def image(tag=1):
    sections = [(b".text", b"test only"), (b".rdata", program(tag)),
                (b".rsrc", b"QDIF" + program(3) + sc.SPIRV)]
    header = bytearray(512)
    header[:2] = b"MZ"
    struct.pack_into("<I", header, 60, 64)
    struct.pack_into("<4sHH12xH2x", header, 64, b"PE\0\0", 0x8664, len(sections), 64)
    struct.pack_into("<H54xI", header, 88, 0x20b, 4096)
    for i, (name, data) in enumerate(sections):
        struct.pack_into("<8s8xII16x", header, 152 + i * 40, name, len(data), len(header))
        header.extend(data)
    return header


class StorefrontTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name) / "Game Files"
        (self.root / "ShaderCache").mkdir(parents=True)
        (self.root / sc.EXE).write_bytes(image())
        (self.root / "BigFile_PC.idx").write_bytes(b"index")
        (self.root / "BigFile_PC.dat").write_bytes(b"pack")
        (self.root / sc.CODE).write_bytes(record(1) + record(2) + record(2))

    def scan(self, store="epic", modules=True):
        return sc.snapshot(self.root, store, modules)

    def test_epic_camera_profile_covers_every_reference_and_matches_launcher(self):
        table = sc.epic_regions()
        self.assertEqual(len(table), 104)
        self.assertEqual(len({row[0] for row in table.values()}), len(table))
        for _, pins in sc.observer_regions():
            for key, size, _ in pins:
                self.assertIn(key, table)
                self.assertGreaterEqual(table[key][1], size)
        self.assertEqual(self.scan()["pe"]["epic_region_checks_on_disk"], {"matched": 0, "total": 104})
        layout = (sc.REPO / "src/common/QuanticGraphicsLayout.hpp").read_text(encoding="ascii")
        launcher = (sc.REPO / "launcher/Launch.ps1").read_text(encoding="utf-8")
        digest = launcher.split("$expectedEpic='")[1].split("'")[0]
        self.assertEqual(len(digest), 64)
        self.assertIn('"' + digest.lower() + '"', layout)

    def test_steam_registration_must_match_id_and_directory(self):
        root = self.root.parent / "steamapps/common/Detroit Become Human"
        root.mkdir(parents=True)
        acf = root.parent.parent / "appmanifest_1222140.acf"
        acf.write_text('"appid" "1222140"\n"installdir" "Detroit Become Human"\n"buildid" "123"\n')
        self.assertEqual(sc.registration(root, "steam")["build"], "123")
        with self.assertRaises(ValueError):
            sc.registration(root.parent / "Another Game", "steam")
        acf.write_text('"appid" "10"\n"installdir" "Detroit Become Human"\n')
        with self.assertRaises(ValueError):
            sc.registration(root, "steam")

    def test_epic_registration_must_be_unique_and_never_copies_launcher_data(self):
        index = self.root.parent / "Epic/UnrealEngineLauncher/LauncherInstalled.dat"
        index.parent.mkdir(parents=True)
        other = {"InstallLocation": str(self.root) + " Other", "AppVersion": "5.6.7"}
        game = {"InstallLocation": str(self.root), "AppVersion": "1.0-123", "AccountId": "private"}
        with patch.dict(os.environ, {"ProgramData": str(self.root.parent), "LOCALAPPDATA": str(self.root.parent)}):
            for entries in ([other], [game, game]):
                index.write_text(json.dumps({"InstallationList": entries}))
                with self.assertRaisesRegex(ValueError, "Epic registration"):
                    sc.snapshot(self.root, "epic", False, registered=True)
            index.write_text(json.dumps({"InstallationList": [other, game]}), encoding="utf-8-sig")
            result = sc.snapshot(self.root, "epic", False, registered=True)
        self.assertEqual(result["client"], {"registered": True, "build": "1.0-123"})
        self.assertNotIn("private", json.dumps(result))
        self.assertFalse(result["matches_steam_exe_bytes"])

    def test_epic_v2_journal_tracks_completion_without_reusing_stale_records(self):
        base = self.root.parent
        journal = base / "com.epicgames.eglv2/installations.jsonl"
        journal.parent.mkdir()
        header = {"version": 1, "entries": 1}
        game = {"installationId": "private", "dir": str(self.root), "platform": "Windows",
                "launchExecutable": sc.EXE, "launchCommand": "private", "complete": True,
                "version": "International_RETAIL_20230908_"}
        pending = dict(game, complete=False)

        def write(*events):
            journal.write_text("\n".join(json.dumps(r) for r in (header, *events)), encoding="utf-8-sig")

        with patch.dict(os.environ, {"ProgramData": str(base), "LOCALAPPDATA": str(base)}):
            write(pending, game)
            result = sc.snapshot(self.root, "epic", False, registered=True)
            self.assertEqual(result["client"], {"registered": True, "build": game["version"]})
            self.assertNotIn("private", json.dumps(result))
            index = base / "Epic/UnrealEngineLauncher/LauncherInstalled.dat"
            index.parent.mkdir(parents=True)
            index.write_text(json.dumps({"InstallationList": [
                {"InstallLocation": str(self.root), "AppVersion": "legacy"}]}))
            for last in (pending, dict(game, complete="false"), dict(game, platform="Linux"),
                         dict(game, dir=str(base)), {"installationId": "private"},
                         dict(game, installationId="second")):
                write(game, last)
                with self.assertRaisesRegex(ValueError, "Epic registration"):
                    sc.registration(self.root, "epic")
            write(dict(game, launchExecutable="Other.exe"))
            self.assertEqual(sc.registration(self.root, "epic")["build"], "legacy")
            journal.write_text('{"installationId":')
            with self.assertRaises(ValueError):
                sc.registration(self.root, "epic")

    def test_two_sources_and_non_disclosure(self):
        (self.root / "GraphicOptions.JSON").write_text("private data")
        (self.root / ".egstore").mkdir()
        (self.root / ".egstore/personal").write_text("private data")
        before = sc.inventory(self.root)
        result = self.scan()
        self.assertEqual(before, sc.inventory(self.root))
        self.assertNotIn("private data", json.dumps(result))
        self.assertNotIn(self.root.parent.name, json.dumps(result))
        self.assertEqual(result["embedded"]["count"], 2)
        self.assertEqual(result["packaged"]["count"], 3)
        self.assertEqual(result["packaged"]["unique"], 2)
        self.assertEqual(result["sha256"][sc.CODE], sc.sha256_file(self.root / sc.CODE))
        self.assertFalse(result["matches_steam_exe_bytes"])
        self.assertIn("kStockGeometrySteamPins", result["source_pins"])

    def test_same_render_code_is_not_executable_equality(self):
        before = self.scan("steam")
        (self.root / sc.EXE).write_bytes(image(2))
        diff = sc.comparison(before, self.scan())
        self.assertTrue(diff["same_text_section"])
        self.assertFalse(diff["same_bytes"][sc.EXE])
        self.assertTrue(diff["same_shader_multisets"]["packaged"])
        self.assertFalse(diff["same_shader_multisets"]["embedded"])

    def test_order_compression_and_multiplicity(self):
        before = self.scan()
        (self.root / sc.CODE).write_bytes(record(2, 0) * 2 + record(1, 0))
        diff = sc.comparison(before, self.scan())
        self.assertFalse(diff["same_bytes"][sc.CODE])
        self.assertTrue(diff["same_shader_multisets"]["packaged"])
        (self.root / sc.CODE).write_bytes(record(1) + record(2))
        self.assertFalse(sc.comparison(before, self.scan())["same_shader_multisets"]["packaged"])

    def test_header_and_trailing_garbage_do_not_count_as_embedded_programs(self):
        blob = sc.SPIRV + bytes(32) + program(1) + program(2)[:-4]
        self.assertEqual(list(sc.embedded_ids(blob)), [(len(program(1)), hashlib.sha256(program(1)).digest())])

    def test_no_matching_by_absence(self):
        (self.root / sc.CODE).unlink()
        result = self.scan()
        self.assertEqual(result["embedded"]["count"], 2)
        self.assertIsNone(sc.comparison(result, result)["same_bytes"][sc.CODE])
        self.assertIsNone(sc.comparison(result, result)["same_shader_multisets"]["packaged"])
        self.assertIsNone(sc.comparison(result, self.scan(modules=False))["same_source_matches"])

    def test_no_heavy_reads_on_incomplete_install(self):
        (self.root / "BigFile_PC.d13").touch()
        with patch.object(sc, "pe_summary") as pe, self.assertRaisesRegex(ValueError, "Empty"):
            self.scan()
        pe.assert_not_called()
        (self.root / sc.EXE).unlink()
        with self.assertRaisesRegex(ValueError, "Missing"):
            self.scan()

    def test_changed_install_does_not_publish_snapshot(self):
        a = sc.inventory(self.root)
        with patch.object(sc, "inventory", side_effect=[a, {**a, sc.CODE: None}]):
            with self.assertRaisesRegex(ValueError, "changed"):
                self.scan()

    def test_bad_pe_range_is_rejected(self):
        (self.root / sc.EXE).write_bytes(image()[:-20])
        with self.assertRaisesRegex(ValueError, "Incomplete PE"):
            self.scan()

    def test_observer_only_counts_exact_reference_locations_in_text(self):
        digest = hashlib.sha256(b"test only").hexdigest()
        wrong = hashlib.sha256(b"something else").hexdigest()
        # The same bytes at a different position must not be accepted.
        pins = [(0x1000, 9, digest), (0x1001, 9, digest), (0x1000, 9, wrong)]
        fake = image()
        struct.pack_into("<I", fake, 152 + 12, 0x1000)
        (self.root / sc.EXE).write_bytes(fake)
        with patch.object(sc, "observer_regions", return_value=[("test", pins)]):
            first = self.scan()
            self.assertEqual(first["pe"]["steam_region_checks_on_disk"]["test"], {"matched": 1, "total": 3})
            self.assertFalse(first["matches_steam_exe_bytes"])
            fake[512] ^= 1
            (self.root / sc.EXE).write_bytes(fake)
            diff = sc.comparison(first, self.scan())
        self.assertEqual(diff["region_groups_with_different_counts"], ["test"])
        self.assertFalse(diff["same_text_section"])

    def test_source_inventory_includes_math_and_hud(self):
        groups = dict(sc.observer_regions())
        self.assertEqual(len(groups["native_camera_math_code"]), 23)
        self.assertEqual(len(groups["stock_late_eye_code"]), 3)
        hud = sc.pin_coverage(set(), {(4, bytes.fromhex("684ded5403a9d805") + bytes(24))})["hud_prefixes"]
        self.assertEqual(hud["found"], 1)
        self.assertEqual(hud["in_exe"], 1)
        self.assertEqual(hud["in_package"], 0)

    def test_rejects_invalid_cache_without_losing_basic_inventory(self):
        bad = zlib.compress(b"QDIF" + struct.pack("<I", 0xffffffff) + program(1))
        for payload in (b"x", record(1)[:-1], struct.pack("<I", sc.MAX_RECORD + 1),
                        struct.pack("<I", len(bad)) + bad, b"\x01\0\0\0x"):
            with self.subTest(size=len(payload)):
                (self.root / sc.CODE).write_bytes(payload)
                with self.assertRaisesRegex(ValueError, "record 1"):
                    self.scan()
        self.assertIsNone(self.scan(modules=False)["packaged"])

    def test_new_pipeline_cache_is_not_a_shader_or_engine_change(self):
        before = self.scan()
        (self.root / sc.STATS).write_bytes(b"Number of created pipelines = 42\r\nTime spent = 4.75s\r\n")
        (self.root / sc.RUNTIME[1]).write_bytes(b"runtime cache")
        after = self.scan()
        self.assertEqual(after["compilation_stats"], {"created_pipelines": 42, "seconds": 4.75})
        diff = sc.comparison(before, after)
        self.assertTrue(diff["same_bytes"][sc.EXE])
        self.assertTrue(diff["same_source_matches"])
        self.assertEqual(diff["runtime_metadata_changed"], list(sc.RUNTIME[:2]))

    def test_watch_is_bounded_and_emits_only_changes(self):
        output = io.StringIO()

        def tick(_):
            (self.root / sc.STATS).touch(exist_ok=True)

        with redirect_stdout(output), patch.object(sc.time, "monotonic", side_effect=[0, 0, 2]), \
                patch.object(sc.time, "sleep", side_effect=tick), patch.object(Path, "open") as opened:
            sc.watch(self.root, 2)
        opened.assert_not_called()
        first, second = map(json.loads, output.getvalue().splitlines())
        self.assertIsNone(first["changed"][sc.STATS])
        self.assertEqual(list(second["changed"]), [sc.STATS])
        with self.assertRaises(ValueError):
            sc.watch(self.root, -1)
