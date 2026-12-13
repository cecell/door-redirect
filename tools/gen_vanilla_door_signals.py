#!/usr/bin/env python
"""Generates src/generated/VanillaDoorSignals.inc: the vanilla fallback table of DoorRedirect's risk rules (RISK_SPEC.md).

The rules that read the cell the door stands in (door-script, trigger-near, linked-ref-user and their arrival-side
versions) can only run while that cell is loaded. When it isn't (usually the arrival side), the DLL falls back on this
table: per vanilla/DLC/CC load door, the script, trigger and linked-ref signals of its own cell and of the cell on the
other side, after the same noise filter the live rules use (src/RiskTables.inc; one table, read here too).

Input : the catalogue CSV (risky-doors-vanilla.csv) from the 2026-12-11 research: --csv <path>, or the
        DOOR_RISK_CSV environment variable
Output: src/generated/VanillaDoorSignals.inc (committed; the build does not run this script)

Regenerate:  python tools/gen_vanilla_door_signals.py [--csv <path>] [--out <path>]
then rebuild. Nothing else from the catalogue goes into the DLL: quests, aliases, properties, locations and factions are
read live from the game.
"""
import argparse
import csv
import fnmatch
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
DEFAULT_CSV = os.environ.get("DOOR_RISK_CSV")
TABLES = os.path.join(ROOT, "src", "RiskTables.inc")
DEFAULT_OUT = os.path.join(ROOT, "src", "generated", "VanillaDoorSignals.inc")

TOKEN = re.compile(r"^0x([0-9A-Fa-f]+)~(.+)$")
SIMILAR = re.compile(r"\s*\(\+\d+ similar\)\s*$")
RE_TRIGGER = re.compile(r"^trigger (\S+) (\d+)u (\S.*)$")
RE_REFR = re.compile(r"^REFR script (\S.*)$")
RE_BASE = re.compile(r"^DOOR base (\S+) script (\S.*)$")
RE_LINK = re.compile(r"^linked-ref (\S+) -> door (\S.*)$")
RE_SCRIPT = re.compile(r"^(\S+?)\[([^\]]*)\]$")


def load_script_rules():
    """[(class, lower-case glob)] from src/RiskTables.inc, in file order."""
    rules = []
    with open(TABLES, encoding="utf-8") as f:
        for line in f:
            m = re.match(r'\s*RISK_SCRIPT\((\w+),\s*"([^"]+)"\)', line)
            if m:
                rules.append((m.group(1), m.group(2).lower()))
    if not rules:
        sys.exit("no RISK_SCRIPT lines found in " + TABLES)
    return rules


def classify(rules, script):
    name = script.lower()
    for cls, pattern in rules:
        if fnmatch.fnmatchcase(name, pattern):
            return cls
    return "Normal"


def events_text(raw):
    """'OnActivate,OnLoad,onActivate' -> 'OnActivate,OnLoad' (case-insensitive unique); '?' (no source) -> ''."""
    seen, out = set(), []
    for e in raw.split(","):
        e = e.strip()
        if not e or e == "?" or e.lower() in seen:
            continue
        seen.add(e.lower())
        out.append(e)
    return ",".join(out)


def who(name):
    """('Plugin.esp', 0xID, '') for a token, ('', 0, 'EditorId') for an editor ID."""
    m = TOKEN.match(name)
    if m:
        return m.group(2), int(m.group(1), 16), ""
    return "", 0, name


def scripts_of(text):
    """'A[OnX,OnY];B[?]' -> [('A', 'OnX,OnY'), ('B', '')]; a part that doesn't read that way is skipped."""
    out = []
    for piece in text.split(";"):
        m = RE_SCRIPT.match(piece.strip())
        if m:
            out.append((m.group(1), events_text(m.group(2))))
    return out


def parse_part(part, rules):
    """One reason of the CSV -> a list of item tuples (one per script; empty when it isn't a script/trigger/linked-ref
    signal or the noise filter drops it)."""
    arrival = part.startswith("arrival: ")
    if arrival:
        part = part[len("arrival: "):]
    part = SIMILAR.sub("", part)
    items = []

    def keep(script):
        return classify(rules, script) not in ("Benign", "Noise")

    m = RE_TRIGGER.match(part)
    if m:
        plugin, ident, edid = who(m.group(1))
        for script, events in scripts_of(m.group(3)):
            if keep(script):
                items.append(("kTrigger", arrival, plugin, ident, edid, script, events, int(m.group(2))))
        return items
    m = RE_REFR.match(part)
    if m:
        for script, events in scripts_of(m.group(1)):
            if keep(script):
                items.append(("kRefrScript", arrival, "", 0, "", script, events, 0))
        return items
    m = RE_BASE.match(part)
    if m:
        for script, events in scripts_of(m.group(2)):
            if keep(script):
                items.append(("kBaseScript", arrival, "", 0, m.group(1), script, events, 0))
        return items
    m = RE_LINK.match(part)
    if m:
        plugin, ident, edid = who(m.group(1))
        for script, events in scripts_of(m.group(2)):
            if keep(script):
                items.append(("kLinkedRef", arrival, plugin, ident, edid, script, events, 0))
        return items
    return items


def cstr(text):
    assert re.fullmatch(r"[A-Za-z0-9_~.,\- ]*", text), text
    return '"' + text + '"'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--csv", default=DEFAULT_CSV, required=DEFAULT_CSV is None)
    ap.add_argument("--out", default=DEFAULT_OUT)
    args = ap.parse_args()

    rules = load_script_rules()
    doors = {}
    total = 0
    with open(args.csv, encoding="utf-8", newline="") as f:
        for row in csv.DictReader(f):
            total += 1
            items, seen = [], set()
            for part in row["reasons"].split(" | "):
                for item in parse_part(part, rules):
                    if item not in seen:
                        seen.add(item)
                        items.append(item)
            if items:
                doors[row["door"]] = items

    token_order = sorted(doors)  # bytewise, the same order as the C++ binary search
    lines = [
        "// Generated by tools/gen_vanilla_door_signals.py from risky-doors-vanilla.csv (research 2026-12-11). Do not edit; regenerate.",
        f"// {len(token_order)} of {total} catalogue doors have script, trigger or linked-ref signals after the RiskTables.inc noise filter.",
        "// Item: kind, arrival side?, owner plugin, local form ID, editor ID, script, events, distance (triggers).",
        "inline constexpr VanillaItem kVanillaItems[] = {",
    ]
    first = {}
    count = 0
    for token in token_order:
        first[token] = (count, len(doors[token]))
        for kind, arrival, plugin, ident, edid, script, events, dist in doors[token]:
            lines.append("\t{ VanillaKind::%s, %s, %s, 0x%X, %s, %s, %s, %d }," % (kind, "true" if arrival else "false", cstr(plugin), ident, cstr(edid),
                                                                           cstr(script), cstr(events), dist))
            count += 1
    lines.append("};")
    lines.append("inline constexpr VanillaDoor kVanillaDoors[] = {")
    for token in token_order:
        start, n = first[token]
        lines.append("\t{ %s, %d, %d }," % (cstr(token), start, n))
    lines.append("};")

    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    size = os.path.getsize(args.out)
    print(f"{len(token_order)} doors, {count} items, {size} bytes of source -> {args.out}")


if __name__ == "__main__":
    main()
