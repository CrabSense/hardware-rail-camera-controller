/*
 * 2026-11-29 20:52 (+07): chân, bộ định thời phát xung, đèn hồng ngoại và lưu cấu hình.
 * Một bộ định thời cho trục ngang, một cho trục đứng (hai động cơ đứng nhận cùng xung).
 */
#include <stddef.h>
#include "rail_hw.h"

#include <string.h>
#include "driver/gpio.h"
#include "driver/gpio_filter.h"
#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "rail_motion.h"
#include "rail_tmc.h"

#define MOTOR_EN_GPIO 32
#define TIMER_HZ      1000000
#define TICK_US       5000
#define LIMIT_LEFT_GPIO   33
#define LIMIT_RIGHT_GPIO  45
#define LIMIT_BOTTOM_GPIO 46
#define LIMIT_TOP_GPIO    47

static const char *TAG = "rail_hw";
static const int step_gpio[RAIL_MOTORS] = { 1, 3, 5 };
static const int dir_gpio[RAIL_MOTORS] = { 2, 4, 20 };

typedef struct {
    gptimer_handle_t timer;
    volatile uint32_t half_us;   /* nửa chu kỳ muốn dùng */
    uint32_t applied_us;
    volatile unsigned high;      /* các chân STEP đang ở mức cao */
    int level;
} pulse_t;

static pulse_t pulses[RAIL_AXES];
static volatile uint32_t step_trace_edges[RAIL_AXES];

uint32_t rail_hw_step_trace(int axis)
{
    return step_trace_edges[axis];
}
static SemaphoreHandle_t lock;
static int lamp_gpio = -1;
static bool lamp_on;
static volatile bool limits_enabled;
static const int limit_gpio[4] = { LIMIT_LEFT_GPIO, LIMIT_RIGHT_GPIO, LIMIT_BOTTOM_GPIO, LIMIT_TOP_GPIO };

bool rail_hal_limits_enabled(void) { return limits_enabled; }

unsigned IRAM_ATTR rail_hal_limit_state(void)
{
    unsigned open = 0;
    for (int i = 0; i < 4; i++) {
        if (gpio_get_level(limit_gpio[i])) {
            open |= 1u << i;
        }
    }
    return open;
}

static uint32_t half_period(uint32_t hz)
{
    return TIMER_HZ / (hz * 2);
}

static void IRAM_ATTR apply_alarm(pulse_t *pulse, gptimer_handle_t timer)
{
    gptimer_alarm_config_t alarm = {
        .reload_count = 0,
        .alarm_count = pulse->applied_us,
        .flags.auto_reload_on_alarm = true,
    };
    gptimer_set_alarm_action(timer, &alarm);
}

static bool IRAM_ATTR step_isr(gptimer_handle_t timer, const gptimer_alarm_event_data_t *event, void *arg)
{
    int axis = (int)(intptr_t)arg;
    pulse_t *pulse = &pulses[axis];
    (void)event;

    /* ESP ngừng STEP khi công tắc thường đã hở liên tục đủ ngưỡng. */
    if (limits_enabled && (rail_motion_limit_latched()
                           || rail_motion_limit_sample(rail_hal_limit_state(), axis, (uint32_t)esp_timer_get_time()))) {
        for (int i = 0; i < RAIL_MOTORS; i++) {
            if (pulse->high & (1u << i)) {
                gpio_set_level(step_gpio[i], 0);
            }
        }
        pulse->level = 0;
        pulse->high = 0;
        gptimer_stop(timer);
        rail_motion_finished(axis);
        return false;
    }

    pulse->level ^= 1;
    if (pulse->level) {
        pulse->high = rail_motion_mask(axis);
        if (pulse->high) step_trace_edges[axis]++;
        for (int i = 0; i < RAIL_MOTORS; i++) {
            if (pulse->high & (1u << i)) {
                gpio_set_level(step_gpio[i], 1);
            }
        }
        return false;
    }
    for (int i = 0; i < RAIL_MOTORS; i++) {
        if (pulse->high & (1u << i)) {
            gpio_set_level(step_gpio[i], 0);
        }
    }
    if (!rail_motion_step(axis)) {
        gptimer_stop(timer);
        rail_motion_finished(axis);
    } else if (pulse->half_us != pulse->applied_us) {
        /* đổi tốc độ ngay sau khi bộ đếm vừa nạp lại */
        pulse->applied_us = pulse->half_us;
        apply_alarm(pulse, timer);
    }
    return false;
}

void rail_hal_save_calibration(void) { rail_hw_save(); }

