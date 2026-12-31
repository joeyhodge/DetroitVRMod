"""Read-only Detroit storefront comparison. Not part of the game launcher."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import struct
import time
import zlib

REPO = Path(__file__).resolve().parents[1]
EXE = "DetroitBecomeHuman.exe"
CODE = "ShaderCache/ShaderCode.bin"
STATS = "ShaderCache/ShaderPipelineCreationStats.txt"
SHADERS = (CODE, "ShaderCache/MainPipelineStates.bin", "ShaderCache/SecondaryPipelineStates.bin")
STATIC = (EXE, "BigFile_PC.idx", "BigFile_PC.dep") + SHADERS
RUNTIME = (STATS, "ShaderCache/VkPipelineCache.bin", "ShaderCache/VkPipelineCache.bak",
           "GraphicOptions.JSON", "WindowInfo.JSON")
MAX_RECORD = 8 << 20
SPIRV = b"\x03\x02\x23\x07"
SCHEMA = "detroitvr-install-v1"


def check(condition, message):
    if not condition:
        raise ValueError(message)


def epic_registrations():
    local = os.environ.get("LOCALAPPDATA")
    journal = Path(local) / "com.epicgames.eglv2/installations.jsonl" if local else None
    if journal and journal.is_file():
        # Keep only Detroit records, not launch commands or client identities.
        latest = {}
        seen = False
        with journal.open(encoding="utf-8-sig") as stream:
            for line in stream:
                if not line.strip():
                    continue
                row = json.loads(line)
                check(isinstance(row, dict), "Invalid Epic installation journal record")
                key = row.get("installationId")
                if isinstance(key, str):
                    key = key.casefold()
                    latest.pop(key, None)
                if str(row.get("launchExecutable", "")).casefold() != EXE.casefold():
                    continue
                seen = True
                check(isinstance(key, str) and key, "Missing Epic installation ID")
                if (row.get("complete") is True and str(row.get("platform", "")).casefold() == "windows"
                        and isinstance(row.get("dir"), str)):
                    latest[key] = (row["dir"], row.get("version", ""))
        if seen:
            return list(latest.values())
    index = Path(os.environ["ProgramData"]) / "Epic/UnrealEngineLauncher/LauncherInstalled.dat"
    entries = json.loads(index.read_text(encoding="utf-8-sig"))["InstallationList"]
    return [(entry.get("InstallLocation"), entry.get("AppVersion", "")) for entry in entries]


def registration(root, store):
    # Only accept an exact installation directory. Never replay arguments
    # from store metadata or include account identifiers in the report.
    root = root.absolute()
    if store == "steam":
        manifest = root.parent.parent / "appmanifest_1222140.acf"
        fields = dict(re.findall(r'^\s*"(appid|installdir|buildid)"\s+"([^"]+)"\s*$',
                                 manifest.read_text(encoding="utf-8-sig"), re.M))
        check(fields.get("appid") == "1222140" and root.parent.name.lower() == "common"
              and root.name.lower() == fields.get("installdir", "").lower(),
              "Not the Steam install registered for app 1222140")
        build = fields.get("buildid", "")
    else:
        matches = [version for location, version in epic_registrations()
                   if isinstance(location, str) and Path(location) == root]
        check(len(matches) == 1, "Expected one Epic registration at this location; check install status")
        build = matches[0]
    valid = isinstance(build, str) and re.fullmatch(r"[\w.+-]{1,96}", build)
    return {"registered": True, "build": build if valid else None}


def stamp(path):
    try:
        s = path.lstat()
    except FileNotFoundError:
        return None
    check(stat.S_ISREG(s.st_mode) and not (getattr(s, "st_file_attributes", 0) &
          stat.FILE_ATTRIBUTE_REPARSE_POINT), f"Not a regular file: {path.name}")
    return s.st_size, s.st_mtime_ns, s.st_ino


def inventory(root):
    # Check for incomplete downloads before reading any large file. Don't
    # descend into .egstore, other stores' files or unrelated captures.
    check(root.is_dir(), "Expected an installed Detroit directory")
    cache = root / "ShaderCache"
    if cache.exists():
        check(cache.is_dir() and cache.resolve().parent == root.resolve() and not cache.is_symlink(),
              "Expected a local ShaderCache directory")
    files = {name: stamp(root / name) for name in STATIC + RUNTIME}
    for p in root.iterdir():
        if re.fullmatch(r"BigFile_PC\.d(at|\d{2})", p.name, re.I):
            info = stamp(p)
            check(info, "Archive list changed; wait for installation to finish")
            files[p.name.lower()] = info
    for name in (EXE, "BigFile_PC.idx", "bigfile_pc.dat"):
        check(files.get(name), f"Missing {name}; wait for installation to finish")
    for name, info in files.items():
        if name not in RUNTIME:
            check(info is None or info[0] > 0, f"Empty {name}; incomplete installation")
    return files


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def embedded_ids(section):
    # Raw SPIR-V arrays have no total-length field. Follow instruction word
    # counts through the final OpFunctionEnd, including consecutive functions.
    # These are candidates, not a substitute for validating a live pipeline.
    for match in re.finditer(SPIRV, section):
        start = match.start()
        pos = start + 20
        limit = min(start + MAX_RECORD, len(section))
        if pos > limit:
            continue
        version, _, bound, schema = struct.unpack_from("<4I", section, start + 4)
        if (version & 0xffff00ff) != 0x10000 or version > 0x10600 or not bound or schema:
            continue
        entry = function = False
        while pos + 4 <= limit:
            op, words = struct.unpack_from("<HH", section, pos)
            pos += 4 * words
            if not words or pos > limit:
                break
            if op == 15 and words >= 4:  # OpEntryPoint
                entry = True
            elif op == 54 and words == 5:  # OpFunction
                function = True
            elif op == 56 and words == 1:  # OpFunctionEnd
                if section[pos:pos + 4] == b"\x36\x00\x05\x00":
                    continue
                if entry and function:
                    yield pos - start, hashlib.sha256(memoryview(section)[start:pos]).digest()
                break


def observer_regions():
    # Use the exact existing Steam reference ranges, not a search for similar
    # code. On-disk mismatches can also result from loader transformations.
    engine = REPO / "src/engine"
    observer = (engine / "PrivateNativeCameraObserver.cpp").read_text(encoding="utf-8")
    targets = (engine / "StockNativeTargetPool.inl").read_text(encoding="utf-8")
    math = (engine / "NativeCameraMathCode.hpp").read_text(encoding="utf-8")
    frustum = (engine / "NativeLateEyeFrustum.hpp").read_text(encoding="utf-8")
    constants = dict(re.findall(r"(\w+_stock_prepare_rva)\s*=\s*(0x[0-9a-f]+);", frustum))
    groups = dict(re.findall(r"constexpr Region (\w+)\[\]\s*\{(.*?)\};", observer + targets, re.S))
    groups["native_camera_math_code"] = math
    groups["temporal"] = next((line for line in observer.splitlines()
                               if line.startswith("constexpr Region pinnedTemporalRegion")), "")
    check(groups.keys() >= {"regions", "worker_drain_code", "late_eye_code", "eye_placement_code",
                            "stock_late_eye_code", "display_loop_code", "target_pool_code"},
          "Unexpected camera reference tables")
    for name, table in groups.items():
        pins = []
        for address, size, digest in re.findall(r'\{\s*([\w:]+),\s*(\w+),\s*"([0-9a-f]{64})"', table):
            if address.startswith("NativeLateEyeFrustum::"):
                address = constants[address.split("::")[1]]
            pins.append((int(address, 0), int(size, 0), digest))
        check(pins and len(pins) == table.count('"') // 2, f"Unexpected region table: {name}")
        yield name, pins


def observer_matches(f, sections):
    def matches(rva, size, digest):
        for base, raw_size, offset in sections:
            if base <= rva and rva + size <= base + raw_size:
                f.seek(offset + rva - base)
                return hashlib.sha256(f.read(size)).hexdigest() == digest
        return False

    steam = {name: {"matched": sum(matches(*pin) for pin in pins), "total": len(pins)}
             for name, pins in observer_regions()}
    epic = epic_regions()
    return steam, {"matched": sum(matches(rva, size, digest) for rva, size, digest in epic.values()),
                   "total": len(epic)}


def epic_regions():
    raw = (REPO / "src/common/EpicCameraProfile.inl").read_text(encoding="ascii")
    rows = re.findall(r'\{(0x[0-9a-f]+),(0x[0-9a-f]+),(\d+),"([0-9a-f]{64})"\}', raw)
    result = {int(key, 16): (int(offset, 16), int(size), digest) for key, offset, size, digest in rows}
    check(result and len(rows) == len(result) == raw.count('"') // 2, "Unexpected Epic code table")
    return result


def pe_summary(path, modules):
    # This is a comparison of disk images, not a decision to use Steam offsets.
    with path.open("rb") as f:
        check(f.read(2) == b"MZ", "Invalid executable header")
        f.seek(60)
        pe, = struct.unpack("<I", f.read(4))
        f.seek(pe)
        sig, machine, count, timestamp, optional = struct.unpack("<4sHHI8xH2x", f.read(24))
        check(sig == b"PE\0\0" and machine == 0x8664 and 0 < count <= 96 and optional >= 60,
              "Expected a 64-bit Windows x86-64 application")
        header = f.read(optional)
        check(len(header) == optional and header[:2] == b"\x0b\x02", "Invalid PE32+ header")
        image_bytes, = struct.unpack_from("<I", header, 56)
        summary = {"machine": "x64", "image_bytes": image_bytes, "timestamp": timestamp,
                   "text_sha256": None}
        embedded = []
        sections = f.read(40 * count)
        check(len(sections) == 40 * count, "Incomplete PE section table")
        length = path.stat().st_size
        code = []
        for name, base, size, offset in struct.iter_unpack("<8s4xIII16x", sections):
            name = name.rstrip(b"\0")
            check(not size or offset + size <= length, "Incomplete PE section")
            if name == b".text" and size:
                check(not code, "Ambiguous .text section")
                code.append((base, size, offset))
                digest = hashlib.sha256()
                f.seek(offset)
                while size:
                    data = f.read(min(size, 1 << 20))
                    check(data, "Incomplete .text section")
                    digest.update(data)
                    size -= len(data)
                summary["text_sha256"] = digest.hexdigest()
            elif modules and name in (b".rdata", b".rsrc"):
                check(size <= 64 << 20, "Unexpectedly large shader container")
                f.seek(offset)
                embedded.extend(embedded_ids(f.read(size)))
        summary["steam_region_checks_on_disk"], summary["epic_region_checks_on_disk"] = observer_matches(f, code)
    return summary, embedded


def module_ids(stream, package_digest):
    # One size-prefixed zlib record at a time. Hash only the SPIR-V after
    # QDIF metadata; never write shader payloads or retain the whole cache.
    index = 0
    while prefix := stream.read(4):
        index += 1
        error = f"Unsupported or truncated shader record {index}"
        check(len(prefix) == 4, error)
        size, = struct.unpack("<I", prefix)
        check(0 < size <= MAX_RECORD, error)
        payload = stream.read(size)
        check(len(payload) == size, error)
        package_digest.update(prefix)
        package_digest.update(payload)
        decoder = zlib.decompressobj()
        try:
            data = decoder.decompress(payload, MAX_RECORD)
        except zlib.error:
            raise ValueError(error) from None
        check(decoder.eof and not decoder.unused_data and len(data) >= 8 and data[:4] == b"QDIF", error)
        start, = struct.unpack_from("<I", data, 4)
        module = memoryview(data)[start:]
        check(start >= 8 and len(module) >= 20 and len(module) % 4 == 0 and
              module[:4] == SPIRV, error)
        yield len(module), hashlib.sha256(module).digest()


def pin_coverage(packaged, embedded):
    # Read existing source identities rather than maintain a second pin list.
    # Only the first digest on each row names the original game program.
    engine = REPO / "src/engine"
    generated = REPO / "src/shaders/generated"
    sources = [engine / "StockGeometrySteam.hpp", generated / "QuanticIndexedMatrixReaders.hpp",
               generated / "QuanticAoColorReaders.hpp", generated / "QuanticZoneWriterPins.hpp",
               generated / "QuanticZoneValidityPins.hpp"]
    all_modules = packaged | embedded

    def coverage(total, found):
        # Compare full matching identities, not just counts or HUD prefixes.
        digest = hashlib.sha256()
        for _, value in sorted(found):
            digest.update(value)
        return {"found": len(found), "total": total, "in_exe": len(found & embedded),
                "in_package": len(found & packaged), "matches_sha256": digest.hexdigest()}

    result = {}
    for source in sources:
        text = source.read_text(encoding="utf-8")
        tables = re.findall(r"inline constexpr \w+ (\w+)\[\]\{(.*?)\};", text, re.S)
        check(tables, f"No shader pins in {source.name}")
        for name, table in tables:
            rows = [line.strip() for line in table.splitlines() if line.strip().startswith("{")]
            pins = set()
            for row in rows:
                match = re.match(r'\{\s*(\d+),[^"]*"([a-f0-9]{64})"', row)
                check(match, f"Unexpected pin format in {name}")
                pins.add((int(match[1]), bytes.fromhex(match[2])))
            check(pins, f"No shader pins in {name}")
            result[name] = coverage(len(pins), pins & all_modules)
    hud = (engine / "StockHud.hpp").read_text(encoding="utf-8")
    prefixes = set(re.findall(r"(?:vs|fs)\s*==\s*0x([a-f0-9]{16})ULL", hud))
    check(prefixes, "No HUD program prefixes")
    matched = {entry for entry in all_modules if entry[1][:8].hex() in prefixes}
    check(len({d[:8] for _, d in matched}) == len(matched), "Ambiguous HUD prefix")
    result["hud_prefixes"] = coverage(len(prefixes), matched)
    return result


def module_summary(records):
    if not records:
        return None
    # Ignore archive order and compression, but preserve repeated modules.
    combined = hashlib.sha256()
    for _, digest in sorted(records):
        combined.update(digest)
    return {"count": len(records), "unique": len(set(records)), "multiset_sha256": combined.hexdigest()}


def compilation_stats(path):
    with path.open("rb") as stream:
        data = stream.read(4096).decode("ascii", errors="ignore")
    values = {}
    count = re.search(r"^Number of created pipelines\s*=\s*(\d+)\s*$", data, re.M)
    elapsed = re.search(r"^Time spent\s*=\s*(\d+(?:\.\d+)?)s\s*$", data, re.M)
    if count:
        values["created_pipelines"] = int(count[1])
    if elapsed:
        values["seconds"] = float(elapsed[1])
    return values


def snapshot(root, store, modules, registered=False):
    client = registration(root, store) if registered else None
    before = inventory(root)
    pe, embedded = pe_summary(root / EXE, modules)
    hashes, packaged = {}, []
    for name in STATIC:
        if not before[name]:
            hashes[name] = None
        elif name == CODE and modules:
            package = hashlib.sha256()
            with (root / CODE).open("rb") as stream:
                packaged = list(module_ids(stream, package))
            hashes[name] = package.hexdigest()
        else:
            hashes[name] = sha256_file(root / name)
    stats = compilation_stats(root / STATS) if before[STATS] else None
    check(before == inventory(root), "Files changed during snapshot; retry when install and game are idle")
    if registered:
        check(client == registration(root, store), "Store registration changed during snapshot")
    identity = (REPO / "src/common/QuanticExecutableIdentity.hpp").read_text(encoding="ascii")
    expected = re.search(r'kQuanticVerifiedSteamHash\s*=\s*"([A-Fa-f0-9]{64})"', identity)
    check(expected, "Cannot identify the pinned Steam executable in the launcher")
    return {
        "schema": SCHEMA, "store_label": store, "client": client,
        "matches_steam_exe_bytes": hashes[EXE] == expected[1].lower(),
        "pe": pe, "sha256": hashes,
        "archive_sizes_only": {name: value[0] for name, value in before.items()
                               if name.startswith("bigfile_pc.")},
        "packaged": module_summary(packaged), "embedded": module_summary(embedded),
        "source_pins": pin_coverage(set(packaged), set(embedded)) if modules else None,
        "compilation_stats": stats,
        "runtime_files": {name: list(before[name][:2]) if before[name] else None for name in RUNTIME},
    }


def comparison(a, b):
    check(a["schema"] == b["schema"] == SCHEMA, "Expected two DetroitVR install snapshots")

    def equal(x, y):
        # Two absent files do not establish equality.
        return None if x is None or y is None else x == y

    reference = a["pe"]["steam_region_checks_on_disk"]
    candidate = b["pe"]["steam_region_checks_on_disk"]
    return {
        "same_bytes": {name: equal(a["sha256"][name], b["sha256"][name]) for name in STATIC},
        "same_text_section": equal(a["pe"]["text_sha256"], b["pe"]["text_sha256"]),
        "same_image_size": a["pe"]["image_bytes"] == b["pe"]["image_bytes"],
        "same_build_timestamp": a["pe"]["timestamp"] == b["pe"]["timestamp"],
        "region_groups_with_different_counts": [key for key in sorted(reference.keys() | candidate.keys())
                                                if reference.get(key) != candidate.get(key)],
        "same_archive_sizes_only": a["archive_sizes_only"] == b["archive_sizes_only"],
        "same_shader_multisets": {
            where: equal((a[where] or {}).get("multiset_sha256"), (b[where] or {}).get("multiset_sha256"))
            for where in ("packaged", "embedded")
        },
        "same_source_matches": equal(a["source_pins"], b["source_pins"]),
        "runtime_metadata_changed": [name for name in RUNTIME
                                     if a["runtime_files"][name] != b["runtime_files"][name]],
    }


def watch(root, seconds):
    check(0 <= seconds <= 3600, "Choose 0 to 3600 seconds")
    check(root.is_dir() and (root / EXE).is_file(), "Expected an installed Detroit directory")
    start = time.monotonic()
    previous = {}
    while True:
        current = {}
        for name in RUNTIME + SHADERS:
            try:
                info = stamp(root / name)
                current[name] = info[:2] if info else None
            except (PermissionError, FileNotFoundError):
                current[name] = "busy"
        delta = {k: v for k, v in current.items() if k not in previous or v != previous[k]}
        elapsed = time.monotonic() - start
        if delta:
            print(json.dumps({"seconds": round(elapsed, 2), "changed": delta}), flush=True)
        previous = current
        if elapsed >= seconds:
            return
        time.sleep(min(2, seconds - elapsed))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    scan = commands.add_parser("snapshot", help="Inventory a finished, idle installation")
    scan.add_argument("store", choices=("steam", "epic"), help="Descriptive label only")
    scan.add_argument("root", type=Path)
    scan.add_argument("--registered", action="store_true", help="Require matching local store registration")
    scan.add_argument("--modules", action="store_true", help="Compare shader identities to source pins")
    compare = commands.add_parser("compare", help="Compare two snapshot JSON files")
    compare.add_argument("reports", nargs=2, type=Path)
    monitor = commands.add_parser("watch", help="Observe file metadata only during a normal flat launch")
    monitor.add_argument("root", type=Path)
    monitor.add_argument("--seconds", type=int, default=1200)
    args = parser.parse_args()
    try:
        if args.command == "watch":
            watch(args.root, args.seconds)
            return
        if args.command == "snapshot":
            result = snapshot(args.root, args.store, args.modules, args.registered)
        else:
            result = comparison(*(json.loads(p.read_text(encoding="utf-8-sig")) for p in args.reports))
        print(json.dumps(result, indent=2, sort_keys=True, allow_nan=False))
    except (OSError, ValueError, KeyError, TypeError, AttributeError, struct.error) as exc:
        parser.exit(1, f"Storefront check failed: {exc}\n")


if __name__ == "__main__":
    main()
