#!/usr/bin/env python3
"""Report Cerulean Crescent's chapter events and roster assets from the local ROM."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re

from inspect_cc_rom import (
    CHAPTER_COUNT, CHAPTER_STRIDE, ROM_LIMIT, TABLES, TEXT_END, US_FILENAME,
    US_SHA1, US_SIZE, WINDOWS_ROM_DIR, address, bounded_read, chapter_group_events,
    decode_menu_label, hexnum, rom_offset, u16, u32, walk_event_scripts,
)


ROOT = Path(__file__).resolve().parents[2]
DEFAULT_ROM = WINDOWS_ROM_DIR / "CeruleanCrescent.gba"


def map_dimensions(data, offset):
    # GBA LZ77 map layouts begin with two literals: width and height.
    if data[offset] != 0x10 or data[offset + 4] & 0xC0:
        raise ValueError(f"invalid compressed map header at {address(offset)}")
    width, height = data[offset + 5:offset + 7]
    if not width or not height or u32(data, offset) >> 8 < 2 + 2 * width * height:
        raise ValueError(f"invalid map dimensions at {address(offset)}")
    return [width, height]


def roster(data, pointer):
    offset = rom_offset(data, pointer, 20)
    if offset is None:
        raise ValueError(f"invalid unit roster pointer {hexnum(pointer)}")
    for site in range(offset, min(offset + 256 * 20, len(data) - 19), 20):
        pid, jid = data[site:site + 2]
        if not pid:
            return
        yield pid, jid, tuple(data[site + 12:site + 16])
    raise ValueError(f"unterminated unit roster at {hexnum(pointer)}")


def custom_spells(data, targets):
    dispatch = targets["spell_animation_dispatch"]
    custom = {index for index in range(108)
              if u32(data, dispatch + index * 4) == 0x0895D7ED}
    table = targets["item_spell_associations"]
    spells = {}
    for index in range(256):
        site = table + index * 16
        item = u16(data, site)
        if item == 0xFFFF:
            return {item: spell for item, spell in spells.items() if spell in custom}
        spells.setdefault(item, u16(data, site + 4))
    raise ValueError("unterminated item spell association table")


def audit(data, clean):
    targets = {name: rom_offset(data, u32(data, anchor)) for name, anchor, _ in TABLES}
    skills = (ROOT / "include/cc_skills.h").read_text(encoding="utf-8")
    personal, class_skills = (
        int(re.search(rf"CC_ADDR_{kind}_SKILL_TABLE\s+(0x[0-9A-Fa-f]+)", skills)[1], 16)
        - 0x08000000 for kind in ("PERSONAL", "CLASS")
    )
    # Cerulean's generated Port_GbaFunc table uses the US function list, plus CC ASMCs in src/cc_skills.c.
    names = (ROOT / "port/data/rom_funcs_us.txt").read_text(encoding="utf-8")
    native = {int(addr, 16): name for name, addr in map(str.split, names.splitlines())}
    cc_skills_src = (ROOT / "src/cc_skills.c").read_text(encoding="utf-8")
    for addr, name in re.findall(r"\{\s*(0x[0-9A-Fa-f]+)u?,\s*(CcAsmc_\w+)\s*\}", cc_skills_src):
        native[int(addr, 16) & ~1] = name
    spells = custom_spells(data, targets)

    chapters = []
    for chapter_id in range(CHAPTER_COUNT):
        row = targets["chapters"] + chapter_id * CHAPTER_STRIDE
        map_id, event_id = data[row + 8], data[row + 0x74]
        if not map_id or not event_id:
            continue
        map_ptr = u32(data, targets["map_layouts"] + map_id * 4)
        group_ptr = u32(data, targets["chapter_event_groups"] + event_id * 4)
        layout, group = rom_offset(data, map_ptr, 7), rom_offset(data, group_ptr, 0x50)
        if layout is None or group is None:
            raise ValueError(f"chapter {chapter_id} has an invalid layout or event group")

        roots = chapter_group_events(data, group)
        loads = {u32(data, group + field) for field in range(0x28, 0x48, 4)}
        units, calls, dynamic = set(), {}, set()
        for site, opcode, length in walk_event_scripts(data, roots):
            if length != 8:
                continue
            if opcode == 0x0D:
                pointer = u32(data, site + 4)
                entry = rom_offset(data, pointer & ~1, 2)
                if entry is not None:
                    implementation = native.get(pointer & ~1)
                    custom = entry >= TEXT_END or data[entry:entry + 8] != clean[entry:entry + 8]
                    calls[pointer] = {"address": hexnum(pointer), "custom": custom,
                                      "status": "handled" if implementation else "UNHANDLED",
                                      "native": implementation}
            elif opcode == 0x2C and data[site] & 0xF != 3:
                pointer = u32(data, site + 4)
                if pointer & 0x80000000:
                    dynamic.add(site)
                else:
                    loads.add(pointer)
            elif opcode == 0x32:
                pid = u16(data, site + 2)
                if 0 < pid <= 0xFF:
                    units.add((pid, 0, ()))
                else:
                    dynamic.add(site)
            elif opcode in (0x0A, 0x0B) and u32(data, site + 4) & 0x80000000:
                dynamic.add(site)

        for pointer in sorted(loads - {0}):
            units.update(roster(data, pointer))
        pids = {pid for pid, _, _ in units}
        classes = {jid or data[targets["characters"] + (pid - 1) * 0x34 + 5]
                   for pid, jid, _ in units} - {0}
        items = {item for _, _, inventory in units for item in inventory} - {0}
        title = decode_menu_label(data, targets, u16(data, row + 0x70))
        chapters.append({
            "id": chapter_id, "title": title or "",
            "map": hexnum(map_ptr), "dimensions": map_dimensions(data, layout),
            "event_group": hexnum(group_ptr),
            "asmcs": [calls[pointer] for pointer in sorted(calls)],
            "characters": sorted(pids), "classes": sorted(classes), "items": sorted(items),
            "personal_skills": sorted({data[personal + pid] for pid in pids} - {0}),
            "class_skills": sorted({data[class_skills + jid] for jid in classes} - {0}),
            "custom_spells": sorted({spells[item] for item in items if item in spells}),
            "unresolved_commands": sorted(address(site) for site in dynamic),
        })
    return chapters


def markdown(chapters, digest):
    lines = [
        "# Cerulean Crescent chapter audit", "",
        f"Generated by `python tools/port/cc_chapter_audit.py` from ROM SHA-1 `{digest}`.", "",
        "Chapter IDs are ROM map IDs in decimal. Asset IDs are hexadecimal.",
        "ASMC status reflects the current native dispatch table. Targets outside vanilla",
        "code or with changed entry bytes are classified as custom.",
        "Static coverage includes all branches, literal event calls, chapter roster pointers,",
        "literal LOAD commands and single-unit spawns. The last column counts unresolved",
        "slot-based calls and loads. Runtime-only inventory and units from previous chapters",
        "can add assets. Alternate maps can share the same event group.", "",
        "Run `python tools/port/cc_chapter_smoke.py` for First Blood (57), Sightseeing (0)",
        "and Friendly Locals (1), or pass ROM map IDs as arguments. The shared harness",
        "checks both hovers and that the stat screen opens. Cutscene maps and maps without",
        "visible units of both factions can fail those checks. ASMC warnings are reported",
        "independently of scenario pass/fail. Run artifacts include the full warning log.",
        "",
        "| ID | Chapter | Map | Event group | ASMCs | Personal skills | Class skills | Classes | Items | Custom spells | Dynamic |",
        "| ---: | --- | --- | --- | --- | --- | --- | --- | --- | --- | ---: |",
    ]

    def ids(values):
        return " ".join(f"`{value:02X}`" for value in values) or "—"

    for ch in chapters:
        calls = "<br>".join(
            f"`{call['address']}` {call['status']}"
            + (f" (`{call['native']}`)" if call["native"] else "")
            + ("" if call["custom"] else " (vanilla)") for call in ch["asmcs"]
        )
        width, height = ch["dimensions"]
        title = ch["title"].replace("|", r"\|")
        fields = [str(ch["id"]), title, f"{width}×{height} `{ch['map']}`",
                  f"`{ch['event_group']}`", calls or "—"]
        fields.extend(ids(ch[key]) for key in ("personal_skills", "class_skills", "classes",
                                               "items", "custom_spells"))
        fields.append(str(len(ch["unresolved_commands"])))
        lines.append("| " + " | ".join(fields) + " |")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rom", type=Path, default=Path(os.environ.get("FE8_CC_ROM", DEFAULT_ROM)))
    parser.add_argument("--us-rom", type=Path)
    parser.add_argument("--output", type=Path, help="report path (default: docs/CC-CHAPTER-AUDIT.md or JSON stdout)")
    parser.add_argument("--format", choices=("markdown", "json"), default="markdown")
    args = parser.parse_args()
    us_rom = args.us_rom or args.rom.with_name(US_FILENAME)
    if args.us_rom is None and not us_rom.is_file():
        us_rom = WINDOWS_ROM_DIR / US_FILENAME
    output = args.output
    if output is None and args.format == "markdown":
        output = ROOT / "docs/CC-CHAPTER-AUDIT.md"
    if output and output.resolve() in {args.rom.resolve(), us_rom.resolve()}:
        parser.error("--output must differ from the input ROMs")
    try:
        data = bounded_read(args.rom, ROM_LIMIT)
        clean = bounded_read(us_rom, US_SIZE)
        digest = hashlib.sha1(data).hexdigest()
        expected = (ROOT / "fe8_cc.sha1").read_text(encoding="utf-8").split()[0]
        if digest != expected or hashlib.sha1(clean).hexdigest() != US_SHA1:
            raise ValueError("requires the repository's Cerulean Crescent ROM and clean FE8 US ROM")
        chapters = audit(data, clean)
        report = (markdown(chapters, digest) if args.format == "markdown" else
                  json.dumps({"rom_sha1": digest, "chapters": chapters}, indent=2) + "\n")
        if output:
            output.write_text(report, encoding="utf-8", newline="\n")
    except (OSError, ValueError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")
    if output:
        print(f"Audited {len(chapters)} chapter maps. Wrote {output}")
    else:
        print(report, end="")


if __name__ == "__main__":
    main()
