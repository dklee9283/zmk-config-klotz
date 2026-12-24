/*
 * KLOTZ 3-LED Active-Only Status Indicator Driver for ZMK v0.3
 *
 * All 3 LEDs turn completely off when the keyboard enters idle or sleep.
 *
 * Left half (central):
 *   LED 0 (P0.20): Awake & host connected (solid dim) / disconnected (slow blink)
 *   LED 1 (P0.22): Active layer (BASE=off, NAVI=dim, SYM=bright, ADJ=fast blink)
 *   LED 2 (P0.24): Caps Lock ON (bright solid) / low battery <=20% (slow blink)
 *
 * Right half (peripheral):
 *   Connected: 3-LED battery gauge (3: >66%, 2: 34-66%, 1: 16-33%, 1 blink: <=15%)
 *   Disconnected: all 3 LEDs slow blink
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/led.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <zmk/activity.h>
#include <zmk/battery.h>
#include <zmk/event_manager.h>
#include <zmk/events/activity_state_changed.h>
#include <zmk/events/battery_state_changed.h>

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/keymap.h>
#include <zmk/usb.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/events/usb_conn_state_changed.h>
#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
#include <zmk/hid_indicators.h>
#include <zmk/events/hid_indicators_changed.h>
#endif
#else
#include <zmk/split/bluetooth/peripheral.h>
#include <zmk/events/split_peripheral_status_changed.h>
#endif

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#if DT_NODE_HAS_STATUS(DT_NODELABEL(backlight), okay)

#define NUM_STATUS_LEDS 3

#define BRT_OFF 0
#define BRT_DIM 10
#define BRT_BRIGHT 35
#define BRT_LAYER_SYM 40

#define BLINK_FAST_MS 150
#define BLINK_SLOW_MS 500

#define HID_CAPS_LOCK_BIT BIT(1)

static const struct device *const leds_dev = DEVICE_DT_GET(DT_NODELABEL(backlight));

static void status_update_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(status_update_work, status_update_handler);
static bool blink_phase = true;
static uint8_t last_brt[NUM_STATUS_LEDS] = {0xFF, 0xFF, 0xFF};

static void apply_leds(const uint8_t target[NUM_STATUS_LEDS]) {
    for (int i = 0; i < NUM_STATUS_LEDS; i++) {
        if (last_brt[i] != target[i]) {
            int rc = led_set_brightness(leds_dev, i, target[i]);
            if (rc == 0) {
                last_brt[i] = target[i];
            } else {
                LOG_WRN("Failed to set KLOTZ LED %d to %u%% (%d)", i, target[i], rc);
            }
        }
    }
}

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
static bool is_host_connected(void) {
    struct zmk_endpoint_instance ep = zmk_endpoints_selected();
#if IS_ENABLED(CONFIG_ZMK_USB)
    if (ep.transport == ZMK_TRANSPORT_USB) {
        return zmk_usb_is_hid_ready();
    }
#endif
#if IS_ENABLED(CONFIG_ZMK_BLE)
    return zmk_ble_active_profile_is_connected();
#else
    return false;
#endif
}
#endif

static void status_update_handler(struct k_work *work) {
    ARG_UNUSED(work);

    if (!device_is_ready(leds_dev)) {
        return;
    }

    /* Turn all LEDs completely off whenever idle or sleeping */
    if (zmk_activity_get_state() != ZMK_ACTIVITY_ACTIVE) {
        uint8_t off[NUM_STATUS_LEDS] = {BRT_OFF, BRT_OFF, BRT_OFF};
        apply_leds(off);
        blink_phase = true;
        return;
    }

    uint8_t target[NUM_STATUS_LEDS] = {BRT_OFF, BRT_OFF, BRT_OFF};
    int32_t next_blink_ms = 0;

    uint8_t soc = zmk_battery_state_of_charge();

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    /* LED 0: Host connection & awake status */
    if (is_host_connected()) {
        target[0] = BRT_DIM;
    } else {
        target[0] = blink_phase ? BRT_DIM : BRT_OFF;
        next_blink_ms = BLINK_SLOW_MS;
    }

    /* LED 1: Active layer (0=BASE off, 1=NAVI dim, 2=SYM bright, 3+=ADJ fast blink) */
    uint8_t layer = zmk_keymap_highest_layer_active();
    if (layer == 1) {
        target[1] = BRT_DIM;
    } else if (layer == 2) {
        target[1] = BRT_LAYER_SYM;
    } else if (layer >= 3) {
        target[1] = blink_phase ? BRT_BRIGHT : BRT_OFF;
        next_blink_ms = BLINK_FAST_MS;
    }

    /* LED 2: Caps Lock ON (bright solid) or low battery <=20% (slow blink) */
    bool caps_on = false;
