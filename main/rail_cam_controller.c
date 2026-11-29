#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rail_net.h"

#define MOTOR_COUNT    3
#define MOTOR_EN_GPIO  32
#define MOTOR_STEP_HZ  1600

static const char *TAG = "rail";

typedef struct {
    int step_gpio;
    int dir_gpio;
    int hz;
    int level;
    bool on;
    gptimer_handle_t timer;
} motor_t;

static motor_t motors[MOTOR_COUNT] = {
    { .step_gpio = 1,  .dir_gpio = 2,  .hz = MOTOR_STEP_HZ },
    { .step_gpio = 3,  .dir_gpio = 4,  .hz = MOTOR_STEP_HZ },
    { .step_gpio = 5,  .dir_gpio = 20, .hz = MOTOR_STEP_HZ },
};

static bool IRAM_ATTR step_isr(gptimer_handle_t timer, const gptimer_alarm_event_data_t *event, void *arg)
{
    motor_t *motor = arg;
    (void)timer;
    (void)event;
    motor->level ^= 1;
    gpio_set_level(motor->step_gpio, motor->level);
    return false;
}

static void motor_apply_hz(motor_t *motor)
{
    gptimer_alarm_config_t alarm = {
        .reload_count = 0,
        .alarm_count = 1000000 / (motor->hz * 2),
        .flags.auto_reload_on_alarm = true,
    };
    bool was_on = motor->on;
    if (was_on) {
        ESP_ERROR_CHECK(gptimer_stop(motor->timer));
    }
    ESP_ERROR_CHECK(gptimer_set_alarm_action(motor->timer, &alarm));
    if (was_on) {
        ESP_ERROR_CHECK(gptimer_start(motor->timer));
    }
}

static void motor_en_update(void)
{
    bool any = false;
    for (int i = 0; i < MOTOR_COUNT; i++) {
        any = any || motors[i].on;
    }
    gpio_set_level(MOTOR_EN_GPIO, any ? 0 : 1);
}

static void motor_steps(motor_t *motor, bool on)
{
    if (on && !motor->on) {
        ESP_ERROR_CHECK(gptimer_set_raw_count(motor->timer, 0));
        ESP_ERROR_CHECK(gptimer_start(motor->timer));
        motor->on = true;
    } else if (!on && motor->on) {
        ESP_ERROR_CHECK(gptimer_stop(motor->timer));
        motor->level = 0;
        gpio_set_level(motor->step_gpio, 0);
        motor->on = false;
    }
    motor_en_update();
}

static void motor_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << 1) | (1ULL << 2) | (1ULL << 3) | (1ULL << 4) |
                        (1ULL << 5) | (1ULL << 20) | (1ULL << MOTOR_EN_GPIO),
        .mode = GPIO_MODE_OUTPUT,
    };
    gptimer_config_t cfg = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000,
    };
    gptimer_event_callbacks_t cbs = { .on_alarm = step_isr };

    ESP_ERROR_CHECK(gpio_config(&io));
    gpio_set_level(MOTOR_EN_GPIO, 1);
    for (int i = 0; i < MOTOR_COUNT; i++) {
        gpio_set_level(motors[i].step_gpio, 0);
        gpio_set_level(motors[i].dir_gpio, 0);
        ESP_ERROR_CHECK(gptimer_new_timer(&cfg, &motors[i].timer));
        ESP_ERROR_CHECK(gptimer_register_event_callbacks(motors[i].timer, &cbs, &motors[i]));
        ESP_ERROR_CHECK(gptimer_enable(motors[i].timer));
        motor_apply_hz(&motors[i]);
    }
    ESP_LOGI(TAG, "idle, EN GPIO%d off", MOTOR_EN_GPIO);
}

static void motor_run(int index, bool forward)
{
    motor_t *motor = &motors[index];
    motor_steps(motor, false);
    gpio_set_level(motor->dir_gpio, forward ? 0 : 1);
    esp_rom_delay_us(5);
    motor_steps(motor, true);
    ESP_LOGI(TAG, "motor %d %s %d step/s", index + 1, forward ? "fwd" : "rev", motor->hz);
}

static void print_status(void)
{
    printf("en %s\n", gpio_get_level(MOTOR_EN_GPIO) ? "off" : "on");
    for (int i = 0; i < MOTOR_COUNT; i++) {
        printf("%d %s %d\n", i + 1, motors[i].on ? "run" : "stop", motors[i].hz);
    }
}

int motor_running(int motor_number)
{
    int index = motor_number - 1;
    if (index < 0 || index >= MOTOR_COUNT) {
        return 0;
    }
    return motors[index].on ? 1 : 0;
}

bool motor_exec(int motor_number, const char *cmd, int hz)
{
    int index = motor_number - 1;
    if (index < 0 || index >= MOTOR_COUNT || cmd == NULL) {
        return false;
    }
    if (strcmp(cmd, "hz") == 0) {
        if (hz < 50) {
            hz = 50;
        } else if (hz > 8000) {
            hz = 8000;
        }
        motors[index].hz = hz;
        motor_apply_hz(&motors[index]);
        return true;
    }
    if (strcmp(cmd, "fwd") == 0) {
        motor_run(index, true);
        return true;
    }
    if (strcmp(cmd, "rev") == 0) {
        motor_run(index, false);
        return true;
    }
    if (strcmp(cmd, "stop") == 0) {
        motor_steps(&motors[index], false);
        ESP_LOGI(TAG, "motor %d stop", motor_number);
        return true;
    }
    return false;
}

static void handle_line(char *line)
{
    int id = 0;
    char cmd[8] = {0};
    int hz = 0;
    char *bar;

    if (strcmp(line, "status") == 0) {
        print_status();
        return;
    }
    if (strncmp(line, "wifi ", 5) == 0) {
        bar = strchr(line + 5, '|');
        if (bar == NULL || bar == line + 5) {
            printf("wifi ten mang|mat khau\n");
            return;
        }
        *bar = 0;
        rail_save_wifi(line + 5, bar + 1);
        printf("da luu wifi, reset board\n");
        return;
    }
    if (strncmp(line, "kiosk ", 6) == 0) {
        rail_save_kiosk(line + 6);
        printf("da luu kiosk\n");
        return;
    }
    if (sscanf(line, "%d %7s %d", &id, cmd, &hz) < 2 || !motor_exec(id, cmd, hz)) {
        printf("lenh: <1-3> fwd|rev|stop|hz <so>\n");
    }
}

static void command_task(void *arg)
{
    char line[64];
    (void)arg;
    while (1) {
        if (fgets(line, sizeof(line), stdin) == NULL) {
            clearerr(stdin);
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] != 0) {
            handle_line(line);
        }
    }
}

void app_main(void)
{
    motor_init();
    rail_net_start();
    xTaskCreate(command_task, "cmd", 4096, NULL, 5, NULL);
}
