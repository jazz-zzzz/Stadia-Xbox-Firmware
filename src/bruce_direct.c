#include "stadia_xinput.h"
#include "series_report_map.h"
#include <stdatomic.h>

enum {
    USB_DEVICE_DESCRIPTOR = 0x0b,
    USB_CONFIGURATION_DESCRIPTOR = 0x0c,
    USB_HID_REPORT_DESCRIPTOR = 0x0f,
    USB_BOS_DESCRIPTOR = 0x11,
    USB_VENDOR_DESCRIPTOR = 0x13,
    USB_INVALID_REQUEST = 1,
    USB_BUSY = 2,
    USB_INVALID_HANDLE = 3,
    USB_GAMEPAD_ENDPOINT = 3,
    USB_CONFIG_SIZE = 49,
    USB_IN_INTERVAL = 41,
    USB_OUT_INTERVAL = 48,
    USB_SPEED_STATUS = 2,
    USB_HIGH_SPEED = 2,
    USB_DEVICE_ROLE = 2,
    SERIES_INPUT_ID = 1,
    SERIES_INPUT_SIZE = 16,
    SERIES_OUTPUT_SIZE = STADIA_BLE_OUTPUT_SIZE,
    XUSB_HS_1000HZ_INTERVAL = 4, // 2^(4-1) = 8 microframes = 1 ms
    XUSB_FS_1000HZ_INTERVAL = 1, // 1 frame = 1 ms
    SERVICE_TIMER_PERIOD_MS = 10,
    LED_PRIORITY_XBOX = 2,
    TMR_CMD_STOP = 3,
    TMR_CMD_START_FROM_ISR = 6,
};

typedef struct {
    const uint8_t *data;
    uint32_t size;
} ByteSpan;

typedef const uint8_t *(*ReportGetter)(const void *, uint32_t *);

typedef struct {
    const ReportGetter *methods;
    uint8_t bytes[1 + SERIES_INPUT_SIZE];
} BlePacket;

typedef struct {
    _Alignas(32) uint8_t usb[32];
    BlePacket ble;
    uint8_t usb_config[USB_CONFIG_SIZE];
    _Alignas(8) uint8_t timer_buf[64];
    _Atomic(void *) service_timer;
    _Atomic uint8_t timer_state;
    volatile uint8_t xusb_mode;
    StadiaModeChord mode_chord;
    StadiaBleRumble ble_rumble;
    StadiaLedState led;
    volatile uint8_t pending_led_cmd;
    volatile uint8_t pending_mode_flash; // 0 = none, 1 = HID flash + release, 2 = XUSB flash
    volatile bool pending_led_valid;
    volatile bool pending_ble_rumble;
    uint8_t pending_ble_packet[SERIES_OUTPUT_SIZE];
} ReportBuffers;

extern _Atomic(ReportBuffers *) report_buffers;

static uint8_t *const input_task = (uint8_t *)0x200108a8;
static uint8_t *const usb_role = (uint8_t *)0x2000a2a8;
static const char mode_key[] = "XusbMode";
static const char timer_name[] = "BruceSvc";

// Built-in gotham_patterns.cc pattern objects in RAM (PatternPlayer priority layer 2).
static const void *const pat_white = (const void *)0x2001cbc0;
static const void *const pat_orange = (const void *)0x2001cc08;
static const void *const pat_off = (const void *)0x2001ca40;
static const void *const pat_ramp_white = (const void *)0x2001c9e0;
static const void *const pat_ramp_orange = (const void *)0x2001ca70;

static void *(*const allocate)(size_t) = (void *(*)(size_t))0x00007f59;
static void (*const release)(void *) = (void (*)(void *))0x000080d9;
static void (*const copy_bytes)(void *, const void *, size_t) =
    (void (*)(void *, const void *, size_t))0x0000b573;
static uint32_t (*const init_usb)(uint32_t, void *, void **) =
    (uint32_t (*)(uint32_t, void *, void **))0x600550e5;
