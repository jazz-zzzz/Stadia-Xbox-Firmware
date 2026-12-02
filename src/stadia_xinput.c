#include "stadia_xinput.h"

enum {
    STADIA_INPUT_REPORT = 3,
    STADIA_RUMBLE_REPORT = 5,
    RUMBLE_IDLE = 0,
    RUMBLE_DELAY = 1,
    RUMBLE_ON = 2,
    LED_BASE_NONE = 0,
    LED_BASE_SOLID = 1,
    LED_BASE_BLINK = 2,
};

static void encode_axis(uint8_t *output, uint8_t raw, bool invert)
{
    // The original descriptor uses the range 1 to 255, centered on 128.
    int offset = (raw ? raw : 1) - 128;
    if (invert) offset = -offset;
    int scale = offset < 0 ? 32768 : 32767;
    uint16_t word = (uint16_t)(offset * scale / 127);
    output[0] = (uint8_t)word;
    output[1] = (uint8_t)(word >> 8);
}

bool stadia_xusb_encode_input(const uint8_t *hid, size_t size,
                              uint8_t xusb[STADIA_XUSB_INPUT_SIZE])
{
    enum { UP = 1, DOWN = 2, LEFT = 4, RIGHT = 8 };
    static const uint8_t dpad[8] = {
        UP, UP | RIGHT, RIGHT, DOWN | RIGHT,
        DOWN, DOWN | LEFT, LEFT, UP | LEFT,
    };

    if (!hid || size < STADIA_HID_INPUT_MIN_SIZE || hid[0] != STADIA_INPUT_REPORT) {
        return false;
    }

    uint8_t hat = hid[1] & 0x0f;
    uint8_t system = hid[2];
    uint8_t buttons = hid[3];

    xusb[0] = 0;
    xusb[1] = STADIA_XUSB_INPUT_SIZE;
    xusb[2] = (hat < sizeof dpad ? dpad[hat] : 0)
              | ((system & 0x60) >> 1)   // Menu and View
              | ((buttons & 0x01) << 6)  // Left stick click
              | (system & 0x80);        // Right stick click
    xusb[3] = ((buttons & 0x04) >> 2)    // Left bumper
              | (buttons & 0x02)         // Right bumper
              | ((system & 0x10) >> 2)  // Guide
              | ((buttons & 0x40) >> 2) // A
              | (buttons & 0x20)        // B
              | ((buttons & 0x10) << 2) // X
              | ((buttons & 0x08) << 4); // Y
    xusb[4] = hid[8];
    xusb[5] = hid[9];
    encode_axis(xusb + 6, hid[4], false);
    encode_axis(xusb + 8, hid[5], true);
    encode_axis(xusb + 10, hid[6], false);
    encode_axis(xusb + 12, hid[7], true);
    for (size_t i = 14; i < STADIA_XUSB_INPUT_SIZE; ++i) xusb[i] = 0;
    return true;
}

bool stadia_xinput_to_hid_rumble(const uint8_t *xusb, size_t size,
                                 uint8_t hid[STADIA_HID_RUMBLE_SIZE])
{
    if (!xusb || size != 8 || xusb[0] != 0 || xusb[1] != 8) return false;

    hid[0] = STADIA_RUMBLE_REPORT;
    // Repeating each byte multiplies the amplitude by 257.
    hid[1] = hid[2] = xusb[3];
    hid[3] = hid[4] = xusb[4];
    return true;
}

bool stadia_xinput_parse_led(const uint8_t *xusb, size_t size, uint8_t *cmd)
{
    if (!xusb || !cmd || size < STADIA_XUSB_LED_MIN_SIZE) return false;
    if (xusb[0] != 0x01 || xusb[1] != 0x03) return false;
    *cmd = xusb[2];
    return true;
}

bool stadia_mode_chord_step(StadiaModeChord *state, uint8_t sys, uint8_t buttons,
                            bool *suppress_x)
{
    bool assistant = (sys & STADIA_ASSISTANT_MASK) != 0;
    bool x = (buttons & STADIA_X_MASK) != 0;
    bool triggered = assistant && x && !state->latched;
    state->latched = triggered || (state->latched && (assistant || x));
    if (suppress_x) *suppress_x = state->latched;
    return triggered;
}

static uint8_t clamp_pct(uint8_t value)
{
    return value > 100 ? 100 : value;
}

