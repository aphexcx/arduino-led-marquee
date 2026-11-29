// sign-emu: runs the sign's real firmware image on a simulated ATmega328P
// (simavr) and shows what the LEDs would show. See ../README.md.
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "emu.h"
#include "avr_ioport.h"

// ---- options ---------------------------------------------------------------
static struct {
    const char *hex;
    int port;                 // 0 = no link
    int headless;
    int band;
    double duration_s;        // 0 = run until stopped
    long until_requests;      // 0 = off
    int until_disconnect;     // stop when the app hangs up
    double speed;             // 0 = as fast as possible
    int speed_set;
    const char *gif, *png_dir, *events;
    int scale, tick_cs;
    double bpm;
    double reset_us;
    double gamma;
    double latency_ms;
    int wait_ms;
    int wait_client_s;
    int directives;
    const char *request_chars;
    int carry_at_column;      // -1 = the firmware's own
    int verbose;
} opt = {
    .port = 14400, .scale = 6, .tick_cs = 2, .reset_us = 50, .gamma = 2.2,
    .latency_ms = 5, .wait_ms = 1000, .request_chars = "~?", .carry_at_column = -1,
};

static void usage(FILE *f)
{
    fputs(
"usage: sign-emu [options] <firmware.hex>\n"
"\n"
"Runs the sign firmware on a simulated ATmega328P and shows both 60 x 7 sides.\n"
"\n"
"  run length\n"
"    --duration <s>         stop after this much simulated time\n"
"    --until-requests <n>   stop when the sign asks for its n-th message\n"
"                           (it has then finished drawing the first n-1)\n"
"    --until-disconnect     stop when the app hangs up (an app that plays a list once\n"
"                           hangs up at the request after its last message)\n"
"    --speed <x>            pace to x times real time (live default 1, 0 = flat out)\n"
"  views\n"
"    --headless             no terminal view (default when stdout is not a terminal)\n"
"    --band                 draw one 120 x 7 band instead of two stacked sides\n"
"    --record <out.gif>     write an animated GIF\n"
"    --png-dir <dir>        write a PNG for every change, plus index.tsv\n"
"    --frames <out.jsonl>   write every latched frame and serial byte as JSON lines\n"
"    --scale <n>            screen pixels per LED in GIF/PNG (default 6)\n"
"    --tick-cs <n>          GIF/PNG sampling tick in 1/100 s (default 2)\n"
"    --gamma <g>            LED value to screen mapping, see README (default 2.2)\n"
"  serial link (the UART to the app)\n"
"    --port <n>             TCP port on 127.0.0.1 (default 14400, 0 = off)\n"
"    --wait-client <s>      before booting, wait up to s seconds for an app to connect\n"
"    --link-latency-ms <n>  simulated time from the end of a request to the first bit\n"
"                           of its reply (default 5)\n"
"    --link-wait-ms <n>     real time the simulated clock is held, at most, for the\n"
"                           whole reply (one JSON object) to arrive (default 1000,\n"
"                           0 = never hold: replies go on the wire as they arrive)\n"
"    --link-directives      let the app place a reply itself: \"@<ms>\\n\" before a reply\n"
"                           replaces --link-latency-ms for it, \"@none\\n\" sends none;\n"
"                           and hold the line LOW: \"@break<ms>\\n\" (a UART break),\n"
"                           \"@after<ms>\\n\" for a gap after the item before\n"
"    --request-chars <s>    bytes that count as a request (default \"~?\")\n"
"  inputs\n"
"    --bpm <n>              pulse the beat input (A0) n times a minute\n"
"  model\n"
"    --reset-us <n>         WS2812 latch time: a low gap longer than this shows the\n"
"                           frame (default 50)\n"
"  a test of the firmware\n"
"    --carry-at-column <set|clear>\n"
"                           put the CPU's carry flag this way as every LED column\n"
"                           begins (at its first bit's rising edge): a colour must\n"
"                           not depend on it (tests/colours_test.py)\n"
"  -v                       log serial bytes and frame timing to stderr\n",
        f);
}

// Exit status: 0 the run ended as asked; 1 it could not start; 2 bad command
// line; 3 the firmware crashed or stopped; 4 a recording could not be written.
#define EXIT_FIRMWARE 3
#define EXIT_RECORDING 4

