#pragma once

/* 2026-11-29 20:52 (+07): phần cứng của khung ray, ngoài phần chuyển động trong rail_motion.h. */

#include <stdbool.h>
#include <stdint.h>

void rail_hw_start(void);
uint32_t rail_hw_step_trace(int axis);
/* Lưu cấu hình chuyển động và chân đèn vào bộ nhớ mạch. */
void rail_hw_save(void);
/* -1 là không có đèn. false khi chân đã dùng cho việc khác. */
bool rail_lamp_pin(int pin);
/* 2026-11-30 22:43 (+07): chân còn trống để nối TMC2209 (UART, DIAG). */
bool rail_pin_free(int pin);
int rail_lamp_gpio(void);
void rail_lamp(bool on);
bool rail_lamp_is_on(void);
/* NC: COM=GND, NC=GPIO; ngắt mạch hoặc chạm công tắc đều trả 1. */
bool rail_hw_set_limits_enabled(bool on);
