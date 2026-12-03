// MOCK self-test (kind=MOCK): compiles the real wokwi/chips/*.chip.c natively
// against the stub wokwi-api.h and checks what they emit. This proves the MOCKS
// and the catalog's byte counts agree with the firmware's documented framing
// rule; it proves nothing about the firmware itself (that is the SIM run).
//
//   cc -std=c11 -Wall -Wextra -Werror -I wokwi/tests -DCHIP_GM65 wokwi/tests/test_chip_mocks.c -o /tmp/t && /tmp/t
//   cc -std=c11 -Wall -Wextra -Werror -I wokwi/tests -DCHIP_KEYPAD wokwi/tests/test_chip_mocks.c -o /tmp/t && /tmp/t
#include "wokwi-api.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------- stub runtime
static uint64_t now_us;
static struct { const char *name; uint32_t value; } attrs[8];
static int attr_count;
static void set_attr(const char *n, uint32_t v) { attrs[attr_count].name = n; attrs[attr_count++].value = v; }
uint32_t attr_init(const char *name, uint32_t def) {
  for (int i = 0; i < attr_count; ++i) if (!strcmp(attrs[i].name, name)) return attrs[i].value;
  return def;
}
uint32_t attr_read(uint32_t a) { return a; }
pin_t pin_init(const char *name, uint32_t mode) { (void)name; (void)mode; return 1; }

#define MAX_TIMERS 4
static struct { timer_config_t cfg; uint64_t due; int armed; } timers[MAX_TIMERS];
static int timer_count;
timer_t timer_init(const timer_config_t *c) { timers[timer_count].cfg = *c; return (timer_t)timer_count++; }
void timer_start(timer_t t, uint32_t us, bool repeat) { (void)repeat; timers[t].due = now_us + us; timers[t].armed = 1; }

static uart_config_t uart_cfg;
static uint8_t tx_bytes[4096];
static uint64_t tx_time[4096];
static size_t tx_count;
static uint64_t uart_done_at; static int uart_busy;
uart_dev_t uart_init(const uart_config_t *c) { uart_cfg = *c; return 1; }
bool uart_write(uart_dev_t u, uint8_t *buf, uint32_t n) {
  (void)u;
  if (uart_busy) return false;
  const uint64_t byte_us = 10000000ull / uart_cfg.baud_rate;   // 8N1 = 10 bits
  for (uint32_t i = 0; i < n; ++i) { tx_bytes[tx_count] = buf[i]; tx_time[tx_count++] = now_us + (i + 1) * byte_us; }
  uart_busy = 1; uart_done_at = now_us + n * byte_us;
  return true;
}
static i2c_config_t i2c_cfg;
i2c_dev_t i2c_init(const i2c_config_t *c) { i2c_cfg = *c; return 1; }

