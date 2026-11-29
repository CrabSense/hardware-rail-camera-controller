#pragma once

/* 2026-11-29 20:52 (+07): phần cứng của khung ray, ngoài phần chuyển động trong rail_motion.h. */

#include <stdbool.h>

void rail_hw_start(void);
/* Lưu cấu hình chuyển động và chân đèn vào bộ nhớ mạch. */
void rail_hw_save(void);
/* -1 là không có đèn. false khi chân đã dùng cho việc khác. */
bool rail_lamp_pin(int pin);
int rail_lamp_gpio(void);
void rail_lamp(bool on);
bool rail_lamp_is_on(void);
