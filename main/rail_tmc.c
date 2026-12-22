/* 2026-11-30 22:43 (+07): xem rail_tmc.h. Số thanh ghi và ý nghĩa bit theo tài liệu TMC2209. */
#include "rail_tmc.h"

#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "rail_hw.h"
#include "rail_motion.h"
#include "rail_tmc_frame.h"

#define TMC_UART        UART_NUM_1
#define TMC_BAUD        115200
#define REG_GCONF       0x00
#define REG_IFCNT       0x02
#define REG_IHOLD_IRUN  0x10
#define REG_TCOOLTHRS   0x14
#define REG_SGTHRS      0x40
#define REG_SG_RESULT   0x41
#define REG_CHOPCONF    0x6C
/* I_scale_analog (giữ dòng chỉnh bằng biến trở), pdn_disable, mstep_reg_select, multistep_filt;
 * bit en_SpreadCycle để 0 vì StallGuard4 chỉ chạy ở StealthChop. */
#define GCONF_VALUE     0x000001C1u
/* IHOLD 16 (đứng yên còn khoảng nửa dòng), IRUN 31, IHOLDDELAY 8. */
#define CURRENT_VALUE   0x00081F10u
/* Giá trị mặc định của hãng, MRES = 5 (8 vi bước). */
#define CHOPCONF_VALUE  0x15000053u
#define TCOOL_VALUE     0x000FFFFFu
#define WRITES          5
/* Dưới tốc độ này StallGuard4 đo không tin được: khoảng 8 % tốc độ tối đa. */
#define STALL_MIN_HZ    600

typedef struct {
    uint8_t on;
    int8_t tx;
    int8_t rx;
    int8_t diag[RAIL_MOTORS];
    uint8_t threshold[RAIL_MOTORS];
} stall_config_t;

static const char *TAG = "rail_tmc";
static stall_config_t cfg = { .on = 0, .tx = -1, .rx = -1, .diag = { -1, -1, -1 } };
static SemaphoreHandle_t bus;
static bool uart_ready;
static volatile unsigned fired;

static void IRAM_ATTR on_diag(void *arg)
{
    __atomic_fetch_or(&fired, 1u << (intptr_t)arg, __ATOMIC_RELAXED);
}

unsigned rail_hal_stalls(void)
{
    return __atomic_exchange_n(&fired, 0, __ATOMIC_RELAXED);
}

bool rail_tmc_has_pins(void)
{
    return cfg.tx >= 0;
}

bool rail_tmc_uses_pin(int pin)
{
    if (pin < 0 || !rail_tmc_has_pins()) {
        return false;
    }
    return pin == cfg.tx || pin == cfg.rx || pin == cfg.diag[0] || pin == cfg.diag[1] || pin == cfg.diag[2];
}

static void save(void)
{
    nvs_handle_t handle;
    if (nvs_open("rail", NVS_READWRITE, &handle) != ESP_OK) {
        ESP_LOGE(TAG, "khong luu duoc cau hinh");
        return;
    }
    nvs_set_blob(handle, "stall", &cfg, sizeof(cfg));
    nvs_commit(handle);
    nvs_close(handle);
}

/* Phải đang giữ bus. */
static bool read_register(uint8_t address, uint8_t reg, uint32_t *value)
{
    uint8_t request[TMC_READ_SIZE];
    uint8_t answer[24];

    tmc_read_frame(request, address, reg);
    uart_flush_input(TMC_UART);
    uart_write_bytes(TMC_UART, request, sizeof(request));
    /* Một dây: nhận lại 4 byte vừa gửi rồi tới 8 byte trả lời. */
    int got = uart_read_bytes(TMC_UART, answer, TMC_READ_SIZE + 8, pdMS_TO_TICKS(20));
    return got > 0 && tmc_parse_reply(answer, (size_t)got, reg, value);
}

/* Phải đang giữ bus. */
static void write_register(uint8_t address, uint8_t reg, uint32_t value)
{
    uint8_t frame[TMC_WRITE_SIZE];
    tmc_write_frame(frame, address, reg, value);
    uart_write_bytes(TMC_UART, frame, sizeof(frame));
    uart_wait_tx_done(TMC_UART, pdMS_TO_TICKS(20));
    esp_rom_delay_us(200);
}

