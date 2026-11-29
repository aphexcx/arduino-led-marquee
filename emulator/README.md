# Sign emulator

Runs the sign's firmware on this computer and shows what the LEDs would show,
so a firmware change can be watched and checked without the hardware.

It runs the **real firmware image**: the same `LED_Marquee.hex` that gets
flashed, executed instruction by instruction on a simulated ATmega328P
([simavr](https://github.com/buserror/simavr)). Nothing in the emulator knows
what the sketch means to draw. It watches the pins: it decodes the WS2812 bit
stream the firmware bit-bangs on PORTD into pictures, and it is the other end
of the firmware's software serial port.

![the sign's startup, a chooser message, a chonky message and a marquee](docs/demo.gif)

## Quick start

Needs a Mac with `cmake`, `make`, the Xcode command-line compiler, `curl` and
`python3` (nothing but its standard library), and on Apple Silicon Rosetta:
the AVR compiler is an Intel program. The Arduino IDE is not needed: the first
run fetches the AVR compiler and the Arduino AVR core, each pinned by version
and checksum (see [The toolchain](#the-toolchain)). Nothing is installed:
everything lands in `emulator/build/` and `emulator/third_party/`, both
gitignored.

```sh
make -C emulator          # firmware image + emulator (first run fetches the toolchain and simavr v1.8)
make -C emulator test     # all tests, about three minutes, no human needed
```

Watch it live, in two terminals:

```sh
emulator/build/sign-emu emulator/build/firmware/LED_Marquee.hex     # the sign
emulator/fake_app.py emulator/playlists/all_types.jsonl             # the app
```

The first terminal shows both sides of the sign, the simulated time and the
speed. The second answers the sign's requests from a playlist. Without the
second, the sign behaves as it does with the app unplugged: it asks, waits a
second, and shows stars.

Type messages yourself:

```sh
emulator/fake_app.py -i            # plain text scrolls; ":F HELLO" sends type F; "{...}" is sent as is
```

Play the jump game, in one window (124 columns by 32 rows or larger):

```sh
emulator/game_app.py               # g or Enter starts, SPACE or the up arrow jumps, q or Ctrl-C quits
```

`game_app.py` starts the emulator with its live view and plays the app's side
itself: a stand-in with the app's rules and shows, by this computer's clock,
so the emulator runs at real-time speed, with the treat (eat it by jumping up
into it: +3). There is no music here, so it pulses the sign's beat input 138
times a minute: the runner and the score flash to it. `--auto 4` presses for
the first four obstacles by itself; options after `--` go to the emulator
(`--record game.gif`).
It connects only when its own emulator has said that it listens, and ends with
a status that is not 0 when that never comes or the emulator ends with an error
(also one it makes as it ends: a recording it could not finish). However it
ends (`q`, Ctrl-C, the window closed, a signal, an error, killed outright), its
emulator ends too.

Every tool and test here that starts an emulator and plays to it does so
through `sign_emu.py`: it waits for the line in which that emulator says it
listens before anything connects, and ends that process by its number. Nothing
connects to an emulator somebody else started or ends one.

## What you see

Each of the 7 LED rows is one 120-pixel strip that goes around the sign like a
belt. Columns 0-59 are side A (nearest the Arduino), columns 60-119 are side B,
mounted back to back with A. Both sides read left to right in strip order;
nothing is mirrored.

- Default view: two labelled 60 x 7 grids, side A above side B.
- `--band`: one 120 x 7 band, side A on the left. This is how a marquee
  travels: it enters at the right edge of side B and leaves at the left edge of
  side A.

Row and column order were worked out from the font data, not assumed:
`Fonts.h` says bit 7 of a column byte is the top row, so PD7 drives the top row
and PD1 the bottom, and the first pixel sent is column 0. The smoke test
proves it: the startup words and a marquee read correctly against `Fonts.h`.

### Brightness on a screen

The firmware gamma-corrects for LEDs (`Gamma.h`), so most of the values it
sends are small. An LED's light output is proportional to the value it is
given; a screen's is proportional to (code/255)^2.2. To show the same relative
brightness, an LED value `v` is drawn as `255 * (v/255)^(1/2.2)`. So LED 255 is
screen 255, LED 64 is screen 136, LED 8 is screen 53. `--gamma 1` shows raw
values; `--gamma <g>` uses another exponent. An LED that is off is drawn as a
faint dot so the panel outline stays visible. The frames dump (`--frames`)
always holds the raw LED values.

## Recording, for a person or an agent

All of this runs headless (no terminal needed; headless is the default when
stdout is not a terminal).

```sh
# terminal 1: boot, wait for the app, stop when the sign asks for its 4th message
emulator/build/sign-emu --headless --wait-client 20 --until-requests 4 \
    --record out.gif --frames out.jsonl emulator/build/firmware/LED_Marquee.hex
# terminal 2
emulator/fake_app.py emulator/playlists/demo.jsonl
```

- `--record out.gif`: animated GIF, timed by the simulated clock.
- `--png-dir dir`: one PNG per change of picture, plus `index.tsv` with each
  file's start time and how long it was shown. A picture is listed only once
  its file has been written and closed whole.
- `--frames out.jsonl`: every latched frame, not sampled, for tests.
- `--scale n`: screen pixels per LED (2 to 64, default 6). `--band`: the
  120 x 7 layout.

Without the app, `--duration <seconds>` stops a run after that much simulated
time; the startup animation takes the first 5.5 s. `--until-disconnect` stops
it when the app hangs up (`fake_app.py --once` does, at the request after its
last message).

Every output replaces what was in its file, so no output may be the firmware
file, and no two outputs the same file. Which file is which is decided by the
file that was opened (its device and inode), never by its path: a link, a
second name, another spelling, or another case on a volume that ignores case
are all the same file. Every output is first opened without being emptied; if
one of them is the firmware or another output the emulator stops with exit
status 2, having emptied nothing, and removes what it had created. The file
that standard error goes to counts as one the emulator holds (the report of
the run is written there); a terminal or `/dev/null` is never a collision.
Nothing is emptied until the run is about to begin, so a run that cannot start
(no app connected, the port taken) leaves every file as it was.
The pictures of `--png-dir` are the emulator's own files in the directory it
opened. Each is checked as it is made: it is never written through a link,
never onto a file that has a second name, and never onto a file the emulator
holds; the run then stops with exit status 4 and that file is not touched.
(An output that is the picture directory itself is no collision of files but
an ordinary failure to create it: exit status 4.)

**When each picture is shown.** A GIF cannot time frames finer than 1/100 s,
and viewers slow down anything under 2/100 s. So the clip is cut into ticks of
2/100 s (`--tick-cs`, 1 to 6000), each exactly 320000 CPU cycles:

- During tick k the clip shows the last frame latched in tick k or earlier,
  and dark before the first. The sign's fastest animations latch a frame every
  3 to 6 ms; the clip shows the last one of each tick.
- A picture that does not change is written once, with the whole time it
  stays. "The picture" is what is drawn: two frames whose LED values differ
  but are drawn in the same screen colours (254 and 255 are, at the default
  mapping) are one picture. One GIF frame can hold at most 655.35 s, so a longer stay is written
  as several frames of the same picture whose times add up to it.
- The clip lasts the run's simulated time rounded up to a whole tick, and at
  least to the end of the tick in which the last frame latched. It is never
  shorter than the run and at most one tick longer, however long the run is.

**What a picture looks like.** A margin of `scale` pixels all round. Each LED
is a square of `scale - 1` pixels with one background pixel to its right and
below. In the default layout side A is above side B with a gap of `scale`
pixels. Colours are as in "Brightness on a screen"; a GIF frame holds 256
colours, so a picture with more loses low bits, as few as it takes (PNGs keep
all of them).

**If a recording cannot be written** (the path cannot be created, the disk is
full, a file size limit is reached), the run stops, the last lines on stderr
say `RECORDING FAILED` with the path and the reason, and the exit status is 4.
A status of 0 means every output was written and closed whole.

Exit status: 0 the run ended as asked; 1 it could not start (firmware file,
port); 2 bad command line (numbers outside their ranges are refused); 3 the
firmware crashed or stopped; 4 a recording could not be written.

### The frames dump

One JSON object per line.

| `type` | fields |
| --- | --- |
| `meta` | first line: firmware path, geometry, options used; `render` holds what is needed to redraw the GIF and PNG pictures from the frames (scale, tick, layout, gamma) |
| `frame` | `t` seconds and `cycle` (CPU cycles) when the LEDs latched; `rows`: 7 strings, `rows[0]` the top row, each 120 x `RRGGBB` raw LED values, column 0 first; `bits`: bits clocked into a strip for this frame (2880 = all 120 columns; fewer means the columns beyond kept their old colour, more means the extra fell off the end of the strip); `send_us`: how long the frame took to clock out, from its first rising edge to its last falling edge (interrupts are off for about that long); `gap_us`: longest pause inside the frame; `t0h_cycles`, `t1h_cycles`: shortest and longest high time of 0 and 1 bits; `marginal`, `partial_bits`: timing trouble, both 0 for a healthy frame |
| `tx` | a byte the sign sent: `t` of its start bit, `byte`, `char` |
| `rx` | a byte sent to the sign, as a listener on the sign's receive pin decoded it: `t` and `cycle` are when its start bit was seen to fall, `due` is the cycle the link's rules put it at (the pin shows it at the first instruction boundary, 0 to 4 cycles later), `byte`, `char` |
| `break` | the app held the line to the sign LOW (see `@break` below): `t` and `cycle` are when the line was seen to fall, `due` the cycle it was due to fall, `end` the cycle it is due to rise again, `ms` the length. Written when it falls, so it is in time order with the frames |
| `beat` | a rising edge on the beat input |
| `end` | last line: `t` and `cycle` when the run stopped |

A reader should skip types it does not know. `tests/check_frames.py` is a
worked example of reading it, and `tests/gif_check.py` redraws the GIF from it.

## The serial link

The firmware talks to the app with SoftwareSerial on Arduino pins 11 (TX) and
10 (RX) at 14400 baud, 8N1, and only listens around each request. The emulator
decodes the bytes the firmware bit-bangs on pin 11 and drives pin 10 with
correctly timed bits in simulated time, so the firmware's own bit-banged
receiver (its pin-change interrupt and delay loops) does the reading.

The link is exposed as a TCP port on localhost, default `127.0.0.1:14400`
(`--port n`, `--port 0` for none). It carries exactly the bytes the UART
carries, nothing added:

- the sign sends one request byte: `~` ("send the next message") or `?`
  (chooser poll). The bench build of the contract 3 firmware
  (`make firmware-debug`) may send 27 characters of text in front of a `~`,
  `#SSS fFFF eEEE aAA bBB lLLL`: what it measured at the last attention (see
  `ChooserDisplay.h`). They are not a request; the `~` behind them is, and is
  answered as usual. `fake_app.py` logs them as "sign said"
- the peer answers with one JSON object and no newline, for example
  `{"type":"F","str":"HELLO"}`; to `?` it may answer with a checksum report,
  `{"c":13345}` (chooser contract version 2; version 1 used `{}`)
- in chooser contract version 3.1 the peer also speaks unasked: it holds the
  line LOW for 50 ms (a UART break), waits 20 ms and sends the new chooser
  message. When it leaves chooser mode it holds the line LOW and sends nothing;
  the sign then asks with `~`. A break is not bytes, so on the TCP port it is a
  directive line, `@break50` (see below; the emulator must run with
  `--link-directives`)

To connect another program, open a TCP connection to that port and do the
same. One client at a time; a new connection replaces the old one. A quick
look by hand: `nc 127.0.0.1 14400`, wait for `~`, type a JSON object.

There is no stdin/stdout mode for the link; use the TCP port.

### When a reply reaches the sign

The firmware runs in simulated time and the peer runs in real time, so the
emulator has to decide at which simulated moment each reply goes on the wire.
The rule is built so that the answer does not depend on this computer: not on
how long the peer took, and not on how TCP cut its bytes into pieces.

1. **A reply is one JSON object.** The emulator follows the brackets and
   strings of the stream to see where each object closes. Whitespace after an
   object (a newline, say) travels in front of the next reply. Each request
   starts a new reply: an object left open by an earlier, unfinished reply
   does not count against it.
2. **The clock is held while a request is answered.** When the sign's request
   byte (`~` or `?`, see `--request-chars`) has gone out, simulated time stops
   until the whole reply has arrived, in however many pieces. It stops for at
   most `--link-wait-ms` of real time (default 1000).
3. **The reply is placed relative to its request.** Its start bit begins
   `--link-latency-ms` (default 5) of simulated time after the end of the
   request's stop bit. That number stands in for the app's reaction time, and
   it is the same for every reply. In cycles: the request ends 10 bit times
   (11111 1/9 cycles) after its start bit began, the reply cannot start before
   that, so it is due 11112 cycles plus the latency after the request's start
   bit. A millisecond is 16000 cycles; fractions go to the nearest cycle.
4. **Replies leave in the order they came, one at a time,** as from one UART.
   A reply's bytes go out back to back at 14400 baud, every bit edge at the
   whole cycle nearest its exact time, so nothing drifts. A reply whose moment
   comes while an earlier one is still going out starts when that one's last
   stop bit ends. A reply that is due later waits for its own moment; it does
   not ride out behind an earlier one.
5. **Every byte is put on the wire at its moment, whether or not the firmware
   is listening.** The emulator never drops, repairs or re-times them. What
   becomes of them is the firmware's own code running. Two cases the link
   tests show: a late reply that lands inside a later request's window is read
   as that request's answer; and a late reply that lands after a read timed
   out with nothing received, while stars are showing, is half received by
   master's firmware (`readSerialData()` returns without `stopSerial()` there,
   and interrupts are off while pixels go out), stays in the receive buffer,
   and makes the next read fail with `InvalidInput`. Firmware with chooser
   contract 3 stops listening after a timed-out read, receives nothing of such
   a reply, and reads cleanly next time. The link test says which it saw.

So a late reply is modelled by its delay alone. `--link-latency-ms 80` makes
every reply 80 ms late, which is past a 60 ms poll timeout and inside the next
request's window.

For a different delay per reply, start the emulator with `--link-directives`.
The peer may then put a line in front of a reply, which the emulator consumes
and does not put on the wire:

| the peer sends | effect |
| --- | --- |
| `@250` newline, then the reply | this reply's start bit begins 250 ms (simulated, fractions allowed) after its request, instead of `--link-latency-ms` |
| `@none` newline | this request gets no reply, and the clock is not held waiting for one |
| `@break50` newline | the line to the sign is held LOW for 50 ms (simulated, fractions allowed, more than 0): a UART break. It is an item of its own and takes its turn on the wire like a reply (rule 4). It is not a reply: a request that is waiting for its answer goes on waiting. A `@250` or `@after20` line in front of it applies to it |
| `@after20` newline, then a reply or `@break` | that item starts no sooner than 20 ms after the item before it ended (its last stop bit, or the end of a break), whenever that was. This is the guard between a break and the message behind it. With `@after0` (or none) the item is glued to a break: the line has one level at a time and does not rise in between, so a byte's start bit is then no falling edge and no receiver finds it |
| `@batch` newline in front of a reply, `@end` newline after it | the clock stays held for the request until `@end` has arrived, not only until the reply is complete. Everything in between (the reply, and pushes behind it) is read with the clock standing still, in however many pieces TCP delivers it, and is placed the same in every run |

A push in chooser contract version 3.1 is therefore `@break50`, `@after20` and
the message, each directive on its own line; leaving chooser mode is
`@break50` alone, and whatever the peer sends next (the answer to the sign's
request) gets `@after20` in front, so that nothing follows a break sooner
than the guard, however soon that request comes. Written in one piece when no
request is waiting, the break starts at the simulated moment the bytes arrive
(put `@<ms>` in front to place it later), and the message starts exactly 20 ms
after the line rises.

What the firmware makes of a break is its own code running: its receiver, if
it is listening when the line falls, reads one `0x00` byte; if it is not, it
receives nothing, and only code that looks at the level of the pin sees it.
The emulator's own listener on that line does not report a break as a byte.

A reply can be delayed past the firmware's timeout and into a later request's
window; rule 4 then decides the order on the wire. Without
`--link-directives` an `@` is an ordinary byte and goes to the sign.

Only those six forms are directives: `@`, then `none`, `batch`, `end`, or a
plain number of milliseconds with `break` or `after` or nothing in front of
it, then a newline, where a reply would start. Anything else that
starts with `@` (a missing newline, a stray letter) is passed to the sign as
the bytes it is, from the first byte that shows it is not a directive. A
mistyped directive is therefore visible on the wire (the sign does not take
those bytes for a message: older firmware answers `InvalidInput`, firmware
with chooser contract 3 lets them go by and asks again) and never swallows
the replies after it.

**When a client goes away.** A client's connection ends when it closes, when
a read or write on it fails, or when another client connects (the new one
replaces it). At that moment:

- Everything it left unfinished and still held back is dropped: the part of
  a reply that had arrived before the object closed, a directive without its
  reply, whitespace waiting for the next reply. None of that reaches the wire
  or the next client. (Bytes that had already gone to the wire under the
  "not repeatable" cases below are on the wire.)
- If the clock was held for its answer, the clock is released at once; the
  request simply gets no reply. The next client never saw that request.
- A reply that had arrived whole is still sent at its moment. It was handed
  over; a client that answers and hangs up does not lose its last reply.

So the next client is served exactly as a first client would be. In the link
tests, a run in which the first client leaves a half-typed directive, half a
JSON object, a directive without a reply, or nothing at all, and a second
client takes over, gives the same frames dump as a run with only the second
client. Two things about a changeover cannot be made repeatable: the simulated
moment a client connects when nothing is being held, and a request that goes
out while no client is connected (nobody answers it).

What is **not** repeatable, and how to tell:

- A reply that is not complete within `--link-wait-ms` of real time. What has
  arrived of it is placed as in rule 3 (a directive that never got its
  newline included: it goes to the sign as the bytes it is), and the rest
  goes on the wire at whatever simulated moment it arrives. The reply is then given up: the next
  request's reply is looked for afresh, and a directive that was waiting for
  the late reply is dropped. The run's summary says
  `NOTE: n request(s) had no complete reply ...`.
- A reply longer than 8192 bytes. It is passed to the wire in pieces as it
  arrives, all placed as in rule 3, so it is repeatable unless its client goes
  away part way through (the pieces already passed on are sent).
- Bytes the peer sends when no request is waiting (a second object for the
  same request, a push, for example). They go on the wire at the simulated
  moment they arrive, plus their directive's delay if they have one. There is
  one way to make them repeatable, and `tests/push_test.py` uses it: send them
  behind the reply to a request, inside `@batch` ... `@end`. They are then
  read while the clock is still held for that request, and the moment they
  arrive is the same in every run (the middle of the request's stop bit).
- `--link-wait-ms 0`: the clock is never held, and everything is placed by
  arrival.

`tests/link_test.py` checks rules 1 to 4 and the directives against the real
firmware, and is a worked example of a peer. `tests/push_test.py` is a worked
example of a peer that pushes.

## Playlists

A playlist is a text file with one JSON object per line. Blank lines and lines
starting with `#` are skipped. `fake_app.py` sends them in order and loops.
Keys starting with `_` are for the fake app and are not sent: `"_polls": n` on
a chooser message says how long it stays selected before the playlist moves on
(default 40, `--chooser-polls`).

`"_seconds": s` says the same for `--contract 3`, in seconds (default 6,
`--chooser-seconds`).

The fake app speaks three versions of the chooser contract:

- `--contract 1` (default): the next n `?` polls are answered with `{}`.
- `--contract 2`: the next n requests are answered about the selected
  message: `?` with `{"c":N}`, where N is the CRC-16/CCITT-FALSE of its `str`,
  a zero byte and its `flashy`; `~` with the message itself again. When the
  playlist moves on to another chooser message, `?` reports the new checksum;
  when it moves on to anything else, `?` is answered like `~`. Use it with
  firmware that polls with `?`: firmware that only sends `~` gets the chooser
  message n times.
- `--contract 3`: requests are answered as with `--contract 2`, for as long as
  the chooser message is selected, which is now a time (`_seconds`), not a
  number of requests: firmware for this version asks only rarely. When the
  time is up the playlist moves on. If the next message is a chooser message
  the app pushes it unasked: the line LOW for `--break-ms` (50), a wait of
  `--guard-ms` (20), the message. If it is of another type the app has left
  chooser mode: it holds the line LOW and sends nothing, and gives that
  message to the sign's next request (contract 3.1: a push never takes a
  message from the list), no sooner than `--guard-ms` after the line rose,
  also when that request was already waiting (`--guard-ms` is at least 0.1:
  with no wait the message is glued to the break). It counts this computer's seconds, so pace the
  emulator, and the break needs the directives:

  ```sh
  emulator/build/sign-emu --speed 1 --link-directives emulator/build/firmware/LED_Marquee.hex
  emulator/fake_app.py --contract 3 emulator/playlists/chooser_push.jsonl
  ```

To add one, copy `playlists/demo.jsonl`, edit, and pass the new file to
`fake_app.py`. `playlists/ads.jsonl` has ads in both styles, short ones and
ones wider than a panel. `playlists/all_types.jsonl` has one of every message
type the firmware's `loop()` understands, with a comment on each:

| type | what the sign does | fields it reads |
| --- | --- | --- |
| `O` | characters one by one, centred; a text wider than a panel moves left to make room for each new letter; the finished text stays `dly` ms | `str`, `r`, `g`, `b`, `dly` |
| `C` | chonky font with colour wave for `dly` ms; a text wider than a panel scrolls to its end first; `scroll` true moves it left by one character instead | `str`, `dly`, `r`, `g`, `b`, `scroll` |
| `H` | chooser: red count, blinking text | `str`, `flashy` |
| `U` | utility: `subtype` `B` brightness shift, `M` beat input on/off | `str`, `subtype` |
| `K` | keyboard echo | `str`, `mode` |
| `F` | flashy fade, then stars | `str` |
| `W` | countdown, then stars | `str` |
| `S` | starfield | `stars` |
| `I` | icon invaders (`str` 1, 2, X, A, B, D) | `str`, `r`, `g`, `b` |
| `T` | track id marquee | `str` |
| `N` | chonky marquee, then stars | `str` |
| `D` | default marquee, then stars | `str` |

## The carry flag before a column (a test of the firmware)

`--carry-at-column set` (or `clear`) puts the CPU's carry flag that way as
every LED column begins, at the rising edge of the column's first bit: the
firmware's first write of it. Between that write and the first step of
`sendBitx8`'s bit walk the firmware does not touch the flag, so it is the
flag as the column began, whatever the code before left there. A colour must
not depend on it; `tests/colours_test.py` holds every byte to that. At the
end of the run sign-emu says at how many columns it put the flag. Nothing
else changes; without the option the flag is the firmware's own.

## Beat input

The firmware flashes the marquee white on a rising edge of A0 (pin-change
interrupt). `--bpm 128` pulses that pin 128 times a minute (high for 30 ms each
time).

## How exact it is

**Executed, not modelled.** The CPU runs the flashed image itself. Every
instruction costs the cycles the ATmega328P datasheet gives it, at 16 MHz.
Timer 0 (`millis`, `delay`), the pin-change interrupts and the I/O ports are
simavr's models of the chip's peripherals. So the firmware's own code paths
decide everything you see: its bit-banged WS2812 timing (measured in every
run: 0 bits high for 5 cycles, 1 bits for 13, as `PixelBitBanging.h` intends),
its integer widths and overflows, its interrupt masking while pixels go out,
its `random()` sequence (never seeded, so the same on the sign), its
SoftwareSerial bit timing and 64-byte receive buffer, ArduinoJson's parsing
and the one-second read timeout.

`make firmware` builds the unmodified sketch with the repo's own toolchain
file, compiler and flags, and prints the image's size and SHA-256. At the
commit this emulator was written against, that HEX is byte-identical to the
one in Afik's last CLion build directory.

**Modelled.** These are stand-ins for things outside the chip:

- The LEDs. A WS2812 model: a high pulse of 9 cycles or more is a 1; pixels
  fill in order, G R B, most significant bit first; bits past pixel 120 fall
  off the end; pixels not addressed in a frame keep their colour; a low gap
  longer than the latch time shows the frame. A frame is the whole picture:
  all strips that have gone quiet for the latch time are taken into it
  together, stamped with the moment the last of them latched. The firmware
  drives all seven strips from one port write, so they do go quiet together
  (within 8 cycles); firmware that drove strips at different times would see
  them grouped this way rather than latched one by one. The **latch time is a
  parameter** (`--reset-us`, default 50, the original WS2812B datasheet value).
  Newer WS2812B strips need about 280. Each run prints the longest pause
  inside a frame and the shortest pause between frames: the pictures are the
  same for any latch time between those two. For the current firmware that is
  25 to 101 us, because the starfield relies on `random()` being slow (about
  100 us) to latch each star. With `--reset-us 280` a whole starfield burst
  latches once, at its end, as a single star, instead of twinkling. Which one
  the real strips do has not been checked. LEDs change colour only at the
  latch, never part way through a frame.
- The serial peer: an ideal UART at exactly 14400 baud on an ideal wire, with
  the fixed answer delay described above. A break is the line LOW for exactly
  the time asked; how long the real app's `sendBreak` holds it, and how long
  after the call it starts, is not known. Each edge is due at the whole cycle
  nearest its exact time and appears on the pin at the first instruction
  boundary from there (0 to 4 cycles later), which is the first moment the
  firmware could see it. The real app's delay is not known
  and varies.
- The app: `fake_app.py` plays a list. The real app's message queue, chooser
  logic and Bluetooth commands are not here.
- The beat input: clean pulses at a fixed rate, not the real beat detector.
- Screen colours: see "Brightness on a screen". Real LED colour, glare and
  viewing distance are not reproduced.

**Missing.**

- Anything electrical: supply sag at high brightness, signal quality on long
  strips, level shifting, dead or miswired LEDs.
- Clock error: exactly 16 MHz here; the Uno's resonator is within about 0.5%.
- Power-on details: the bootloader's wait before the sketch starts, reset and
  brown-out behaviour. RAM starts as zeros.
- The diagnostic LED on pin 13 and the pulse on pin 8 are not shown.
- It has not been compared with the physical sign. Nothing here touches
  hardware.

### What the emulator shows about the current firmware

Seen while building this; the firmware is not changed by this directory.

- A one-character string is drawn one column further right on side B than on
  side A (61 columns are sent per side).
- One star in eight is invisible (`y = r & 0x07` can be 7, and `2 << 7` does
  not fit in the row byte).
- At the end of a marquee the frames get shorter than the strip, so the
  columns beyond them keep what they last showed until a later frame reaches
  them.

## Files

| | |
| --- | --- |
| `Makefile` | `make`, `make toolchain` (only fetch the compiler and the core), `make firmware`, `make firmware-debug` (a second image built with `FW_DEBUG_FLAGS`, default `-DCHOOSER_DEBUG_PANEL_B=1`: the chooser's measurements on panel B), `make run`, `make test`, `make test-ads`, `make test-fixes`, `make test-leftover`, `make test-colours`, `make clean` |
| `firmware/` | CMake wrapper that builds the unmodified sketch (no upload target) |
| `fetch_simavr.sh` | clones simavr at the pinned commit into `third_party/` |
| `fetch_toolchain.sh` | fetches the Arduino AVR core and the AVR compiler into `third_party/`, by version and SHA-256, and lays them out as the directory the repo's toolchain file expects |
| `src/` | the emulator: `main.c`, `ihex.c` (firmware image reader), `ws2812.c` (LED decoder), `softuart.c` (serial pins, the queue of replies and breaks), `reply.c` (cuts the app's bytes into replies and directives), `link.c` (TCP), `view.c` (terminal), `record.c` (GIF, PNG, frames dump) |
| `fake_app.py` | the app's side of the link |
| `playlists/` | `all_types.jsonl`, `demo.jsonl`, `chooser_push.jsonl` (for `--contract 3`), `ads.jsonl` |
| `test.sh` | runs every test below |
| `tests/check_frames.py` | the smoke run's frames against `Fonts.h`, and its GIF against its frames |
| `tests/gif_check.py` | what a recording must be, stated from the rules above in exact arithmetic: a strict GIF decoder, and the GIF and PNG pictures and their times against the frames dump |
| `tests/gif_cases.py`, `tests/gif_case.c` | chosen, random and very long-held pictures through the GIF encoder |
| `tests/link_test.py` | the serial link's timing model against the real firmware, with clients that come and go; the line held LOW |
| `tests/push_test.py` | chooser contract version 3.1 measured on the real firmware: how soon a push is on the LEDs (also one that falls into the sign's own read), how steady the scroll is between pushes, that nothing is sent while a text moves, that a change that was not pushed is found at the next stand-still, that the sign asks when the app leaves chooser mode. `run` plays a scripted app; `check` reads the dump of any run. For the bench image it also reads the numbers on panel B and the lines of numbers sent to the app, and holds them against what was on the wire. Skipped by `test.sh` for firmware without that contract |
| `tests/cross_test.py` | bytes of the app's that begin while the sign's own request goes out (a newline written late behind the last message), and the answer right behind them, on the real firmware: the bytes moved through the request bit by bit, the answer back to back with them or up to 20 ms later; it must be read every time, and asked for once. `--full` is the whole table; `--expect-lost` is for firmware from before that was so. Skipped by `test.sh` for firmware whose serial port cannot do it |
| `tests/ads_test.py` | the ads (`O` and `C`) on the real firmware: every frame against `Fonts.h`, both sides equal, 120 columns, the scroll of a text wider than a panel, and `dly` as real time |
| `tests/fixes_test.py` | messages the sign must survive and draw as they read, on the real firmware: brightness numbers of any size, keyboard lines of any length, empty texts, a negative number of stars, icons it does not have. Every frame of every part of a message (the clear, the fade, the count, the last blink, the starfield) is worked out from the sketch's senders with `Fonts.h`, `Gamma.h` and the brightness shift, and the drawn frames are held against that one for one; (a star's place from the sign's random numbers, a colour's bytes as asked, shifted by the brightness shift); every list has a limit of simulated time, so a message that never ends is a failed check |
| `tests/colours_test.py` | every colour byte goes out as it was asked, whatever the carry flag holds when its column begins: one table on the real firmware, 13 values in each of the three channels, with the flag set and clear as each column begins (`--carry-at-column`: the flag green begins with; red and blue begin with what the byte before leaves), at every brightness shift (0 to 8). The chonky ad sends the bytes: its green and blue as they come, its red wave through every value; at the first lit column of a message's first frame its three channels are three values of the table, so a byte sent in another channel's place is seen |
| `tests/fixes_selftest.py` | the checks of `fixes_test.py` and `leftover_test.py` themselves, on frames in memory (no emulator): what the reviews of those tests found, by name; the right frames of every message must pass; and every message with one of its parts missing, one frame long, half as long, dark, moved, stuck, a frame short or long, backwards, a bit or a column off in length, a column to the right or half as bright must fail |
| `tests/leftover_test.py` | a track id (`T`) and the icons (`I`) after a white text that fills both sides to their last column: the sign is cleared first, every frame after that is worked out from `Fonts.h` or `Icons.h` and compared column for column and in its length to the bit, and no column a frame does not write is lit; the marquees (`T`, and `D` and `N` as they are, with their stars) also in their colour, which goes round with the characters |
| `tests/game_test.py` | the jump game's frame (`G`) on the real firmware: every frame of a list against `Icons.h`, the shapes, the palette and the treat's looks, on both sides, the score in a colour of the marquee's wheel; one table of answers that are not a good frame (absent, torn, no JSON, no message, late): the picture stays, nothing is said, the sign asks again when it should and leaves the game after a second of them; and a scripted game's frames a second and time from a press to the LEDs, also with a treat in every frame and the beat input pulsed (the runner and the score flash to each beat, the score goes round the wheel in 10 to 20 s) |
| `tests/record_fail_test.py` | recordings that cannot be created, written or closed |
| `tests/cli_test.py` | command line values that are refused; outputs that are the firmware, the report's file or one another under any name; and that nothing is emptied before the run begins |
| `tests/fake_app_wire_test.py` | what `fake_app.py --contract 3` writes when it leaves chooser mode, as a listener on the sign's receive pin decodes it: nothing behind a break before the guard |
| `tests/test_ihex.c` | the firmware image reader, built with the address and undefined-behaviour sanitizers |
| `tests/test_fake_app.py`, `tests/check_meta.py` | the fake app's checksum and answers; the dump's first line |
| `docs/demo.gif` | `demo.jsonl` recorded with `--bpm 128 --scale 4 --tick-cs 4` |

Build notes:

- `firmware/CMakeLists.txt` mirrors the three settings of the repo's
  `CMakeLists.txt` (sketch, board `uno`, toolchain file) but sets no serial
  port, so its build tree has no avrdude target. Keep it in step if the top
  one changes.
- `firmware/toolchain.cmake` loads the repo's `cmake/ArduinoToolchain.cmake`
  unchanged behind a one-function shim, because current CMake (3.25 and later)
  cannot load that file as it is.
- Homebrew has no simavr formula for this Mac, so the Makefile compiles
  simavr's sources directly (only the ATmega328 core), without libelf: the
  emulator reads the Intel HEX file itself. A file that is cut short (no
  end-of-file record), has a line that is not a record, or places data
  outside the 32 KiB flash is refused, not loaded as far as it goes.
- `make ARDUINO_SDK=/path/to/Arduino.app/Contents/Java` builds with an
  Arduino IDE's compiler and core instead (as every image was built before
  the toolchain was fetched; with the IDE 1.8.19 the image is the same file).
  Nothing is fetched then. It is for a computer the pinned compiler does not
  run on.

## The toolchain

What the image is made of besides the sketch, and where each comes from.
`make firmware` fetches the first two on its first run
(`./fetch_toolchain.sh`), into `third_party/`:

| | version | pinned by |
| --- | --- | --- |
| the Arduino AVR core (`Arduino.h`, `millis`, the pin tables) | ArduinoCore-avr 1.8.8 | the archive's SHA-256, as Arduino's package index gives it |
| the compiler | avr-gcc 7.3.0-atmel3.6.1-arduino7, the Arduino project's newest (an Intel program: it needs Rosetta on an Apple Silicon Mac) | the archive's SHA-256, as Arduino's package index gives it |
| ArduinoJson | 6.21.6, the last of version 6: `ArduinoJson-v6.21.6.h` in the repo | the file itself |
| SoftwareSerial | the core's with this repo's changes, `SoftwareSerial/` in the repo | the files themselves |
| simavr (the emulator only) | v1.8, its newest tag | the tag's commit (`./fetch_simavr.sh`) |

cmake is run with the fetched toolchain first in `PATH`, and a build tree
whose compilers, archiver or objcopy are not from it is refused, so an
`avr-gcc` that happens to be installed on the computer never builds the image.
cmake is also told where the toolchain is, and so is every small test project
it configures for its compiler checks: the repo's toolchain file never goes
looking for an Arduino IDE, and on a Mac that has one in `/Applications` the
build does not read it.
When the core's or the compiler's version in `fetch_toolchain.sh` changes, the
toolchain's directory has a new name and the firmware's build trees are made
afresh.

**It will not run for ever.** Arduino publishes this compiler for the Mac as
an Intel program only, and macOS translates Intel programs (Rosetta 2) up to
and including macOS 27; from macOS 28 on, expected in the autumn of 2027, it
is said not to. (The IDE 1.8.19, which built the images until now, carries the
same Intel compiler.) By then the compiler has to be built for Apple Silicon
from Arduino's sources, or replaced, with what the next paragraph says that
costs.

**Why the compiler is from 2018.** The sketch is not independent of its
compiler: SoftwareSerial's bit times are its delay loops plus the compiled
code between them. Measured with avr-gcc 16.2.0 (built from the released
sources of GCC 16.2.0, Binutils 2.47 and AVR-LibC 2.3.2) on 2026-11-19: with
7.3.0 the request byte's stop bit begins 10000 cycles after its start bit
(exact: 10000); with 16.2.0, 9968. The receiver read a sender from 13700 to
15250 baud with 7.3.0 and from 13750 to 15400 with 16.2.0 (nominal 14400).

The image was 326 bytes smaller (text 21362 against 21688). The change is
not large, but a compiler that is taken later has to come with the serial
delays counted again. Also, simavr v1.8's description of the ATmega328P does
not work when it is compiled against AVR-LibC 2.3.2's headers (the emulator
stops at once).

(That day one colour depended on the compiler too: `sendBitx8` walked its
bit mask with `ror`, which shifts the carry flag in, and the stars' green
went out as `0x60` with 7.3.0 and as `0x40` with 16.2.0: 985 LED values of the
smoke playlist differed, all of them that one. It walks with `lsr` since
bead lm-ocu, and every colour byte goes out as asked whatever the flag
holds: `tests/colours_test.py`. Not measured with 16.2.0 again.)

## Speed

Unpaced, about 4 to 4.6 times real time on this MacBook, so the live view has
room to run at real time (`--speed 1`, the live default; `--speed 0` runs flat
out, which is the headless default). If the Mac cannot keep up, the view says
so in yellow under the title.
