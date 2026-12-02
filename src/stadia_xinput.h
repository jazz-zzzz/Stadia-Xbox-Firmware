#ifndef STADIA_XINPUT_H
#define STADIA_XINPUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    STADIA_HID_INPUT_MIN_SIZE = 10,
    STADIA_HID_RUMBLE_SIZE = 5,
    STADIA_XUSB_INPUT_SIZE = 20,
    STADIA_XUSB_LED_MIN_SIZE = 3,
    STADIA_BLE_OUTPUT_SIZE = 8,
    STADIA_BLE_RUMBLE_MAX_TICKS = 1000, // 10 s safety timeout @ 10 ms/tick
    STADIA_ASSISTANT_MASK = 0x02,       // hid[2]
    STADIA_X_MASK = 0x10,               // hid[3]
};

// Hardware stick deadzone parameters passed to Joystick::SetCalibration(0x600e01b4).
// Tuned to 5.0% inner, 1.5% outer (vs stock 12.5% / 5.0%) to absorb natural
// potentiometer centering tolerance without hurting responsiveness.
#define STADIA_STICK_INNER_DEADZONE_BITS 0x3d4ccccdu // 0.050f
#define STADIA_STICK_OUTER_DEADZONE_BITS 0x3c75c28fu // 0.015f

typedef struct {
    bool latched;
} StadiaModeChord;

typedef struct {
    uint16_t left_u16;
    uint16_t right_u16;
    uint16_t duration_ticks;
    uint16_t delay_ticks;
    uint16_t phase_ticks;
    uint16_t safety_ticks;
    uint8_t loops_left;
    uint8_t phase; // 0 = IDLE, 1 = DELAY, 2 = ON
    bool infinite;
    bool active_motors;
} StadiaBleRumble;

typedef enum {
    STADIA_LED_PAT_NONE = 0,
    STADIA_LED_PAT_OFF,
    STADIA_LED_PAT_WHITE,
    STADIA_LED_PAT_ORANGE,
    STADIA_LED_PAT_RAMP_WHITE,
    STADIA_LED_PAT_RAMP_ORANGE,
} StadiaLedPattern;

typedef struct {
    uint8_t base_mode; // 0 = NONE, 1 = SOLID, 2 = BLINK
    StadiaLedPattern pat_a;
    StadiaLedPattern pat_b;
    StadiaLedPattern player_pat;
    StadiaLedPattern flash_pat;
    StadiaLedPattern current_pat;
    uint16_t blink_half_ticks;
    uint16_t flash_half_ticks;
    uint16_t timer_ticks;
    uint8_t blink_phase;
    uint8_t flash_toggles;
    bool emitted;
} StadiaLedState;

bool stadia_xusb_encode_input(const uint8_t *hid, size_t size,
                              uint8_t xusb[STADIA_XUSB_INPUT_SIZE]);

bool stadia_xinput_to_hid_rumble(const uint8_t *xusb, size_t size,
                                 uint8_t hid[STADIA_HID_RUMBLE_SIZE]);

bool stadia_xinput_parse_led(const uint8_t *xusb, size_t size, uint8_t *cmd);

bool stadia_mode_chord_step(StadiaModeChord *state, uint8_t sys, uint8_t buttons,
                            bool *suppress_x);

bool stadia_ble_rumble_parse(StadiaBleRumble *st, const uint8_t data[STADIA_BLE_OUTPUT_SIZE],
                             uint16_t *out_left, uint16_t *out_right);

bool stadia_ble_rumble_tick(StadiaBleRumble *st, uint16_t *out_left, uint16_t *out_right);

void stadia_led_set_cmd(StadiaLedState *st, uint8_t cmd);
void stadia_led_release(StadiaLedState *st);
void stadia_led_flash_mode(StadiaLedState *st, bool xusb_mode);
bool stadia_led_tick(StadiaLedState *st, StadiaLedPattern *out_pat);
bool stadia_led_is_animating(const StadiaLedState *st);

#endif
