#include "stadia_xinput.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail_count = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++fail_count;                                                        \
        }                                                                        \
    } while (0)

static int16_t read_s16(const uint8_t *p)
{
    uint16_t u = (uint16_t)p[0] | ((uint16_t)p[1] << 8);
    return (int16_t)u;
}

static void test_xusb_encode(void)
{
    uint8_t xusb[STADIA_XUSB_INPUT_SIZE];
    uint8_t bad[STADIA_HID_INPUT_MIN_SIZE] = {0};
    CHECK(!stadia_xusb_encode_input(NULL, 10, xusb));
    CHECK(!stadia_xusb_encode_input(bad, 9, xusb));
    CHECK(!stadia_xusb_encode_input(bad, 10, xusb)); // report id != 3

    // Center sticks (128), neutral hat (8), all buttons/triggers 0.
    uint8_t hid_center[STADIA_HID_INPUT_MIN_SIZE] = {3, 8, 0, 0, 128, 128, 128, 128, 0, 0};
    CHECK(stadia_xusb_encode_input(hid_center, sizeof hid_center, xusb));
    CHECK(xusb[0] == 0 && xusb[1] == STADIA_XUSB_INPUT_SIZE);
    CHECK(xusb[2] == 0 && xusb[3] == 0 && xusb[4] == 0 && xusb[5] == 0);
    CHECK(read_s16(xusb + 6) == 0);
    CHECK(read_s16(xusb + 8) == 0);
    CHECK(read_s16(xusb + 10) == 0);
    CHECK(read_s16(xusb + 12) == 0);

    // Extreme axes (0->1 -> -32768, 255 -> +32767; Y inverted), hat=Up-Right(1),
    // Guide(0x10) + Menu(0x20) + View(0x40) + RS(0x80), A(0x40)+B(0x20)+X(0x10)+Y(0x08)+LB(0x04)+RB(0x02)+LS(0x01),
    // triggers 123 / 245.
    uint8_t hid_full[STADIA_HID_INPUT_MIN_SIZE] = {3, 1, 0xf0, 0x7f, 0, 255, 255, 1, 123, 245};
    CHECK(stadia_xusb_encode_input(hid_full, sizeof hid_full, xusb));
    CHECK(xusb[2] == ((1 | 8) | 0x30 | 0x40 | 0x80)); // UP|RIGHT | Start|Back | LS | RS
    CHECK(xusb[3] == (0x01 | 0x02 | 0x04 | 0x10 | 0x20 | 0x40 | 0x80));
    CHECK(xusb[4] == 123 && xusb[5] == 245);
    CHECK(read_s16(xusb + 6) == -32768);
    CHECK(read_s16(xusb + 8) == -32768);  // inverted 255 -> -127 * 32768 / 127
    CHECK(read_s16(xusb + 10) == 32767);
    CHECK(read_s16(xusb + 12) == 32767);  // inverted 1 -> +127 * 32767 / 127
}

static void test_xusb_rumble_and_led(void)
{
    uint8_t hid[STADIA_HID_RUMBLE_SIZE];
    uint8_t good_rumble[8] = {0x00, 0x08, 0x00, 0x7f, 0xff, 0x00, 0x00, 0x00};
    uint8_t led_pkt[3] = {0x01, 0x03, 0x06};

    CHECK(stadia_xinput_to_hid_rumble(good_rumble, sizeof good_rumble, hid));
    CHECK(hid[0] == 5 && hid[1] == 0x7f && hid[2] == 0x7f && hid[3] == 0xff && hid[4] == 0xff);
    CHECK(!stadia_xinput_to_hid_rumble(led_pkt, sizeof led_pkt, hid));

    uint8_t cmd = 0xff;
    CHECK(stadia_xinput_parse_led(led_pkt, sizeof led_pkt, &cmd) && cmd == 0x06);
    CHECK(!stadia_xinput_parse_led(good_rumble, sizeof good_rumble, &cmd));
    CHECK(!stadia_xinput_parse_led(led_pkt, 2, &cmd));
}

