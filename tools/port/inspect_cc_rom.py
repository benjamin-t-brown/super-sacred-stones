#!/usr/bin/env python3
"""Audit a local Cerulean Crescent GBA image against verified clean FE8 US.

The default report is JSON on stdout. --output writes the same report to a
file. --ups optionally verifies the patch against both ROMs. --us-symbols
accepts the upstream FE8U nm listing to annotate changed regions.
"""

import argparse
from bisect import bisect_right
from collections import defaultdict, deque
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
import zlib


ROM_BASE = 0x08000000
ROM_LIMIT = 0x02000000
US_SIZE = 0x01000000
US_SHA1 = "c25b145e37456171ada4b0d440bf88a19f4d509f"
US_FILENAME = "Fire Emblem - The Sacred Stones (USA, Australia).gba"
WINDOWS_ROM_DIR = Path("C:/progs/msys2/tmp/opencode/rom")
TEXT_END = 0xD74C8  # First .rodata, gUninitializedMemory (ldscript.txt).
ARM_CORE_END = 0xA20
CHAPTER_STRIDE = 0x94
CHAPTER_COUNT = (0x8B363C - 0x8B0890) // CHAPTER_STRIDE
# FEBuilderGBA ROMFE8U.cs, corroborated against the clean US ROM.
# (name, a known consumer's literal/slot, expected clean US file offset).
TABLES = (
    ("chapters", 0x03462C, 0x8B0890),
    ("characters", 0x010108, 0x803D64),
    ("classes", 0x019458, 0x807110),  # Zero-indexed base, before gClassData.
    ("items", 0x0177C0, 0x809B10),
    ("text", 0x00A2A0, 0x15D48C),
    ("huffman_tree", 0x0006E0, 0x15A72C),
    ("huffman_root_pointer", 0x0006DC, 0x15D488),
    ("portraits", 0x005524, 0x8ACBC4),
    ("map_tilesets_and_palettes", 0x019968, 0x8B363C),
    ("map_tile_configuration", 0x019900, 0x8B363C),
    ("map_layouts", 0x034680, 0x8B363C),
    ("map_changes", 0x0346AC, 0x8B363C),
    ("map_tile_animation", 0x030134, 0x8B363C),
    ("chapter_event_groups", 0x0346DC, 0x8B363C),
    ("battle_animations", 0x059BD8, 0xC00008),
    ("battle_animation_palettes", 0x059BFC, 0xEF8008),
    ("character_palette_ids", 0x057394, 0x95EEA4),
    ("character_palette_classes", 0x0575B4, 0x95E0A4),
    ("item_spell_associations", 0x058014, 0x8AFBD8),
    ("spell_animation_dispatch", 0x05B3F8, 0x5D4E60),
    ("songs", 0x0028BC, 0x224470),
    ("event_dispatch_low", 0x00CEE0, 0x591B28),
    ("event_dispatch_world_map", 0x00CF08, 0x591C98),
    ("event_list_dispatch", 0x082F0C, 0x9E84F4),
    ("battle_quotes", 0x0846AC, 0x9EC6BC),
    ("defeat_quotes", 0x08472C, 0x9ECD4C),
    ("forced_deployment", 0x08483C, 0x9ED64C),
    ("world_map_begin_events", 0x0BA3D0, 0x8B39EC),
    ("world_map_intro_events", 0x0BA41C, 0x8B3AD8),
    ("conversation_backgrounds", 0x00E894, 0x95DD1C),
    ("item_icons", 0x0036B4, 0x5926F4),
    ("item_icon_palette", 0x0035D0, 0x5996F4),
    ("standing_map_sprites", 0x026730, 0x8AF880),
    ("moving_map_sprites", 0x079584, 0x9A2E00),
    ("affinity_bonuses", 0x028534, 0x8B05F8),
    ("promotion_branches", 0x0CC7D0, 0x95DFA4),
    ("sound_room", 0x01BC14, 0xA20E74),
    ("boss_battle_music", 0x072908, 0x758A60),
    ("footstep_dispatch", 0x078DD4, 0x078DD8),
    ("prep_shop_inventory", 0x099E64, 0xA188E4),
    ("ending_titles", 0x0B6728, 0xA3D1B0),
    ("ending_entries_eirika", 0xA3D1A8, 0xA3CD68),
    ("unit_menu_items", 0x59D1F8, 0x59CA34),
    ("map_menu_items", 0x59D21C, 0x59CE6C),
    ("item_menu_items", 0x59D120, 0x59C5B4),
    ("status_help_stats", 0x0889D8, 0xA00BC4),
    ("status_help_ranks", 0x0889F8, 0xA00F44),
    ("world_map_palette_map", 0x0BA800, 0xA96064),
    ("misc_ui_graphics", 0x0156AC, 0x59E8E0),
    ("battle_backgrounds", 0x075A68, 0x75A794),
    ("summon_config", 0x02442C, 0x95F5A4),
    ("battle_hud_background", 0x051F68, 0x801C14),
    ("battle_hud_left_name", 0x051FC8, 0x801F7C),
    ("battle_hud_left_item", 0x052028, 0x801FF4),
    ("battle_hud_right_name", 0x052088, 0x802044),
    ("battle_hud_right_item", 0x052164, 0x8020BC),
    ("ai_staff_dispatch", 0x03FA3C, 0x0D868C),
    ("ai_staff_dispatch_first", 0x03FAE0, 0x0D8690),
    ("item_usability_dispatch", 0x0288AC, 0x0288B0),
    ("item_effect_dispatch", 0x02FC8C, 0x02FC90),
    ("staff_target_dispatch", 0x028E88, 0x028E8C),
    ("staff_animation_dispatch", 0x072590, 0x072594),
    ("stat_booster_dispatch", 0x02F8B4, 0x02F8B8),
    ("guide_chapters", 0x0CE1FC, 0xB12AE0),
)
US_EXTENTS = {
    "characters": 0x807164 - 0x803D64,
    "classes": 0x809B10 - 0x807110,
    "items": 0x80B808 - 0x809B10,
    "chapters": CHAPTER_COUNT * CHAPTER_STRIDE,
    "text": 0x1609BC - 0x15D48C,
    "huffman_tree": 0x15D488 - 0x15A72C,
    "huffman_root_pointer": 4,
    "songs": 0x2263B0 - 0x224470,
    "event_dispatch_low": 0x46 * 4,
    "event_dispatch_world_map": 0x50 * 4,
    "event_list_dispatch": 0x11 * 8,
    "character_palette_ids": 7 * 256,
    "character_palette_classes": 7 * 256,
    "world_map_begin_events": 0x8B3AD8 - 0x8B39EC,
    "world_map_intro_events": 0x8B3BC4 - 0x8B3AD8,
    "item_icon_palette": 32,
}
RECORD_SIZES = {
    "chapters": 0x94, "characters": 0x34, "classes": 0x54, "items": 0x24,
    "portraits": 0x1C, "text": 4, "songs": 8, "battle_animations": 0x20,
    "battle_animation_palettes": 0x10, "item_spell_associations": 0x10,
    "map_tilesets_and_palettes": 4, "map_tile_configuration": 4,
    "map_layouts": 4, "map_changes": 4, "map_tile_animation": 4,
    "chapter_event_groups": 4,
}
DISPATCH_LAYOUTS = {
    "event_dispatch_low": (0x46, 4, 0),
    "event_dispatch_world_map": (0x50, 4, 0),
    "event_list_dispatch": (0x11, 8, 0),
    "spell_animation_dispatch": ((0x5D4F84 - 0x5D4E60) // 4, 4, 0),
}
MENU_FIELDS = ("available", "draw", "select", "idle", "switch_in", "switch_out")
EVENT_LIST_LENGTHS = (1, 3, 3, 4, 4, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 4, 4)


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def hexnum(value):
    return f"0x{value:08X}"


def address(offset):
    return hexnum(ROM_BASE + offset)


def rom_offset(data, value, size=1):
    offset = value - ROM_BASE
    return offset if 0 <= offset <= len(data) - size else None


def describe_rom(data):
    if not 0xC0 <= len(data) <= ROM_LIMIT:
        raise ValueError("GBA ROM size must be between 192 bytes and 32 MiB")
    return {
        "sha1": hashlib.sha1(data).hexdigest(),
        "size_bytes": len(data),
        "title": data[0xA0:0xAC].rstrip(b"\x00 ").decode("ascii", errors="replace"),
        "game_code": data[0xAC:0xB0].decode("ascii", errors="replace"),
        "header_checksum_valid": (-0x19 - sum(data[0xA0:0xBD])) & 0xFF == data[0xBD],
    }


def bounded_read(path, limit):
    with path.open("rb") as stream:
        data = stream.read(limit + 1)
    if len(data) > limit:
        raise ValueError(f"{path} exceeds the {limit}-byte input limit")
    return data


def verify_ups(path, clean, patched):
    """Check UPS1 sizes and CRCs, then replay its XOR runs."""
    patch = bounded_read(path, 3 * ROM_LIMIT + 32)
    if len(patch) < 18 or patch[:4] != b"UPS1":
        raise ValueError("invalid UPS1 header")
    end = len(patch) - 12
    input_crc, output_crc, patch_crc = struct.unpack_from("<III", patch, end)
    if (zlib.crc32(clean), zlib.crc32(patched), zlib.crc32(patch[:-4])) != (
        input_crc, output_crc, patch_crc
    ):
        raise ValueError("UPS CRC mismatch (clean ROM, patched ROM, or UPS file)")
    cursor = 4

    def read_number():
        nonlocal cursor
        value, shift = 0, 1
        for _ in range(5):
            if cursor >= end:
                break
            byte = patch[cursor]
            cursor += 1
            value += (byte & 0x7F) * shift
            if byte & 0x80:
                return value
            shift <<= 7
            value += shift
        raise ValueError("invalid UPS variable-length integer")

    if (read_number(), read_number()) != (len(clean), len(patched)):
        raise ValueError("UPS declared ROM sizes do not match inputs")
    replay = bytearray(clean[:len(patched)])
    replay.extend(bytes(len(patched) - len(replay)))
    offset = 0
    runs = 0
    while cursor < end:
        offset += read_number()
        terminator = patch.find(b"\x00", cursor, end)
        if terminator == -1 or offset + terminator - cursor > max(len(clean), len(patched)):
            raise ValueError("UPS XOR run exceeds input/output bounds")
        for delta in patch[cursor:terminator]:
            if offset < len(replay):
                replay[offset] ^= delta
            offset += 1
        cursor = terminator + 1
        offset += 1
        runs += 1
    if replay != patched:
        raise ValueError("UPS replay differs from the patched ROM")
    return {
        "sha1": hashlib.sha1(patch).hexdigest(),
        "size_bytes": len(patch),
        "input_crc32": hexnum(input_crc),
        "output_crc32": hexnum(output_crc),
        "patch_crc32": hexnum(patch_crc),
        "xor_runs": runs,
    }


def pointer_sites(clean, target):
    word = struct.pack("<I", target)
    return [m.start() for m in re.compile(re.escape(word)).finditer(clean, 0, TEXT_END)
            if m.start() % 4 == 0]


def inspect_tables(clean, patched):
    tables = {}
    targets = {}
    for name, anchor, old_offset in TABLES:
        old_target = ROM_BASE + old_offset
        if u32(clean, anchor) != old_target:
            raise ValueError(f"incorrect clean ROM reference for {name} at {hexnum(anchor)}")
        target = u32(patched, anchor)
        offset = rom_offset(patched, target)
        targets[name] = offset
        refs = pointer_sites(clean, old_target)
        record = {
            "anchor_offset": hexnum(anchor),
            "us_address": address(old_offset),
            "cc_address": hexnum(target),
            "cc_offset": hexnum(offset) if offset is not None else None,
            "status": ("anchor_overwritten" if offset is None else
                       "retained_address" if offset == old_offset else "repointed"),
            "baseline_text_word_matches": {
                hexnum(site): hexnum(u32(patched, site)) for site in refs
            },
        }
        if name in RECORD_SIZES:
            record["record_size_bytes"] = RECORD_SIZES[name]
        extent = US_EXTENTS.get(name)
        if extent and offset is not None and offset + extent <= len(patched):
            record["compared_prefix_bytes"] = extent
            record["changed_bytes_in_prefix"] = sum(
                left != right for left, right in zip(
                    clean[old_offset:old_offset + extent], patched[offset:offset + extent]
                )
            )
        tables[name] = record
    root = targets["huffman_root_pointer"]
    if root is not None and root + 4 <= len(patched):
        node = u32(patched, root)
        offset = rom_offset(patched, node, 4)
        tables["huffman_root_node"] = {
            "anchor_offset": hexnum(root),
            "cc_address": hexnum(node),
            "cc_offset": hexnum(offset) if offset is not None else None,
        }
    return tables, targets


def changed_runs(clean, patched, start, end):
    """Yield exact unequal byte ranges without retaining ROM payloads."""
    run = None
    for offset in range(start, end, 0x10000):
        limit = min(offset + 0x10000, end)
        before, after = clean[offset:limit], patched[offset:limit]
        if before == after and run is None:
            continue
        for pos, (left, right) in enumerate(zip(before, after), offset):
            if left != right:
                if run is None:
                    run = pos
            elif run is not None:
                yield run, pos
                run = None
    if run is not None:
        yield run, end


def read_symbols(path):
    if path is None:
        return {}, None
    data = bounded_read(path, ROM_LIMIT)
    symbols = {}
    for match in re.finditer(rb"^(08[0-9a-fA-F]{6}) [tT] (\S+)(?:\t([^\r\n]+))?",
                             data, re.MULTILINE):
        raw_address, name, source = match.groups()
        offset = int(raw_address, 16) - ROM_BASE
        location = source.decode("utf-8", errors="replace") if source else ""
        label = {"name": name.decode("ascii", errors="replace")}
        if "/fireemblem8u/" in location:
            label["source"] = location.rsplit("/fireemblem8u/", 1)[-1]
        # The first label at an address can be an ARM/Thumb section boundary.
        symbols[offset] = label
    if symbols.get(0x803D64, {}).get("name") != "gCharacterData":
        raise ValueError("--us-symbols must be an FE8 US nm listing")
    return symbols, hashlib.sha1(data).hexdigest()


def signed(value, bits):
    sign = 1 << (bits - 1)
    return (value ^ sign) - sign


def thumb_transfer(data, offset, limit):
    """Decode Thumb-1 direct BL/B and common literal-based BX trampolines."""
    first = u16(data, offset)
    if first == 0x4778 and offset % 4 == 0 and offset + 8 <= limit:
        # BX PC switches to the ARM sequence at the next word.
        arm = arm_transfer(data, offset + 4, limit)
        if arm and arm[0] in ("arm_literal_pc", "arm_literal_bx"):
            kind, size, destination, literal = arm
            return f"thumb_to_{kind}", size + 4, destination, literal
    if first & 0xF800 == 0xF000 and offset + 4 <= limit:
        second = u16(data, offset + 2)
        if second & 0xF800 == 0xF800:
            displacement = ((first & 0x7FF) << 12) | ((second & 0x7FF) << 1)
            return "thumb_bl", 4, offset + 4 + signed(displacement, 23), None
    if first & 0xF800 == 0xE000:
        return "thumb_b", 2, offset + 4 + signed(first & 0x7FF, 11) * 2, None
    if first & 0xF800 != 0x4800:
        return None
    register = (first >> 8) & 7
    bx = 0x4700 | register << 3
    mov_pc = 0x4687 | register << 3
    mov_lr = 0x4686 | register << 3
    literal = ((offset + 4) & ~3) + (first & 0xFF) * 4
    if literal + 4 > len(data):
        return None
    # A direct BX often follows a MOV LR, Rm or alignment NOP. The linked
    # FEBuilder replacement stub instead BLs to an adjacent BX Rm.
    for site in range(offset + 2, min(offset + 14, limit - 1), 2):
        insn = u16(data, site)
        if insn in (bx, mov_pc):
            kind = "thumb_literal_bx" if insn == bx else "thumb_literal_mov_pc"
            return kind, site + 2 - offset, u32(data, literal) - ROM_BASE, literal
        if insn == mov_lr and site + 4 <= limit and u16(data, site + 2) == 0xF800:
            return "thumb_literal_bl_lr", site + 4 - offset, u32(data, literal) - ROM_BASE, literal
        if insn & 0xF800 == 0xF000 and site + 4 <= limit:
            second = u16(data, site + 2)
            if second & 0xF800 == 0xF800:
                disp = ((insn & 0x7FF) << 12) | ((second & 0x7FF) << 1)
                gate = site + 4 + signed(disp, 23)
                if 0 <= gate <= len(data) - 2 and u16(data, gate) == bx:
                    return "thumb_literal_bl_bx", site + 4 - offset, u32(data, literal) - ROM_BASE, literal
            break
        if insn not in (0x46C0, 0x46FE, 0x46F7, mov_lr):
            break
    return None


def arm_transfer(data, offset, limit):
    """Decode ARMv4T B/BL, LDR PC literals, and LDR/BX pairs."""
    insn = u32(data, offset)
    if insn >> 28 == 0xF:
        return None
    if insn & 0x0E000000 == 0x0A000000:
        kind = "arm_bl" if insn & 0x01000000 else "arm_b"
        return kind, 4, offset + 8 + signed(insn & 0xFFFFFF, 24) * 4, None
    if insn & 0x0F7F0000 != 0x051F0000:
        return None
    delta = insn & 0xFFF
    literal = offset + 8 + (delta if insn & 0x00800000 else -delta)
    if not 0 <= literal <= len(data) - 4 or literal % 4:
        return None
    register = (insn >> 12) & 15
    target = u32(data, literal) - ROM_BASE
    if register == 15:
        return "arm_literal_pc", 4, target, literal
    if offset + 8 <= limit and u32(data, offset + 4) == (0xE12FFF10 | register):
        return "arm_literal_bx", 8, target, literal
    return None


def code_audit(clean, patched, symbols, tables):
    # The ROM header body is tracked separately from executable text.
    spans = [(0, 4), (0xC0, ARM_CORE_END), (ARM_CORE_END, TEXT_END)]
    table_bytes = set()
    for record in tables.values():
        for site, value in record.get("baseline_text_word_matches", {}).items():
            site = int(site, 16)
            if u32(clean, site) != int(value, 16) and rom_offset(patched, int(value, 16)) is not None:
                table_bytes.update(range(site, site + 4))
    owners = sorted(offset for offset in symbols if offset < TEXT_END)
    regions = []
    for start, end in spans:
        step = 4 if end <= ARM_CORE_END else 2
        transfer = arm_transfer if step == 4 else thumb_transfer
        previous = None
        for lo, hi in changed_runs(clean, patched, start, end):
            # Group bytes within one patch site for instruction inspection, but
            # retain each exact run. Split at known FE8U labels when available.
            while lo < hi:
                index = bisect_right(owners, lo)
                owner = owners[index - 1] if index else None
                stop = min(hi, owners[index]) if index < len(owners) else hi
                if previous and lo - previous["end"] <= 4 and previous["owner"] == owner:
                    previous["end"] = stop
                else:
                    previous = {"start": lo, "end": stop, "owner": owner, "runs": []}
                    regions.append(previous)
                previous["runs"].append((lo, stop))
                lo = stop

        for record in reversed(regions):
            lo, hi = record["start"], record["end"]
            if lo < start:
                break
            jumps = []
            stub_end = 0
            for site in range(max(start, lo // step * step - 12), hi, step):
                if site < stub_end:
                    continue
                if site in table_bytes or site + step > end:
                    continue
                found = transfer(patched, site, end)
                if not found:
                    continue
                kind, size, dest, literal = found
                if not 0 <= dest < len(patched) or transfer(clean, site, end) == found:
                    continue
                if not any(site < b and site + size > a or
                           literal is not None and literal < b and literal + 4 > a
                           for a, b in record["runs"]):
                    continue
                jump = {"offset": hexnum(site), "size_bytes": size,
                        "kind": kind, "target_address": address(dest),
                        "target_offset": hexnum(dest & ~1)}
                if literal is not None:
                    jump["literal_offset"] = hexnum(literal)
                    if site <= literal <= site + size + 4:
                        jump["veneer_span_bytes"] = max(size, literal + 4 - site)
                        stub_end = site + jump["veneer_span_bytes"]
                if dest & ~1 in symbols:
                    jump["us_label_at_target"] = symbols[dest & ~1]["name"]
                jumps.append(jump)
            record["transfer_candidates"] = jumps

    result = []
    for region in regions:
        lo, hi, owner = region["start"], region["end"], region["owner"]
        runs = region["runs"]
        result.append({
            "offset": hexnum(lo),
            "address": address(lo),
            "size_bytes": hi - lo,
            "changed_bytes": sum(b - a for a, b in runs),
            "runs": [[hexnum(a), b - a] for a, b in runs],
            "kind": ("table_words" if all(pos in table_bytes for a, b in runs
                                          for pos in range(a, b))
                     else "transfer_candidate" if region["transfer_candidates"]
                     else "other_text_change"),
            **({"vanilla_owner": {"offset": hexnum(owner), **symbols[owner]}}
               if owner is not None else {}),
            **({"transfers": region["transfer_candidates"]} if region["transfer_candidates"] else {}),
        })
    return result


def decode_menu_label(data, targets, message):
    table, tree, root_literal = (targets[key] for key in
                                 ("text", "huffman_tree", "huffman_root_pointer"))
    if table is None or table + message * 4 + 4 > len(data):
        return None
    pointer = u32(data, table + message * 4)
    offset = rom_offset(data, pointer & 0x7FFFFFFF)
    if offset is None:
        return None
    if pointer & 0x80000000:
        raw = data[offset:offset + 80].partition(b"\x00")[0]
    else:
        if tree is None or root_literal is None or root_literal + 4 > len(data):
            return None
        root = rom_offset(data, u32(data, root_literal), 4)
        if root is None:
            return None
        node = root
        raw = bytearray()
        for byte in data[offset:offset + 192]:
            for bit in range(8):
                node = tree + u16(data, node + ((byte >> bit) & 1) * 2) * 4
                if node + 4 > len(data):
                    return None
                leaf = u32(data, node)
                if leaf & 0x80000000:
                    if leaf & 0xFFFF == 0 or len(raw) >= 80:
                        return render_label(raw)
                    raw.append(leaf & 0xFF)
                    if leaf & 0xFF00:
                        raw.append((leaf >> 8) & 0xFF)
                    node = root
        return None
    return render_label(raw)


def render_label(raw):
    return "".join(chr(char) for char in raw if 0x20 <= char < 0x7F).strip()


def callback(data, clean, pointer, symbols):
    offset = rom_offset(data, pointer & ~1, 2)
    if offset is None:
        return None
    result = {"address": hexnum(pointer), "offset": hexnum(offset),
              "state": "thumb" if pointer & 1 else "arm_or_data",
              "region": "expanded" if offset >= len(clean) else
              "vanilla_text" if offset < TEXT_END else "vanilla_data_area",
              "entry_differs_from_clean": data[offset:offset + 8] != clean[offset:offset + 8]}
    if offset in symbols:
        result["vanilla_label"] = symbols[offset]["name"]
    return result


def menus(data, clean, targets, symbols):
    result = {}
    for name in ("unit_menu_items", "map_menu_items", "item_menu_items"):
        offset = targets[name]
        if offset is None:
            continue
        entries = []
        for index in range(256):
            row = offset + index * 0x24
            if row + 0x24 > len(data):
                break
            if data[row:row + 8] == bytes(8):
                break
            label_id = u16(data, row + 4)
            calls = {}
            for field, delta in zip(MENU_FIELDS, range(0xC, 0x24, 4)):
                target = callback(data, clean, u32(data, row + delta), symbols)
                if target is not None:
                    calls[field] = target
            entries.append({"index": index, "offset": hexnum(row), "text_id": hexnum(label_id),
                            "label": decode_menu_label(data, targets, label_id), "callbacks": calls})
        result[name] = entries
    return result


def dispatch_changes(data, clean, targets, symbols):
    result = {}
    base = {name: offset for name, _, offset in TABLES}
    for name, (count, stride, field) in DISPATCH_LAYOUTS.items():
        offset = targets[name]
        if offset is None or offset + count * stride > len(data):
            continue
        changes = []
        for index in range(count):
            slot = offset + index * stride + field
            old = u32(clean, base[name] + index * stride + field)
            new = u32(data, slot)
            if new != old:
                changes.append({"index": index, "offset": hexnum(slot),
                                "us_word": hexnum(old), "cc_word": hexnum(new),
                                "callback": callback(data, clean, new, symbols)})
        result[name] = changes
    return result


def thumb_ldr_slot(data, site):
    if not 0 <= site <= len(data) - 2:
        return None
    insn = u16(data, site)
    if insn & 0xF800 == 0x4800:
        slot = ((site + 4) & ~3) + (insn & 0xFF) * 4
        if slot + 4 <= len(data):
            return slot
    return None


def custom_dispatch(data, clean, targets, symbols):
    """Read indirect tables added behind Cerulean Crescent's veneers."""
    result = {}
    for name, site, pc_delta in (
        ("battle_stat_chain", 0x02A95C, 2),
        ("battle_hit_proc_chain", 0x02B3EC, 0x1C),
    ):
        hook = thumb_transfer(data, site, TEXT_END)
        if not hook or hook[3] is None or not 0 <= (hook[2] & ~1) <= len(data) - 32:
            continue
        pc = (hook[2] & ~1) + pc_delta
        mov, add = u16(data, pc), u16(data, pc + 2)
        register = mov & 7
        if mov & ~7 == 0x4678 and add >> 8 == (0x30 | register):
            table = (pc + 4 + (add & 0xFF)) & ~3
            entries = read_chain(data, clean, table, symbols)
            if entries is not None:
                result[name] = {"hook_offset": hexnum(site), "loader_offset": hexnum(pc),
                                "offset": hexnum(table), "entries": entries}

    # Stat getters load a dispatcher and a zero-terminated modifier list.
    # The twin-literal entry signature identifies this ABI in CC v2.12.
    wrappers = {}
    for site in range(0x0191A0, 0x01924C, 4):
        hook = thumb_transfer(data, site, TEXT_END)
        if not hook or hook[0] != "thumb_literal_bx":
            continue
        wrapper = hook[2] & ~1
        if not 0 <= wrapper <= len(data) - 32 or data[wrapper:wrapper + 8] != bytes.fromhex(
            "00b5044b9e46044b"
        ):
            continue
        slot = thumb_ldr_slot(data, wrapper + 6)
        table = rom_offset(data, u32(data, slot), 4)
        if table is None:
            continue
        entries = read_chain(data, clean, table, symbols)
        if entries is not None:
            wrappers[hexnum(site)] = {
                "vanilla_owner": symbols.get(site, {}).get("name"),
                "wrapper_offset": hexnum(wrapper), "list_literal_offset": hexnum(slot),
                "list_offset": hexnum(table), "entries": entries,
            }
    result["unit_stat_chains"] = wrappers

    base = targets["spell_animation_dispatch"]
    if base is not None and base + 256 * 4 <= len(data):
        first = DISPATCH_LAYOUTS["spell_animation_dispatch"][0] - 1
        handler = u32(data, base + first * 4)
        entry = rom_offset(data, handler & ~1)
        # CC's custom spell handler indexes five words per spell at +0x64.
        if entry is not None and entry + 0x66 <= len(data) and u16(data, entry + 0x64) == 0x4EEA:
            slot = thumb_ldr_slot(data, entry + 0x64)
            table = rom_offset(data, u32(data, slot), 4) if slot is not None else None
            if table is not None:
                records = []
                for index in range(first, 256):
                    row = table + index * 20
                    if row + 20 > len(data) or u32(data, base + index * 4) != handler:
                        break
                    records.append({"index": index, "offset": hexnum(row),
                                    "words": [hexnum(word) for word in struct.unpack_from("<5I", data, row)]})
                result["custom_spell_animation_assets"] = {
                    "handler_address": hexnum(handler), "anchor_offset": hexnum(slot),
                    "offset": hexnum(table), "record_size_bytes": 20, "entries": records,
                }
    return result


def read_chain(data, clean, table, symbols):
    entries = []
    for index in range(128):
        site = table + index * 4
        if site + 4 > len(data):
            break
        word = u32(data, site)
        if word == 0:
            return entries
        target = callback(data, clean, word | 1, symbols)
        if target is None:
            break
        entries.append({"offset": hexnum(site), "stored_word": hexnum(word), "callback": target})
    return None


def item_dispatch(data, clean, targets, symbols):
    """Inventory the split item jump tables and sentinel-ended AI staff table."""
    result = {}
    names = ("item_usability_dispatch", "item_effect_dispatch", "stat_booster_dispatch",
             "staff_target_dispatch", "staff_animation_dispatch")
    for name in names:
        base = targets[name]
        if base is None or base + 256 * 4 > len(data):
            continue
        groups = defaultdict(list)
        for item in range(256):
            word = u32(data, base + item * 4)
            if rom_offset(data, word & ~1, 2) is not None:
                groups[word].append(item)
        result[name] = [{"target_address": hexnum(word), "item_ids": items}
                        for word, items in sorted(groups.items())]
    base = targets["ai_staff_dispatch"]
    if base is not None:
        entries = []
        for site in range(base, min(base + 8 * 256, len(data) - 7), 8):
            item = u16(data, site)
            if item == 0:
                break
            entries.append({"item_id": item, "offset": hexnum(site + 4),
                            "callback": callback(data, clean, u32(data, site + 4), symbols)})
        result["ai_staff_dispatch"] = entries
    return result


def chapter_events(data, clean, targets, symbols):
    """Resolve the chapter's eight asset IDs and its event-group pointer."""
    chapters, roots, predicates = [], set(), {}
    table = targets["chapters"]
    if table is None or table + CHAPTER_COUNT * CHAPTER_STRIDE > len(data):
        return chapters, roots, []
    assets = (
        (4, "map_tilesets_and_palettes"), (5, "map_tilesets_and_palettes"),
        (6, "map_tilesets_and_palettes"), (7, "map_tile_configuration"),
        (8, "map_layouts"), (9, "map_tile_animation"), (10, "map_tile_animation"),
        (11, "map_changes"), (0x74, "chapter_event_groups"),
    )
    for index in range(CHAPTER_COUNT):
        row = table + index * CHAPTER_STRIDE
        entries = {}
        for field, name in assets:
            base = targets[name]
            slot = base + data[row + field] * 4 if base is not None else len(data)
            value = u32(data, slot) if slot + 4 <= len(data) else 0
            entries[hexnum(field)] = {"id": data[row + field], "address": hexnum(value)}
        entry = {"id": index, "offset": hexnum(row), "assets_by_field": entries}
        chapters.append(entry)
        world_map_id = data[row + 0x75]
        for name in ("world_map_begin_events", "world_map_intro_events"):
            base = targets[name]
            if base is not None and (world_map_id + 1) * 4 <= US_EXTENTS[name]:
                word = u32(data, base + world_map_id * 4)
                entry[name] = hexnum(word)
                script = rom_offset(data, word, 4)
                if script is not None and script % 2 == 0:
                    roots.add(script)
        group_word = int(entries[hexnum(0x74)]["address"], 16)
        group = rom_offset(data, group_word, 0x50)
        if group is not None and group % 4 == 0:
            roots.update(chapter_group_events(data, group, entry, clean, symbols, predicates))
    return chapters, roots, [predicates[site] for site in sorted(predicates)]


def chapter_group_events(data, group, entry=None, clean=None, symbols=None, predicates=None):
    """Collect the event entry points belonging to one chapter event group."""
    roots = set()
    for field in (0x48, 0x4C):
        scene = u32(data, group + field)
        if entry is not None:
            entry["begin_scene" if field == 0x48 else "end_scene"] = hexnum(scene)
        script = rom_offset(data, scene, 4)
        if script is not None and script % 2 == 0:
            roots.add(script)
    tutorial = rom_offset(data, u32(data, group + 0x1C), 4)
    if tutorial is not None:
        for site in range(tutorial, min(tutorial + 4 * 256, len(data) - 3), 4):
            script = rom_offset(data, u32(data, site), 4)
            if script is None or script % 2:
                break
            roots.add(script)
    for field in range(0, 0x1C, 4):
        listing = rom_offset(data, u32(data, group + field), 4)
        if listing is None or listing % 4:
            continue
        for _ in range(256):
            opcode = u16(data, listing)
            if not 0 < opcode < len(EVENT_LIST_LENGTHS):
                break
            size = EVENT_LIST_LENGTHS[opcode] * 4
            if listing + size > len(data):
                break
            script = rom_offset(data, u32(data, listing + 4), 4)
            if script is not None and script % 2 == 0 and opcode != 0x0A:
                roots.add(script)
            if predicates is not None and opcode in (4, 0x0E):
                site = listing + (12 if opcode == 4 else 8)
                target = callback(data, clean, u32(data, site), symbols)
                if target is not None:
                    predicates[site] = {"offset": hexnum(site), "opcode": opcode,
                                        "callback": target}
            listing += size
            if listing + 4 > len(data):
                break
    return roots


def event_command(data, site):
    if site + 4 <= len(data):
        opcode = data[site + 1]
        length = (data[site] >> 4) * 2
        if 4 <= length <= len(data) - site and (opcode <= 0x45 or 0x80 <= opcode <= 0xCF):
            return opcode, length
    return None


def event_labels(data, root, wanted, cache):
    # Event09_Goto scans linearly from the start of the current script.
    # Remember work across branches. A label can follow an early return.
    labels, start, scanned = cache.get(root, ({}, root, 0))
    while wanted not in labels and scanned < 4096:
        command = event_command(data, start)
        if command is None:
            break
        opcode, length = command
        if opcode == 8 and length == 4:
            labels.setdefault(u16(data, start + 2), start)
        start += length
        scanned += 1
    cache[root] = labels, start, scanned
    return labels.get(wanted)


def walk_event_scripts(data, roots):
    """Yield reachable command sites, following calls and both branch paths."""
    visited = set()
    label_cache = {}
    pending = deque((start, start) for start in sorted(roots))
    while pending:
        root, start = pending.popleft()
        for _ in range(4096):
            command = event_command(data, start)
            if (root, start) in visited or command is None:
                break
            opcode, length = command
            visited.add((root, start))
            if opcode == 0x01:
                break
            yield start, opcode, length
            if opcode in (0x0A, 0x0B) and length == 8:
                word = u32(data, start + 4)
                callee = rom_offset(data, word, 4)
                if callee is not None and callee % 2 == 0:
                    pending.append((callee, callee))
            if opcode in (0x09, 0x0C):
                label = event_labels(data, root, u16(data, start + 2), label_cache)
                if label is not None:
                    pending.append((root, label))
                if opcode == 0x09:
                    break
            start += length


def event_asm(data, clean, roots, symbols):
    """Find rooted ASMCs and separately report unrooted instruction signatures."""
    rooted, dynamic_calls = set(), set()
    for site, opcode, length in walk_event_scripts(data, roots):
        if opcode == 0x0D and length == 8:
            rooted.add(site)
        if opcode in (0x0A, 0x0B) and length == 8 and u32(data, site + 4) & 0x80000000:
            dynamic_calls.add(site)

    # Canonical ASMC/ASMC2 with zero first argument, aligned instruction and
    # an in-image callback word. Unrooted matches can be data collisions.
    candidates = {match.start() for match in re.finditer(rb"[\x40\x41]\x0D\x00\x00", data)
                  if match.start() % 2 == 0}
    calls = []
    for site in sorted(candidates | rooted):
        if site + 8 > len(data) or data[site:site + 8] == clean[site:site + 8]:
            continue
        target = callback(data, clean, u32(data, site + 4), symbols)
        if site in rooted or target and (
            u32(data, site + 4) & 1 or int(target["offset"], 16) % 4 == 0
        ):
            calls.append({"offset": hexnum(site), "size_bytes": 8,
                          "evidence": "chapter_script" if site in rooted else "signature_candidate",
                          "callback": target})
    return calls, sorted(hexnum(site) for site in dynamic_calls)


def changed_literals(clean, patched, symbols):
    """Find changed ROM-to-ROM words used by a clean PC-relative load."""
    loads = defaultdict(list)
    for pos in range(0xC0, ARM_CORE_END, 4):
        insn = u32(clean, pos)
        if insn & 0x0F7F0000 == 0x051F0000:
            delta = insn & 0xFFF
            loads[pos + 8 + (delta if insn & 0x00800000 else -delta)].append((pos, 4))
    for pos in range(ARM_CORE_END, TEXT_END, 2):
        insn = u16(clean, pos)
        if insn & 0xF800 == 0x4800:
            loads[((pos + 4) & ~3) + (insn & 0xFF) * 4].append((pos, 2))
    result = []
    for slot, positions in sorted(loads.items()):
        if not 0 <= slot <= TEXT_END - 4:
            continue
        old, new = u32(clean, slot), u32(patched, slot)
        if old == new or rom_offset(clean, old) is None or rom_offset(patched, new) is None:
            continue
        record = {"offset": hexnum(slot), "us_address": hexnum(old), "cc_address": hexnum(new),
                  "cc_offset": hexnum(new - ROM_BASE),
                  "clean_load_sites": [hexnum(pos) for pos, _ in positions],
                  "unchanged_load_sites": [hexnum(pos) for pos, width in positions
                                           if clean[pos:pos + width] == patched[pos:pos + width]]}
        if old - ROM_BASE in symbols:
            record["vanilla_label"] = symbols[old - ROM_BASE]["name"]
        result.append(record)
    return result


def changed_proc_callbacks(clean, patched, symbols):
    """Compare callback operands of known vanilla Proc scripts in place."""
    callbacks = []
    seen = set()
    offsets = sorted(symbols)
    for index, offset in enumerate(offsets[:-1]):
        symbol = symbols[offset]
        if offset < TEXT_END or not symbol["name"].startswith(("ProcScr_", "gProc_", "gProcScr_")):
            continue
        end = min(offsets[index + 1], len(clean))
        for site in range(offset, end - 7, 8):
            opcode = u16(clean, site)
            if opcode == 0 or opcode > 0x19:
                break
            if opcode not in (2, 3, 4, 0x14, 0x16, 0x18) or site in seen:
                continue
            if u16(patched, site) != opcode or u32(clean, site + 4) == u32(patched, site + 4):
                continue
            target = callback(patched, clean, u32(patched, site + 4), symbols)
            if target is not None:
                seen.add(site)
                callbacks.append({"offset": hexnum(site + 4), "size_bytes": 4,
                                  "proc": symbol["name"], "opcode": opcode,
                                  "us_callback": hexnum(u32(clean, site + 4)), "cc_callback": target})
    return callbacks


def audit(clean, patched, symbols, symbol_sha1):
    clean_info, patched_info = describe_rom(clean), describe_rom(patched)
    if clean_info["sha1"] != US_SHA1:
        raise ValueError(f"wrong clean FE8 US ROM SHA-1: {clean_info['sha1']}")
    if len(patched) < len(clean):
        raise ValueError("patched ROM is shorter than clean FE8 US")
    tables, targets = inspect_tables(clean, patched)
    chapters, roots, predicates = chapter_events(patched, clean, targets, symbols)
    calls, dynamic_calls = event_asm(patched, clean, roots, symbols)
    regions = code_audit(clean, patched, symbols, tables)
    return {
        "schema_version": 1,
        "rom_base": address(0),
        "clean_fe8_us": clean_info,
        "cerulean_crescent": patched_info,
        "fe8u_nm_sha1": symbol_sha1,
        "vanilla_text_end_offset_exclusive": hexnum(TEXT_END),
        "vanilla_header_changed_runs": [[hexnum(lo), hi - lo] for lo, hi in
                                         changed_runs(clean, patched, 4, 0xC0)],
        "vanilla_text_changed_bytes": sum(region["changed_bytes"] for region in regions),
        "expanded_bytes": len(patched) - len(clean),
        "tables": tables,
        "chapter_assets": chapters,
        "vanilla_text_changes": regions,
        "changed_rom_literal_candidates": changed_literals(clean, patched, symbols),
        "dispatch_changes": dispatch_changes(patched, clean, targets, symbols),
        "custom_dispatch": custom_dispatch(patched, clean, targets, symbols),
        "item_dispatch_targets": item_dispatch(patched, clean, targets, symbols),
        "menu_items": menus(patched, clean, targets, symbols),
        "proc_callback_changes": changed_proc_callbacks(clean, patched, symbols),
        "event_asm_calls": calls,
        "event_dynamic_call_sites": dynamic_calls,
        "event_list_asm_predicates": predicates,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rom", type=Path, help="patched Cerulean Crescent GBA ROM")
    parser.add_argument("--us-rom", type=Path, help="clean FE8 US ROM (defaults to the input directory)")
    parser.add_argument("--ups", type=Path, help="verify that this local UPS produces the patched ROM")
    parser.add_argument("--us-symbols", type=Path, help="optional FE8U decompilation nm symbol listing")
    parser.add_argument("--output", type=Path, help="write JSON to this path instead of stdout")
    args = parser.parse_args()
    us_rom = args.us_rom
    if us_rom is None:
        us_rom = args.rom.with_name(US_FILENAME)
        if sys.platform == "win32" and not us_rom.is_file():
            us_rom = WINDOWS_ROM_DIR / US_FILENAME
    if args.output and any(args.output.resolve() == path.resolve() for path in
                           (args.rom, us_rom, args.ups, args.us_symbols) if path is not None):
        parser.error("--output must differ from the input files")

    try:
        patched = bounded_read(args.rom, ROM_LIMIT)
        clean = bounded_read(us_rom, US_SIZE)
        symbols, symbol_sha1 = read_symbols(args.us_symbols)
        report = audit(clean, patched, symbols, symbol_sha1)
        if args.ups is not None:
            report["ups_verification"] = verify_ups(args.ups, clean, patched)
        payload = json.dumps(report, indent=2, ensure_ascii=True) + "\n"
        if args.output:
            args.output.write_text(payload, encoding="utf-8", newline="\n")
        else:
            sys.stdout.write(payload)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")


if __name__ == "__main__":
    main()
