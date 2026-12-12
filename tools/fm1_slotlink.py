# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments
"""USB-MIDI link and slot replies shared by the wavetable uploader (tools/fm1_wavetable_upload.py).

The USR1..USR3 slots hold wavetables only: an FSMP sample header is refused by the device, so slot_info
reports just empty and wavetable slots. Protocol: web/EDITOR_PROTOCOL.md, cmds 11..15.
"""
import re
import sys
import time

HDR = [0x7D, 0x46, 0x4C]
RC = {1: "size", 2: "header", 3: "data CRC", 4: "flash"}


def printable(b):
    """bytes from the device as text for the terminal: printable ASCII only (no escape sequences)"""
    return "".join(chr(c) if 32 <= c < 127 else "?" for c in b)


def slot_info(r):
    """the SMP_INFO reply -> one line per slot; ValueError when it is malformed"""
    try:
        n, i, out = r[0], 2, []
        for k in range(n):
            nz = r[i]
            j = r.index(0, i + 1)
            name = printable(r[i + 1:j])
            if not nz:
                out.append(f"USR{k + 1}: empty")
            elif nz & 0x20:
                out.append(f"USR{k + 1}: wavetable, {name}, {r[j + 1]} KiB")
            else:
                out.append(f"USR{k + 1}: not a wavetable")
            i = j + 2
        return out
    except (IndexError, ValueError):
        raise ValueError("malformed SMP_INFO reply from the device") from None


def pack7_groups(b):
    """groups of up to 7 bytes, each preceded by their top bits (editor.c ed_unpack7).

    Named for the format: fm1_install.py's pack7_bits is a different packing (ota.c ota_pack7)."""
    out = []
    for i in range(0, len(b), 7):
        g = b[i:i + 7]
        out.append(sum(((x >> 7) & 1) << j for j, x in enumerate(g)))
        out += [x & 0x7F for x in g]
    return out


class Link:
    def __init__(self):
        try:
            import mido
        except ImportError:
            sys.exit("needs mido: pip install mido python-rtmidi")
        self.mido = mido
        def is_fm1(n):
            return re.search(r"felucca|fm-?1", n, re.I)
        outs = [n for n in mido.get_output_names() if is_fm1(n)]
        ins = [n for n in mido.get_input_names() if is_fm1(n)]
        if not outs or not ins:
            sys.exit("no MIDI port named FM-1 or Felucca: connect the FM-1 by USB")
        self.o = mido.open_output(outs[0])
        self.i = mido.open_input(ins[0])
        for _ in range(3):                          # the first frame after opening the port can be lost
            try:
                self.req(1, [], 1.0)
                break
            except TimeoutError:
                pass

    def req(self, cmd, args, timeout=3.0):
        for _ in self.i.iter_pending():
            pass
        self.o.send(self.mido.Message("sysex", data=HDR + [cmd] + list(args)))
        t0 = time.time()
        while time.time() - t0 < timeout:
            for m in self.i.iter_pending():
                if m.type == "sysex" and list(m.data[:4]) == HDR + [cmd]:
                    return list(m.data[4:])
            time.sleep(0.002)
        raise TimeoutError(f"no reply to cmd {cmd}")