// ---- state -----------------------------------------------------------------
static avr_t *avr;
static volatile sig_atomic_t g_stop;
static uint64_t g_frames, g_requests, g_rx_bytes, g_tx_bytes, g_marginal, g_partial, g_framing_errors;
static uint64_t g_rx_wire_errors;   // bytes to the sign that the wire did not carry as asked
static uint32_t g_gap_max, g_t0h_min = UINT32_MAX, g_t0h_max, g_t1h_min = UINT32_MAX, g_t1h_max;
static uint64_t g_bits_min = UINT64_MAX, g_bits_max;
static char g_last_tx[80], g_last_rx[80];   // the latest bytes each way, for the view
static int g_beat_on;
static double g_wall_blocked;     // real seconds spent holding for the app

static double wall_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void on_signal(int sig)
{
    g_stop = 1;
}

static void tail_append(char *tail, size_t cap, uint8_t byte)
{
    char piece[8];
    if (byte >= 0x20 && byte < 0x7f)
        snprintf(piece, sizeof(piece), "%c", byte);
    else
        snprintf(piece, sizeof(piece), "\\x%02x", byte);
    size_t len = strlen(tail), add = strlen(piece);
    if (len + add >= cap - 1) {
        size_t drop = len + add - (cap - 2);
        memmove(tail, tail + drop, len - drop + 1);
    }
    strcat(tail, piece);
}

// ---- callbacks -------------------------------------------------------------
static void on_frame(const image_t *img, uint64_t latch_cycle, const ws_frame_info_t *info)
{
    g_frames++;
    g_marginal += info->marginal;
    if (info->partial_bits)
        g_partial++;
    if (info->gap_max > g_gap_max) g_gap_max = info->gap_max;
    if (info->t0h_max) {
        if (info->t0h_min < g_t0h_min) g_t0h_min = info->t0h_min;
        if (info->t0h_max > g_t0h_max) g_t0h_max = info->t0h_max;
    }
    if (info->t1h_max) {
        if (info->t1h_min < g_t1h_min) g_t1h_min = info->t1h_min;
        if (info->t1h_max > g_t1h_max) g_t1h_max = info->t1h_max;
    }
    if (info->bits < g_bits_min) g_bits_min = info->bits;
    if (info->bits > g_bits_max) g_bits_max = info->bits;
    rec_frame(img, latch_cycle, info);
    if (opt.verbose > 1)
        fprintf(stderr, "[%10.6f] frame %llu: %llu bits/strip, longest gap %.1f us\n",
                cycles_to_s(latch_cycle), (unsigned long long) g_frames,
                (unsigned long long) info->bits, info->gap_max / 16.0);
}

// ---- replies from the app ----------------------------------------------------
// While a request is being answered (g_hold.active), a reply is placed
// relative to the end of that request's stop bit. Anything else the app sends
// is placed relative to the moment it arrives.
// With "@batch" in front of the reply the hold does not end when the reply
// is complete (reply_seen) but at "@end": what the app sends in between is
// read with the clock standing still.
static struct {
    int active, done;
    int keep, reply_seen;
    uint64_t base;
} g_hold;

// Milliseconds as CPU cycles, to the nearest cycle (16000 cycles in a
// millisecond). Every caller's value is at most 1e9 ms, 1.6e13 cycles.
static uint64_t ms_to_cycles(double ms)
{
    return (uint64_t) llround(ms * (F_CPU_HZ / 1000.0));
}
static uint64_t g_unfinished_replies, g_link_changes, g_breaks;

static void deliver(const reply_t *r, void *param)
{
    int held = g_hold.active && !g_hold.done;
    int answering = held && !g_hold.reply_seen;
    if (r->batch || r->end) {
        if (held && r->batch)
            g_hold.keep = 1;
        if (held && r->end)
            g_hold.done = 1;
        return;
    }
    uint64_t base = answering ? g_hold.base : avr->cycle;
    double ms = r->has_delay ? r->delay_ms : answering ? opt.latency_ms : 0;
    uint64_t after = r->has_after ? ms_to_cycles(r->after_ms) : 0;
    if (r->break_ms > 0) {
        // A break is placed like a reply. At least one cycle long.
        uint64_t low = ms_to_cycles(r->break_ms);
        uart_rx_enqueue_break(low ? low : 1, base + ms_to_cycles(ms), after);
    } else if (r->n) {
        uart_rx_enqueue(r->data, r->n, base + ms_to_cycles(ms), after);
    }
    if (answering && r->complete) {
        if (g_hold.keep)
            g_hold.reply_seen = 1;
        else
            g_hold.done = 1;
    }
}

