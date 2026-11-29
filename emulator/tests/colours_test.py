#!/usr/bin/env python3
"""A colour byte goes out as it was asked, whatever the carry flag holds when its column begins.

One table on the real firmware image: each value of VALUES in each of the three channels, with
the CPU's carry flag set and with it clear as every column begins (sign-emu --carry-at-column),
at every brightness shift the firmware has (0 to BRIGHTNESS_SHIFT_MAX of BrightnessShift.h, set
with the 'B' utility message). A byte asked v goes out as v >> shift, and as nothing else.

The bytes come from the chonky ad ('C'), the one style that sends any byte it is given: its
message's green and blue as they come (no Gamma.h), and red as the wave, which is the low byte
of dly at column 0 of the first frame, plus 10 a column and less 10 a frame. At every shift there
is one message per value: value i of VALUES is its green, value i + 1 its blue and value i + 2 the
red of the text's first lit column of the first frame (dly makes it so), so the three channels of
that LED are three values and each is held to a value of its own (a byte of one channel sent in
another's place is a wrong cell there; elsewhere the wave's red may meet green or blue). Every LED of every frame of every such message is held to what
was asked of it (the red of the other columns and frames too, a value each), and every LED the
text does not light must be dark.

sign-emu puts the carry flag the way it is told at the rising edge of each column's first bit:
nothing between that edge and the first step of sendBitx8's bit walk touches the flag, so it is
the flag as the column began. It counts those columns, and every column of the run must be one.
The flag so put is the one green, the column's first byte, begins with. Red and blue begin with
what the byte before them leaves: the walk ends with the flag set, and a brightness shift of 1 or
more leaves the last bit it pushed out. That is all they can begin with, in both runs.

Prints the table and writes it to <work dir>/colours.tsv: for each carry, shift, channel and
value, the bytes it went out as and on how many LEDs.

usage: colours_test.py <sign-emu> <firmware.hex> <repo root> <work dir> [port]
Python 3 standard library only. Uses two TCP ports from `port` (default 14490).
"""
import json
import os
import re
import sys
import threading

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), os.pardir))
import sign_emu  # noqa: E402

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ads_test as A  # noqa: E402

COLS, PANEL, ROWS = A.COLS, A.PANEL, A.ROWS
# Bit 0 alone (the walk's last step), bit 1 alone, bit 7 alone and with bit 0, alternate bits both
# ways, runs of ones from bit 0 up and from bit 7 down, the extremes, the startup fade's grey 0x5f,
# the chooser text's 0x34 and the starlight's 0x40.
VALUES = [0x00, 0x01, 0x02, 0x34, 0x40, 0x55, 0x5f, 0x7f, 0x80, 0x81, 0xaa, 0xfe, 0xff]
TEXT = "ENERGY"           # chonky letters that fit a panel (6 x 9 columns)
CHANNELS = ("red", "green", "blue")
failures = []
print_lock = threading.Lock()


def check(log, ok, text):
    log.append("  %s  %s" % ("ok  " if ok else "FAIL", text))
    if not ok:
        failures.append(text)


def messages(env):
    """For every shift: the 'B' message, then one 'C' per value."""
    out = []
    side = env["side"]
    first = next(c for c in range(PANEL) if side[c])
    for shift in range(env["max_shift"] + 1):
        out.append({"type": "U", "subtype": "B", "str": str(shift)})
        for i, g in enumerate(VALUES):
            b, r = VALUES[(i + 1) % len(VALUES)], VALUES[(i + 2) % len(VALUES)]
            # red at column c of frame 0 is the low byte of dly plus 10 c; dly is 40 to 295 ms
            # (a frame every AD_WAVE_FRAME_MS, at least 3 frames)
            dly = 40 + ((r - 10 * first - 40) & 0xFF)
            out.append({"type": "C", "str": TEXT, "r": 0, "g": g, "b": b, "dly": dly, "scroll": False,
                        "_shift": shift, "_g": g, "_b": b})
    return out