// Advance to the next event; returns 0 when nothing is pending.
static int step(void) {
  uint64_t best = UINT64_MAX; int which = -2;
  for (int i = 0; i < timer_count; ++i) if (timers[i].armed && timers[i].due < best) { best = timers[i].due; which = i; }
  if (uart_busy && uart_done_at <= best) { best = uart_done_at; which = -1; }
  if (which == -2) return 0;
  now_us = best;
  if (which == -1) { uart_busy = 0; if (uart_cfg.write_done) uart_cfg.write_done(uart_cfg.user_data); }
  else { timers[which].armed = 0; timers[which].cfg.callback(timers[which].cfg.user_data); }
  return 1;
}

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { ++failures; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#if defined(CHIP_GM65)
#include "../chips/gm65-scanner.chip.c"
// Firmware framing rule (esp/mesflow_app.cpp readScannerCommands/dispatchScannerFrame):
// every byte counts as observed; CR or LF ends a frame when observed>1, else clears;
// 50 ms without a byte ends a frame (TIMEOUT); >256 stored bytes = FRAME_ERROR.
typedef struct { unsigned observed; const char *reason; int overflow; char head[16]; } frame_out;
static int frame_bytes(frame_out *out, int max) {
  int n = 0; unsigned observed = 0, stored = 0; char head[16] = {0}; int overflow = 0;
  for (size_t i = 0; i < tx_count; ++i) {
    if (observed && tx_time[i] - tx_time[i - 1] >= 50000) {   // quiet gap before this byte
      out[n].observed = observed; out[n].reason = "TIMEOUT"; out[n].overflow = overflow;
      memcpy(out[n].head, head, sizeof head); if (++n == max) return n;
      observed = stored = 0; overflow = 0; memset(head, 0, sizeof head);
    }
    const uint8_t v = tx_bytes[i];
    ++observed;
    if (stored < 256) { if (stored < sizeof head - 1) head[stored] = (char)v; ++stored; } else overflow = 1;
    if (v == '\r' || v == '\n') {
      if (observed > 1) {
        out[n].observed = observed; out[n].reason = "CR_LF"; out[n].overflow = overflow;
        memcpy(out[n].head, head, sizeof head); if (++n == max) return n;
      }
      observed = stored = 0; overflow = 0; memset(head, 0, sizeof head);
    }
  }
  if (observed) { out[n].observed = observed; out[n].reason = "TIMEOUT"; out[n].overflow = overflow; memcpy(out[n].head, head, sizeof head); ++n; }
  return n;
}

static int run_program(uint32_t program, uint32_t baud, frame_out *out) {
  memset(timers, 0, sizeof timers); timer_count = 0; attr_count = 0; tx_count = 0; now_us = 0; uart_busy = 0;
  set_attr("program", program); set_attr("baud", baud); set_attr("startMs", 40000);
  chip_init();
  while (step()) {}
  CHECK(tx_count == 0 || tx_time[0] >= 40000000ull, "program %u: first byte before startMs", program);
  return frame_bytes(out, 16);
}

int main(void) {
  frame_out f[16]; int n;
  n = run_program(1, 9600, f);
  CHECK(n == 1 && f[0].observed == 15 && !strcmp(f[0].reason, "CR_LF"), "P1 employee: n=%d obs=%u", n, n ? f[0].observed : 0);
  n = run_program(2, 9600, f);
  CHECK(n == 3 && f[0].observed == 14 && f[1].observed == 15 && f[2].observed == 14, "P2 op/emp/op n=%d", n);
  n = run_program(3, 9600, f);
  CHECK(n == 3, "P3 fragmented: n=%d (want 1 merged + 2 split)", n);
  if (n == 3) {
    CHECK(f[0].observed == 15 && !strcmp(f[0].reason, "CR_LF"), "P3 30 ms gap must merge: obs=%u %s", f[0].observed, f[0].reason);
    CHECK(f[1].observed == 10 && !strcmp(f[1].reason, "TIMEOUT"), "P3 120 ms gap first part: obs=%u %s", f[1].observed, f[1].reason);
    CHECK(f[2].observed == 5 && !strcmp(f[2].reason, "CR_LF"), "P3 120 ms gap second part: obs=%u %s", f[2].observed, f[2].reason);
  }
  n = run_program(4, 9600, f);
  CHECK(n == 3 && f[0].observed == 15 && f[1].observed == 14 && f[2].observed == 14 && !strcmp(f[1].head, f[2].head),
        "P4 back-to-back + duplicate n=%d", n);
  n = run_program(5, 9600, f);
  CHECK(n == 3 && f[0].observed == 8 && f[1].observed == 300 && f[1].overflow && !strcmp(f[1].reason, "TIMEOUT") && f[2].observed == 15,
        "P5 malformed/overflow/recovery n=%d obs=%u,%u", n, n > 1 ? f[0].observed : 0, n > 1 ? f[1].observed : 0);
  n = run_program(6, 9600, f);
  CHECK(n == 2 && f[0].observed == 15 && f[1].observed == 71, "P6 PO6391 n=%d obs=%u", n, n > 1 ? f[1].observed : 0);
  // UTF-8 bytes of the printed label are present verbatim (GHẾ = 47 48 E1 BA BE).
  const uint8_t ghe[] = {'G', 'H', 0xE1, 0xBA, 0xBE};
  CHECK(memmem(tx_bytes, tx_count, ghe, sizeof ghe) != NULL, "P6 UTF-8 bytes missing");
  // Wrong-baud scenario uses program 4 at 115200: timing is 12x faster, bytes identical.
  n = run_program(4, 115200, f);
  CHECK(n == 3, "P4@115200 n=%d", n);
  printf("%s gm65 mock: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}

#elif defined(CHIP_KEYPAD)
#include "../chips/pcf8574-keypad.chip.c"
// Firmware pair scanner (esp/mesflow_app.cpp scanKeypadPair), through the chip's
// I2C callbacks: drive one pin low at a time, read back, collect closed pairs.
static int scan_pair(void) {
  int found = -1, count = 0;
  for (int first = 0; first < 8; ++first) {
    i2c_cfg.write(i2c_cfg.user_data, (uint8_t)(0xFF & ~(1u << first)));
    const uint8_t sample = i2c_cfg.read(i2c_cfg.user_data);
    for (int second = first + 1; second < 8; ++second)
      if (!(sample & (1u << second))) { found = (first << 4) | second; ++count; }
  }
  i2c_cfg.write(i2c_cfg.user_data, 0xFF);
  return count == 0 ? -1 : count == 1 ? found : -2;
}

int main(void) {
  // Mapping preloaded by wokwi/nvs/*.csv (mf_keypad/pairs), key order "123456789*0#".
  static const uint8_t nvs_pairs[12] = {0x04, 0x05, 0x06, 0x14, 0x15, 0x16, 0x24, 0x25, 0x26, 0x34, 0x35, 0x36};
  const char *order = "123456789*0#";
  set_attr("program", 2); set_attr("startMs", 40000); set_attr("address", 0x20);
  chip_init();
  CHECK(i2c_cfg.address == 0x20, "address 0x%02X", i2c_cfg.address);
  CHECK(scan_pair() == -1, "idle must read no key");
  int presses = 0;
  while (step()) {
    const int p = scan_pair();
    if (p >= 0) {
      const char *key = strchr(order, "123456789*0#"[presses]);
      CHECK(key && p == nvs_pairs[key - order], "key %c decoded pair 0x%02X want 0x%02X", *key, p, nvs_pairs[key - order]);
      ++presses;
    }
  }
  CHECK(presses == 12, "presses=%d want 12", presses);
  // The NVS mapping satisfies the firmware's 3x4 validation (4 rows deg 3, 3 cols deg 4, 1 unused).
  int degree[8] = {0};
  for (int i = 0; i < 12; ++i) { ++degree[nvs_pairs[i] >> 4]; ++degree[nvs_pairs[i] & 15]; }
  int rows = 0, cols = 0, unused = 0;
  for (int i = 0; i < 8; ++i) rows += degree[i] == 3, cols += degree[i] == 4, unused += degree[i] == 0;
  CHECK(rows == 4 && cols == 3 && unused == 1, "mapping shape rows=%d cols=%d unused=%d", rows, cols, unused);
  printf("%s keypad mock: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
#else
#error "define CHIP_GM65 or CHIP_KEYPAD"
#endif