// The app holds the line to the sign LOW. Recorded when it falls, with the
// cycle it will rise again.
static void on_break(uint64_t start_cycle, uint64_t due_cycle, uint64_t end_cycle)
{
    char extra[128];
    g_breaks++;
    snprintf(extra, sizeof(extra), "\"due\":%llu,\"end\":%llu,\"ms\":%.6f",
             (unsigned long long) due_cycle, (unsigned long long) end_cycle,
             (double) (end_cycle - due_cycle) / (F_CPU_HZ / 1000.0));
    rec_event("break", start_cycle, extra);
    tail_append(g_last_rx, sizeof(g_last_rx), '_');   // the view shows a break as a low line
    if (opt.verbose)
        fprintf(stderr, "[%10.6f] app -> sign: line LOW for %.3f ms\n", cycles_to_s(start_cycle),
                (double) (end_cycle - due_cycle) / (F_CPU_HZ / 1000.0));
}

// The client changed: it closed, a read or write on it failed, or another
// connected. Everything that belonged to the old connection and was not
// finished goes with it:
//   - what it had sent of a reply that was not complete, a directive in
//     progress or waiting for its reply, whitespace waiting for the next reply
//   - the hold on the clock, if the sign's request was waiting for its answer
//     (the next client never saw that request)
// A reply that had arrived whole is not touched: it was handed over, and it
// goes on the wire at its moment even though its sender is gone.
static void on_link_change(int connected)
{
    g_link_changes++;
    reply_reset();
    g_hold.active = 0;
    if (!connected && opt.until_disconnect)
        g_stop = 1;
    if (opt.verbose)
        fprintf(stderr, "[%10.6f] link: %s\n", cycles_to_s(avr->cycle),
                connected ? "a client connected" : "the client is gone");
}

static void json_byte(char *out, size_t cap, uint8_t byte)
{
    if (byte >= 0x20 && byte < 0x7f && byte != '"' && byte != '\\')
        snprintf(out, cap, "\"byte\":%u,\"char\":\"%c\"", byte, byte);
    else
        snprintf(out, cap, "\"byte\":%u", byte);
}

static void on_tx(uint8_t byte, int framing_ok, uint64_t start_cycle, uint64_t end_cycle)
{
    char extra[64];
    g_tx_bytes++;
    if (!framing_ok)
        g_framing_errors++;
    json_byte(extra, sizeof(extra), byte);
    rec_event("tx", start_cycle, extra);
    tail_append(g_last_tx, sizeof(g_last_tx), byte);
    if (opt.verbose)
        fprintf(stderr, "[%10.6f] sign -> app: 0x%02x %c%s\n", cycles_to_s(start_cycle), byte,
                byte >= 0x20 && byte < 0x7f ? byte : '.', framing_ok ? "" : "  (framing error)");
    int is_request = strchr(opt.request_chars, byte) != NULL && byte != 0;
    if (is_request) {
        g_requests++;
        g_last_rx[0] = 0;
        if (opt.until_requests && (long) g_requests >= opt.until_requests) {
            g_stop = 1;
            return;
        }
    }
    link_send(byte);
    if (is_request && opt.wait_ms > 0 && link_connected()) {
        // Hold the simulated clock until the app's whole reply (one JSON
        // object) is here, however many pieces it comes in, then put it on
        // the wire a fixed simulated time after the request. How long the app
        // took on this Mac, and how TCP cut its reply up, therefore do not
        // reach the firmware, and runs repeat exactly.
        uint8_t buf[4096];
        double t0 = wall_now(), deadline = t0 + opt.wait_ms / 1000.0;
        reply_new_exchange(0);      // this request's reply starts outside any object
        g_hold.active = 1;
        g_hold.done = 0;
        g_hold.keep = 0;
        g_hold.reply_seen = 0;
        g_hold.base = end_cycle;
        // on_link_change() ends the hold (g_hold.active = 0) if the client
        // goes away or is replaced while the clock is held for it.
        while (g_hold.active && !g_hold.done && !g_stop) {
            double left = deadline - wall_now();
            if (left <= 0)
                break;
            size_t n = link_read(buf, sizeof(buf), (int) (left * 1000.0) + 1);
            if (n)
                reply_feed(buf, n, deliver, NULL);
        }
        if (g_hold.active && !g_hold.done && !g_stop) {
            // The reply did not finish in time. What has arrived of it goes
            // where a reply goes; the rest goes on the wire when it comes.
            g_unfinished_replies++;
            reply_give_up(deliver, NULL);   // it must not swallow or delay later replies
        }
        g_hold.active = 0;
        // Anything the client sent after its reply in the same breath is not
        // an answer to this request: like all unasked-for bytes, it goes on
        // the wire as it arrives, whichever read it happened to arrive in.
        reply_flush(deliver, NULL);
        g_wall_blocked += wall_now() - t0;
    }
}

