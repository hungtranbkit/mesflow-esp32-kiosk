// Minimal native STUB of the Wokwi chips C API, for wokwi/tests/test_chip_mocks.c only.
// It records UART bytes with simulated timestamps and drives one-shot timers,
// so the mock chips can be checked off-line. It is not the Wokwi simulator.
#pragma once
#define _GNU_SOURCE 1
// System headers first: POSIX also defines timer_t, so the Wokwi one is renamed below.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define timer_t wokwi_timer_t
#define WOKWI_API_H 1  // the CLI-provided wokwi/chips/wokwi-api.h (if present) is skipped
enum { LOW = 0, HIGH = 1 };
typedef int32_t pin_t;
typedef uint32_t uart_dev_t, i2c_dev_t, wokwi_timer_t;
#define NO_PIN ((pin_t)-1)
enum { INPUT = 0, OUTPUT = 1, INPUT_PULLUP = 2, INPUT_PULLDOWN = 3, ANALOG = 4, OUTPUT_LOW = 16, OUTPUT_HIGH = 17 };
typedef struct { pin_t tx, rx; uint32_t baud_rate; void (*rx_data)(void *, uint8_t); void (*write_done)(void *); void *user_data; } uart_config_t;
typedef struct { void *user_data; uint32_t address; pin_t scl, sda; bool (*connect)(void *, uint32_t, bool); uint8_t (*read)(void *); bool (*write)(void *, uint8_t); void (*disconnect)(void *); } i2c_config_t;
typedef struct { void *user_data; void (*callback)(void *); } timer_config_t;
pin_t pin_init(const char *name, uint32_t mode);
uint32_t attr_init(const char *name, uint32_t default_value);
uint32_t attr_read(uint32_t attr);
uart_dev_t uart_init(const uart_config_t *config);
bool uart_write(uart_dev_t uart, uint8_t *buffer, uint32_t count);
i2c_dev_t i2c_init(const i2c_config_t *config);
timer_t timer_init(const timer_config_t *config);
void timer_start(timer_t timer, uint32_t micros, bool repeat);
