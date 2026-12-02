#pragma once

/* 2026-11-29 20:52 (+07): camera OV5647 cắm cổng MIPI CSI của ESP32-P4, trả ảnh JPEG. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

void rail_camera_start(void);
bool rail_camera_ready(void);
/* Chụp một khung hình mới sau thời điểm gọi. Phải gọi rail_camera_release sau khi dùng ảnh. */
esp_err_t rail_camera_capture(const uint8_t **jpeg, size_t *size);
void rail_camera_release(void);