/* IFCNT tăng đúng bằng số lần ghi thành công. Phải đang giữ bus. */
static bool configure_one(int motor_index)
{
    uint8_t address = (uint8_t)motor_index;
    uint32_t before = 0;
    uint32_t after = 0;

    if (!read_register(address, REG_IFCNT, &before)) {
        return false;
    }
    write_register(address, REG_GCONF, GCONF_VALUE);
    write_register(address, REG_IHOLD_IRUN, CURRENT_VALUE);
    write_register(address, REG_CHOPCONF, CHOPCONF_VALUE);
    write_register(address, REG_TCOOLTHRS, TCOOL_VALUE);
    write_register(address, REG_SGTHRS, cfg.threshold[motor_index]);
    return read_register(address, REG_IFCNT, &after) && ((after - before) & 0xFF) == WRITES;
}

unsigned rail_tmc_configure(void)
{
    unsigned missing = 0;
    if (!rail_tmc_has_pins() || !uart_ready) {
        return rail_tmc_has_pins() ? 0x7u : 0;
    }
    xSemaphoreTake(bus, portMAX_DELAY);
    for (int i = 0; i < RAIL_MOTORS; i++) {
        if (!configure_one(i) && !configure_one(i)) {
            missing |= 1u << i;
        }
    }
    xSemaphoreGive(bus);
    return missing;
}

/* Driver mất cấu hình khi mất nguồn động cơ, nên cấu hình lại trước mỗi lượt chạy. */
bool rail_hal_drivers_ready(void)
{
    unsigned missing = rail_tmc_configure();
    if (missing != 0) {
        ESP_LOGW(TAG, "TMC2209 khong tra loi, dong co (bit) 0x%x", missing);
    }
    return missing == 0;
}

int rail_hal_load(int motor_index)
{
    return rail_tmc_load(motor_index);
}

int rail_tmc_load(int motor_index)
{
    uint32_t value = 0;
    if (!rail_tmc_has_pins() || !uart_ready || motor_index < 0 || motor_index >= RAIL_MOTORS) {
        return -1;
    }
    xSemaphoreTake(bus, portMAX_DELAY);
    bool ok = read_register((uint8_t)motor_index, REG_SG_RESULT, &value);
    xSemaphoreGive(bus);
    return ok ? (int)(value & 0x3FF) : -1;
}

static void apply_action(void)
{
    rail_motion_set_stall(cfg.on != 0 && rail_tmc_has_pins(), STALL_MIN_HZ);
}

void rail_tmc_measuring(bool on)
{
    if (on) {
        rail_motion_set_stall(false, STALL_MIN_HZ);
    } else {
        apply_action();
    }
}

static void detach_diag(void)
{
    for (int i = 0; i < RAIL_MOTORS; i++) {
        if (cfg.diag[i] >= 0) {
            gpio_isr_handler_remove(cfg.diag[i]);
            gpio_reset_pin(cfg.diag[i]);
        }
    }
}