static void test_mode_chord(void)
{
    StadiaModeChord state = {0};
    bool suppress_x = false;

    // Guide + Up must never trigger mode switch (prevents Xbox Game Bar conflicts).
    CHECK(!stadia_mode_chord_step(&state, 0x10, 0x00, &suppress_x));
    CHECK(!suppress_x);

    // Assistant alone or X alone do not trigger.
    CHECK(!stadia_mode_chord_step(&state, STADIA_ASSISTANT_MASK, 0x00, &suppress_x));
    CHECK(!suppress_x);
    CHECK(!stadia_mode_chord_step(&state, 0x00, STADIA_X_MASK, &suppress_x));
    CHECK(!suppress_x);

    // Assistant + X triggers once on rising edge and suppresses X until both released.
    CHECK(stadia_mode_chord_step(&state, STADIA_ASSISTANT_MASK, STADIA_X_MASK, &suppress_x));
    CHECK(suppress_x);
    CHECK(!stadia_mode_chord_step(&state, STADIA_ASSISTANT_MASK, STADIA_X_MASK, &suppress_x));
    CHECK(suppress_x);

    // Release X while holding Assistant: stays latched, no retrigger.
    CHECK(!stadia_mode_chord_step(&state, STADIA_ASSISTANT_MASK, 0x00, &suppress_x));
    CHECK(suppress_x);

    // Press X again before releasing Assistant: still suppressed, no retrigger.
    CHECK(!stadia_mode_chord_step(&state, STADIA_ASSISTANT_MASK, STADIA_X_MASK, &suppress_x));
    CHECK(suppress_x);

    // Release both: clears latch and allows future trigger.
    CHECK(!stadia_mode_chord_step(&state, 0x00, 0x00, &suppress_x));
    CHECK(!suppress_x);
    CHECK(stadia_mode_chord_step(&state, STADIA_ASSISTANT_MASK, STADIA_X_MASK, &suppress_x));
}

static void test_ble_rumble_state_machine(void)
{
    StadiaBleRumble st = {0};
    uint16_t l = 1, r = 1;

    // 1. Main motors masked by enable_mask=0x03, duration=30ms (3 ticks), loop=0.
    uint8_t main_only[8] = {0x03, 100, 100, 50, 100, 3, 0, 0};
    CHECK(stadia_ble_rumble_parse(&st, main_only, &l, &r));
    CHECK(l == (50u * 65535u / 100u) && r == 65535u);
    CHECK(!stadia_ble_rumble_tick(&st, &l, &r)); // tick 1 (2 left)
    CHECK(!stadia_ble_rumble_tick(&st, &l, &r)); // tick 2 (1 left)
    CHECK(stadia_ble_rumble_tick(&st, &l, &r));  // tick 3 -> expires, stops
    CHECK(l == 0 && r == 0 && st.phase == 0);
    CHECK(!stadia_ble_rumble_tick(&st, &l, &r)); // stays idle

    // 2. Trigger-only L/R mixed at 50%, combined clamped to 100%.
    uint8_t trig_mix[8] = {0x0f, 80, 60, 10, 80, 1, 0, 0};
    CHECK(stadia_ble_rumble_parse(&st, trig_mix, &l, &r));
    CHECK(l == (50u * 65535u / 100u)); // 10 + 80/2 = 50%
    CHECK(r == 65535u);                 // min(100, 80 + 60/2) = 100%

    // 3. Preempt with delayed looped effect: start_delay=2, duration=2, loop=2 (3 ON pulses total).
    uint8_t delayed_loop[8] = {0x02, 0, 0, 100, 0, 2, 2, 2};
    CHECK(stadia_ble_rumble_parse(&st, delayed_loop, &l, &r)); // stops previous active motors
    CHECK(l == 0 && r == 0 && st.phase == 1);
    CHECK(!stadia_ble_rumble_tick(&st, &l, &r)); // delay tick 1
    CHECK(stadia_ble_rumble_tick(&st, &l, &r));  // delay tick 2 -> pulse 1 ON
    CHECK(l == 65535u && r == 0);
    CHECK(!stadia_ble_rumble_tick(&st, &l, &r)); // on tick 1
    CHECK(stadia_ble_rumble_tick(&st, &l, &r));  // on tick 2 -> gap delay
    CHECK(l == 0 && r == 0);
    CHECK(!stadia_ble_rumble_tick(&st, &l, &r)); // delay tick 1
    CHECK(stadia_ble_rumble_tick(&st, &l, &r));  // delay tick 2 -> pulse 2 ON
    CHECK(l == 65535u);
    CHECK(!stadia_ble_rumble_tick(&st, &l, &r)); // on tick 1
    CHECK(stadia_ble_rumble_tick(&st, &l, &r));  // on tick 2 -> gap delay
    CHECK(l == 0);
    CHECK(!stadia_ble_rumble_tick(&st, &l, &r)); // delay tick 1
    CHECK(stadia_ble_rumble_tick(&st, &l, &r));  // delay tick 2 -> pulse 3 ON
    CHECK(l == 65535u);
    CHECK(!stadia_ble_rumble_tick(&st, &l, &r)); // on tick 1
    CHECK(stadia_ble_rumble_tick(&st, &l, &r));  // on tick 2 -> done, idle
    CHECK(l == 0 && r == 0 && st.phase == 0);

    // 4. Infinite loop (loop=255) hits 10s (1000-tick) safety cap.
    uint8_t inf_pkt[8] = {0x01, 0, 0, 0, 40, 10, 0, 255};
    CHECK(stadia_ble_rumble_parse(&st, inf_pkt, &l, &r));
    CHECK(r == (40u * 65535u / 100u));
    int stopped = 0;
    for (int i = 0; i < STADIA_BLE_RUMBLE_MAX_TICKS; ++i) {
        if (stadia_ble_rumble_tick(&st, &l, &r) && l == 0 && r == 0) {
            stopped = i + 1;
            break;
        }
    }
    CHECK(stopped == STADIA_BLE_RUMBLE_MAX_TICKS);
    CHECK(st.phase == 0);

    // 5. Immediate stop packet (duration = 0).
    CHECK(stadia_ble_rumble_parse(&st, inf_pkt, &l, &r));
    uint8_t stop_pkt[8] = {0x0f, 50, 50, 50, 50, 0, 0, 0};
    CHECK(stadia_ble_rumble_parse(&st, stop_pkt, &l, &r));
    CHECK(l == 0 && r == 0 && st.phase == 0);
}