void rail_hal_lock(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
}

void rail_hal_unlock(void)
{
    xSemaphoreGive(lock);
}

void rail_hal_direction(int motor_index, int level)
{
    gpio_set_level(dir_gpio[motor_index], level);
}

void rail_hal_start(int axis, uint32_t hz)
{
    pulse_t *pulse = &pulses[axis];
    pulse->level = 0;
    pulse->high = 0;
    pulse->half_us = pulse->applied_us = half_period(hz);
    esp_rom_delay_us(5);
    ESP_ERROR_CHECK(gptimer_set_raw_count(pulse->timer, 0));
    apply_alarm(pulse, pulse->timer);
    ESP_ERROR_CHECK(gptimer_start(pulse->timer));
}

void rail_hal_speed(int axis, uint32_t hz)
{
    pulses[axis].half_us = half_period(hz);
}

void rail_hal_abort(int axis)
{
    if (axis < 0 || axis >= RAIL_AXES || pulses[axis].timer == NULL) {
        return;
    }
    gptimer_stop(pulses[axis].timer);
}

void rail_hal_enable(bool on)
{
    gpio_set_level(MOTOR_EN_GPIO, on ? 0 : 1);
}

static void tick(void *arg)
{
    (void)arg;
    rail_motion_tick(TICK_US / 1000000.0f);
}