#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
    caps_on = (zmk_hid_indicators_get_current_profile() & HID_CAPS_LOCK_BIT) != 0;
#endif
    if (caps_on) {
        target[2] = BRT_BRIGHT;
    } else if (soc > 0 && soc <= 20) {
        target[2] = blink_phase ? BRT_DIM : BRT_OFF;
        if (next_blink_ms == 0 || BLINK_SLOW_MS < next_blink_ms) {
            next_blink_ms = BLINK_SLOW_MS;
        }
    }
#else
    /* Peripheral (right half): split link status + 3-LED battery gauge */
    if (!zmk_split_bt_peripheral_is_connected()) {
        uint8_t val = blink_phase ? BRT_DIM : BRT_OFF;
        target[0] = val;
        target[1] = val;
        target[2] = val;
        next_blink_ms = BLINK_SLOW_MS;
    } else if (soc == 0) {
        /* Battery not yet sampled right after boot; show awake LED */
        target[0] = BRT_DIM;
    } else if (soc > 66) {
        target[0] = BRT_DIM;
        target[1] = BRT_DIM;
        target[2] = BRT_DIM;
    } else if (soc > 33) {
        target[0] = BRT_DIM;
        target[1] = BRT_DIM;
    } else if (soc > 15) {
        target[0] = BRT_DIM;
    } else {
        target[0] = blink_phase ? BRT_DIM : BRT_OFF;
        next_blink_ms = BLINK_SLOW_MS;
    }
#endif

    apply_leds(target);

    if (next_blink_ms > 0) {
        blink_phase = !blink_phase;
        k_work_reschedule(&status_update_work, K_MSEC(next_blink_ms));
    } else {
        blink_phase = true;
    }
}

static int klotz_status_leds_listener(const zmk_event_t *eh) {
    ARG_UNUSED(eh);
    blink_phase = true;
    k_work_reschedule(&status_update_work, K_NO_WAIT);
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(klotz_status_leds, klotz_status_leds_listener);
ZMK_SUBSCRIPTION(klotz_status_leds, zmk_activity_state_changed);
ZMK_SUBSCRIPTION(klotz_status_leds, zmk_battery_state_changed);

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
ZMK_SUBSCRIPTION(klotz_status_leds, zmk_layer_state_changed);
ZMK_SUBSCRIPTION(klotz_status_leds, zmk_endpoint_changed);
#if IS_ENABLED(CONFIG_ZMK_USB)
ZMK_SUBSCRIPTION(klotz_status_leds, zmk_usb_conn_state_changed);
#endif
#if IS_ENABLED(CONFIG_ZMK_BLE)
ZMK_SUBSCRIPTION(klotz_status_leds, zmk_ble_active_profile_changed);
#endif
#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
ZMK_SUBSCRIPTION(klotz_status_leds, zmk_hid_indicators_changed);
#endif
#else
ZMK_SUBSCRIPTION(klotz_status_leds, zmk_split_peripheral_status_changed);
#endif

static int klotz_status_leds_init(void) {
    if (!device_is_ready(leds_dev)) {
        LOG_ERR("KLOTZ status LED device not ready");
        return -ENODEV;
    }

    k_work_schedule(&status_update_work, K_MSEC(100));
    return 0;
}

SYS_INIT(klotz_status_leds_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

#endif /* DT_NODE_HAS_STATUS(DT_NODELABEL(backlight), okay) */