static bool attach(void)
{
    uart_config_t port = {
        .baud_rate = TMC_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    if (!uart_ready) {
        if (uart_driver_install(TMC_UART, 256, 0, 0, NULL, 0) != ESP_OK) {
            return false;
        }
        uart_ready = true;
    }
    if (uart_param_config(TMC_UART, &port) != ESP_OK
            || uart_set_pin(TMC_UART, cfg.tx, cfg.rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        return false;
    }
    esp_err_t service = gpio_install_isr_service(0);
    if (service != ESP_OK && service != ESP_ERR_INVALID_STATE) {
        return false;
    }
    for (int i = 0; i < RAIL_MOTORS; i++) {
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << cfg.diag[i],
            .mode = GPIO_MODE_INPUT,
            .pull_down_en = GPIO_PULLDOWN_ENABLE,
            .intr_type = GPIO_INTR_POSEDGE,
        };
        if (gpio_config(&io) != ESP_OK
                || gpio_isr_handler_add(cfg.diag[i], on_diag, (void *)(intptr_t)i) != ESP_OK) {
            return false;
        }
    }
    return true;
}

static bool pins_usable(const int pins[], int count)
{
    for (int i = 0; i < count; i++) {
        if (!rail_pin_free(pins[i])) {
            return false;
        }
        for (int j = 0; j < i; j++) {
            if (pins[i] == pins[j]) {
                return false;
            }
        }
    }
    return true;
}

const char *rail_tmc_set_pins(int tx, int rx, const int diag[3])
{
    int pins[2 + RAIL_MOTORS] = { tx, rx, diag[0], diag[1], diag[2] };
    rail_status_t status;

    rail_motion_status(&status);
    if (status.moving) {
        return "dang chay, go stop truoc";
    }
    cfg.on = 0;
    apply_action();
    /* giữ bus để lệnh chạy từ mạng không dùng UART lúc đang đổi chân */
    xSemaphoreTake(bus, portMAX_DELAY);
    stall_config_t old = cfg;
    if (rail_tmc_has_pins()) {
        detach_diag();
    }
    cfg.tx = -1;
    if (!pins_usable(pins, 2 + RAIL_MOTORS)) {
        cfg = old;
        if (rail_tmc_has_pins()) {
            attach();
        }
        xSemaphoreGive(bus);
        return "chan trung nhau hoac dang dung cho viec khac";
    }
    cfg.tx = (int8_t)tx;
    cfg.rx = (int8_t)rx;
    for (int i = 0; i < RAIL_MOTORS; i++) {
        cfg.diag[i] = (int8_t)diag[i];
    }
    bool ok = attach();
    if (ok) {
        save();
    } else {
        detach_diag();
        cfg.tx = -1;
    }
    xSemaphoreGive(bus);
    return ok ? NULL : "khong mo duoc UART hoac chan DIAG";
}

const char *rail_tmc_remove_pins(void)
{
    rail_status_t status;
    rail_motion_status(&status);
    if (status.moving) {
        return "dang chay, go stop truoc";
    }
    cfg.on = 0;
    apply_action();
    xSemaphoreTake(bus, portMAX_DELAY);
    if (rail_tmc_has_pins()) {
        detach_diag();
    }
    cfg.tx = cfg.rx = -1;
    save();
    xSemaphoreGive(bus);
    return NULL;
}

const char *rail_tmc_set_threshold(int motor, int value)
{
    if (motor < 1 || motor > RAIL_MOTORS || value < 0 || value > 255) {
        return "dong co 1..3, nguong 0..255";
    }
    cfg.threshold[motor - 1] = (uint8_t)value;
    if (value == 0) {
        cfg.on = 0;
        apply_action();
    }
    save();
    return NULL;
}

const char *rail_tmc_set_enabled(bool on)
{
    if (on) {
        if (!rail_tmc_has_pins()) {
            return "chua khai chan (stallpins TX RX DIAG1 DIAG2 DIAG3)";
        }
        for (int i = 0; i < RAIL_MOTORS; i++) {
            if (cfg.threshold[i] == 0) {
                return "chua dat nguong du ba dong co (sgtest, stallthr)";
            }
        }
        if (rail_tmc_configure() != 0) {
            return "co driver khong tra loi (stall check)";
        }
    }
    cfg.on = on ? 1 : 0;
    apply_action();
    save();
    return NULL;
}

void rail_tmc_describe(char *out, size_t out_len)
{
    if (!rail_tmc_has_pins()) {
        snprintf(out, out_len, "phat hien ket: chua khai chan");
        return;
    }
    snprintf(out, out_len, "phat hien ket: %s, uart %d %d, diag %d %d %d, nguong %d %d %d",
             cfg.on ? "BAT" : "tat", cfg.tx, cfg.rx, cfg.diag[0], cfg.diag[1], cfg.diag[2],
             cfg.threshold[0], cfg.threshold[1], cfg.threshold[2]);
}

/* Gọi sau rail_hw_start. */
void rail_tmc_start(void)
{
    nvs_handle_t handle;
    stall_config_t saved;
    size_t size = sizeof(saved);

    bus = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(bus != NULL ? ESP_OK : ESP_ERR_NO_MEM);
    if (nvs_open("rail", NVS_READONLY, &handle) == ESP_OK) {
        if (nvs_get_blob(handle, "stall", &saved, &size) == ESP_OK && size == sizeof(saved)) {
            cfg = saved;
        }
        nvs_close(handle);
    }
    if (rail_tmc_has_pins()) {
        int pins[2 + RAIL_MOTORS] = { cfg.tx, cfg.rx, cfg.diag[0], cfg.diag[1], cfg.diag[2] };
        if (!pins_usable(pins, 2 + RAIL_MOTORS)) {
            ESP_LOGE(TAG, "saved TMC pins conflict with reserved limit switch inputs; TMC disabled");
            cfg.tx = -1;
            cfg.on = 0;
        } else if (!attach()) {
            ESP_LOGE(TAG, "khong mo duoc UART hoac chan DIAG");
        } else if (rail_tmc_configure() != 0) {
            ESP_LOGW(TAG, "driver chua tra loi (nguon dong co da bat chua?)");
        }
    }
    apply_action();
}