static void (*const stop_usb)(void *) = (void (*)(void *))0x600d1067;
static void (*const start_usb)(void *) = (void (*)(void *))0x600d105f;
static uint32_t (*const usb_status)(void *, uint32_t, uint8_t *) =
    (uint32_t (*)(void *, uint32_t, uint8_t *))0x600d1179;
static uint32_t (*const set_poll_period)(void *, uint32_t) =
    (uint32_t (*)(void *, uint32_t))0x60076439;
static void (*const delay_ticks)(uint32_t) = (void (*)(uint32_t))0x0000737d;
static void **(*const get_stores)(void) = (void **(*)(void))0x60065d81;
static uint32_t (*const read_setting)(void *, const char *, void *, uint32_t, uint32_t) =
    (uint32_t (*)(void *, const char *, void *, uint32_t, uint32_t))0x600cb599;
static uint32_t (*const write_setting)(void *, const char *, const void *, uint32_t) =
    (uint32_t (*)(void *, const char *, const void *, uint32_t))0x60101199;
static uint32_t (*const usb_send)(void *, uint32_t, const uint8_t *, uint32_t) =
    (uint32_t (*)(void *, uint32_t, const uint8_t *, uint32_t))0x600d0e17;
static uint32_t (*const usb_device_event)(void *, uint32_t, void *) =
    (uint32_t (*)(void *, uint32_t, void *))0x60060d55;
static void (*const usb_rumble)(const uint8_t *, uint32_t) =
    (void (*)(const uint8_t *, uint32_t))0x60058b65;
static uint32_t (*const ble_send)(void *, const void *) =
    (uint32_t (*)(void *, const void *))0x60081551;
static void (*const rumble_payload)(const uint8_t *, uint32_t) =
    (void (*)(const uint8_t *, uint32_t))0x60058aa9;
static uint32_t (*const set_gatt_value)(void *, const ByteSpan *) =
    (uint32_t (*)(void *, const ByteSpan *))0x600df4c5;
static void *(*const create_static_timer)(const char *, uint32_t, uint32_t, void *,
                                          void (*)(void *), void *) =
    (void *(*)(const char *, uint32_t, uint32_t, void *, void (*)(void *), void *))0x600cad25;
static uint32_t (*const start_timer)(void *) = (uint32_t (*)(void *))0x600dee01;
static int32_t (*const timer_generic_cmd)(void *, int32_t, uint32_t, int32_t *, uint32_t) =
    (int32_t (*)(void *, int32_t, uint32_t, int32_t *, uint32_t))0x6013d2a1;
static uint32_t (*const get_tick_count_isr)(void) = (uint32_t (*)(void))0x600ca561;
static void *(*const get_pattern_player)(void) = (void *(*)(void))0x6007f871;
static void (*const set_led_pattern)(void *, uint32_t, const void *) =
    (void (*)(void *, uint32_t, const void *))0x6005ac85;

static const uint8_t usb_device[] = {
    18, 1, 0x00, 0x02, 0xff, 0xff, 0xff, 64,
    0x5e, 0x04, 0x8e, 0x02, 0x14, 0x01, 1, 2, 3, 1,
};

static const uint8_t usb_configuration[] = {
    9, 2, 49, 0, 1, 1, 0, 0x80, 250,
    9, 4, 0, 0, 2, 0xff, 0x5d, 1, 0,
    17, 0x21, 0, 1, 1, 0x25, 0x83, STADIA_XUSB_INPUT_SIZE,
    0, 0, 0, 0, 0x13, 0x03, 8, 0, 0,
    7, 5, 0x83, 3, 32, 0, XUSB_HS_1000HZ_INTERVAL,
    7, 5, 0x03, 3, 32, 0, 6,
};

_Static_assert(sizeof usb_configuration == 49, "XUSB descriptor length");
_Static_assert(sizeof series_report_map == 283, "Series report map length");

static void write_word(uint8_t *dest, uint16_t value)
{
    dest[0] = (uint8_t)value;
    dest[1] = (uint8_t)(value >> 8);
}

