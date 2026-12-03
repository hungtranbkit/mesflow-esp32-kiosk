// PCF8574T + 3x4 matrix keypad MOCK for Wokwi (custom chip, C API).
//
// Models only what the firmware's pair scanner relies on: an I2C slave at a
// configurable 7-bit address (default 0x20) with quasi-bidirectional P0..P7.
// A write latches the output byte; a read returns, for every pin, 1 only if its
// latch bit is 1 AND no pressed key shorts it to a pin whose latch bit is 0.
//
// The key matrix matches the SYNTHETIC mapping preloaded in wokwi/nvs/*.csv
// (mf_keypad/pairs = 04 05 06 14 15 16 24 25 26 34 35 36): rows P0..P3,
// columns P4..P6, P7 unused, key order "123456789*0#".
// Not modelled: INT pin, I2C clock stretching/glitches, contact bounce,
// ghosting, electrical faults, hot-plug. Those stay hardware (HIL) checks.
//
// Attributes: address (default 32 = 0x20), program (key script), startMs,
//             holdMs (default 250), gapMs (default 600).
#include "wokwi-api.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const char KEYS[] = "123456789*0#";
// program 1: quantity-style entry "1","2","#"; program 2: every key once.
static const char *PROGRAMS[] = {"", "12#", "123456789*0#"};
#define PROGRAM_COUNT (sizeof(PROGRAMS) / sizeof(PROGRAMS[0]))

typedef struct {
  uint8_t latch;
  int8_t pressed;      // index into KEYS, -1 = none
  const char *script;
  uint8_t pos;
  uint32_t hold_us, gap_us;
  timer_t timer;
} chip_state_t;

static uint8_t pins_of(int8_t key, uint8_t *a, uint8_t *b) {
  if (key < 0) return 0;
  *a = (uint8_t)(key / 3);          // row P0..P3
  *b = (uint8_t)(4 + key % 3);      // column P4..P6
  return 1;
}

static uint8_t port_value(chip_state_t *chip) {
  uint8_t v = chip->latch, a, b;
  if (pins_of(chip->pressed, &a, &b)) {
    const uint8_t low = !((chip->latch >> a) & 1) || !((chip->latch >> b) & 1);
    if (low) v &= (uint8_t)~((1u << a) | (1u << b));
  }
  return v;
}

static bool on_connect(void *user_data, uint32_t address, bool read) { return true; }
static uint8_t on_read(void *user_data) { return port_value((chip_state_t *)user_data); }
static bool on_write(void *user_data, uint8_t data) {
  ((chip_state_t *)user_data)->latch = data;
  return true;
}
static void on_disconnect(void *user_data) {}

static void on_timer(void *user_data) {
  chip_state_t *chip = (chip_state_t *)user_data;
  if (chip->pressed >= 0) {              // release, then wait gap
    printf("[KEYPAD MOCK] release '%c'\n", KEYS[chip->pressed]);
    chip->pressed = -1;
    timer_start(chip->timer, chip->gap_us, false);
    return;
  }
  const char key = chip->script[chip->pos];
  if (!key) { printf("[KEYPAD MOCK] program done\n"); return; }
  chip->pos++;
  const char *hit = strchr(KEYS, key);
  chip->pressed = hit ? (int8_t)(hit - KEYS) : -1;
  printf("[KEYPAD MOCK] press '%c'\n", key);
  timer_start(chip->timer, chip->hold_us, false);
}

void chip_init(void) {
  static chip_state_t chip;
  memset(&chip, 0, sizeof(chip));
  chip.latch = 0xFF;
  chip.pressed = -1;
  const uint32_t address = attr_read(attr_init("address", 0x20));
  uint32_t program = attr_read(attr_init("program", 0));
  const uint32_t start_ms = attr_read(attr_init("startMs", 20000));
  chip.hold_us = attr_read(attr_init("holdMs", 250)) * 1000u;
  chip.gap_us = attr_read(attr_init("gapMs", 600)) * 1000u;
  if (program >= PROGRAM_COUNT) program = 0;
  chip.script = PROGRAMS[program];

  const i2c_config_t i2c = {
      .address = address,
      .scl = pin_init("SCL", INPUT_PULLUP),
      .sda = pin_init("SDA", INPUT_PULLUP),
      .connect = on_connect,
      .read = on_read,
      .write = on_write,
      .disconnect = on_disconnect,
      .user_data = &chip,
  };
  pin_init("VCC", INPUT);
  pin_init("GND", INPUT);
  i2c_init(&i2c);
  const timer_config_t timer_config = {.callback = on_timer, .user_data = &chip};
  chip.timer = timer_init(&timer_config);
  printf("[KEYPAD MOCK] address=0x%02X program=%u keys=\"%s\"\n", address, program, chip.script);
  if (chip.script[0]) timer_start(chip.timer, start_ms * 1000u, false);
}