// A byte seen on the line to the sign. byte and start_cycle are what the
// listener on the pin saw; due_cycle and sent are what the driver was asked
// to put there. They should agree: the byte exactly, and the start bit at the
// first instruction boundary not before its due cycle.
static void on_rx(uint8_t byte, int framing_ok, uint64_t start_cycle, uint64_t due_cycle,
                  uint8_t sent)
{
    char extra[128], value[64];
    g_rx_bytes++;
    if (byte != sent || !framing_ok || start_cycle < due_cycle)
        g_rx_wire_errors++;
    json_byte(value, sizeof(value), byte);
    snprintf(extra, sizeof(extra), "%s,\"due\":%llu", value, (unsigned long long) due_cycle);
    rec_event("rx", start_cycle, extra);
    tail_append(g_last_rx, sizeof(g_last_rx), byte);
    if (opt.verbose > 1)
        fprintf(stderr, "[%10.6f] app -> sign: 0x%02x %c\n", cycles_to_s(start_cycle), byte,
                byte >= 0x20 && byte < 0x7f ? byte : '.');
}

// ---- beat input on A0 (PC0) -------------------------------------------------
#define BEAT_HIGH_MS 30.0
static uint64_t g_beat_period;

static void beat_set(int level)
{
    avr_ioport_external_t e = { .name = 'C', .mask = 1, .value = level ? 1 : 0 };
    avr_ioctl(avr, AVR_IOCTL_IOPORT_SET_EXTERNAL('C'), &e);
    avr_raise_irq(avr_io_getirq(avr, AVR_IOCTL_IOPORT_GETIRQ('C'), 0), level ? 1 : 0);
    g_beat_on = level;
    if (level)
        rec_event("beat", avr->cycle, NULL);
}

static avr_cycle_count_t beat_timer(avr_t *a, avr_cycle_count_t when, void *param)
{
    uint64_t high = ms_to_cycles(BEAT_HIGH_MS);
    if (!g_beat_on) {
        beat_set(1);
        return when + high;
    }
    beat_set(0);
    return when + g_beat_period - high;
}

static void no_sleep(avr_t *a, avr_cycle_count_t how_long)
{
    // simavr would sleep in real time here; simulated time is all that counts.
}

// ---- main -------------------------------------------------------------------
// A number option. Anything that is not a number in [min, max] is refused
// here, with the range, so that no later conversion to an integer type, a
// cycle count or a file field can overflow or be given nonsense.
static double arg_num(int argc, char **argv, int *i, double min, double max)
{
    const char *name = argv[*i];
    if (*i + 1 >= argc) {
        fprintf(stderr, "sign-emu: %s needs a value\n", name);
        exit(2);
    }
    const char *text = argv[++*i];
    char *end;
    errno = 0;
    double v = strtod(text, &end);
    if (end == text || *end || errno || !(v >= min && v <= max)) {
        fprintf(stderr, "sign-emu: %s %s: expected a number from %g to %g\n", name, text, min, max);
        exit(2);
    }
    return v;
}

