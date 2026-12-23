/*
 * 2026-11-29 20:59 (+07): khởi động mạch khung ray và nhận lệnh gõ qua cáp USB.
 * Chuyển động ở rail_motion.c, phần cứng ở rail_hw.c, camera ở rail_camera.c, mạng ở rail_net.c.
 * 2026-11-30 22:43 (+07): lệnh chỉnh tay (manual) và phát hiện kẹt TMC2209 (stall, stallpins, stallthr, sgtest).
 */
#include <math.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "rail_camera.h"
#include "rail_hw.h"
#include "rail_motion.h"
#include "rail_net.h"
#include "rail_tmc.h"

#define WORDS 6
#define HOTSPOT_COMMAND "wifi-hotspot "
#define HOTSPOT_PREFIX_LEN (sizeof(HOTSPOT_COMMAND) - 1)

static const char *HELP =
    "status                     xem trang thai va cau hinh\n"
    "setzero                    dat goc tai vi tri hien tai\n"
    "move X Z                   di toi vi tri (mm)\n"
    "jog x|z D                  di them D mm (am la lui)\n"
    "home                       ve goc\n"
    "stop                       dung\n"
    "1|2|3 fwd|rev|stop         chay thu mot dong co (mat goc)\n"
    "1|2|3 hz N                 toc do chay thu (xung/giay)\n"
    "dir 1|2|3 0|1              1 = dao chieu dong co\n"
    "spm x|z N                  so xung cho 1 mm\n"
    "cal x|z LENH DO_DUOC       hieu chinh spm: da lenh LENH mm, do duoc DO_DUOC mm\n"
    "speed N | accel N          toc do mm/s, tang toc mm/s2\n"
    "max X Z                    hanh trinh toi da (mm)\n"
    "zone X Z | zone off        khoa vung an toan: tu goc den X, Z; lenh qua mang khong noi duoc\n"
    "jogmax N                   quang duong toi da moi lan jog (mm), mac dinh 1000\n"
    "hold 0|1                   giu luc dong co khi dung yen\n"
    "manual on|off              chinh tay: nha luc de day bang tay (mat goc)\n"
    "limits on|off              bat/tat bao ve NC GPIO33/45/46/47\n"
    "stallpins TX RX D1 D2 D3   chan UART va DIAG noi toi 3 TMC2209\n"
    "stallpins off              bo noi UART (tra MS1, MS2 ve GND)\n"
    "sgtest x|z D P             chay D mm o P % va do tai de chon nguong\n"
    "stallthr 1|2|3 N           nguong ket 0..255, cao hon thi nhay hon\n"
    "stall on|off|check         bat, tat phat hien ket; kiem tra 3 driver\n"
    "lamppin N                  chan den hong ngoai (-1 = khong co)\n"
    "lamp 0|1                   tat, bat den\n"
    "capture                    chup thu mot anh\n"
    "wifi TEN|MATKHAU           luu mang, sau do bam reset\n"
    "wifi-hotspot URL|TEN|MATKHAU  luu hotspot uu tien va khoi dong lai\n"
    "kiosk http://IP:8090       dia chi kiosk\n";

