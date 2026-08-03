#!/usr/bin/env python3
"""Prove the schematic is electrically 1:1 with the board.

The schematic was backported from the finished PCB, and KiCad only
forward-annotates schematic -> board, so nothing keeps the two in step
automatically. This compares them pin by pin and exits non-zero on any
discrepancy, so it can be used as a gate after editing either file.

Usage:
    kicad-cli sch export netlist --format kicadsexpr \\
        -o /tmp/door-opener-mini.net door-opener-mini.kicad_sch   (from hardware/)
    tools/check-netlist.py /tmp/door-opener-mini.net door-opener-mini.kicad_pcb

Note kicad-cli may print "schematic has annotation errors" during the export.
That warning is spurious here - it still writes a complete, correct netlist.

Pads that carry no net on the PCB simply do not appear in the board file, so a
pin present only in the schematic is fine *if* the schematic also shows it
unconnected. That covers J1's unused pins and the whole of J2.
"""

import re
import sys


def span(text, start):
    """Return the index of the paren closing the one opened at `start`."""
    depth = 0
    i = start
    while True:
        if text[i] == "(":
            depth += 1
        elif text[i] == ")":
            depth -= 1
            if depth == 0:
                return i
        i += 1


def children(text, tag):
    """Yield every top-level s-expression beginning with `tag`."""
    i = 0
    while True:
        i = text.find(tag, i)
        if i < 0:
            return
        end = span(text, i)
        yield text[i:end + 1]
        i = end


def read_schematic_nets(path):
    """Map (ref, pin) -> net name from a kicadsexpr netlist export."""
    text = open(path).read()
    start = text.find("\n\t(nets")
    if start < 0:
        sys.exit(f"{path}: no (nets section - did the export succeed?")
    nets = text[start:span(text, text.index("(", start)) + 1]

    out = {}
    # Note the newline: the exporter puts "(net" on a line of its own, so
    # searching for "(net " with a trailing space silently matches nothing.
    for block in children(nets, "(net\n"):
        name = re.search(r'\(name "([^"]*)"\)', block)
        name = name.group(1).lstrip("/") if name else "?"
        for node in re.finditer(
            r'\(node\n\s*\(ref "([^"]*)"\)\s*\n\s*\(pin "([^"]*)"\)', block
        ):
            out[(node.group(1), node.group(2))] = name
    return out


def read_pcb_nets(path):
    """Map (ref, pad) -> net name from a .kicad_pcb."""
    text = open(path).read()
    out = {}
    for footprint in children(text, "(footprint "):
        ref = re.search(r'\(property "Reference" "([^"]+)"', footprint)
        if not ref:
            continue
        for pad in children(footprint, '(pad "'):
            number = pad.split('"')[1]
            # Pads in this file store the net as (net "NAME") with no net number.
            net = re.search(r'\(net "([^"]*)"\)', pad)
            if net:
                out[(ref.group(1), number)] = net.group(1)
    return out


def main():
    netlist = sys.argv[1] if len(sys.argv) > 1 else "/tmp/door-opener-mini.net"
    pcb = sys.argv[2] if len(sys.argv) > 2 else "door-opener-mini.kicad_pcb"

    sch = read_schematic_nets(netlist)
    brd = read_pcb_nets(pcb)
    print(f"schematic pin-nets: {len(sch)}    pcb pad-nets: {len(brd)}")

    failures = []

    for key in sorted(set(sch) & set(brd)):
        if sch[key] != brd[key]:
            failures.append(
                f"net differs at {key[0]} pin {key[1]}: "
                f"schematic '{sch[key]}' vs board '{brd[key]}'"
            )

    for key in sorted(set(brd) - set(sch)):
        failures.append(
            f"board has {key[0]} pad {key[1]} on '{brd[key]}', schematic has no such pin"
        )

    no_connect = []
    for key in sorted(set(sch) - set(brd)):
        if sch[key].startswith("unconnected-"):
            no_connect.append(f"{key[0]}.{key[1]}")
        else:
            failures.append(
                f"schematic has {key[0]} pin {key[1]} on '{sch[key]}', "
                f"but that pad carries no net on the board"
            )

    if no_connect:
        print(f"no-connect pins (expected): {len(no_connect)}")
        print("  " + " ".join(no_connect))

    if failures:
        print(f"\nFAIL - {len(failures)} discrepancies:")
        for line in failures:
            print(f"  {line}")
        return 1

    print(f"\nOK - all {len(set(brd))} board pads match the schematic, net for net.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