static void load_config(rail_config_t *config, int *lamp)
{
    nvs_handle_t handle;
    rail_config_t saved;
    size_t size = sizeof(saved);
    int32_t pin = -1;

    rail_motion_defaults(config);
    // 2026-11-30 17:10 (+07): cấu hình bản trước ngắn hơn (chưa có vùng an toàn) vẫn được đọc.
    saved = *config;
    *lamp = -1;
    if (nvs_open("rail", NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    if (nvs_get_blob(handle, "motion", &saved, &size) == ESP_OK
            && (size == sizeof(saved) || size == offsetof(rail_config_t, safe_mm))) {
        *config = saved;
        /* 40/200 = 8 vi bước (đi nửa quãng). 320 = lần nhầm vít 5 mm. */
        if (config->spm[RAIL_X] == 40.0f || config->spm[RAIL_X] == 320.0f) {
            config->spm[RAIL_X] = 80.0f;
        }
        if (config->spm[RAIL_Z] == 200.0f) {
            config->spm[RAIL_Z] = 400.0f;
        }
    }
    if (nvs_get_i32(handle, "lamp", &pin) == ESP_OK) {
        *lamp = (int)pin;
    }
    nvs_close(handle);
}

void rail_hw_save(void)
{
    rail_config_t config;
    nvs_handle_t handle;
    rail_motion_get_config(&config);
    if (nvs_open("rail", NVS_READWRITE, &handle) != ESP_OK) {
        ESP_LOGE(TAG, "khong luu duoc cau hinh");
        return;
    }
    nvs_set_blob(handle, "motion", &config, sizeof(config));
    nvs_set_i32(handle, "lamp", lamp_gpio);
    nvs_set_u8(handle, "limits", limits_enabled ? 1 : 0);
    nvs_commit(handle);
    nvs_close(handle);
}

static bool pin_taken(int pin)
{
    if (pin == MOTOR_EN_GPIO || pin == 7 || pin == 8 || (pin >= 14 && pin <= 19) || pin == 54
        || pin == LIMIT_LEFT_GPIO || pin == LIMIT_RIGHT_GPIO || pin == LIMIT_BOTTOM_GPIO || pin == LIMIT_TOP_GPIO) {
        return true;
    }
    for (int i = 0; i < RAIL_MOTORS; i++) {
        if (pin == step_gpio[i] || pin == dir_gpio[i]) {
            return true;
        }
    }
    return false;
}

bool rail_lamp_pin(int pin)
{
    if (pin != -1 && (!GPIO_IS_VALID_OUTPUT_GPIO(pin) || pin_taken(pin) || rail_tmc_uses_pin(pin))) {
        return false;
    }
    if (lamp_gpio >= 0) {
        gpio_set_level(lamp_gpio, 0);
        gpio_reset_pin(lamp_gpio);
    }
    lamp_gpio = pin;
    lamp_on = false;
    if (pin >= 0) {
        gpio_reset_pin(pin);
        gpio_set_direction(pin, GPIO_MODE_OUTPUT);
        gpio_set_level(pin, 0);
    }
    return true;
}

// 2026-11-30 22:43 (+07): loại thêm chân đèn, chân USB và chân khởi động/cáp nạp của ESP32-P4 (24, 25, 34..38).
bool rail_pin_free(int pin)
{
    return GPIO_IS_VALID_OUTPUT_GPIO(pin) && !pin_taken(pin) && pin != lamp_gpio
           && pin != 24 && pin != 25 && !(pin >= 34 && pin <= 38);
}

int rail_lamp_gpio(void)
{
    return lamp_gpio;
}

void rail_lamp(bool on)
{
    lamp_on = on;
    if (lamp_gpio >= 0) {
        gpio_set_level(lamp_gpio, on ? 1 : 0);
    }
}

bool rail_lamp_is_on(void)
{
    return lamp_on;
}

bool rail_hw_set_limits_enabled(bool on)
{
    if (on) {
        for (int i = 0; i < 4; i++) {
            if (rail_tmc_uses_pin(limit_gpio[i]) || lamp_gpio == limit_gpio[i]) {
                return false;
            }
        }
        if (rail_hal_limit_state()) {
            return false; /* dây hở hoặc đang chạm biên: không cho bật rồi chạy */
        }
        if (!rail_motion_limit_rearm()) {
            return false; /* chỉ tái kích hoạt khi ray đứng yên, mọi công tắc đã đóng */
        }
    }
    limits_enabled = on;
    rail_hw_save();
    return true;
}

/* Gọi sau nvs_flash_init. */
void rail_hw_start(void)
{
    uint64_t mask = 1ULL << MOTOR_EN_GPIO;
    for (int i = 0; i < RAIL_MOTORS; i++) {
        mask |= (1ULL << step_gpio[i]) | (1ULL << dir_gpio[i]);
    }
    gpio_config_t io = { .pin_bit_mask = mask, .mode = GPIO_MODE_OUTPUT };
    gptimer_config_t timer = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = TIMER_HZ,
    };
    gptimer_event_callbacks_t callbacks = { .on_alarm = step_isr };
    rail_config_t config;
    int lamp;

    ESP_ERROR_CHECK(gpio_config(&io));
    uint64_t limit_mask = 0;
    for (int i = 0; i < 4; i++) {
        limit_mask |= 1ULL << limit_gpio[i];
    }
    gpio_config_t limit_io = {
        .pin_bit_mask = limit_mask, .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&limit_io));
    // Reject short glitches at the GPIO. The STEP ISR still stops on the first open sample.
    for (int i = 0; i < 4; i++) {
        gpio_pin_glitch_filter_config_t filter_config = { .gpio_num = limit_gpio[i] };
        gpio_glitch_filter_handle_t filter;
        ESP_ERROR_CHECK(gpio_new_pin_glitch_filter(&filter_config, &filter));
        ESP_ERROR_CHECK(gpio_glitch_filter_enable(filter));
    }
    gpio_set_level(MOTOR_EN_GPIO, 1);
    for (int i = 0; i < RAIL_MOTORS; i++) {
        gpio_set_level(step_gpio[i], 0);
        gpio_set_level(dir_gpio[i], 0);
    }
    lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(lock != NULL ? ESP_OK : ESP_ERR_NO_MEM);
    for (int axis = 0; axis < RAIL_AXES; axis++) {
        ESP_ERROR_CHECK(gptimer_new_timer(&timer, &pulses[axis].timer));
        ESP_ERROR_CHECK(gptimer_register_event_callbacks(pulses[axis].timer, &callbacks,
                                                         (void *)(intptr_t)axis));
        ESP_ERROR_CHECK(gptimer_enable(pulses[axis].timer));
    }
    load_config(&config, &lamp);
    nvs_handle_t limit_nvs;
    uint8_t saved_limits = 0;
    if (nvs_open("rail", NVS_READONLY, &limit_nvs) == ESP_OK) {
        nvs_get_u8(limit_nvs, "limits", &saved_limits);
        nvs_close(limit_nvs);
    }
    limits_enabled = saved_limits == 1;
    if (limits_enabled && rail_hal_limit_state()) {
        ESP_LOGW(TAG, "NC limit switch open at startup: motion is blocked");
    }
    rail_motion_init(&config);
    rail_lamp_pin(lamp);

    esp_timer_create_args_t periodic = { .callback = tick, .name = "rail_tick" };
    esp_timer_handle_t handle;
    ESP_ERROR_CHECK(esp_timer_create(&periodic, &handle));
    ESP_ERROR_CHECK(esp_timer_start_periodic(handle, TICK_US));
    ESP_LOGI(TAG, "idle, EN GPIO%d off", MOTOR_EN_GPIO);
}