static void print_status(void)
{
    char net[256];
    rail_config_t c;
    rail_status_t s;

    rail_net_describe(net, sizeof(net));
    rail_motion_get_config(&c);
    rail_motion_status(&s);
    printf("%s\n", net);
    printf("%s, %s, x %.2f z %.2f mm, lenh %s %s %s\n",
           s.moving ? "dang chay" : "dung", s.homed ? "da dat goc" : "CHUA DAT GOC",
           s.x, s.z, s.last_id, s.result, s.error);
    printf("dong co %d %d %d, dao chieu %d %d %d\n",
           s.motor_on[0], s.motor_on[1], s.motor_on[2], c.invert[0], c.invert[1], c.invert[2]);
    printf("cong tac NC %s, trai %d phai %d duoi %d tren %d (1=ho/cham bien)\n",
           s.limits_enabled ? "BAT" : "TAT", !!(s.limit_open & 1), !!(s.limit_open & 2),
           !!(s.limit_open & 4), !!(s.limit_open & 8));
    for (int axis = 0; axis < RAIL_AXES; axis++) {
        uint32_t duration[4], closed[4];
        for (unsigned edge = 0; edge < 4; edge++) {
            rail_motion_limit_trace(axis, edge, &duration[edge], &closed[edge]);
        }
        printf("STEP %c edges=%" PRIu32 " max_open_us=%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32
               " closed=%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 "\n",
               axis == RAIL_X ? 'X' : 'Z', rail_hw_step_trace(axis),
               duration[0], duration[1], duration[2], duration[3], closed[0], closed[1], closed[2], closed[3]);
    }
    printf("spm x %.3f z %.3f, speed %.1f, accel %.1f, max %.1f %.1f, jogmax %.1f, hold %d\n",
           c.spm[RAIL_X], c.spm[RAIL_Z], c.speed, c.accel,
           c.max_mm[RAIL_X], c.max_mm[RAIL_Z], c.jog_max, c.hold);
    if (c.safe_mm[RAIL_X] > 0 || c.safe_mm[RAIL_Z] > 0) {
        printf("vung an toan x %.1f z %.1f mm (da khoa, 0 = khong khoa truc do)\n",
               c.safe_mm[RAIL_X], c.safe_mm[RAIL_Z]);
    } else {
        printf("vung an toan: chua khoa\n");
    }
    rail_tmc_describe(net, sizeof(net));
    printf("%s%s\n", net, s.manual ? " | DANG CHINH TAY (dong co nha luc)" : "");
    printf("den chan %d %s, camera %s\n", rail_lamp_gpio(),
           rail_lamp_is_on() ? "bat" : "tat", rail_camera_ready() ? "san sang" : "KHONG CO");
}

static bool to_number(const char *text, float *out)
{
    char *end;
    if (text == NULL) {
        return false;
    }
    *out = strtof(text, &end);
    return end != text && *end == 0 && isfinite(*out);
}

static int to_axis(const char *text)
{
    if (text != NULL && strcmp(text, "x") == 0) {
        return RAIL_X;
    }
    if (text != NULL && strcmp(text, "z") == 0) {
        return RAIL_Z;
    }
    return -1;
}

static void answer(const char *error)
{
    if (error == NULL) {
        printf("ok\n");
    } else if (strcmp(error, "no_origin") == 0) {
        printf("loi: chua dat goc. Dua cum camera ve goc roi go setzero\n");
    } else if (strcmp(error, "limit") == 0) {
        printf("loi: vuot gioi han (xem max, jogmax)\n");
    } else if (strcmp(error, "manual") == 0) {
        printf("loi: dang chinh tay, go manual off hoac setzero\n");
    } else if (strcmp(error, "driver") == 0) {
        printf("loi: TMC2209 khong tra loi (kiem tra nguon dong co, day UART; go stall check)\n");
    } else if (strcmp(error, "busy") == 0) {
        printf("loi: dang chay, go stop truoc\n");
    } else if (strcmp(error, "pulse") == 0) {
        printf("loi: khong phat duoc xung STEP (timer/chan xung)\n");
    } else if (strcmp(error, "noload") == 0) {
        printf("loi: TMC khong thay tai (kiem tra day STEP/dong co)\n");
    } else {
        printf("loi: %s\n", error);
    }
}

static void save_config(const rail_config_t *config)
{
    const char *error = rail_motion_set_config(config);
    if (error == NULL) {
        rail_hw_save();
        print_status();
    } else {
        answer(error);
    }
}

static void report(const char *error)
{
    printf(error == NULL ? "ok\n" : "loi: %s\n", error);
}

