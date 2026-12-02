#pragma once

/* 2026-11-30 22:43 (+07): khung tin UART của TMC2209 (theo tài liệu hãng). Không phụ thuộc ESP-IDF để thử được trên máy tính. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TMC_WRITE_SIZE 8
#define TMC_READ_SIZE  4

uint8_t tmc_crc(const uint8_t *data, size_t length);
void tmc_write_frame(uint8_t out[TMC_WRITE_SIZE], uint8_t address, uint8_t reg, uint32_t value);
void tmc_read_frame(uint8_t out[TMC_READ_SIZE], uint8_t address, uint8_t reg);
/* Tìm khung trả lời của thanh ghi reg trong dữ liệu nhận được (có thể lẫn tiếng vọng của lệnh vừa gửi). */
bool tmc_parse_reply(const uint8_t *data, size_t length, uint8_t reg, uint32_t *value);
