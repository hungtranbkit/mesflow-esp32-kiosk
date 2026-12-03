// GM65/GM865 QR scanner MOCK for Wokwi (custom chip, C API).
//
// It is NOT a model of the real module: there is no optics, no decode, no
// EEPROM, no power-on banner and no host command protocol. It only replays
// fixed SYNTHETIC frames on its TX pin at a configurable baud, so the real
// firmware UART1 path (GPIO44 RX, 50 ms quiet-gap framing, CR/LF, UTF-8
// filter, duplicate window, overflow) runs unmodified in the simulator.
//
// Attributes (diagram.json "attrs"):
//   baud     UART baud of the mock module (default 9600, the reference board's)
//   program  which frame script to replay (see PROGRAMS below)
//   startMs  simulated ms after power-on before the first frame (default 20000)
//
// Every frame payload is synthetic. The PO6391 label is the printed test label
// already public in tools/test_qr_lookup_url_encoding.py (no personal data).
#include "wokwi-api.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
  uint32_t gap_ms;      // quiet time BEFORE this frame (after previous frame finished)
  const char *data;     // raw bytes (may contain UTF-8 / control bytes)
  uint16_t len;         // 0 = strlen(data)
  uint16_t split_at;    // >0: send data[0..split_at) then pause split_gap_ms
  uint16_t split_gap_ms;
} frame_t;

#define F(gap, s) {gap, s, 0, 0, 0}

// 1: one employee QR.
static const frame_t P1[] = {F(0, "WF|EMP|SIM0001\r\n")};
// 2: operation before employee (must be rejected), then employee, then operation.
static const frame_t P2[] = {F(0, "WF|OPID|90001\r\n"), F(3000, "WF|EMP|SIM0002\r\n"),
                             F(3000, "WF|OPID|90001\r\n")};
// 3: one employee QR fragmented by a 30 ms gap (< 50 ms frame timeout) -> ONE frame;
//    then one with a 120 ms gap (> timeout) -> TWO frames, proving the boundary.
static const frame_t P3[] = {{0, "WF|EMP|SIM0003\r\n", 0, 10, 30},
                             {3000, "WF|EMP|SIM0013\r\n", 0, 10, 120}};
// 4: back-to-back employee+operation in one burst, then an exact repeat of the
//    operation inside the 3 s duplicate window.
static const frame_t P4[] = {F(0, "WF|EMP|SIM0004\r\nWF|OPID|90004\r\n"), F(500, "WF|OPID|90004\r\n")};
// 5: malformed: binary/control bytes, then a 300-byte unterminated burst
//    (overflow -> FRAME_ERROR), then a valid employee QR proving recovery.
static const char P5_BIN[] = {0x00, (char)0xFF, 0x13, 'G', 'A', 'R', 'B', '\r', '\n'};
static char P5_LONG[300];
static const frame_t P5[] = {{0, P5_BIN, sizeof(P5_BIN), 0, 0}, {2000, P5_LONG, sizeof(P5_LONG), 0, 0},
                             F(2000, "WF|EMP|SIM0005\r\n")};
// 6: printed PO6391 OP01 label with Vietnamese UTF-8 (prior scanner regression #16),
//    preceded by an employee scan.
static const frame_t P6[] = {
    F(0, "WF|EMP|SIM0006\r\n"),
    F(3000, "WF|OP|6391 - NEWARK ARM CHAIR ( GH\xe1\xba\xbe C\xc3\x93 TAY )-KM-967-232006L-01-OP01\r\n")};

typedef struct { const frame_t *frames; uint8_t count; } program_t;
static const program_t PROGRAMS[] = {
    {0, 0}, {P1, 1}, {P2, 3}, {P3, 2}, {P4, 2}, {P5, 3}, {P6, 2},
};
#define PROGRAM_COUNT (sizeof(PROGRAMS) / sizeof(PROGRAMS[0]))

typedef struct {
  uart_dev_t uart;
  timer_t timer;
  const program_t *prog;
  uint8_t index;      // current frame
  uint8_t phase;      // 0 = send first part, 1 = send remainder
  uint8_t busy;
  const uint8_t *pending;
  uint32_t pending_len;
} chip_state_t;

static void send_bytes(chip_state_t *chip, const uint8_t *data, uint32_t len) {
  chip->busy = 1;
  if (!uart_write(chip->uart, (uint8_t *)data, len)) {
    // Still transmitting: retry the same chunk from write_done.
    chip->pending = data;
    chip->pending_len = len;
  }
}

static void on_timer(void *user_data) {
  chip_state_t *chip = (chip_state_t *)user_data;
  if (chip->index >= chip->prog->count) return;
  const frame_t *f = &chip->prog->frames[chip->index];
  const uint32_t len = f->len ? f->len : (uint32_t)strlen(f->data);
  if (chip->phase == 0 && f->split_at && f->split_at < len) {
    printf("[GM65 MOCK] frame %u part 1/2 (%u bytes)\n", chip->index + 1, f->split_at);
    send_bytes(chip, (const uint8_t *)f->data, f->split_at);
  } else {
    const uint32_t off = chip->phase == 1 ? f->split_at : 0;
    printf("[GM65 MOCK] frame %u %s(%u bytes)\n", chip->index + 1, off ? "part 2/2 " : "", len - off);
    chip->phase = 2;
    send_bytes(chip, (const uint8_t *)f->data + off, len - off);
  }
}

static void on_write_done(void *user_data) {
  chip_state_t *chip = (chip_state_t *)user_data;
  if (chip->pending) {
    const uint8_t *d = chip->pending; uint32_t n = chip->pending_len;
    chip->pending = 0;
    send_bytes(chip, d, n);
    return;
  }
  chip->busy = 0;
  const frame_t *f = &chip->prog->frames[chip->index];
  if (chip->phase == 0) {          // first fragment done -> intra-frame gap
    chip->phase = 1;
    timer_start(chip->timer, (uint32_t)f->split_gap_ms * 1000u, false);
    return;
  }
  chip->index++;
  chip->phase = 0;
  if (chip->index < chip->prog->count) {
    const uint32_t gap = chip->prog->frames[chip->index].gap_ms;
    timer_start(chip->timer, (gap ? gap : 1) * 1000u, false);
  } else {
    printf("[GM65 MOCK] program done\n");
  }
  return;
}

void chip_init(void) {
  static chip_state_t chip;
  memset(&chip, 0, sizeof(chip));
  memset(P5_LONG, 'A', sizeof(P5_LONG));
  const uint32_t baud = attr_read(attr_init("baud", 9600));
  uint32_t program = attr_read(attr_init("program", 1));
  const uint32_t start_ms = attr_read(attr_init("startMs", 20000));
  if (program >= PROGRAM_COUNT) program = 0;
  chip.prog = &PROGRAMS[program];

  const uart_config_t uart_config = {
      .tx = pin_init("TX", INPUT_PULLUP),
      .rx = pin_init("RX", INPUT),
      .baud_rate = baud,
      .rx_data = 0,
      .write_done = on_write_done,
      .user_data = &chip,
  };
  pin_init("VCC", INPUT);
  pin_init("GND", INPUT);
  chip.uart = uart_init(&uart_config);
  const timer_config_t timer_config = {.callback = on_timer, .user_data = &chip};
  chip.timer = timer_init(&timer_config);
  printf("[GM65 MOCK] baud=%u program=%u frames=%u start_ms=%u\n", baud, program, chip.prog->count, start_ms);
  if (chip.prog->count) timer_start(chip.timer, start_ms * 1000u, false);
}
