/*
 * KLOTZ 3-LED Active-Only Battery Gauge Driver for ZMK v0.3
 *
 * Runs identically on both halves (left and right), displaying each side's
 * own battery level at the lowest brightness (1%) while active.
 * All 3 LEDs turn completely off when idle (>30s) or sleeping.
 *
 *   > 66%     : 3 LEDs solid (1%)
 *   34% - 66% : 2 LEDs solid (1%)
 *   11% - 33% : 1 LED solid  (1%)
 *   <= 10%    : 1 LED flickering (1%)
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

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#if DT_NODE_HAS_STATUS(DT_NODELABEL(backlight), okay)

#define NUM_STATUS_LEDS 3

#define BRT_OFF 0
#define BRT_LOWEST 1

#define FLICKER_MS 350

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
    bool should_flicker = false;

    uint8_t soc = zmk_battery_state_of_charge();

    if (soc == 0) {
        /* Battery not yet sampled right after boot; show 1 LED solid */
        target[0] = BRT_LOWEST;
    } else if (soc > 66) {
        target[0] = BRT_LOWEST;
        target[1] = BRT_LOWEST;
        target[2] = BRT_LOWEST;
    } else if (soc > 33) {
        target[0] = BRT_LOWEST;
        target[1] = BRT_LOWEST;
    } else if (soc > 10) {
        target[0] = BRT_LOWEST;
    } else {
        target[0] = blink_phase ? BRT_LOWEST : BRT_OFF;
        should_flicker = true;
    }

    apply_leds(target);

    if (should_flicker) {
        blink_phase = !blink_phase;
        k_work_reschedule(&status_update_work, K_MSEC(FLICKER_MS));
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