// 2026-11-30 22:43 (+07): chạy thử không dừng khi kẹt, đo SG_RESULT ở quãng giữa để gợi ý ngưỡng.
static void measure_load(int axis, float distance, float percent)
{
    static int samples[RAIL_MOTORS][200];
    int count = 0;
    rail_status_t s;

    if (!rail_tmc_has_pins()) {
        printf("chua khai chan (stallpins)\n");
        return;
    }
    rail_tmc_measuring(true);
    const char *error = rail_motion_jog(NULL, axis, distance, RAIL_PERCENT(percent), 0, 0);
    if (error == NULL) {
        do {
            vTaskDelay(pdMS_TO_TICKS(30));
            for (int i = 0; i < RAIL_MOTORS && count < 200; i++) {
                samples[i][count] = rail_tmc_load(i);
            }
            if (count < 200) {
                count++;
            }
            rail_motion_status(&s);
        } while (s.moving);
    }
    rail_tmc_measuring(false);
    if (error != NULL) {
        answer(error);
        return;
    }
    for (int i = 0; i < RAIL_MOTORS; i++) {
        if ((axis == RAIL_X) != (i == 0)) {
            continue;
        }
        int low = -1;
        /* bỏ một phần tư đầu và cuối là lúc tăng, giảm tốc */
        for (int n = count / 4; n < count - count / 4; n++) {
            if (samples[i][n] >= 0 && (low < 0 || samples[i][n] < low)) {
                low = samples[i][n];
            }
        }
        if (low < 0 || count < 8) {
            printf("dong co %d: khong du so do (chay dai hon hoac kiem tra stall check)\n", i + 1);
        } else {
            printf("dong co %d: tai thap nhat %d, thu: stallthr %d %d\n", i + 1, low, i + 1, low / 4);
        }
    }
}

/* Trả false khi dòng lệnh không đúng cú pháp. */
static bool handle_setting(char *word[], int count)
{
    rail_config_t c;
    float a = 0;
    float b = 0;
    int axis;

    rail_motion_get_config(&c);
    if (strcmp(word[0], "spm") == 0 && count == 3) {
        axis = to_axis(word[1]);
        if (axis < 0 || !to_number(word[2], &a) || a < 1 || a > 20000) {
            return false;
        }
        c.spm[axis] = a;
    } else if (strcmp(word[0], "cal") == 0 && count == 4) {
        axis = to_axis(word[1]);
        if (axis < 0 || !to_number(word[2], &a) || !to_number(word[3], &b) || a == 0 || b == 0) {
            return false;
        }
        a = c.spm[axis] * fabsf(a) / fabsf(b);
        if (a < 1 || a > 20000) {
            return false;
        }
        c.spm[axis] = a;
    } else if (strcmp(word[0], "dir") == 0 && count == 3) {
        if (!to_number(word[1], &a) || !to_number(word[2], &b) || a < 1 || a > RAIL_MOTORS) {
            return false;
        }
        c.invert[(int)a - 1] = b != 0;
    } else if (strcmp(word[0], "zone") == 0 && count == 2 && strcmp(word[1], "off") == 0) {
        // 2026-11-30 17:10 (+07): khóa vùng an toàn.
        c.safe_mm[RAIL_X] = 0;
        c.safe_mm[RAIL_Z] = 0;
    } else if (strcmp(word[0], "zone") == 0 && count == 3) {
        if (!to_number(word[1], &a) || !to_number(word[2], &b) || a <= 0 || b <= 0 || a > 10000 || b > 10000) {
            return false;
        }
        c.safe_mm[RAIL_X] = a;
        c.safe_mm[RAIL_Z] = b;
    } else if (strcmp(word[0], "max") == 0 && count == 3) {
        if (!to_number(word[1], &a) || !to_number(word[2], &b) || a <= 0 || b <= 0) {
            return false;
        }
        c.max_mm[RAIL_X] = a;
        c.max_mm[RAIL_Z] = b;
    } else if (count == 2 && to_number(word[1], &a) && strcmp(word[0], "speed") == 0 && a >= 1) {
        c.speed = a;
    } else if (count == 2 && to_number(word[1], &a) && strcmp(word[0], "accel") == 0 && a >= 1) {
        c.accel = a;
    } else if (count == 2 && to_number(word[1], &a) && strcmp(word[0], "jogmax") == 0 && a > 0) {
        c.jog_max = a;
    } else if (count == 2 && to_number(word[1], &a) && strcmp(word[0], "hold") == 0) {
        c.hold = a != 0;
    } else {
        return false;
    }
    save_config(&c);
    return true;
}