// The same for options that are whole numbers.
static long arg_int(int argc, char **argv, int *i, long min, long max)
{
    const char *name = argv[*i];
    double v = arg_num(argc, argv, i, (double) min, (double) max);
    if (v != (double) (long) v) {
        fprintf(stderr, "sign-emu: %s %s: expected a whole number\n", name, argv[*i]);
        exit(2);
    }
    return (long) v;
}

static const char *arg_str(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        fprintf(stderr, "sign-emu: %s needs a value\n", argv[*i]);
        exit(2);
    }
    return argv[++*i];
}

int main(int argc, char **argv)
{
    opt.headless = !isatty(STDOUT_FILENO);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        // The ranges keep every derived number in its type: cycle counts in 64
        // bits (1e9 s is 1.6e16 cycles), the latch time in 32, the canvas in
        // GIF's 16-bit sizes, the port in 16.
        if (!strcmp(a, "--duration")) opt.duration_s = arg_num(argc, argv, &i, 1e-6, 1e9);
        else if (!strcmp(a, "--until-requests")) opt.until_requests = arg_int(argc, argv, &i, 1, 1000000000);
        else if (!strcmp(a, "--until-disconnect")) opt.until_disconnect = 1;
        else if (!strcmp(a, "--speed")) { opt.speed = arg_num(argc, argv, &i, 0, 1000); opt.speed_set = 1; }
        else if (!strcmp(a, "--headless")) opt.headless = 1;
        else if (!strcmp(a, "--band")) opt.band = 1;
        else if (!strcmp(a, "--record")) opt.gif = arg_str(argc, argv, &i);
        else if (!strcmp(a, "--png-dir")) opt.png_dir = arg_str(argc, argv, &i);
        else if (!strcmp(a, "--frames")) opt.events = arg_str(argc, argv, &i);
        else if (!strcmp(a, "--scale")) opt.scale = (int) arg_int(argc, argv, &i, 2, 64);
        else if (!strcmp(a, "--tick-cs")) opt.tick_cs = (int) arg_int(argc, argv, &i, 1, 6000);
        else if (!strcmp(a, "--gamma")) opt.gamma = arg_num(argc, argv, &i, 0.1, 10);
        else if (!strcmp(a, "--port")) opt.port = (int) arg_int(argc, argv, &i, 0, 65535);
        else if (!strcmp(a, "--wait-client")) opt.wait_client_s = (int) arg_int(argc, argv, &i, 0, 86400);
        else if (!strcmp(a, "--link-latency-ms")) opt.latency_ms = arg_num(argc, argv, &i, 0, 1e6);
        else if (!strcmp(a, "--link-wait-ms")) opt.wait_ms = (int) arg_int(argc, argv, &i, 0, 3600000);
        else if (!strcmp(a, "--link-directives")) opt.directives = 1;
        else if (!strcmp(a, "--request-chars")) opt.request_chars = arg_str(argc, argv, &i);
        else if (!strcmp(a, "--bpm")) opt.bpm = arg_num(argc, argv, &i, 1, 600);
        else if (!strcmp(a, "--reset-us")) opt.reset_us = arg_num(argc, argv, &i, 1, 1e6);
        else if (!strcmp(a, "--carry-at-column")) {
            const char *v = arg_str(argc, argv, &i);
            if (!strcmp(v, "set")) opt.carry_at_column = 1;
            else if (!strcmp(v, "clear")) opt.carry_at_column = 0;
            else { fprintf(stderr, "sign-emu: --carry-at-column %s: expected set or clear\n", v); return 2; }
        }
        else if (!strcmp(a, "-v")) opt.verbose++;
        else if (!strcmp(a, "-vv")) opt.verbose += 2;
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) { usage(stdout); return 0; }
        else if (a[0] == '-') { fprintf(stderr, "sign-emu: unknown option %s\n\n", a); usage(stderr); return 2; }
        else opt.hex = a;
    }
    if (!opt.hex) {
        usage(stderr);
        return 2;
    }
    if (!opt.speed_set)
        opt.speed = opt.headless ? 0 : 1;

    // The firmware is opened once and read from that descriptor, which stays
    // open to the end of the run: the file the outputs are compared with
    // (record.c, "whose file is whose") is the file that was loaded.
    int hex_fd = open(opt.hex, O_RDONLY);
    FILE *hex_file = hex_fd >= 0 ? fdopen(hex_fd, "r") : NULL;
    if (!hex_file || rec_hold_input(hex_fd, "the firmware file") != 0) {
        fprintf(stderr, "sign-emu: cannot read Intel HEX file %s\n", opt.hex);
        return 1;
    }
    // The report of the run goes to standard error: an output that is that
    // very file would have the report written into it. (No matter if there
    // is no standard error to identify.)
    rec_hold_input(STDERR_FILENO, "standard error (this report)");

    // The simulated chip.
    avr = avr_make_mcu_by_name("atmega328p");
    if (!avr) {
        fprintf(stderr, "sign-emu: simavr has no atmega328p core\n");
        return 1;
    }
    if (avr_init(avr) != 0) {
        fprintf(stderr, "sign-emu: simavr could not set up the atmega328p\n");
        return 1;
    }
    avr->frequency = (uint32_t) F_CPU_HZ;
    avr->log = LOG_ERROR;
    avr->sleep = no_sleep;
    static uint8_t flash[32768];
    memset(flash, 0xff, sizeof(flash));
    long size = load_ihex_file(hex_file, flash, sizeof(flash));
    if (size <= 0) {
        fprintf(stderr, "sign-emu: cannot read Intel HEX file %s\n", opt.hex);
        return 1;
    }
    avr_loadcode(avr, flash, (uint32_t) size, 0);
    avr->codeend = (uint32_t) size;

    // The world around it.
    view_set_gamma(opt.gamma);
    rec_configure(opt.band, opt.scale, opt.tick_cs);
    view_set_band(opt.band);
    // reset_us is at most 1e6, so the latch time is at most 1.6e7 cycles.
    if (ws_init(avr, (uint32_t) (opt.reset_us * F_CPU_HZ / 1e6), on_frame) ||
        uart_init(avr, 14400, on_tx, on_rx)) {
        fprintf(stderr, "sign-emu: simavr's atmega328p has no port B or port D to attach to\n");
        return 1;
    }
    ws_carry_at_column(opt.carry_at_column);
    uart_on_break(on_break);
    reply_init(opt.directives);
    if (opt.bpm > 0) {
        // bpm is 1..600: a period of 0.1 to 60 s, always longer than the pulse.
        g_beat_period = (uint64_t) (60.0 / opt.bpm * F_CPU_HZ);
        avr_ioport_external_t low = { .name = 'C', .mask = 1, .value = 0 };
        if (!avr_io_getirq(avr, AVR_IOCTL_IOPORT_GETIRQ('C'), 0) ||
            avr_ioctl(avr, AVR_IOCTL_IOPORT_SET_EXTERNAL('C'), &low) != 0) {
            fprintf(stderr, "sign-emu: simavr's atmega328p has no port C for the beat input\n");
            return 1;
        }
        beat_set(0);
        avr_cycle_timer_register(avr, g_beat_period, beat_timer, NULL);
    }

    // The outputs. Each is opened without being emptied and must be a file of
    // its own: not the firmware, not another output, under whatever name.
    // Only when all of them are open and all differ is anything emptied.
    int refused = (opt.gif && rec_gif_open(opt.gif)) || (opt.png_dir && rec_png_open(opt.png_dir));
    if (!refused && opt.events) {
        char settings[512];
        int n = snprintf(settings, sizeof(settings),
                 "\"f_cpu\":16000000,\"rows\":%d,\"cols\":%d,"
                 "\"panel_cols\":%d,\"reset_us\":%.17g,\"baud\":14400,\"link_latency_ms\":%.17g,"
                 "\"bpm\":%.17g,\"row_order\":\"rows[0] is the top row\","
                 "\"pixel_format\":\"6 hex digits RRGGBB per column, raw LED values\"",
                 ROWS, COLS, PANEL_COLS, opt.reset_us, opt.latency_ms, opt.bpm);
        if (n < 0 || n >= (int) sizeof(settings)) {
            fprintf(stderr, "sign-emu: internal error: settings do not fit the meta line\n");
            rec_abandon();
            return 1;
        }
        refused = rec_events_open(opt.events, opt.hex, settings) != 0;
    }
    if (refused) {
        rec_abandon();
        if (rec_same_file()) {
            fprintf(stderr, "sign-emu: %s: nothing was written\n", rec_error());
            return 2;
        }
        fprintf(stderr, "sign-emu: recording failed: %s\n", rec_error());
        return EXIT_RECORDING;
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGXFSZ, SIG_IGN);       // a file size limit is then a write error, which is reported

    if (opt.port > 0) {
        link_on_change(on_link_change);
        if (link_listen(opt.port)) {
            fprintf(stderr, "sign-emu: cannot listen on 127.0.0.1:%d: %s\n", opt.port, strerror(errno));
            rec_abandon();
            return 1;
        }
        if (opt.wait_client_s > 0) {
            fprintf(stderr, "sign-emu: waiting for an app on tcp 127.0.0.1:%d ...\n", opt.port);
            double until = wall_now() + opt.wait_client_s;
            while (!g_stop && !link_wait_client(100) && wall_now() < until)
                ;
            if (!link_connected()) {
                fprintf(stderr, "sign-emu: no app connected within %d s\n", opt.wait_client_s);
                rec_abandon();
                return 1;
            }
        }
    }

    // The run begins: only now are the outputs emptied and begun. (Whatever
    // stopped it before this left every file as it was.)
    if (rec_start()) {
        fprintf(stderr, "sign-emu: recording failed: %s\n", rec_error());
        return EXIT_RECORDING;
    }

    if (!opt.headless)
        view_open();

    // Run. One slice is 1 ms of simulated time.
    const uint64_t slice = (uint64_t) (F_CPU_HZ / 1000);
    // To the nearest cycle; --duration is at most 1e9 s, 1.6e16 cycles.
    const uint64_t end_cycle = opt.duration_s > 0 ? (uint64_t) llround(opt.duration_s * F_CPU_HZ)
                                                  : UINT64_MAX;
    double wall_start = wall_now();
    double pace_wall = wall_start, pace_sim = 0;        // pacing reference
    double meas_wall = wall_start, meas_sim = 0, speed_now = 0, last_draw = 0;
    int state = cpu_Running;
    uint8_t buf[4096];

    while (!g_stop && avr->cycle < end_cycle) {
        uint64_t target = avr->cycle + slice;
        if (target > end_cycle)
            target = end_cycle;
        while (avr->cycle < target && !g_stop) {
            state = avr_run(avr);
            if (state == cpu_Done || state == cpu_Crashed)
                break;
        }
        if (state == cpu_Done || state == cpu_Crashed)
            break;
        ws_poll(avr->cycle);
        if (rec_failed())
            break;                  // an output could not be written: stop and say so

        // Bytes the app sent on its own (not as a held answer) go on the wire now.
        if (opt.port > 0) {
            size_t n = link_read(buf, sizeof(buf), 0);
            if (n) {
                reply_feed(buf, n, deliver, NULL);
                reply_flush(deliver, NULL);
            }
        }

        double sim = cycles_to_s(avr->cycle);
        double now = wall_now();
        if (g_wall_blocked > 0) {       // time spent holding for the app is not ours
            pace_wall += g_wall_blocked;
            meas_wall += g_wall_blocked;
            wall_start += g_wall_blocked;
            g_wall_blocked = 0;
        }
        if (opt.speed > 0) {
            double due = pace_wall + (sim - pace_sim) / opt.speed;
            if (due > now) {
                struct timespec ts;
                double d = due - now;
                ts.tv_sec = (time_t) d;
                ts.tv_nsec = (long) ((d - (double) ts.tv_sec) * 1e9);
                nanosleep(&ts, NULL);
                now = wall_now();
            } else if (now - due > 0.25) {
                pace_wall = now;        // fell behind: do not sprint to catch up
                pace_sim = sim;
            }
        }
        if (now - meas_wall >= 0.5) {
            speed_now = (sim - meas_sim) / (now - meas_wall);
            meas_wall = now;
            meas_sim = sim;
        }
        if (!opt.headless && now - last_draw >= 1.0 / 60) {
            view_status_t st = {
                .sim_s = sim, .speed_now = speed_now, .speed_target = opt.speed,
                .frames = g_frames, .requests = g_requests, .rx_bytes = g_rx_bytes,
                .port = opt.port, .client = link_connected(),
                .last_tx = g_last_tx, .last_rx = g_last_rx,
                .bpm = opt.bpm, .beat_on = g_beat_on,
                .marginal = g_marginal, .partial = g_partial,
            };
            view_draw(ws_image(), &st);
            last_draw = now;
        }
    }

    double wall = wall_now() - wall_start;
    double sim = cycles_to_s(avr->cycle);
    if (!opt.headless)
        view_close();
    int recording_failed = rec_close(avr->cycle) != 0;
    link_close();

    FILE *out = stderr;
    fprintf(out, "sign-emu: simulated %.3f s in %.3f s of real time: %.2fx real time%s\n", sim, wall,
            wall > 0 ? sim / wall : 0, opt.speed > 0 ? " (paced)" : " (unpaced)");
    fprintf(out, "sign-emu: frames latched %llu, bits per strip per frame %llu..%llu\n",
            (unsigned long long) g_frames, (unsigned long long) (g_frames ? g_bits_min : 0),
            (unsigned long long) g_bits_max);
    fprintf(out, "sign-emu: WS2812 high times: 0-bit %u..%u cycles, 1-bit %u..%u cycles\n",
            g_t0h_max ? g_t0h_min : 0, g_t0h_max, g_t1h_max ? g_t1h_min : 0, g_t1h_max);
    fprintf(out, "sign-emu: WS2812 low gaps: longest inside a frame %.1f us, shortest between "
                 "frames %.1f us: these pictures hold for any latch time between the two "
                 "(used %.0f us)\n",
            g_gap_max / 16.0, ws_shortest_latch_gap() / 16.0, opt.reset_us);
    fprintf(out, "sign-emu: serial: sign sent %llu bytes (%llu requests), app sent %llu bytes\n",
            (unsigned long long) g_tx_bytes, (unsigned long long) g_requests,
            (unsigned long long) g_rx_bytes);
    if (g_breaks)
        fprintf(out, "sign-emu: serial: the app held the line LOW %llu time(s)\n",
                (unsigned long long) g_breaks);
    if (opt.carry_at_column >= 0)
        fprintf(out, "sign-emu: the carry flag %s at the start of %llu columns\n",
                opt.carry_at_column ? "set" : "cleared", (unsigned long long) ws_carry_columns());
    if (g_unfinished_replies)
        fprintf(out, "sign-emu: NOTE: %llu request(s) had no complete reply within %d ms of real "
                     "time; from there this run's timing depends on this computer\n",
                (unsigned long long) g_unfinished_replies, opt.wait_ms);
    if (uart_rx_dropped())
        fprintf(out, "sign-emu: WARNING: %zu bytes from the app were dropped: the queue to the "
                     "sign was full\n", uart_rx_dropped());
    if (g_rx_wire_errors)
        fprintf(out, "sign-emu: WARNING: %llu byte(s) to the sign were not seen on the wire as "
                     "they were sent (an emulator fault, unless bytes were sent with no gap behind "
                     "a break: their first start bit is then no edge)\n",
                (unsigned long long) g_rx_wire_errors);
    if (g_marginal || g_partial || g_framing_errors)
        fprintf(out, "sign-emu: WARNING: %llu marginal WS2812 pulses, %llu frames with a partial "
                     "pixel, %llu serial framing errors\n",
                (unsigned long long) g_marginal, (unsigned long long) g_partial,
                (unsigned long long) g_framing_errors);
    if (recording_failed)
        fprintf(out, "sign-emu: RECORDING FAILED, the run was stopped: %s\n", rec_error());
    if (state == cpu_Crashed) {
        fprintf(out, "sign-emu: the firmware CRASHED at pc=0x%04x (simavr stopped the CPU)\n", avr->pc);
        return EXIT_FIRMWARE;
    }
    if (state == cpu_Done) {
        fprintf(out, "sign-emu: the firmware stopped (sleep with interrupts off) at pc=0x%04x\n", avr->pc);
        return EXIT_FIRMWARE;
    }
    return recording_failed ? EXIT_RECORDING : 0;
}