static const void *map_pattern(StadiaLedPattern pat)
{
    switch (pat) {
    case STADIA_LED_PAT_OFF:
        return pat_off;
    case STADIA_LED_PAT_WHITE:
        return pat_white;
    case STADIA_LED_PAT_ORANGE:
        return pat_orange;
    case STADIA_LED_PAT_RAMP_WHITE:
        return pat_ramp_white;
    case STADIA_LED_PAT_RAMP_ORANGE:
        return pat_ramp_orange;
    case STADIA_LED_PAT_NONE:
    default:
        return NULL;
    }
}

static void send_rumble_words(uint16_t left, uint16_t right)
{
    uint8_t out[4];
    write_word(out, left);
    write_word(out + 2, right);
    rumble_payload(out, sizeof out);
}

static void bruce_service_timer_cb(void *timer)
{
    ReportBuffers *buffers = atomic_load(&report_buffers);
    if (!buffers) return;

    // 1. Apply any newly received BLE rumble packet and advance rumble state machine.
    uint16_t left = 0;
    uint16_t right = 0;
    bool apply_rumble = false;

    if (buffers->pending_ble_rumble) {
        uint8_t pkt[SERIES_OUTPUT_SIZE];
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        copy_bytes(pkt, buffers->pending_ble_packet, sizeof pkt);
        buffers->pending_ble_rumble = false;
        apply_rumble = stadia_ble_rumble_parse(&buffers->ble_rumble, pkt, &left, &right);
    } else {
        apply_rumble = stadia_ble_rumble_tick(&buffers->ble_rumble, &left, &right);
    }
    if (apply_rumble) send_rumble_words(left, right);

    // 2. Apply any pending LED command or mode-switch flash in Tmr Svc task context.
    uint8_t flash = buffers->pending_mode_flash;
    if (flash != 0) {
        buffers->pending_mode_flash = 0;
        stadia_led_flash_mode(&buffers->led, flash == 2);
    }
    if (buffers->pending_led_valid) {
        uint8_t cmd = buffers->pending_led_cmd;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        buffers->pending_led_valid = false;
        if (buffers->xusb_mode) stadia_led_set_cmd(&buffers->led, cmd);
    }

    StadiaLedPattern next_pat;
    if (stadia_led_tick(&buffers->led, &next_pat)) {
        void *pp = get_pattern_player();
        if (pp) set_led_pattern(pp, LED_PRIORITY_XBOX, map_pattern(next_pat));
    }

    // 3. Stop periodic timer when both rumble and LED animations are completely idle.
    if (buffers->ble_rumble.phase == 0 && !stadia_led_is_animating(&buffers->led) &&
        !buffers->pending_ble_rumble && !buffers->pending_led_valid &&
        buffers->pending_mode_flash == 0) {
        timer_generic_cmd(timer, TMR_CMD_STOP, 0, NULL, 0);
    }
}

static void ensure_service_timer(ReportBuffers *buffers)
{
    if (!buffers || atomic_load(&buffers->timer_state) == 2) return;
    if (((*(const volatile uint32_t *)0xe000ed04u) & 0x1ffu) != 0) return;

    uint8_t expected = 0;
    if (!atomic_compare_exchange_strong(&buffers->timer_state, &expected, 1)) return;
    void *t = create_static_timer(timer_name, SERVICE_TIMER_PERIOD_MS, 1, buffers,
                                  bruce_service_timer_cb, buffers->timer_buf);
    atomic_store(&buffers->service_timer, t);
    atomic_store(&buffers->timer_state, t ? 2 : 0);
}

static void kick_service_timer(ReportBuffers *buffers)
{
    void *t = atomic_load(&buffers->service_timer);
    if (!t) return;
    if (((*(const volatile uint32_t *)0xe000ed04u) & 0x1ffu) != 0) {
        int32_t woken = 0;
        uint32_t tick = get_tick_count_isr();
        if (timer_generic_cmd(t, TMR_CMD_START_FROM_ISR, tick, &woken, 0) != 0 && woken) {
            *(volatile uint32_t *)0xe000ed04u = 0x10000000u;
        }
    } else {
        start_timer(t);
    }
}