bool stadia_ble_rumble_parse(StadiaBleRumble *st, const uint8_t data[STADIA_BLE_OUTPUT_SIZE],
                             uint16_t *out_left, uint16_t *out_right)
{
    uint8_t mask = data[0];
    uint8_t lt = (mask & 0x08) ? clamp_pct(data[1]) : 0;
    uint8_t rt = (mask & 0x04) ? clamp_pct(data[2]) : 0;
    uint8_t lm = (mask & 0x02) ? clamp_pct(data[3]) : 0;
    uint8_t rm = (mask & 0x01) ? clamp_pct(data[4]) : 0;

    // Stadia has two main motors; mix trigger rumble softly (50%) into each side.
    uint8_t eff_l = clamp_pct((uint8_t)(lm + lt / 2));
    uint8_t eff_r = clamp_pct((uint8_t)(rm + rt / 2));
    uint8_t duration = data[5];
    uint8_t delay = data[6];
    uint8_t loop = data[7];

    if (duration == 0 || (eff_l == 0 && eff_r == 0)) {
        *st = (StadiaBleRumble){0};
        *out_left = 0;
        *out_right = 0;
        return true;
    }

    st->left_u16 = (uint16_t)((uint32_t)eff_l * 65535u / 100u);
    st->right_u16 = (uint16_t)((uint32_t)eff_r * 65535u / 100u);
    st->duration_ticks = duration;
    st->delay_ticks = delay;
    st->infinite = (loop == 255);
    st->loops_left = loop;
    st->safety_ticks = STADIA_BLE_RUMBLE_MAX_TICKS;

    if (delay > 0) {
        bool was_active = st->active_motors;
        st->phase = RUMBLE_DELAY;
        st->phase_ticks = delay;
        st->active_motors = false;
        *out_left = 0;
        *out_right = 0;
        return was_active;
    }

    st->phase = RUMBLE_ON;
    st->phase_ticks = duration;
    st->active_motors = true;
    *out_left = st->left_u16;
    *out_right = st->right_u16;
    return true;
}

bool stadia_ble_rumble_tick(StadiaBleRumble *st, uint16_t *out_left, uint16_t *out_right)
{
    if (st->phase == RUMBLE_IDLE) return false;

    if (--st->safety_ticks == 0) {
        *st = (StadiaBleRumble){0};
        *out_left = 0;
        *out_right = 0;
        return true;
    }

    if (--st->phase_ticks > 0) return false;

    if (st->phase == RUMBLE_DELAY) {
        st->phase = RUMBLE_ON;
        st->phase_ticks = st->duration_ticks;
        st->active_motors = true;
        *out_left = st->left_u16;
        *out_right = st->right_u16;
        return true;
    }

    // phase == RUMBLE_ON
    if (st->infinite || st->loops_left > 0) {
        if (!st->infinite) --st->loops_left;
        if (st->delay_ticks > 0) {
            st->phase = RUMBLE_DELAY;
            st->phase_ticks = st->delay_ticks;
            st->active_motors = false;
            *out_left = 0;
            *out_right = 0;
            return true;
        }
        st->phase_ticks = st->duration_ticks;
        return false;
    }

    *st = (StadiaBleRumble){0};
    *out_left = 0;
    *out_right = 0;
    return true;
}

static StadiaLedPattern player_color(const StadiaLedState *st)
{
    return st->player_pat != STADIA_LED_PAT_NONE ? st->player_pat : STADIA_LED_PAT_WHITE;
}

static void set_solid(StadiaLedState *st, StadiaLedPattern pat, uint8_t flashes,
                      StadiaLedPattern flash_pat)
{
    st->base_mode = LED_BASE_SOLID;
    st->pat_a = pat;
    st->pat_b = pat;
    st->blink_half_ticks = 0;
    st->blink_phase = 0;
    if (flashes > 0) {
        st->flash_toggles = (uint8_t)(flashes * 2);
        st->flash_pat = flash_pat;
        st->flash_half_ticks = 12;
        st->timer_ticks = 12;
    } else {
        st->flash_toggles = 0;
        st->timer_ticks = 0;
    }
    st->emitted = false;
}

static void set_blink(StadiaLedState *st, StadiaLedPattern a, StadiaLedPattern b,
                      uint16_t half_ticks, uint8_t flashes, StadiaLedPattern flash_pat)
{
    st->base_mode = LED_BASE_BLINK;
    st->pat_a = a;
    st->pat_b = b;
    st->blink_half_ticks = half_ticks;
    st->blink_phase = 0;
    if (flashes > 0) {
        st->flash_toggles = (uint8_t)(flashes * 2);
        st->flash_pat = flash_pat;
        st->flash_half_ticks = 12;
        st->timer_ticks = 12;
    } else {
        st->flash_toggles = 0;
        st->timer_ticks = half_ticks;
    }
    st->emitted = false;
}

