/* 2026-11-29 20:50 (+07): xem rail_motion.h. */
#include "rail_motion.h"

#include <math.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#define RAIL_ISR IRAM_ATTR
#else
#define RAIL_ISR
#endif

#define ENDLESS INT32_MAX

typedef struct {
    volatile bool running;
    volatile int32_t position;   /* bước tính từ gốc */
    volatile int32_t done;
    volatile int32_t target;
    volatile unsigned mask;
    volatile int sign;
    bool raw;                    /* chạy thử từng động cơ, không có đích */
    float hz;                    /* tốc độ hiện tại */
    float top_hz;                /* tốc độ muốn đạt */
} axis_t;

static rail_config_t cfg;
static axis_t axes[RAIL_AXES];
static float raw_hz[RAIL_MOTORS];
static bool homed;
static bool enabled;
static char last_id[RAIL_ID_SIZE];
static char result[8];
static char error[16];
static const char *volatile stop_reason;
static volatile bool stopping;

static int axis_of(int motor_index)
{
    return motor_index == 0 ? RAIL_X : RAIL_Z;
}

static unsigned motors_of(int axis)
{
    return axis == RAIL_X ? 0x1u : 0x6u;
}

static bool any_running(void)
{
    return axes[RAIL_X].running || axes[RAIL_Z].running;
}

static float clamp(float value, float low, float high)
{
    return value < low ? low : value > high ? high : value;
}

static void copy(char *to, size_t size, const char *from)
{
    strncpy(to, from != NULL ? from : "", size - 1);
    to[size - 1] = 0;
}

static void set_enabled(bool on)
{
    enabled = on;
    rail_hal_enable(on);
}

void rail_motion_defaults(rail_config_t *config)
{
    memset(config, 0, sizeof(*config));
    config->spm[RAIL_X] = 40.0f;    /* GT2, puli 20 răng, 8 vi bước */
    config->spm[RAIL_Z] = 200.0f;   /* vít T8 bước 8 mm, 8 vi bước */
    config->accel = 100.0f;
    config->max_mm[RAIL_X] = 500.0f;
    config->max_mm[RAIL_Z] = 500.0f;
    config->jog_max = 100.0f;
    config->speed = 30.0f;
    config->hold = true;
}

static void sanitize(rail_config_t *config)
{
    rail_config_t safe;
    rail_motion_defaults(&safe);
    for (int axis = 0; axis < RAIL_AXES; axis++) {
        if (!(config->spm[axis] >= 1.0f && config->spm[axis] <= 20000.0f)) {
            config->spm[axis] = safe.spm[axis];
        }
        if (!(config->max_mm[axis] > 0.0f && config->max_mm[axis] <= 10000.0f)) {
            config->max_mm[axis] = safe.max_mm[axis];
        }
        if (!(config->safe_mm[axis] >= 0.0f && config->safe_mm[axis] <= 10000.0f)) {
            config->safe_mm[axis] = 0.0f;
        }
    }
    if (!(config->accel >= 1.0f && config->accel <= 5000.0f)) {
        config->accel = safe.accel;
    }
    if (!(config->jog_max > 0.0f && config->jog_max <= 2000.0f)) {
        config->jog_max = safe.jog_max;
    }
    if (!(config->speed >= 1.0f && config->speed <= 1000.0f)) {
        config->speed = safe.speed;
    }
}

void rail_motion_init(const rail_config_t *config)
{
    cfg = *config;
    sanitize(&cfg);
    memset(axes, 0, sizeof(axes));
    for (int i = 0; i < RAIL_MOTORS; i++) {
        raw_hz[i] = 1600.0f;
    }
    homed = false;
    stopping = false;
    stop_reason = NULL;
    last_id[0] = 0;
    result[0] = 0;
    error[0] = 0;
    set_enabled(false);
}

void rail_motion_get_config(rail_config_t *config)
{
    rail_hal_lock();
    *config = cfg;
    rail_hal_unlock();
}

const char *rail_motion_set_config(const rail_config_t *config)
{
    const char *answer = NULL;
    rail_hal_lock();
    if (any_running()) {
        answer = "busy";
    } else {
        rail_config_t next = *config;
        sanitize(&next);
        if (memcmp(next.invert, cfg.invert, sizeof(cfg.invert)) != 0) {
            homed = false;
        }
        cfg = next;
    }
    rail_hal_unlock();
    return answer;
}