static ReportBuffers *input_buffers(void)
{
    ReportBuffers *buffers = atomic_load(&report_buffers);
    if (buffers) return buffers;

    void *raw = allocate(sizeof *buffers + 31);
    if (!raw) return NULL;
    uint8_t *base = (uint8_t *)(((uintptr_t)raw + 31) & ~(uintptr_t)31);
    for (size_t i = 0; i < sizeof(ReportBuffers); ++i) base[i] = 0;

    buffers = (ReportBuffers *)base;
    copy_bytes(buffers->usb_config, usb_configuration, sizeof usb_configuration);
    buffers->xusb_mode = 1;

    // USB attachment and the BLE input task may allocate concurrently.
    ReportBuffers *existing = NULL;
    if (atomic_compare_exchange_strong(&report_buffers, &existing, buffers)) return buffers;
    release(raw);
    return existing;
}

uint32_t bruce_direct_usb_init(uint32_t controller, void *config, void **handle)
{
    ReportBuffers *buffers = input_buffers();
    if (!buffers) return USB_BUSY;
    ensure_service_timer(buffers);

    uint8_t saved_mode = 1;
    void *store = get_stores()[0];
    if (store && read_setting(store, mode_key, &saved_mode, sizeof saved_mode, 0) == 0 &&
        saved_mode <= 1) {
        buffers->xusb_mode = saved_mode;
    } else {
        buffers->xusb_mode = 1;
    }
    return init_usb(controller, config, handle);
}

static uint32_t apply_usb_period(void *task, uint32_t period_ms)
{
    uint32_t status = set_poll_period(task, period_ms);
    if (status == 0) *(uint32_t *)((uint8_t *)task + 0x6c) = period_ms - 1;
    return status;
}

uint32_t bruce_direct_poll_period(uint8_t *task, uint32_t period)
{
    const uint8_t *target = *(const uint8_t **)(task + 0x240);
    ReportBuffers *buffers = atomic_load(&report_buffers);
    if (buffers && buffers->xusb_mode &&
        target == (const uint8_t *)0x20003064 && *(const uint32_t *)(target + 8) == 0) {
        // Wired XUSB is locked to 1000 Hz (1 ms).
        return apply_usb_period(task, 1);
    }
    return set_poll_period(task, period);
}

static void *active_usb_handle(void)
{
    if (*(volatile uint32_t *)(usb_role + 0x90) != USB_DEVICE_ROLE) return NULL;
    return *(void *volatile *)(usb_role + 0x98);
}

static void toggle_usb_mode(ReportBuffers *buffers)
{
    void *controller = active_usb_handle();
    if (!controller) return;

    uint8_t new_mode = buffers->xusb_mode ? 0 : 1;
    void *store = get_stores()[0];
    if (store) write_setting(store, mode_key, &new_mode, sizeof new_mode);

    stop_usb(controller);
    buffers->xusb_mode = new_mode;
    apply_usb_period(input_task, new_mode ? 1u : 4u);

    buffers->pending_led_valid = false;
    buffers->pending_mode_flash = new_mode ? 2 : 1;
    kick_service_timer(buffers);

    // Distinct tactile feedback: 1 pulse for XUSB, 2 quick pulses for Stock HID.
    if (new_mode) {
        send_rumble_words(0xb0b0u, 0xb0b0u);
        delay_ticks(80);
        send_rumble_words(0, 0);
    } else {
        for (int i = 0; i < 2; ++i) {
            if (i > 0) delay_ticks(60);
            send_rumble_words(0xb0b0u, 0xb0b0u);
            delay_ticks(60);
            send_rumble_words(0, 0);
        }
    }

    if (active_usb_handle() == controller) start_usb(controller);
}