static bool handle_words(char *word[], int count)
{
    float a = 0;
    float b = 0;

    if (strcmp(word[0], "help") == 0) {
        printf("%s", HELP);
    } else if (strcmp(word[0], "status") == 0) {
        print_status();
    } else if (strcmp(word[0], "setzero") == 0) {
        answer(rail_motion_set_zero());
    } else if (strcmp(word[0], "home") == 0) {
        answer(rail_motion_home(NULL, 0));
    } else if (strcmp(word[0], "stop") == 0) {
        rail_motion_stop(NULL);
        answer(NULL);
    } else if (strcmp(word[0], "move") == 0 && count == 3
               && to_number(word[1], &a) && to_number(word[2], &b)) {
        answer(rail_motion_move(NULL, a, b, 0, 0, 0));
    } else if (strcmp(word[0], "jog") == 0 && count == 3
               && to_axis(word[1]) >= 0 && to_number(word[2], &a)) {
        answer(rail_motion_jog(NULL, to_axis(word[1]), a, 0, 0, 0));
    } else if (strcmp(word[0], "manual") == 0 && count == 2
               && (strcmp(word[1], "on") == 0 || strcmp(word[1], "off") == 0)) {
        answer(rail_motion_manual(strcmp(word[1], "on") == 0));
    } else if (strcmp(word[0], "limits") == 0 && count == 2) {
        rail_status_t current;
        rail_motion_status(&current);
        if (current.moving) {
            answer("busy");
        } else if (strcmp(word[1], "on") == 0 || strcmp(word[1], "off") == 0) {
            answer(rail_hw_set_limits_enabled(strcmp(word[1], "on") == 0) ? NULL : "limit_switch_or_pin_conflict");
        } else {
            return false;
        }
    } else if (strcmp(word[0], "stallpins") == 0 && count == 2 && strcmp(word[1], "off") == 0) {
        report(rail_tmc_remove_pins());
    } else if (strcmp(word[0], "stallpins") == 0 && count == 6) {
        int pin[5];
        for (int i = 0; i < 5; i++) {
            if (!to_number(word[i + 1], &a)) {
                return false;
            }
            pin[i] = (int)a;
        }
        report(rail_tmc_set_pins(pin[0], pin[1], &pin[2]));
    } else if (strcmp(word[0], "stallthr") == 0 && count == 3
               && to_number(word[1], &a) && to_number(word[2], &b)) {
        report(rail_tmc_set_threshold((int)a, (int)b));
    } else if (strcmp(word[0], "stall") == 0 && count == 2 && strcmp(word[1], "check") == 0) {
        if (!rail_tmc_has_pins()) {
            printf("chua khai chan (stallpins)\n");
        } else {
            unsigned missing = rail_tmc_configure();
            for (int i = 0; i < RAIL_MOTORS; i++) {
                printf("driver %d: %s\n", i + 1, (missing & (1u << i)) ? "KHONG TRA LOI" : "ok");
            }
        }
    } else if (strcmp(word[0], "stall") == 0 && count == 2
               && (strcmp(word[1], "on") == 0 || strcmp(word[1], "off") == 0)) {
        report(rail_tmc_set_enabled(strcmp(word[1], "on") == 0));
    } else if (strcmp(word[0], "sgtest") == 0 && count == 4 && to_axis(word[1]) >= 0
               && to_number(word[2], &a) && to_number(word[3], &b) && b >= 1 && b <= 100) {
        measure_load(to_axis(word[1]), a, b);
    } else if (strcmp(word[0], "lamp") == 0 && count == 2 && to_number(word[1], &a)) {
        rail_lamp(a != 0);
        printf(rail_lamp_gpio() < 0 ? "chua dat chan den (lamppin N)\n" : "ok\n");
    } else if (strcmp(word[0], "lamppin") == 0 && count == 2 && to_number(word[1], &a)) {
        if (rail_lamp_pin((int)a)) {
            rail_hw_save();
            printf("ok\n");
        } else {
            printf("loi: chan nay dang dung cho viec khac\n");
        }
    } else if (strcmp(word[0], "capture") == 0) {
        const uint8_t *jpeg;
        size_t size;
        esp_err_t err = rail_camera_capture(&jpeg, &size);
        if (err == ESP_OK) {
            rail_camera_release();
            printf("chup duoc %u byte, xem anh tai http://<ip mach>/api/capture\n", (unsigned)size);
        } else {
            printf("loi camera: %s\n", esp_err_to_name(err));
        }
    } else if (count >= 2 && strlen(word[0]) == 1 && word[0][0] >= '1' && word[0][0] <= '3') {
        int motor = word[0][0] - '0';
        if (strcmp(word[1], "fwd") == 0) {
            answer(rail_motion_motor(motor, 1));
        } else if (strcmp(word[1], "rev") == 0) {
            answer(rail_motion_motor(motor, -1));
        } else if (strcmp(word[1], "stop") == 0) {
            answer(rail_motion_motor(motor, 0));
        } else if (strcmp(word[1], "hz") == 0 && count == 3 && to_number(word[2], &a)) {
            rail_motion_motor_hz(motor, (int)a);
            answer(NULL);
        } else {
            return false;
        }
    } else {
        return handle_setting(word, count);
    }
    return true;
}