/* Phải đang giữ khóa và trục đang đứng. */
static void start_axis(int axis, int32_t steps, int sign, unsigned mask, float top_hz)
{
    axis_t *a = &axes[axis];
    a->top_hz = clamp(top_hz, RAIL_MIN_HZ, RAIL_MAX_HZ);
    a->hz = a->top_hz < RAIL_START_HZ ? a->top_hz : RAIL_START_HZ;
    a->done = 0;
    a->target = steps;
    a->sign = sign;
    a->mask = mask;
    a->raw = steps == ENDLESS;
    for (int i = 0; i < RAIL_MOTORS; i++) {
        if (mask & (1u << i)) {
            rail_hal_direction(i, (sign > 0) != cfg.invert[i] ? 0 : 1);
        }
    }
    a->running = true;
    rail_hal_start(axis, (uint32_t)a->hz);
}

static void begin(const char *id)
{
    copy(last_id, sizeof(last_id), id);
    result[0] = 0;
    error[0] = 0;
    stopping = false;
    stop_reason = NULL;
}

static bool repeated(const char *id)
{
    return id != NULL && id[0] != 0 && strncmp(id, last_id, sizeof(last_id) - 1) == 0;
}

/* Đi tới vị trí tuyệt đối tính bằng bước. Phải đang giữ khóa. */
static void go_to(const char *id, const int32_t target[RAIL_AXES], float speed)
{
    int32_t delta[RAIL_AXES];
    float mm_s = speed > 0 ? speed : cfg.speed;

    begin(id);
    for (int axis = 0; axis < RAIL_AXES; axis++) {
        delta[axis] = target[axis] - axes[axis].position;
    }
    if (delta[RAIL_X] == 0 && delta[RAIL_Z] == 0) {
        copy(result, sizeof(result), "done");
        return;
    }
    set_enabled(true);
    for (int axis = 0; axis < RAIL_AXES; axis++) {
        if (delta[axis] != 0) {
            start_axis(axis, delta[axis] > 0 ? delta[axis] : -delta[axis], delta[axis] > 0 ? 1 : -1,
                       motors_of(axis), mm_s * cfg.spm[axis]);
        }
    }
}

static int32_t to_steps(int axis, float mm)
{
    return (int32_t)lroundf(mm * cfg.spm[axis]);
}

static void note_limits(float max_x, float max_z)
{
    if (max_x > 0 && max_x <= 10000) {
        cfg.max_mm[RAIL_X] = max_x;
    }
    if (max_z > 0 && max_z <= 10000) {
        cfg.max_mm[RAIL_Z] = max_z;
    }
}

// 2026-11-30 17:10 (+07): giới hạn thật là số nhỏ hơn giữa hành trình (máy chủ gửi) và khóa vùng an toàn.
static float upper(int axis)
{
    float limit = cfg.max_mm[axis];
    if (cfg.safe_mm[axis] > 0 && cfg.safe_mm[axis] < limit) {
        limit = cfg.safe_mm[axis];
    }
    return limit;
}

static bool inside(int axis, float mm)
{
    return mm >= -0.01f && mm <= upper(axis) + 0.01f;
}

const char *rail_motion_move(const char *id, float x, float z, float speed, float max_x, float max_z)
{
    const char *answer = NULL;
    rail_hal_lock();
    if (repeated(id)) {
        /* đã nhận lệnh này */
    } else if (any_running()) {
        answer = "busy";
    } else if (!isfinite(x) || !isfinite(z)) {
        answer = "bad_request";
    } else if (!homed) {
        answer = "no_origin";
    } else {
        note_limits(max_x, max_z);
        if (!inside(RAIL_X, x) || !inside(RAIL_Z, z)) {
            answer = "limit";
        } else {
            int32_t target[RAIL_AXES] = { to_steps(RAIL_X, x), to_steps(RAIL_Z, z) };
            go_to(id, target, speed);
        }
    }
    rail_hal_unlock();
    return answer;
}