uint32_t bruce_direct_usb_event(void *handle, uint32_t event, void *param)
{
    ReportBuffers *buffers = atomic_load(&report_buffers);
    if (buffers && !buffers->xusb_mode) {
        return usb_device_event(handle, event, param);
    }

    if (event == USB_DEVICE_DESCRIPTOR) {
        if (!param) return USB_INVALID_REQUEST;
        *(ByteSpan *)param = (ByteSpan){usb_device, sizeof usb_device};
        return 0;
    }
    if (event == USB_CONFIGURATION_DESCRIPTOR) {
        if (!param || !buffers) return USB_INVALID_REQUEST;
        uint8_t speed;
        uint32_t status = usb_status(handle, USB_SPEED_STATUS, &speed);
        if (status != 0) return status;
        buffers->usb_config[USB_IN_INTERVAL] = speed == USB_HIGH_SPEED
                                                   ? XUSB_HS_1000HZ_INTERVAL
                                                   : XUSB_FS_1000HZ_INTERVAL;
        buffers->usb_config[USB_OUT_INTERVAL] = speed == USB_HIGH_SPEED ? 6 : 4;
        *(ByteSpan *)param = (ByteSpan){buffers->usb_config, sizeof buffers->usb_config};
        return 0;
    }
    if (event == USB_HID_REPORT_DESCRIPTOR || event == USB_BOS_DESCRIPTOR || event == USB_VENDOR_DESCRIPTOR) {
        return USB_INVALID_REQUEST;
    }
    return usb_device_event(handle, event, param);
}

uint32_t bruce_direct_usb_send(void *handle, uint32_t endpoint, const uint8_t *data, uint32_t size)
{
    if (endpoint != USB_GAMEPAD_ENDPOINT) return usb_send(handle, endpoint, data, size);
    if (!handle) return USB_INVALID_HANDLE;

    ReportBuffers *buffers = atomic_load(&report_buffers);
    if (!buffers) return USB_BUSY;
    ensure_service_timer(buffers);

    if (!data || size < STADIA_HID_INPUT_MIN_SIZE || data[0] != 3) {
        if (!buffers->xusb_mode) return usb_send(handle, endpoint, data, size);
        return USB_INVALID_REQUEST;
    }

    bool suppress_x = false;
    if (stadia_mode_chord_step(&buffers->mode_chord, data[2], data[3], &suppress_x)) {
        toggle_usb_mode(buffers);
        return USB_BUSY;
    }

    if (!buffers->xusb_mode) {
        if (suppress_x && size <= sizeof buffers->usb) {
            copy_bytes(buffers->usb, data, size);
            buffers->usb[3] &= (uint8_t)~STADIA_X_MASK;
            return usb_send(handle, endpoint, buffers->usb, size);
        }
        return usb_send(handle, endpoint, data, size);
    }

    if (((const volatile uint8_t *)handle)[0x11]) return USB_BUSY;
    stadia_xusb_encode_input(data, size, buffers->usb);
    if (suppress_x) buffers->usb[3] &= (uint8_t)~0x40; // Suppress Xbox X bit
    return usb_send(handle, endpoint, buffers->usb, STADIA_XUSB_INPUT_SIZE);
}

void bruce_direct_usb_receive(const uint8_t *data, uint32_t size)
{
    ReportBuffers *buffers = atomic_load(&report_buffers);
    if (!data) return;
    if (buffers && !buffers->xusb_mode) {
        usb_rumble(data, size);
        return;
    }

    uint8_t report[STADIA_HID_RUMBLE_SIZE];
    if (stadia_xinput_to_hid_rumble(data, size, report)) {
        usb_rumble(report, sizeof report);
        return;
    }

    uint8_t led_cmd;
    if (buffers && stadia_xinput_parse_led(data, size, &led_cmd)) {
        buffers->pending_led_cmd = led_cmd;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        buffers->pending_led_valid = true;
        kick_service_timer(buffers);
    }
}