static void test_led_sequencer(void)
{
    StadiaLedState st = {0};
    StadiaLedPattern pat = STADIA_LED_PAT_NONE;

    // 0x00 -> solid OFF, stops animating after first tick.
    stadia_led_set_cmd(&st, 0x00);
    CHECK(stadia_led_tick(&st, &pat) && pat == STADIA_LED_PAT_OFF);
    CHECK(!stadia_led_is_animating(&st));
    CHECK(!stadia_led_tick(&st, &pat));

    // 0x02 (Player 1) -> 1 white blink then solid WHITE.
    stadia_led_set_cmd(&st, 0x02);
    CHECK(stadia_led_tick(&st, &pat) && pat == STADIA_LED_PAT_WHITE);
    int transitions = 0;
    for (int i = 0; i < 40; ++i) {
        if (stadia_led_tick(&st, &pat)) ++transitions;
    }
    CHECK(transitions == 2); // WHITE -> OFF -> WHITE
    CHECK(pat == STADIA_LED_PAT_WHITE && !stadia_led_is_animating(&st));

    // 0x03 (Player 2) -> 2 orange blinks then solid ORANGE.
    stadia_led_set_cmd(&st, 0x03);
    CHECK(stadia_led_tick(&st, &pat) && pat == STADIA_LED_PAT_ORANGE);
    transitions = 0;
    for (int i = 0; i < 60; ++i) {
        if (stadia_led_tick(&st, &pat)) ++transitions;
    }
    CHECK(transitions == 4); // ORANGE -> OFF -> ORANGE -> OFF -> ORANGE
    CHECK(pat == STADIA_LED_PAT_ORANGE && !stadia_led_is_animating(&st));

    // 0x08 (Player 3 solid/breathe) -> WHITE <-> RAMP_WHITE.
    stadia_led_set_cmd(&st, 0x08);
    CHECK(stadia_led_tick(&st, &pat) && pat == STADIA_LED_PAT_WHITE);
    CHECK(stadia_led_is_animating(&st));
    for (int i = 0; i < 80; ++i) stadia_led_tick(&st, &pat);
    CHECK(pat == STADIA_LED_PAT_RAMP_WHITE);

    // 0x09 (Player 4) -> ORANGE <-> RAMP_ORANGE.
    stadia_led_set_cmd(&st, 0x09);
    CHECK(stadia_led_tick(&st, &pat) && pat == STADIA_LED_PAT_ORANGE);
    for (int i = 0; i < 80; ++i) stadia_led_tick(&st, &pat);
    CHECK(pat == STADIA_LED_PAT_RAMP_ORANGE);

    // 0x0A (Rotate) -> WHITE <-> ORANGE.
    stadia_led_set_cmd(&st, 0x0a);
    CHECK(stadia_led_tick(&st, &pat) && pat == STADIA_LED_PAT_WHITE);
    for (int i = 0; i < 25; ++i) stadia_led_tick(&st, &pat);
    CHECK(pat == STADIA_LED_PAT_ORANGE);

    // Flash Stock HID (xusb_mode=false) -> 2 orange flashes -> NONE release.
    stadia_led_flash_mode(&st, false);
    CHECK(stadia_led_tick(&st, &pat) && pat == STADIA_LED_PAT_ORANGE);
    for (int i = 0; i < 50; ++i) stadia_led_tick(&st, &pat);
    CHECK(pat == STADIA_LED_PAT_NONE && !stadia_led_is_animating(&st));

    // Flash XUSB (xusb_mode=true) -> 1 white flash -> solid WHITE.
    stadia_led_flash_mode(&st, true);
    CHECK(stadia_led_tick(&st, &pat) && pat == STADIA_LED_PAT_WHITE);
    for (int i = 0; i < 30; ++i) stadia_led_tick(&st, &pat);
    CHECK(pat == STADIA_LED_PAT_WHITE && !stadia_led_is_animating(&st));
}

int main(void)
{
    test_xusb_encode();
    test_xusb_rumble_and_led();
    test_mode_chord();
    test_ble_rumble_state_machine();
    test_led_sequencer();
    if (fail_count != 0) {
        fprintf(stderr, "%d test(s) failed.\n", fail_count);
        return 1;
    }
    printf("All unit tests passed.\n");
    return 0;
}