const char *rail_motion_home(const char *id, float speed)
{
    const char *answer = NULL;
    rail_hal_lock();
    if (repeated(id)) {
        /* đã nhận lệnh này */
    } else if (any_running()) {
        answer = "busy";
    } else if (!homed) {
        answer = "no_origin";
    } else {
        int32_t target[RAIL_AXES] = { 0, 0 };
        go_to(id, target, speed);
    }
    rail_hal_unlock();
    return answer;
}

const char *rail_motion_jog(const char *id, int axis, float distance, float speed, float max_x, float max_z)
{
    const char *answer = NULL;
    rail_hal_lock();
    if (repeated(id)) {
        /* đã nhận lệnh này */
    } else if (any_running()) {
        answer = "busy";
    } else if ((axis != RAIL_X && axis != RAIL_Z) || !isfinite(distance) || distance == 0) {
        answer = "bad_request";
    } else {
        note_limits(max_x, max_z);
        float now = axes[axis].position / cfg.spm[axis];
        if (homed ? !inside(axis, now + distance) : fabsf(distance) > cfg.jog_max) {
            answer = "limit";
        } else {
            int32_t target[RAIL_AXES] = { axes[RAIL_X].position, axes[RAIL_Z].position };
            target[axis] += to_steps(axis, distance);
            go_to(id, target, speed);
        }
    }
    rail_hal_unlock();
    return answer;
}

const char *rail_motion_set_zero(void)
{
    const char *answer = NULL;
    rail_hal_lock();
    if (any_running()) {
        answer = "busy";
    } else {
        axes[RAIL_X].position = 0;
        axes[RAIL_Z].position = 0;
        homed = true;
        begin("setzero");
        set_enabled(cfg.hold);
    }
    rail_hal_unlock();
    return answer;
}

/* Rút đích về đúng quãng phanh từ tốc độ hiện tại. */
static void brake(int axis)
{
    axis_t *a = &axes[axis];
    float accel = cfg.accel * cfg.spm[axis];
    int32_t distance = (int32_t)(a->hz * a->hz / (2.0f * accel)) + 1;
    int32_t target = a->done + distance;
    if (target < a->target) {
        a->target = target;
    }
}

// 2026-11-30 17:03 (+07): bỏ gốc (xem rail_motion.h). Dừng trước, gốc chỉ có lại sau setzero.
void rail_motion_forget_zero(void)
{
    rail_hal_lock();
    homed = false;
    /* đang dừng vì lý do khác (ví dụ "wifi") thì giữ nguyên lý do đó */
    if (any_running() && !stopping) {
        stop_reason = NULL;
        stopping = true;
        for (int axis = 0; axis < RAIL_AXES; axis++) {
            if (axes[axis].running) {
                brake(axis);
            }
        }
    }
    rail_hal_unlock();
}

void rail_motion_stop(const char *why)
{
    rail_hal_lock();
    if (any_running()) {
        stop_reason = why;
        stopping = true;
        for (int axis = 0; axis < RAIL_AXES; axis++) {
            if (axes[axis].running) {
                brake(axis);
            }
        }
    }
    rail_hal_unlock();
}

const char *rail_motion_motor(int motor, int direction)
{
    const char *answer = NULL;
    int index = motor - 1;
    if (index < 0 || index >= RAIL_MOTORS) {
        return "bad_request";
    }
    int axis = axis_of(index);
    unsigned bit = 1u << index;
    axis_t *a = &axes[axis];

    rail_hal_lock();
    bool rail_job = (axes[RAIL_X].running && !axes[RAIL_X].raw)
                    || (axes[RAIL_Z].running && !axes[RAIL_Z].raw);
    if (direction == 0) {
        if (a->running && (a->mask & bit)) {
            if (!a->raw) {
                /* dừng một động cơ giữa lượt chạy theo mm thì dừng cả lượt */
                stopping = true;
                stop_reason = NULL;
                for (int other = 0; other < RAIL_AXES; other++) {
                    if (axes[other].running) {
                        brake(other);
                    }
                }
            } else if (a->mask == bit) {
                brake(axis);
            } else {
                a->mask &= ~bit;
            }
        }
    } else if (cfg.safe_mm[RAIL_X] > 0 || cfg.safe_mm[RAIL_Z] > 0) {
        // 2026-11-30 17:10 (+07): chạy thử không có đích nên không chặn được theo vùng: đã khóa vùng thì từ chối.
        answer = "limit";
    } else if (rail_job) {
        answer = "busy";
    } else if (a->running) {
        /* thêm động cơ thứ hai của trục đứng: dùng chung nhịp xung */
        rail_hal_direction(index, (direction > 0) != cfg.invert[index] ? 0 : 1);
        a->mask |= bit;
    } else {
        homed = false;
        begin("manual");
        set_enabled(true);
        start_axis(axis, ENDLESS, direction > 0 ? 1 : -1, bit, raw_hz[index]);
    }
    rail_hal_unlock();
    return answer;
}