void stadia_led_set_cmd(StadiaLedState *st, uint8_t cmd)
{
    switch (cmd) {
    case 0x00:
        set_solid(st, STADIA_LED_PAT_OFF, 0, STADIA_LED_PAT_NONE);
        break;
    case 0x01:
        set_blink(st, STADIA_LED_PAT_WHITE, STADIA_LED_PAT_OFF, 35, 0, STADIA_LED_PAT_NONE);
        break;
    case 0x02:
    case 0x06:
        st->player_pat = STADIA_LED_PAT_WHITE;
        set_solid(st, STADIA_LED_PAT_WHITE, cmd == 0x02 ? 1 : 0, STADIA_LED_PAT_WHITE);
        break;
    case 0x03:
    case 0x07:
        st->player_pat = STADIA_LED_PAT_ORANGE;
        set_solid(st, STADIA_LED_PAT_ORANGE, cmd == 0x03 ? 2 : 0, STADIA_LED_PAT_ORANGE);
        break;
    case 0x04:
    case 0x08:
        st->player_pat = STADIA_LED_PAT_WHITE;
        set_blink(st, STADIA_LED_PAT_WHITE, STADIA_LED_PAT_RAMP_WHITE, 80,
                  cmd == 0x04 ? 3 : 0, STADIA_LED_PAT_WHITE);
        break;
    case 0x05:
    case 0x09:
        st->player_pat = STADIA_LED_PAT_ORANGE;
        set_blink(st, STADIA_LED_PAT_ORANGE, STADIA_LED_PAT_RAMP_ORANGE, 80,
                  cmd == 0x05 ? 4 : 0, STADIA_LED_PAT_ORANGE);
        break;
    case 0x0a:
        set_blink(st, STADIA_LED_PAT_WHITE, STADIA_LED_PAT_ORANGE, 25, 0, STADIA_LED_PAT_NONE);
        break;
    case 0x0b:
        set_blink(st, player_color(st), STADIA_LED_PAT_OFF, 40, 0, STADIA_LED_PAT_NONE);
        break;
    case 0x0c:
        set_blink(st, STADIA_LED_PAT_WHITE, STADIA_LED_PAT_OFF, 75, 0, STADIA_LED_PAT_NONE);
        break;
    case 0x0d:
        set_blink(st, STADIA_LED_PAT_WHITE, STADIA_LED_PAT_ORANGE, 50, 0, STADIA_LED_PAT_NONE);
        break;
    default:
        break;
    }
}

void stadia_led_release(StadiaLedState *st)
{
    st->base_mode = LED_BASE_NONE;
    st->flash_toggles = 0;
    st->timer_ticks = 0;
    st->emitted = false;
}

void stadia_led_flash_mode(StadiaLedState *st, bool xusb_mode)
{
    if (xusb_mode) {
        if (st->base_mode == LED_BASE_NONE) {
            st->base_mode = LED_BASE_SOLID;
            st->pat_a = STADIA_LED_PAT_WHITE;
            st->pat_b = STADIA_LED_PAT_WHITE;
            st->player_pat = STADIA_LED_PAT_WHITE;
        }
        st->flash_toggles = 2; // 1 white flash
        st->flash_pat = STADIA_LED_PAT_WHITE;
        st->flash_half_ticks = 12;
        st->timer_ticks = 12;
    } else {
        st->base_mode = LED_BASE_NONE;
        st->flash_toggles = 4; // 2 orange flashes, then release layer
        st->flash_pat = STADIA_LED_PAT_ORANGE;
        st->flash_half_ticks = 10;
        st->timer_ticks = 10;
    }
    st->emitted = false;
}

static StadiaLedPattern desired_pattern(const StadiaLedState *st)
{
    if (st->flash_toggles > 0) {
        return (st->flash_toggles & 1) == 0 ? st->flash_pat : STADIA_LED_PAT_OFF;
    }
    if (st->base_mode == LED_BASE_SOLID) return st->pat_a;
    if (st->base_mode == LED_BASE_BLINK) return st->blink_phase == 0 ? st->pat_a : st->pat_b;
    return STADIA_LED_PAT_NONE;
}

bool stadia_led_tick(StadiaLedState *st, StadiaLedPattern *out_pat)
{
    bool first = !st->emitted;
    if (!first) {
        if (st->flash_toggles > 0) {
            if (--st->timer_ticks == 0) {
                --st->flash_toggles;
                if (st->flash_toggles > 0) {
                    st->timer_ticks = st->flash_half_ticks;
                } else {
                    st->blink_phase = 0;
                    st->timer_ticks = st->blink_half_ticks;
                }
            }
        } else if (st->base_mode == LED_BASE_BLINK && st->blink_half_ticks > 0) {
            if (--st->timer_ticks == 0) {
                st->blink_phase ^= 1;
                st->timer_ticks = st->blink_half_ticks;
            }
        } else {
            return false;
        }
    }

    st->emitted = true;
    StadiaLedPattern next = desired_pattern(st);
    if (first || next != st->current_pat) {
        st->current_pat = next;
        *out_pat = next;
        return true;
    }
    return false;
}

bool stadia_led_is_animating(const StadiaLedState *st)
{
    return !st->emitted || st->flash_toggles > 0 || st->base_mode == LED_BASE_BLINK;
}
