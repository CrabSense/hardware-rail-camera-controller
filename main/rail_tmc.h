#pragma once

/*
 * 2026-11-30 22:43 (+07): cấu hình ba TMC2209 qua UART một dây và đọc chân DIAG để phát hiện kẹt (StallGuard4).
 * Chưa khai chân thì phần này không làm gì, driver chạy theo chân MS1, MS2 như trước.
 * Đã khai chân: địa chỉ driver 1, 2, 3 là 0, 1, 2 (MS1, MS2 chọn địa chỉ) và 8 vi bước đặt bằng thanh ghi.
 */

#include <stdbool.h>
#include <stddef.h>

void rail_tmc_start(void);
/* Các hàm đặt trả NULL khi xong, ngược lại trả câu giải thích. Giá trị được lưu vào bộ nhớ mạch. */
const char *rail_tmc_set_pins(int tx, int rx, const int diag[3]);
const char *rail_tmc_remove_pins(void);
const char *rail_tmc_set_threshold(int motor, int value);
const char *rail_tmc_set_enabled(bool on);
/* Cấu hình lại cả ba driver. Trả bit của các động cơ KHÔNG trả lời (0 là tốt cả). */
unsigned rail_tmc_configure(void);
bool rail_tmc_has_pins(void);
bool rail_tmc_uses_pin(int pin);
/* Tải đo được của một động cơ (SG_RESULT, càng thấp càng nặng), -1 khi không đọc được. */
int rail_tmc_load(int motor_index);
/* true: tạm không dừng khi báo kẹt (để đo). false: trở lại theo cấu hình. */
void rail_tmc_measuring(bool on);
void rail_tmc_describe(char *out, size_t out_len);
