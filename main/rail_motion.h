#pragma once

/*
 * 2026-11-29 20:50 (+07): di chuyển theo mm cho khung ray: gốc đặt bằng lệnh (chưa có công tắc
 * hành trình), giới hạn mềm, tăng giảm tốc, hai động cơ đứng chạy cùng một nhịp.
 * 2026-12-01 10:29 (+07): đổi cả X và Z thì hai trục chạy cùng lúc theo đường thẳng tới đích.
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
#define RAIL_CORNERS_SIZE 96
#define RAIL_MIN_HZ      50
#define RAIL_MAX_HZ      8000
#define RAIL_START_HZ    200
/* 2026-11-30 22:42 (+07): tốc độ theo phần trăm. Đối số speed: > 0 là mm/s, 0 là dùng cấu hình,
 * RAIL_PERCENT(p) là p % tốc độ tối đa của từng trục (100 % = RAIL_MAX_HZ xung/giây). */
#define RAIL_PERCENT(p)  (-(float)(p))
/* 2026-11-30 22:42 (+07): bỏ qua tín hiệu kẹt trong số bước đầu tiên của mỗi lượt (đang lấy đà). */
#define RAIL_STALL_SKIP  320
/* 2026-12-01 11:05 (+07): tắt phát hiện "không tải". SG_RESULT của TMC2209 tối đa 510 nên ngưỡng đang đặt (900)
 * không bao giờ tới, mà việc đọc UART cả ba driver ở mỗi nhịp 5 ms lại làm trễ nhịp tính tốc độ.
 * Chỉ bật lại sau khi đo được ngưỡng trên khung thật. */
#ifndef RAIL_NOLOAD_CHECK
#define RAIL_NOLOAD_CHECK 0
#endif

typedef struct {
    float spm[RAIL_AXES];        /* số bước trên một mm */
    bool invert[RAIL_MOTORS];    /* đảo chiều từng động cơ */
    float accel;                 /* mm/s2 */
    float max_mm[RAIL_AXES];     /* hành trình tối đa, máy chủ gửi kèm lệnh */
    float jog_max;               /* quãng đường tối đa mỗi lệnh khi chưa đặt gốc */
    float speed;                 /* mm/s khi lệnh không ghi tốc độ */
    bool hold;                   /* 2026-11-30 22:43: giữ lực khi đứng yên, trừ lúc chỉnh tay */
    /* 2026-11-30 17:10 (+07): khóa vùng an toàn, chỉ đặt qua cáp USB, 0 là chưa khóa. Lệnh qua mạng
     * không nới được. Phải nằm cuối cấu trúc để còn đọc được cấu hình đã lưu của bản trước. */
    float safe_mm[RAIL_AXES];
} rail_config_t;

typedef struct {
    bool moving;
    bool homed;
    bool manual;                 /* đang chỉnh tay: động cơ nhả lực */
    float x;
    float z;
    char last_id[RAIL_ID_SIZE];
    char result[8];              /* "", "done", "stopped", "error" */
    char error[16];
    bool motor_on[RAIL_MOTORS];
    char corners[RAIL_CORNERS_SIZE];
    bool limits_enabled;
    unsigned limit_open;         /* bit 0 trái, 1 phải, 2 dưới, 3 trên; NC hở = 1 */
    int calibration_phase;       /* 0 rảnh; 1..14 đang dò gốc/đo hành trình */
    float max_x;
    float max_z;
} rail_status_t;

void rail_motion_defaults(rail_config_t *config);
void rail_motion_init(const rail_config_t *config);
void rail_motion_get_config(rail_config_t *config);
/* Đổi chiều quay làm mất gốc. Trả "busy" khi đang chạy. */
const char *rail_motion_set_config(const rail_config_t *config);

