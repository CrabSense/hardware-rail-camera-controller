#pragma once

/*
 * 2026-11-29 20:50 (+07): di chuyển theo mm cho khung ray: gốc đặt bằng lệnh (chưa có công tắc
 * hành trình), giới hạn mềm, tăng giảm tốc, hai động cơ đứng chạy cùng một nhịp.
 * Tệp này không phụ thuộc ESP-IDF để thử được trên máy tính.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RAIL_AXES        2
#define RAIL_X           0
#define RAIL_Z           1
#define RAIL_MOTORS      3
#define RAIL_ID_SIZE     48
#define RAIL_MIN_HZ      50
#define RAIL_MAX_HZ      8000
#define RAIL_START_HZ    200

typedef struct {
    float spm[RAIL_AXES];        /* số bước trên một mm */
    bool invert[RAIL_MOTORS];    /* đảo chiều từng động cơ */
    float accel;                 /* mm/s2 */
    float max_mm[RAIL_AXES];     /* hành trình tối đa, máy chủ gửi kèm lệnh */
    float jog_max;               /* quãng đường tối đa mỗi lệnh khi chưa đặt gốc */
    float speed;                 /* mm/s khi lệnh không ghi tốc độ */
    bool hold;                   /* giữ lực động cơ khi đứng yên và đã đặt gốc */
    /* 2026-11-30 17:10 (+07): khóa vùng an toàn, chỉ đặt qua cáp USB, 0 là chưa khóa. Lệnh qua mạng
     * không nới được. Phải nằm cuối cấu trúc để còn đọc được cấu hình đã lưu của bản trước. */
    float safe_mm[RAIL_AXES];
} rail_config_t;

typedef struct {
    bool moving;
    bool homed;
    float x;
    float z;
    char last_id[RAIL_ID_SIZE];
    char result[8];              /* "", "done", "stopped", "error" */
    char error[16];
    bool motor_on[RAIL_MOTORS];
} rail_status_t;

void rail_motion_defaults(rail_config_t *config);
void rail_motion_init(const rail_config_t *config);
void rail_motion_get_config(rail_config_t *config);
/* Đổi chiều quay làm mất gốc. Trả "busy" khi đang chạy. */
const char *rail_motion_set_config(const rail_config_t *config);

/*
 * Các lệnh trả NULL khi nhận, ngược lại trả mã lỗi:
 * "busy", "no_origin", "limit", "bad_request".
 * speed, max_x, max_z <= 0 thì dùng giá trị trong cấu hình.
 * Lệnh trùng mã với lệnh vừa nhận không làm khung chạy thêm.
 */
const char *rail_motion_move(const char *id, float x, float z, float speed, float max_x, float max_z);
const char *rail_motion_home(const char *id, float speed);
const char *rail_motion_jog(const char *id, int axis, float distance, float speed, float max_x, float max_z);
const char *rail_motion_set_zero(void);
/* 2026-11-30 17:03 (+07): dừng nếu đang chạy và bỏ gốc. Dùng khi mất Wi-Fi, mất mạng hoặc lỗi:
 * vị trí đang đếm không còn đáng tin vì cụm camera có thể đã bị di chuyển bằng tay. */
void rail_motion_forget_zero(void);
/* why = NULL: dừng theo lệnh. Ngược lại lượt chạy kết thúc với lỗi why. */
void rail_motion_stop(const char *why);

/* Chạy thử một động cơ (1..3): direction 1, -1 hoặc 0 để dừng. Chạy thử làm mất gốc. */
const char *rail_motion_motor(int motor, int direction);
void rail_motion_motor_hz(int motor, int hz);

void rail_motion_status(rail_status_t *status);

/* Gọi đều đặn để tăng giảm tốc và tắt/giữ lực động cơ. */
void rail_motion_tick(float seconds);

/* Gọi từ ngắt: các động cơ đang nhận xung của một trục (bit 0 = động cơ 1). */
unsigned rail_motion_mask(int axis);
/* Gọi từ ngắt sau mỗi xung. false: trục đã tới đích, dừng bộ định thời. */
bool rail_motion_step(int axis);
/* Gọi từ ngắt sau khi bộ định thời đã dừng. */
void rail_motion_finished(int axis);

/* Phần cứng. Bản trên mạch nằm ở rail_hw.c, bản giả nằm ở bài thử. */
void rail_hal_lock(void);
void rail_hal_unlock(void);
void rail_hal_direction(int motor_index, int level);
void rail_hal_start(int axis, uint32_t hz);
void rail_hal_speed(int axis, uint32_t hz);
void rail_hal_enable(bool on);