def run(env, carry, port):
    """One run of the list with the carry flag put `carry` as every column begins. Returns the
    frames of each message (each a dict of the dump), the columns sign-emu put the flag at and
    the columns the run sent."""
    name = "carry-" + carry
    dump = os.path.join(env["work"], name + ".jsonl")
    log = os.path.join(env["work"], name + ".log")
    sent_list = env["messages"]
    emu = sign_emu.Emu(
        [env["emu"], "--headless", "--port", str(port), "--wait-client", "30", "--carry-at-column", carry,
         "--until-requests", str(len(sent_list) + 1), "--duration", "900", "--frames", dump, env["hex"]],
        port, log=log)
    try:
        sock = emu.connect()
        sent = 0
        while sent < len(sent_list):
            data = sock.recv(4096)
            if not data:
                break
            for byte in data:
                if byte == ord("~") and sent < len(sent_list):
                    m = {k: v for k, v in sent_list[sent].items() if not k.startswith("_")}
                    sock.sendall(json.dumps(m, separators=(",", ":")).encode("ascii"))
                    sent += 1
        status = emu.wait(timeout=900)
        sock.close()
    finally:
        emu.end()
    said = open(log, encoding="utf-8", errors="replace").read()
    if status != 0:
        raise RuntimeError("%s: sign-emu exited with status %s: %s" % (name, status, said.strip()[-300:]))
    m = re.search(r"carry flag %s at the start of (\d+) columns" % ("set" if carry == "set" else "cleared"), said)
    if not m:
        raise RuntimeError("%s: sign-emu did not say that it %s the carry flag at the start of the columns: %s"
                           % (name, "set" if carry == "set" else "cleared", said.strip()[-300:]))
    requests, frames, columns = [], [], 0
    for line in open(dump, encoding="utf-8"):
        d = json.loads(line)
        if d["type"] == "frame":
            frames.append(d)
            columns += d["bits"] // 24
        elif d["type"] == "tx":
            if d.get("char") != "~":
                raise RuntimeError("%s: the sign sent %r: it could not read a message" % (name, d.get("char")))
            requests.append(d["t"])
    if len(requests) != len(sent_list) + 1:
        raise RuntimeError("%s: the sign asked %d times for %d messages: the run did not get to its end"
                           % (name, len(requests), len(sent_list)))
    out, at = [], 0
    for i in range(len(sent_list)):
        while at < len(frames) and frames[at]["t"] <= requests[i]:
            at += 1
        first = at
        while at < len(frames) and frames[at]["t"] <= requests[i + 1]:
            at += 1
        out.append(frames[first:at])
    return out, int(m.group(1)), columns


def tally(env, carry, runs, table, log):
    """Every LED of every frame of the 'C' messages against what was asked of it."""
    side = env["side"]
    lit = [[c for c in range(COLS) if side[c % PANEL] & (0x80 >> row)] for row in range(ROWS)]
    dark = [[c for c in range(COLS) if not side[c % PANEL] & (0x80 >> row)] for row in range(ROWS)]
    wrong_frames = 0
    for message, frames in zip(env["messages"], runs):
        if message["type"] != "C":
            continue
        shift, g, b = message["_shift"], message["_g"], message["_b"]
        if not frames or any(f["bits"] != COLS * 24 or f["marginal"] or f["partial_bits"] for f in frames):
            wrong_frames += 1
            continue
        green, blue = table.setdefault((carry, shift, "green", g), {}), table.setdefault((carry, shift, "blue", b), {})
        for k, f in enumerate(frames):
            base = message["dly"] - 10 * k
            for row in range(ROWS):
                px = bytes.fromhex(f["rows"][row])           # red, green, blue of each column
                for c in lit[row]:
                    red = table.setdefault((carry, shift, "red", (base + 10 * (c % PANEL)) & 0xFF), {})
                    for cell, byte in ((red, px[3 * c]), (green, px[3 * c + 1]), (blue, px[3 * c + 2])):
                        cell[byte] = cell.get(byte, 0) + 1
                for c in dark[row]:
                    if px[3 * c:3 * c + 3] != b"\0\0\0":
                        cell = table.setdefault((carry, shift, "dark", 0), {})
                        cell[px[3 * c:3 * c + 3].hex()] = cell.get(px[3 * c:3 * c + 3].hex(), 0) + 1
    check(log, wrong_frames == 0, "carry %s: every 'C' message drew frames of 120 columns of clean bits "
          "(%d did not)" % (carry, wrong_frames))


