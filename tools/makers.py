#!/usr/bin/env python3
"""Make firmware/src/makers.h: the address IDs (OUIs) of common makers, from the IEEE list.

    curl -L -o data/oui.csv https://standards-oui.ieee.org/oui/oui.csv
    python3 tools/makers.py data/oui.csv

The first three bytes of a fixed address say who made the device. The full list has about
40,000 entries; this keeps only the makers whose devices turn up at home, so it fits in a
few KB.
"""
import csv
import re
import sys

# Short name: pattern for the registered organisation names.
MAKERS = {
    "Apple": r"^Apple,? Inc",
    "Samsung": r"^Samsung Electro",
    "Google": r"^Google,? (Inc|LLC)|^Nest Labs",
    "Amazon": r"^Amazon Technologies|^Amazon\.com",
    "Espressif": r"^Espressif",
    "Sonos": r"^Sonos",
    "HP": r"^Hewlett[ -]Packard|^HP Inc",
    "Intel": r"^Intel (Corporate|Corporation)",
    "LG": r"^LG Electronics|^LG Innotek",
    "Sony": r"^Sony ",
    "Huawei": r"^Huawei",
    "Xiaomi": r"Xiaomi",
    "TP-Link": r"^TP-LINK|^TP-Link",
    "Microsoft": r"^Microsoft",
    "Dell": r"^Dell ",
    "Lenovo": r"^Lenovo|^Motorola Mobility",
    "Canon": r"^Canon ",
    "Epson": r"^Seiko Epson",
    "Brother": r"^Brother Industries",
    "Roku": r"^Roku",
    "Nintendo": r"^Nintendo",
    "Raspberry Pi": r"^Raspberry Pi",
    "Murata": r"^Murata",
    "Realtek": r"^Realtek",
    "MediaTek": r"^MediaTek",
    "Liteon": r"^Liteon|^Lite-On",
    "AzureWave": r"^AzureWave",
    "Foxconn": r"^Hon Hai|^Foxconn|Fugui Precision",
    "OnePlus": r"^OnePlus",
    "Oppo": r"OPPO",
    "Vivo": r"^vivo Mobile",
    "Fitbit": r"^Fitbit",
    "Garmin": r"^Garmin",
    "Philips": r"^Philips Lighting|^Signify",
    "Ring": r"^Ring LLC",
    "Hisense": r"^Hisense",
    "TCL": r"^TCL ",
    "Panasonic": r"^Panasonic",
    "Sharp": r"^Sharp Corp",
    "Netgear": r"^NETGEAR",
    "Asus": r"^ASUSTek",
    "Belkin": r"^Belkin",
    "Bose": r"^Bose Corp",
    "Tesla": r"^Tesla",
    "Texas Instruments": r"^Texas Instruments",
    "Tuya": r"Tuya",
    "Wyze": r"^Wyze",
    "Arlo": r"^Arlo",
    "Ecobee": r"^ecobee",
    "Dyson": r"^Dyson",
    "ZTE": r"^zte corp",
    "eero": r"^eero",
    "Hikvision": r"Hikvision",
    "Silicon Labs": r"^Silicon Laboratories",
    "D-Link": r"^D-Link",
    "Casa Systems": r"^Casa Systems",
    "Arcadyan": r"^Arcadyan",
    "Sagemcom": r"^Sagemcom",
    "NetComm": r"^NetComm",
    "Arris": r"^ARRIS|^Commscope",
    "Ubiquiti": r"^Ubiquiti",
    "Linksys": r"^Linksys|^Belkin International",
}


def main():
    names = list(MAKERS)
    pats = [re.compile(MAKERS[n], re.I) for n in names]
    rows = []
    for r in csv.DictReader(open(sys.argv[1], encoding="utf-8")):
        if r["Registry"] != "MA-L":
            continue
        for i, p in enumerate(pats):
            if p.search(r["Organization Name"].strip()):
                rows.append((int(r["Assignment"], 16), i))
                break
    rows.sort()
    used = {i for _, i in rows}
    out = ["// Made by tools/makers.py from the IEEE OUI list: address IDs of common makers.",
           "#pragma once",
           "#include <stdint.h>",
           "static const char *MAKER_NAME[] = {" + ", ".join(f'"{n}"' for n in names) + "};",
           f"enum {{ NMAKERS = {len(names)}, NOUIS = {len(rows)} }};",
           "// Each entry: the three address bytes << 8 | maker. Sorted.",
           "static const uint32_t OUIS[NOUIS] = {"]
    for k in range(0, len(rows), 6):
        out.append("  " + ", ".join(f"0x{o:06X}{i:02X}" for o, i in rows[k:k + 6]) + ",")
    out.append("};")
    open("firmware/src/makers.h", "w").write("\n".join(out) + "\n")
    print(f"{len(rows)} address IDs, {len(used)} of {len(names)} makers found")
    for i, n in enumerate(names):
        if i not in used:
            print("  not found:", n)


if __name__ == "__main__":
    main()
