/*
 * 2026-11-30 22:44 (+07): thử khung tin UART của TMC2209 trên máy tính.
 *   gcc -Wall -Wextra -Imain test/test_rail_tmc.c main/rail_tmc_frame.c -o /tmp/tmc_test && /tmp/tmc_test
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "rail_tmc_frame.h"

int main(void)
{
    uint8_t read[TMC_READ_SIZE];
    uint8_t write[TMC_WRITE_SIZE];
    uint32_t value = 0;

    /* khung đọc GCONF và IOIN của driver địa chỉ 0: mã kiểm tra đã biết trước */
    tmc_read_frame(read, 0, 0x00);
    assert(read[0] == 0x05 && read[1] == 0 && read[2] == 0 && read[3] == 0x48);
    tmc_read_frame(read, 0, 0x06);
    assert(read[3] == 0x6F);

    tmc_write_frame(write, 2, 0x40, 0x01020304);
    assert(write[1] == 2 && write[2] == 0xC0);
    assert(write[3] == 1 && write[4] == 2 && write[5] == 3 && write[6] == 4);
    assert(write[7] == tmc_crc(write, 7));

    /* trả lời nằm sau tiếng vọng của lệnh vừa gửi */
    uint8_t line[12];
    tmc_read_frame(line, 1, 0x41);
    uint8_t reply[8] = { 0x05, 0xFF, 0x41, 0, 0, 0x01, 0x2C, 0 };
    reply[7] = tmc_crc(reply, 7);
    memcpy(line + 4, reply, 8);
    assert(tmc_parse_reply(line, sizeof(line), 0x41, &value) && value == 300);
    assert(!tmc_parse_reply(line, sizeof(line), 0x02, &value));
    assert(!tmc_parse_reply(line, 11, 0x41, &value));
    line[10] ^= 1;
    assert(!tmc_parse_reply(line, sizeof(line), 0x41, &value));

    puts("rail tmc OK");
    return 0;
}