/*
 * Các lệnh trả NULL khi nhận, ngược lại trả mã lỗi:
 * "busy", "no_origin", "limit", "bad_request", "manual" (đang chỉnh tay), "driver" (TMC2209 không trả lời).
 * Trong lúc chạy mạch có thể dừng với error: "stall", "pulse" (hết xung timer), "noload" (TMC không thấy tải).
 * speed = 0 và max_x, max_z <= 0 thì dùng giá trị trong cấu hình.
 * Lệnh trùng mã với lệnh vừa nhận không làm khung chạy thêm.
 */
const char *rail_motion_move(const char *id, float x, float z, float speed, float max_x, float max_z);
const char *rail_motion_home(const char *id, float speed);
const char *rail_motion_jog(const char *id, int axis, float distance, float speed, float max_x, float max_z);
const char *rail_motion_set_zero(void);
/* 2026-11-30 17:03 (+07): dừng nếu đang chạy và bỏ gốc. Dùng khi mất Wi-Fi, mất mạng hoặc lỗi:
 * vị trí đang đếm không còn đáng tin vì cụm camera có thể đã bị di chuyển bằng tay. */
void rail_motion_forget_zero(void);
/* 2026-11-30 22:42 (+07): chế độ chỉnh tay. Bật: nhả lực cả ba động cơ, bỏ gốc, không nhận lệnh chạy.
 * Tắt (hoặc set_zero): giữ lực trở lại. Trả "busy" khi đang chạy. */
const char *rail_motion_manual(bool on);
/* 2026-11-30 22:42 (+07): dừng ngay khi TMC2209 báo kẹt (chân DIAG), lúc trục đang chạy từ min_hz trở lên. */
void rail_motion_set_stall(bool on, int min_hz);
/* why = NULL: dừng theo lệnh. Ngược lại lượt chạy kết thúc với lỗi why. */
void rail_motion_stop(const char *why);
/* Gọi từ ISR phát xung trước cạnh STEP lên khi công tắc NC mở. */
void rail_motion_limit_trip(unsigned open_mask);
bool rail_motion_limit_latched(void);
/* Trả true khi timer phải dừng trước cạnh STEP tiếp theo. */
bool rail_motion_limit_sample(unsigned open_mask, int axis, uint32_t now_us);
void rail_motion_limit_trace(int axis, unsigned edge, uint32_t *max_open_us, uint32_t *closed_transitions);
/* Chỉ tái kích hoạt bảo vệ khi ray đứng yên và cả bốn công tắc đã đóng. */
bool rail_motion_limit_rearm(void);

/* Chạy thử một động cơ (1..3): direction 1, -1 hoặc 0 để dừng. Chạy thử làm mất gốc. */
const char *rail_motion_motor(int motor, int direction);
void rail_motion_motor_hz(int motor, int hz);

void rail_motion_status(rail_status_t *status);

/* 2026-12-01 21:56 (+07): bốn góc vùng chạy do web ghi, controller chỉ giữ hộ trong RAM: "x,z;x,z;x,z;x,z", góc chưa ghi
 * để trống. Khởi động lại hoặc mất Wi-Fi thì xóa (data = RAIL_NO_CORNERS). Trả NULL khi nhận, "bad_request" khi sai. */
#define RAIL_NO_CORNERS ";;;"
const char *rail_motion_set_corners(const char *data);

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
/* Dừng bộ định thời của trục (khi ISR không còn chạy được). */
void rail_hal_abort(int axis);
void rail_hal_enable(bool on);
/* 2026-11-30 22:42 (+07): các động cơ vừa báo kẹt kể từ lần hỏi trước (bit 0 = động cơ 1). */
unsigned rail_hal_stalls(void);
/* false khi đã khai chân UART mà driver chưa cấu hình được: không cho chạy. */
bool rail_hal_drivers_ready(void);
/* SG_RESULT 0..1023 (càng thấp càng nặng), -1 khi chưa khai UART hoặc không đọc được. */
int rail_hal_load(int motor_index);
void rail_hal_save_calibration(void);
bool rail_hal_limits_enabled(void);
unsigned rail_hal_limit_state(void);