static void handle_line(char *line)
{
    char *word[WORDS + 1];
    char *save = NULL;
    int count = 0;

    /* Tên mạng và mật khẩu có thể chứa dấu cách nên xử lý riêng. */
    if (strncmp(line, HOTSPOT_COMMAND, HOTSPOT_PREFIX_LEN) == 0) {
        char *kiosk = line + HOTSPOT_PREFIX_LEN;
        char *ssid = strchr(kiosk, '|');
        if (!ssid) {
            printf("hotspot-invalid\n");
            return;
        }
        *ssid++ = 0;
        char *pass = strchr(ssid, '|');
        if (!pass) {
            printf("hotspot-invalid\n");
            return;
        }
        *pass++ = 0;
        if (!kiosk[0] || !wifi_kiosk_ok(kiosk) || !ssid[0] || strlen(ssid) >= WIFI_SSID_SIZE || !wifi_pass_ok(pass)) {
            printf("hotspot-invalid\n");
            return;
        }
        rail_status_t status;
        rail_motion_status(&status);
        if (status.moving) {
            printf("hotspot-busy\n");
            return;
        }
        if (!rail_save_hotspot(ssid, pass, kiosk)) {
            printf("hotspot-save-failed\n");
            return;
        }
        printf("hotspot-saved\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(150));
        esp_restart();
        return;
    }
    if (strncmp(line, "wifi ", 5) == 0) {
        char *bar = strchr(line + 5, '|');
        if (bar == NULL || bar == line + 5) {
            printf("wifi ten mang|mat khau\n");
            return;
        }
        *bar = 0;
        rail_save_wifi(line + 5, bar + 1);
        printf("da luu wifi, bam nut reset tren mach\n");
        return;
    }
    if (strncmp(line, "kiosk ", 6) == 0) {
        rail_save_kiosk(line + 6);
        printf("da luu kiosk\n");
        return;
    }
    for (char *part = strtok_r(line, " ", &save); part != NULL && count <= WORDS;
            part = strtok_r(NULL, " ", &save)) {
        word[count++] = part;
    }
    if (count == 0) {
        return;
    }
    if (count > WORDS || !handle_words(word, count)) {
        printf("khong hieu lenh, go help\n");
    }
}

/* Đọc từng ký tự để gõ trực tiếp trong cửa sổ theo dõi cũng không bị đứt dòng. */
static void command_task(void *arg)
{
    char line[HOTSPOT_PREFIX_LEN + WIFI_KIOSK_SIZE + WIFI_SSID_SIZE + WIFI_PASS_SIZE + 2];
    size_t length = 0;
    (void)arg;

    setvbuf(stdin, NULL, _IONBF, 0);
    while (1) {
        int c = fgetc(stdin);
        if (c == EOF) {
            clearerr(stdin);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (c == '\r' || c == '\n') {
            if (length > 0) {
                printf("\n");
                line[length] = 0;
                length = 0;
                handle_line(line);
            }
        } else if (c == 8 || c == 127) {
            if (length > 0) {
                length--;
                printf("\b \b");
            }
        } else if ((unsigned char)c >= 32 && length < sizeof(line) - 1) {
            line[length++] = (char)c;
            if (length <= HOTSPOT_PREFIX_LEN || memcmp(line, HOTSPOT_COMMAND, HOTSPOT_PREFIX_LEN) != 0) {
                putchar(c);
            }
        }
        fflush(stdout);
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    rail_hw_start();
    rail_tmc_start();
    /* Lệnh gõ qua cáp chạy trước, để vẫn thử được khi camera hoặc mạng gặp lỗi. */
    xTaskCreate(command_task, "cmd", 6144, NULL, 5, NULL);
    rail_camera_start();
    rail_net_start();
    printf("go help de xem lenh\n");
}