static const uint8_t *packet_bytes(const void *object, uint32_t *len)
{
    *len = sizeof ((const BlePacket *)object)->bytes;
    return ((const BlePacket *)object)->bytes;
}

static const ReportGetter packet_methods[] = {packet_bytes};

uint32_t bruce_direct_ble_send(void *context, const void *report)
{
    uint32_t size;
    const ReportGetter *methods = *(const ReportGetter *const *)report;
    const uint8_t *hid = methods[0](report, &size);
    if (!hid || size < STADIA_HID_INPUT_MIN_SIZE || hid[0] != 3) return 0x0d;

    ReportBuffers *buffers = input_buffers();
    if (!buffers) return 0x08;
    ensure_service_timer(buffers);

    BlePacket *packet = &buffers->ble;
    packet->methods = packet_methods;
    packet->bytes[0] = SERIES_INPUT_ID;
    uint8_t *data = packet->bytes + 1;
    for (size_t i = 0; i < 4; ++i) {
        // Bluetooth Series uses unsigned axes with Y increasing downwards.
        int axis = (hid[4 + i] ? hid[4 + i] : 1) - 128;
        write_word(data + 2 * i, (uint16_t)(32768 + axis * 258));
    }
    write_word(data + 8, (uint16_t)(4 * hid[8] + (hid[8] >> 6)));
    write_word(data + 10, (uint16_t)(4 * hid[9] + (hid[9] >> 6)));

    uint8_t hat = hid[1] & 0x0f;
    data[12] = hat < 8 ? hat + 1 : 0;
    const uint8_t sys = hid[2];
    const uint8_t keys = hid[3];
    uint16_t buttons = ((keys & 0x40) >> 6) | ((keys & 0x20) >> 4)  // A, B
                     | ((keys & 0x10) >> 1) | ((keys & 0x08) << 1)  // X, Y
                     | ((keys & 0x04) << 4) | ((keys & 0x02) << 6)  // LB, RB
                     | ((sys & 0x40) << 4) | ((sys & 0x20) << 6)    // View, Menu
                     | ((sys & 0x10) << 8) | ((keys & 1) << 13)     // Guide, LS
                     | ((sys & 0x80) << 7);                        // RS
    write_word(data + 13, buttons);
    data[15] = sys & 1; // Capture becomes Share in the Series report.
    return ble_send(context, packet);
}

uint32_t bruce_direct_ble_receive(void *context, const ByteSpan *report)
{
    (void)context;
    if (!report || report->size != SERIES_OUTPUT_SIZE || !report->data) return 0;

    ReportBuffers *buffers = atomic_load(&report_buffers);
    if (buffers && atomic_load(&buffers->service_timer)) {
        copy_bytes(buffers->pending_ble_packet, report->data, SERIES_OUTPUT_SIZE);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        buffers->pending_ble_rumble = true;
        kick_service_timer(buffers);
        return 0;
    }

    // Fallback if timer has not been initialized yet: direct scaled rumble.
    StadiaBleRumble tmp = {0};
    uint16_t left = 0;
    uint16_t right = 0;
    if (stadia_ble_rumble_parse(&tmp, report->data, &left, &right)) {
        send_rumble_words(left, right);
    }
    return 0;
}

void bruce_direct_ble_report_map(void)
{
    const ByteSpan map = {series_report_map, sizeof series_report_map};
    set_gatt_value((void *)0x200038f8, &map);
}

__attribute__((naked)) void bruce_direct_stick_cal(void)
{
    __asm__ volatile(
        ".fpu fpv5-d16\n"
        "vldr.32 s0, 1f\n"
        "vldr.32 s1, 2f\n"
        "ldr ip, 3f\n"
        "bx ip\n"
        ".balign 4\n"
        "1: .word %c0\n"
        "2: .word %c1\n"
        "3: .word 0x600e01b5\n"
        :
        : "i"(STADIA_STICK_INNER_DEADZONE_BITS),
          "i"(STADIA_STICK_OUTER_DEADZONE_BITS));
}
