# v5.6.19 - Keypad grid test (QA candidate, not released)

- New keypad test screen: a 3x4 grid with a highlight on the pressed key, last key, unique keys tested (x/12), press count and I2C error count.
- Entry: hold `*` for 5 s → MENU KHÔI PHỤC → `6` Thông tin thiết bị → `9`; or the USB/web command `keypad-test grid`.
- Exit: hold `*` for 2 s (a short `*` still counts as a key), `keypad-test stop`, or 120 s without a key press.
- Does not write NVS, does not calibrate, sends no business data; scanner/MES/network are paused while the test is open.
- All other behaviour is the same as 5.6.18.