void rail_motion_motor_hz(int motor, int hz)
{
    int index = motor - 1;
    if (index < 0 || index >= RAIL_MOTORS) {
        return;
    }
    rail_hal_lock();
    raw_hz[index] = clamp((float)hz, RAIL_MIN_HZ, RAIL_MAX_HZ);
    axis_t *a = &axes[axis_of(index)];
    if (a->running && a->raw) {
        a->top_hz = raw_hz[index];
    }
    rail_hal_unlock();
}

void rail_motion_status(rail_status_t *status)
{
    rail_hal_lock();
    memset(status, 0, sizeof(*status));
    status->moving = any_running();
    status->homed = homed;
    status->x = axes[RAIL_X].position / cfg.spm[RAIL_X];
    status->z = axes[RAIL_Z].position / cfg.spm[RAIL_Z];
    copy(status->last_id, sizeof(status->last_id), last_id);
    if (!status->moving) {
        copy(status->result, sizeof(status->result), result);
        copy(status->error, sizeof(status->error), error);
    }
    for (int i = 0; i < RAIL_MOTORS; i++) {
        const axis_t *a = &axes[axis_of(i)];
        status->motor_on[i] = a->running && (a->mask & (1u << i));
    }
    rail_hal_unlock();
}

void rail_motion_tick(float seconds)
{
    rail_hal_lock();
    for (int axis = 0; axis < RAIL_AXES; axis++) {
        axis_t *a = &axes[axis];
        if (!a->running) {
            continue;
        }
        float accel = cfg.accel * cfg.spm[axis];
        float left = (float)(a->target - a->done);
        float hz = a->hz + accel * seconds;
        float braking = sqrtf(2.0f * accel * (left > 0 ? left : 0));
        float floor_hz = a->top_hz < RAIL_START_HZ ? a->top_hz : RAIL_START_HZ;
        if (hz > braking) {
            hz = braking;
        }
        if (hz > a->top_hz) {
            hz = a->top_hz;
        }
        if (hz < floor_hz) {
            hz = floor_hz;
        }
        a->hz = hz;
        rail_hal_speed(axis, (uint32_t)hz);
    }
    if (!any_running() && enabled && !(cfg.hold && homed)) {
        set_enabled(false);
    }
    rail_hal_unlock();
}

unsigned RAIL_ISR rail_motion_mask(int axis)
{
    return axes[axis].mask;
}

bool RAIL_ISR rail_motion_step(int axis)
{
    axis_t *a = &axes[axis];
    a->position += a->sign;
    if (a->done < ENDLESS - 1) {
        a->done++;
    }
    return a->done < a->target;
}

void RAIL_ISR rail_motion_finished(int axis)
{
    axes[axis].running = false;
    axes[axis].mask = 0;
    if (axes[1 - axis].running) {
        return;
    }
    if (!stopping) {
        result[0] = 'd'; result[1] = 'o'; result[2] = 'n'; result[3] = 'e'; result[4] = 0;
        return;
    }
    const char *why = stop_reason;
    const char *text = why != NULL ? "error" : "stopped";
    int i = 0;
    for (; text[i] != 0 && i < (int)sizeof(result) - 1; i++) {
        result[i] = text[i];
    }
    result[i] = 0;
    for (i = 0; why != NULL && why[i] != 0 && i < (int)sizeof(error) - 1; i++) {
        error[i] = why[i];
    }
    error[i] = 0;
}