def report(env, table, log):
    """The table: the cells of VALUES must all be there and right; any other cell (a red of the wave
    at another value) must be right too."""
    lines, rows, wrong = [], [], 0
    for carry in ("set", "clear"):
        for shift in range(env["max_shift"] + 1):
            for ch in CHANNELS:
                parts = []
                for v in VALUES:
                    seen = table.get((carry, shift, ch, v), {})
                    want = v >> shift
                    ok = bool(seen) and set(seen) == {want}
                    wrong += not ok
                    shown = "/".join("%02x" % b for b in sorted(seen)) or "none"
                    parts.append("%02x>%s%s" % (v, shown, "" if ok else "!"))
                    rows.append("%s\t%d\t%s\t%02x\t%02x\t%s\t%s" % (
                        carry, shift, ch, v, want, ",".join("%02x:%d" % (b, n) for b, n in sorted(seen.items())),
                        "ok" if ok else "WRONG"))
                lines.append("    carry %-5s shift %d %-5s %s" % (carry, shift, ch, " ".join(parts)))
    others = [(key, seen) for key, seen in table.items()
              if key[2] in CHANNELS and key[3] not in VALUES and set(seen) != {key[3] >> key[1]}]
    dark = [(key, seen) for key, seen in table.items() if key[2] == "dark"]
    cells = 2 * (env["max_shift"] + 1) * len(CHANNELS) * len(VALUES)
    check(log, wrong == 0, "%d cells (%d values x 3 channels x the carry set and clear as the column begins x "
          "shifts 0 to %d): "
          "every byte went out as it was asked, shifted right by the brightness shift (%d did not; "
          "a '!' below: what it went out as instead, or 'none': no LED had it)"
          % (cells, len(VALUES), env["max_shift"], wrong))
    others_count = sum(1 for key in table if key[2] in CHANNELS and key[3] not in VALUES)
    check(log, not others, "the wave's other reds went out as asked too (%d more cells: a red the table "
          "does not have, at a carry and a shift)%s"
          % (others_count, "" if not others else ": not " + ", ".join(
              "carry %s shift %d red %02x > %s" % (k[0], k[1], k[3], "/".join("%02x" % b for b in sorted(s)))
              for k, s in others[:8])))
    check(log, not dark, "every LED the text does not light is dark%s"
          % ("" if not dark else ": not at carry/shift " + ", ".join("%s/%d" % (k[0], k[1]) for k, _ in dark)))
    log.append("  the table (asked > went out; values in hex):")
    log.extend(lines)
    with open(os.path.join(env["work"], "colours.tsv"), "w", encoding="utf-8") as f:
        f.write("carry\tshift\tchannel\tasked\twanted\twent out as (byte:LEDs)\tstatus\n")
        f.write("\n".join(rows) + "\n")


def main():
    if len(sys.argv) < 5:
        sys.exit(__doc__)
    root = sys.argv[3]
    fonts = open(os.path.join(root, "Fonts.h"), encoding="utf-8", errors="replace").read()
    shift_h = open(os.path.join(root, "BrightnessShift.h"), encoding="utf-8", errors="replace").read()
    m = re.search(r"^#define\s+BRIGHTNESS_SHIFT_MAX\s+(\d+)\s*$", shift_h, re.M)
    if not m:
        sys.exit("BrightnessShift.h has no #define BRIGHTNESS_SHIFT_MAX <number>")
    chonk = A.Font(A.table(fonts, "FontChonk[]"), 8, 8)
    side = A.side(chonk.columns(TEXT.encode("ascii")), 0)
    if not any(side) or len(chonk.columns(TEXT.encode("ascii"))) - 1 > PANEL:
        sys.exit("colours_test: %r is not a chonky text that fits a panel and lights something" % TEXT)
    env = {"emu": sys.argv[1], "hex": sys.argv[2], "work": sys.argv[4], "side": side,
           "max_shift": int(m.group(1))}
    env["messages"] = messages(env)
    port = int(sys.argv[5]) if len(sys.argv) > 5 else 14490
    os.makedirs(env["work"], exist_ok=True)

    results = {}

    def work(i, carry):
        try:
            results[carry] = run(env, carry, port + i)
        except Exception as e:                  # noqa: BLE001 (reported below as a failed check)
            results[carry] = e

    threads = [threading.Thread(target=work, args=(i, carry)) for i, carry in enumerate(("set", "clear"))]
    for t in threads:
        t.start()
    for t in threads:
        t.join()

    log, table = ["colour bytes on the real firmware, %d values, shifts 0 to %d, the carry set and clear "
                  "as every column begins" % (len(VALUES), env["max_shift"])], {}
    for carry in ("set", "clear"):
        r = results[carry]
        if isinstance(r, Exception):
            check(log, False, "carry %s: the run: %s" % (carry, r))
            continue
        runs, forced, columns = r
        check(log, forced == columns and columns > 0, "carry %s: sign-emu put the flag at the start of "
              "every column the run sent (%d of %d)" % (carry, forced, columns))
        tally(env, carry, runs, table, log)
    if table:
        report(env, table, log)
    print("\n".join(log))
    if failures:
        print("colours test: %d check(s) FAILED" % len(failures))
        sys.exit(1)
    print("colours test: all checks passed")


if __name__ == "__main__":
    main()
