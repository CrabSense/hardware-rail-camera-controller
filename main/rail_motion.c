/* 2026-11-29 20:50 (+07): xem rail_motion.h. */
#include "rail_motion.h"

#include <math.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#define RAIL_ISR IRAM_ATTR
#define RAIL_DATA DRAM_ATTR
#else
#define RAIL_ISR
#define RAIL_DATA
#endif

#define ENDLESS INT32_MAX
/* 2026-12-01 10:35 (+07): hết xung timer nếu done đứng quá lâu (kể cả tốc độ RAIL_MIN_HZ). */
#define RAIL_PULSE_DEAD_S 0.15f
/* StallGuard cao = gần như không tải; cần UART TMC. */
#define RAIL_NOLOAD_SG    900
#define RAIL_NOLOAD_S     0.35f
#define RAIL_NOLOAD_SKIP  200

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
    float accel;                 /* bước/s2 của lượt đang chạy */
} axis_t;

/* 2026-12-01 10:29 (+07): chạy chéo theo đường thẳng. Chỉ bộ định thời của trục nhiều bước hơn (trục dẫn)
 * chạy; trục kia nhận xung xen vào theo đúng tỉ lệ (Bresenham), nên hai trục cùng xuất phát,
 * cùng tới đích, kể cả khi đang tăng giảm tốc hoặc phanh. */
static struct {
    volatile bool on;
    volatile int leader;
    volatile int32_t whole;      /* số bước của trục dẫn */
    volatile int32_t part;       /* số bước của trục theo */
    volatile int32_t error;
} line;

static rail_config_t cfg;
static axis_t axes[RAIL_AXES];
static float raw_hz[RAIL_MOTORS];
static bool homed;
static bool manual;
static bool hold_ok;             /* chỉ giữ lực sau đặt gốc, lệnh đi, hoặc Hold */
static bool stall_on;
static float stall_min_hz;
static bool enabled;
static char last_id[RAIL_ID_SIZE];
static char result[8];
static char error[16];
static char corners[RAIL_CORNERS_SIZE];
static const char *volatile stop_reason;
static volatile bool stopping;
static int32_t pulse_done[RAIL_AXES];
static float pulse_quiet[RAIL_AXES];
static float noload_quiet;
static volatile unsigned limit_latch;
static unsigned limit_pending_mask[RAIL_AXES];
static uint32_t limit_open_since_us[RAIL_AXES][4];
static uint32_t limit_closed_since_us[RAIL_AXES][4];
static unsigned limit_closing_mask[RAIL_AXES];
static volatile uint32_t limit_max_open_us[RAIL_AXES][4];
static volatile uint32_t limit_closed_transitions[RAIL_AXES][4];
typedef enum {
    CAL_IDLE, CAL_BOTTOM, CAL_BOTTOM_BACK, CAL_BOTTOM_LATCH, CAL_BOTTOM_CLEAR,
    CAL_LEFT, CAL_LEFT_BACK, CAL_LEFT_LATCH, CAL_LEFT_CLEAR,
    CAL_TOP, CAL_TOP_BACK, CAL_RETURN_Z, CAL_RIGHT, CAL_RIGHT_BACK, CAL_RETURN_X
} calibration_phase_t;
static volatile calibration_phase_t cal_phase;
static volatile bool cal_hit;
static volatile unsigned cal_expected;
static volatile unsigned cal_allowed;
static float measured_x, measured_z;
static bool save_calibration;
#define CAL_CLEAR_MM 5.0f
#define CAL_MARGIN_MM 5.0f
static const char RAIL_DATA limit_left[] = "limit_left";
static const char RAIL_DATA limit_right[] = "limit_right";
static const char RAIL_DATA limit_bottom[] = "limit_bottom";
static const char RAIL_DATA limit_top[] = "limit_top";
static const char *const RAIL_DATA limit_names[4] = {
    limit_left, limit_right, limit_bottom, limit_top
};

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

static bool follower(int axis)
{
    return line.on && axis != line.leader;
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
    config->spm[RAIL_X] = 80.0f;    /* GT2 puli 20 răng, 16 vi bước (đo 15 mm → 7.5 mm với 40) */
    config->spm[RAIL_Z] = 400.0f;   /* vít bước 8 mm, 16 vi bước */
    config->accel = 100.0f;
    config->max_mm[RAIL_X] = 500.0f;
    config->max_mm[RAIL_Z] = 500.0f;
    config->jog_max = 1000.0f;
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
    line.on = false;
    for (int i = 0; i < RAIL_MOTORS; i++) {
        raw_hz[i] = 1600.0f;
    }
    homed = false;
    manual = false;
    hold_ok = false;
    stall_on = false;
    stall_min_hz = 0;
    stopping = false;
    stop_reason = NULL;
    last_id[0] = 0;
    limit_latch = 0;
    memset(limit_pending_mask, 0, sizeof(limit_pending_mask));
    memset(limit_closing_mask, 0, sizeof(limit_closing_mask));
    cal_phase = CAL_IDLE;
    cal_hit = false;
    cal_expected = cal_allowed = 0;
    measured_x = measured_z = 0;
    save_calibration = false;
    result[0] = 0;
    error[0] = 0;
    // 2026-12-01 21:56 (+07): vừa khởi động thì chưa có góc nào.
    memcpy(corners, RAIL_NO_CORNERS, sizeof(RAIL_NO_CORNERS));
    /* Boot không bật EN. Giữ lực sau đặt gốc, lần đi đầu, hoặc lệnh Hold. */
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
    if (any_running() || cal_phase != CAL_IDLE) {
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

// 2026-11-30 22:42 (+07): tốc độ xung muốn đạt của một trục, từ mm/s hoặc phần trăm (số âm, xem RAIL_PERCENT).
static float top_hz_for(int axis, float speed)
{
    if (speed < 0) {
        return RAIL_MAX_HZ * clamp(-speed, 1, 100) / 100.0f;
    }
    return (speed > 0 ? speed : cfg.speed) * cfg.spm[axis];
}

/* Phải đang giữ khóa và trục đang đứng. Đặt chiều và đích, chưa phát xung. */
static void prepare_axis(int axis, int32_t steps, int sign, unsigned mask, float top_hz)
{
    axis_t *a = &axes[axis];
    a->top_hz = clamp(top_hz, RAIL_MIN_HZ, RAIL_MAX_HZ);
    a->hz = a->top_hz < RAIL_START_HZ ? a->top_hz : RAIL_START_HZ;
    a->accel = cfg.accel * cfg.spm[axis];
    a->done = 0;
    a->target = steps;
    a->sign = sign;
    a->mask = mask;
    a->raw = steps == ENDLESS;
    pulse_done[axis] = 0;
    pulse_quiet[axis] = 0;
    noload_quiet = 0;
    for (int i = 0; i < RAIL_MOTORS; i++) {
        if (mask & (1u << i)) {
            rail_hal_direction(i, (sign > 0) != cfg.invert[i] ? 0 : 1);
        }
    }
}

static void start_timer(int axis)
{
    axes[axis].running = true;
    rail_hal_start(axis, (uint32_t)axes[axis].hz);
}

/* Phải đang giữ khóa và trục đang đứng. */
static void start_axis(int axis, int32_t steps, int sign, unsigned mask, float top_hz)
{
    prepare_axis(axis, steps, sign, mask, top_hz);
    start_timer(axis);
}

/* Các pha tự dò chỉ dùng một trục mỗi lần. */
static void cal_start(calibration_phase_t phase, int axis, int sign, float mm, float speed,
                      unsigned expected, unsigned allowed)
{
    int32_t steps = (int32_t)lroundf(mm * cfg.spm[axis]);
    cal_phase = phase;
    cal_hit = false;
    cal_expected = expected;
    cal_allowed = allowed;
    result[0] = 0;
    error[0] = 0;
    start_axis(axis, steps > 0 ? steps : 1, sign, motors_of(axis), top_hz_for(axis, speed));
}

static void cal_seek(calibration_phase_t phase, int axis, int sign, unsigned expected, float speed)
{
    cal_phase = phase;
    cal_hit = false;
    cal_expected = expected;
    cal_allowed = 0;
    result[0] = 0;
    error[0] = 0;
    prepare_axis(axis, ENDLESS, sign, motors_of(axis), top_hz_for(axis, speed));
    axes[axis].raw = false;
    start_timer(axis);
}

static void cal_target(calibration_phase_t phase, int axis, int32_t target)
{
    int32_t delta = target - axes[axis].position;
    if (delta == 0) {
        cal_phase = phase;
        cal_hit = false;
        cal_expected = cal_allowed = 0;
        return;
    }
    cal_start(phase, axis, delta > 0 ? 1 : -1,
              fabsf((float)delta) / cfg.spm[axis], 10.0f, 0, 0);
}

// 2026-12-01 10:29 (+07): chạy cả hai trục theo đường thẳng. Tốc độ và gia tốc của trục dẫn được hạ
// vừa đủ để trục theo không vượt tốc độ, gia tốc của chính nó.
static void start_line(const int32_t delta[RAIL_AXES], float speed)
{
    int32_t steps[RAIL_AXES] = { delta[RAIL_X] > 0 ? delta[RAIL_X] : -delta[RAIL_X],
                                 delta[RAIL_Z] > 0 ? delta[RAIL_Z] : -delta[RAIL_Z] };
    int lead = steps[RAIL_Z] > steps[RAIL_X] ? RAIL_Z : RAIL_X;
    int other = 1 - lead;
    float ratio = (float)steps[lead] / (float)steps[other];
    float top = fminf(clamp(top_hz_for(lead, speed), RAIL_MIN_HZ, RAIL_MAX_HZ),
                      clamp(top_hz_for(other, speed), RAIL_MIN_HZ, RAIL_MAX_HZ) * ratio);
    float accel = fminf(cfg.accel * cfg.spm[lead], cfg.accel * cfg.spm[other] * ratio);

    prepare_axis(lead, steps[lead], delta[lead] > 0 ? 1 : -1, motors_of(lead), top);
    prepare_axis(other, steps[other], delta[other] > 0 ? 1 : -1, motors_of(other), top / ratio);
    axes[lead].accel = accel;
    axes[other].hz = axes[lead].hz / ratio;
    line.leader = lead;
    line.whole = steps[lead];
    line.part = steps[other];
    line.error = steps[lead] / 2;
    line.on = true;
    axes[other].running = true;
    start_timer(lead);
}

static void request_stop(const char *why)
{
    homed = false;
    cal_phase = CAL_IDLE;
    stopping = true;
    stop_reason = why;
    for (int axis = 0; axis < RAIL_AXES; axis++) {
        if (axes[axis].running && axes[axis].done + 1 < axes[axis].target) {
            axes[axis].target = axes[axis].done + 1;
        }
    }
}

static void begin(const char *id)
{
    __atomic_store_n(&limit_latch, 0, __ATOMIC_RELAXED);
    memset(limit_pending_mask, 0, sizeof(limit_pending_mask));
    memset(limit_closing_mask, 0, sizeof(limit_closing_mask));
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
static const char *go_to(const char *id, const int32_t target[RAIL_AXES], float speed)
{
    int32_t delta[RAIL_AXES];

    for (int axis = 0; axis < RAIL_AXES; axis++) {
        delta[axis] = target[axis] - axes[axis].position;
    }
    bool still = delta[RAIL_X] == 0 && delta[RAIL_Z] == 0;
    if (!still && !rail_hal_drivers_ready()) {
        return "driver";
    }
    begin(id);
    if (still) {
        copy(result, sizeof(result), "done");
        return NULL;
    }
    hold_ok = true;
    set_enabled(true);
    rail_hal_stalls();      /* bỏ tín hiệu cũ */
    line.on = false;
    if (delta[RAIL_X] != 0 && delta[RAIL_Z] != 0) {
        start_line(delta, speed);
        return NULL;
    }
    for (int axis = 0; axis < RAIL_AXES; axis++) {
        if (delta[axis] != 0) {
            start_axis(axis, delta[axis] > 0 ? delta[axis] : -delta[axis], delta[axis] > 0 ? 1 : -1,
                       motors_of(axis), top_hz_for(axis, speed));
        }
    }
    return NULL;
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
    return mm >= (rail_hal_limits_enabled() ? CAL_CLEAR_MM - 0.01f : -0.01f)
           && mm <= upper(axis) + 0.01f;
}

const char *rail_motion_move(const char *id, float x, float z, float speed, float max_x, float max_z)
{
    const char *answer = NULL;
    rail_hal_lock();
    if (repeated(id)) {
        /* đã nhận lệnh này */
    } else if (manual) {
        answer = "manual";
    } else if (any_running() || cal_phase != CAL_IDLE) {
        answer = "busy";
    } else if (!isfinite(x) || !isfinite(z)) {
        answer = "bad_request";
    } else if (!homed) {
        answer = "no_origin";
    } else {
        note_limits(max_x, max_z);
        if (!inside(RAIL_X, x) || !inside(RAIL_Z, z)
            || (max_x > 0 && x > max_x) || (max_z > 0 && z > max_z)) {
            answer = "limit";
        } else {
            // 2026-12-01 20:01 (+07): x, z là tọa độ trên màn hình (dương là vào trong khung), controller đếm ngược
            // nên đổi dấu. Trước đây giữ nguyên dấu nên chạy tới hộp bị đi ngược chiều và kẹt.
            int32_t target[RAIL_AXES] = { to_steps(RAIL_X, -x), to_steps(RAIL_Z, -z) };
            answer = go_to(id, target, speed);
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
    } else if (manual) {
        answer = "manual";
    } else if (any_running() || cal_phase != CAL_IDLE) {
        answer = "busy";
    } else if (rail_hal_limits_enabled()) {
        if (!rail_hal_drivers_ready()) {
            answer = "driver";
        } else {
            begin(id);
            homed = false;
            hold_ok = true;
            set_enabled(true);
            if (rail_hal_limit_state() & 1u)
                cal_start(CAL_LEFT_BACK, RAIL_X, -1, CAL_CLEAR_MM, 10, 0, 1u);
            else
                cal_seek(CAL_LEFT, RAIL_X, 1, 1u, 12.0f);
        }
    } else if (!homed) {
        answer = "no_origin";
    } else {
        int32_t target[RAIL_AXES] = { 0, 0 };
        answer = go_to(id, target, speed);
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
    } else if (manual) {
        answer = "manual";
    } else if (any_running() || cal_phase != CAL_IDLE) {
        answer = "busy";
    } else if ((axis != RAIL_X && axis != RAIL_Z) || !isfinite(distance) || distance == 0) {
        answer = "bad_request";
    } else {
        note_limits(max_x, max_z);
        float now = axes[axis].position / cfg.spm[axis];
        float cap = axis == RAIL_X ? max_x : max_z;
        /* Khi NC đang bật, công tắc hành trình bảo vệ giới hạn chạy tay.
         * Khi NC tắt, tiếp tục dùng giới hạn tọa độ đã cấu hình. */
        float next_ui = -(now + distance);
        if (fabsf(distance) > 1000.01f || (!rail_hal_limits_enabled() && homed && (!inside(axis, next_ui)
            || (cap > 0 && next_ui > cap + 0.01f)))) {
            answer = "limit";
        } else {
            int32_t target[RAIL_AXES] = { axes[RAIL_X].position, axes[RAIL_Z].position };
            target[axis] += to_steps(axis, distance);
            answer = go_to(id, target, speed);
        }
    }
    rail_hal_unlock();
    return answer;
}

const char *rail_motion_set_zero(void)
{
    const char *answer = NULL;
    rail_hal_lock();
    if (any_running() || cal_phase != CAL_IDLE) {
        answer = "busy";
    } else if (rail_hal_limits_enabled()) {
        answer = "use_home";
    } else {
        axes[RAIL_X].position = 0;
        axes[RAIL_Z].position = 0;
        homed = true;
        manual = false;
        hold_ok = true;
        begin("setzero");
        set_enabled(cfg.hold);
    }
    rail_hal_unlock();
    return answer;
}

// 2026-11-30 22:42 (+07): chế độ chỉnh tay (xem rail_motion.h).
const char *rail_motion_manual(bool on)
{
    const char *answer = NULL;
    rail_hal_lock();
    if (any_running() || cal_phase != CAL_IDLE) {
        answer = "busy";
    } else {
        manual = on;
        if (on) {
            homed = false;
            hold_ok = false;
        } else {
            hold_ok = true;
        }
        set_enabled(!manual && cfg.hold);
    }
    rail_hal_unlock();
    return answer;
}

void rail_motion_set_stall(bool on, int min_hz)
{
    rail_hal_lock();
    stall_on = on;
    stall_min_hz = (float)min_hz;
    rail_hal_unlock();
}

/* Rút đích về đúng quãng phanh từ tốc độ hiện tại. */
static void brake(int axis)
{
    axis_t *a = &axes[axis];
    if (follower(axis)) {
        return;             /* trục theo dừng cùng trục dẫn */
    }
    float accel = a->accel;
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
    cal_phase = CAL_IDLE;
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
    bool calibration_waiting = cal_phase != CAL_IDLE && !any_running();
    cal_phase = CAL_IDLE;
    if (calibration_waiting) {
        copy(result, sizeof(result), why ? "error" : "stopped");
        copy(error, sizeof(error), why);
    }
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

void RAIL_ISR rail_motion_limit_trip(unsigned open_mask)
{
    if (!open_mask || !any_running()) {
        return;
    }
    __atomic_fetch_or(&limit_latch, open_mask, __ATOMIC_RELAXED);
    homed = false;
    cal_phase = CAL_IDLE;
    stopping = true;
    for (unsigned i = 0; i < 4; i++) {
        if (open_mask & (1u << i)) {
            stop_reason = limit_names[i];
            break;
        }
    }
}

bool RAIL_ISR rail_motion_limit_latched(void)
{
    return __atomic_load_n(&limit_latch, __ATOMIC_RELAXED) != 0;
}

bool rail_motion_limit_rearm(void)
{
    bool ready = false;
    rail_hal_lock();
    if (!any_running() && cal_phase == CAL_IDLE && rail_hal_limit_state() == 0) {
        __atomic_store_n(&limit_latch, 0, __ATOMIC_RELAXED);
        if (strcmp(error, "limit_left") == 0 || strcmp(error, "limit_right") == 0
            || strcmp(error, "limit_bottom") == 0 || strcmp(error, "limit_top") == 0) {
            error[0] = 0;
            result[0] = 0;
        }
        ready = true;
    }
    rail_hal_unlock();
    return ready;
}

bool RAIL_ISR rail_motion_limit_sample(unsigned open_mask, int axis, uint32_t now_us)
{
    unsigned relevant = 0;
    if (axes[axis].running) {
        if (axis == RAIL_X) relevant |= axes[axis].sign > 0 ? 1u : 2u;
        else relevant |= axes[axis].sign > 0 ? 4u : 8u;
    }
    if (line.on) {
        int other = 1 - axis;
        if (axes[other].running) {
            if (other == RAIL_X) relevant |= axes[other].sign > 0 ? 1u : 2u;
            else relevant |= axes[other].sign > 0 ? 4u : 8u;
        }
    }
    open_mask &= relevant;
    unsigned pending = limit_pending_mask[axis];
    unsigned qualified = 0;
    for (unsigned i = 0; i < 4; i++) {
        unsigned bit = 1u << i;
        if (!(open_mask & bit)) {
            if (pending & bit) {
                if (!(limit_closing_mask[axis] & bit)) {
                    limit_closing_mask[axis] |= bit;
                    limit_closed_since_us[axis][i] = now_us;
                    limit_closed_transitions[axis][i]++;
                } else if ((uint32_t)(now_us - limit_closed_since_us[axis][i]) >= 20000u) {
                    pending &= ~bit;
                    limit_closing_mask[axis] &= ~bit;
                }
            }
            continue;
        }
        if ((limit_closing_mask[axis] & bit)
            && (uint32_t)(now_us - limit_closed_since_us[axis][i]) >= 20000u) {
            pending &= ~bit;
        }
        limit_closing_mask[axis] &= ~bit;
        if (!(pending & bit)) {
            limit_open_since_us[axis][i] = now_us;
            pending |= bit;
        }
        uint32_t duration = now_us - limit_open_since_us[axis][i];
        if (duration > limit_max_open_us[axis][i]) limit_max_open_us[axis][i] = duration;
        if (duration >= 100000u) qualified |= bit;
    }
    limit_pending_mask[axis] = pending;
    if (!qualified) return false;
    if (cal_phase != CAL_IDLE && (qualified & cal_expected) != 0
        && (qualified & ~cal_expected) == 0) {
        cal_hit = true;
        return true;
    }
    rail_motion_limit_trip(qualified);
    return true;
}

void rail_motion_limit_trace(int axis, unsigned edge, uint32_t *max_open_us, uint32_t *closed_transitions)
{
    *max_open_us = limit_max_open_us[axis][edge];
    *closed_transitions = limit_closed_transitions[axis][edge];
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
    } else if (manual) {
        answer = "manual";
    } else if (rail_job || cal_phase != CAL_IDLE) {
        answer = "busy";
    } else if (a->running) {
        /* thêm động cơ thứ hai của trục đứng: dùng chung nhịp xung */
        rail_hal_direction(index, (direction > 0) != cfg.invert[index] ? 0 : 1);
        a->mask |= bit;
    } else if (!rail_hal_drivers_ready()) {
        answer = "driver";
    } else {
        homed = false;
        hold_ok = true;
        begin("manual");
        set_enabled(true);
        rail_hal_stalls();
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
    status->moving = any_running() || cal_phase != CAL_IDLE;
    status->homed = homed;
    status->manual = manual;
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
    copy(status->corners, sizeof(status->corners), corners);
    status->limits_enabled = rail_hal_limits_enabled();
    status->limit_open = rail_hal_limit_state();
    status->calibration_phase = cal_phase;
    status->max_x = cfg.max_mm[RAIL_X];
    status->max_z = cfg.max_mm[RAIL_Z];
    rail_hal_unlock();
}

// 2026-12-01 21:56 (+07): chỉ nhận số và dấu phân cách, vì chuỗi được trả lại nguyên trong JSON trạng thái.
const char *rail_motion_set_corners(const char *data)
{
    size_t length = data == NULL ? 0 : strlen(data);
    int parts = 0;
    if (length >= RAIL_CORNERS_SIZE || length == 0 || strspn(data, "0123456789.,;-") != length) {
        return "bad_request";
    }
    for (size_t i = 0; i < length; i++) {
        parts += data[i] == ';';
    }
    if (parts != 3) {
        return "bad_request";
    }
    rail_hal_lock();
    memcpy(corners, data, length + 1);
    rail_hal_unlock();
    return NULL;
}

// 2026-11-30 22:42 (+07): kẹt hoặc chạm cuối ray: dừng ngay (không phanh dài để khỏi ép thêm), bỏ gốc vì đã mất bước.
static void check_stall(void)
{
    unsigned hit = rail_hal_stalls();
    bool stalled = false;
    if (!stall_on || hit == 0) {
        return;
    }
    for (int axis = 0; axis < RAIL_AXES; axis++) {
        const axis_t *a = &axes[axis];
        if (a->running && (a->mask & hit) && a->done >= RAIL_STALL_SKIP && a->hz >= stall_min_hz) {
            stalled = true;
        }
    }
    if (stalled) {
        request_stop("stall");
    }
}

static void settle_stopped(const char *why)
{
    stopping = true;
    stop_reason = why;
    homed = false;
    cal_phase = CAL_IDLE;
    for (int axis = 0; axis < RAIL_AXES; axis++) {
        if (!axes[axis].running) {
            continue;
        }
        rail_hal_abort(axis);
        axes[axis].running = false;
        axes[axis].mask = 0;
    }
    line.on = false;    /* 2026-12-01 11:05 (+07): kẻo lượt chỉnh tay sau còn kéo theo trục kia */
    copy(result, sizeof(result), "error");
    copy(error, sizeof(error), why);
}

/* Ngắt timer không tăng done: timer/chân xung hỏng — ISR không còn chạy nên phải kết thúc tại đây. */
static void check_pulse(float seconds)
{
    for (int axis = 0; axis < RAIL_AXES; axis++) {
        axis_t *a = &axes[axis];
        /* 2026-12-01 11:05 (+07): trục theo không có bộ định thời riêng, bước của nó có thể cách nhau rất lâu:
         * chỉ xét trục dẫn, nếu không đi chéo sẽ báo hết xung nhầm. */
        if (!a->running || follower(axis)) {
            pulse_quiet[axis] = 0;
            continue;
        }
        int32_t done = a->done;
        if (done != pulse_done[axis]) {
            pulse_done[axis] = done;
            pulse_quiet[axis] = 0;
            continue;
        }
        pulse_quiet[axis] += seconds;
        if (pulse_quiet[axis] >= RAIL_PULSE_DEAD_S) {
            settle_stopped("pulse");
            return;
        }
    }
}

#if RAIL_NOLOAD_CHECK
/* Có UART TMC: đang bước mà SG gần max liên tục → gần như không có tải / STEP không tới driver. */
static void check_noload(float seconds)
{
    bool measuring = false;
    bool free = true;
    bool warmed = false;

    for (int axis = 0; axis < RAIL_AXES; axis++) {
        const axis_t *a = &axes[axis];
        if (!a->running) {
            continue;
        }
        if (a->done >= RAIL_NOLOAD_SKIP) {
            warmed = true;
        }
        for (int i = 0; i < RAIL_MOTORS; i++) {
            if (!(a->mask & (1u << i))) {
                continue;
            }
            int load = rail_hal_load(i);
            if (load < 0) {
                continue;
            }
            measuring = true;
            if (load < RAIL_NOLOAD_SG) {
                free = false;
            }
        }
    }
    if (!measuring || !warmed) {
        noload_quiet = 0;
        return;
    }
    if (free) {
        noload_quiet += seconds;
        if (noload_quiet >= RAIL_NOLOAD_S) {
            request_stop("noload");
        }
    } else {
        noload_quiet = 0;
    }
}
#endif

static void cal_advance(void)
{
    unsigned open = rail_hal_limit_state();
    switch (cal_phase) {
    case CAL_BOTTOM:
        if (!cal_hit) break;
        cal_start(CAL_BOTTOM_BACK, RAIL_Z, -1, CAL_CLEAR_MM, 10, 0, 4u);
        return;
    case CAL_BOTTOM_BACK:
        if (open & 4u) break;
        cal_start(CAL_BOTTOM_LATCH, RAIL_Z, 1, CAL_CLEAR_MM * 2, 3, 4u, 0);
        return;
    case CAL_BOTTOM_LATCH:
        if (!cal_hit) break;
        axes[RAIL_Z].position = 0;
        cal_start(CAL_BOTTOM_CLEAR, RAIL_Z, -1, CAL_CLEAR_MM, 10, 0, 4u);
        return;
    case CAL_BOTTOM_CLEAR:
        if (open & 4u) break;
        axes[RAIL_Z].position = 0;
        cal_phase = CAL_IDLE;
        cal_expected = cal_allowed = 0;
        homed = true;
        copy(result, sizeof(result), "done");
        save_calibration = true;
        return;
    case CAL_LEFT:
        if (!cal_hit) break;
        cal_start(CAL_LEFT_BACK, RAIL_X, -1, CAL_CLEAR_MM, 10, 0, 1u);
        return;
    case CAL_LEFT_BACK:
        if (open & 1u) break;
        cal_start(CAL_LEFT_LATCH, RAIL_X, 1, CAL_CLEAR_MM * 2, 3, 1u, 0);
        return;
    case CAL_LEFT_LATCH:
        if (!cal_hit) break;
        axes[RAIL_X].position = 0;
        cal_start(CAL_LEFT_CLEAR, RAIL_X, -1, CAL_CLEAR_MM, 10, 0, 1u);
        return;
    case CAL_LEFT_CLEAR:
        if (open & 1u) break;
        axes[RAIL_X].position = 0;
        if (open & 4u)
            cal_start(CAL_BOTTOM_BACK, RAIL_Z, -1, CAL_CLEAR_MM, 10, 0, 4u);
        else
            cal_seek(CAL_BOTTOM, RAIL_Z, 1, 4u, 12);
        return;
    case CAL_TOP:
        if (!cal_hit) break;
        measured_z = -axes[RAIL_Z].position / cfg.spm[RAIL_Z];
        if (measured_z <= 2 * CAL_MARGIN_MM + 10) break;
        cal_start(CAL_TOP_BACK, RAIL_Z, 1, CAL_CLEAR_MM, 10, 0, 8u);
        return;
    case CAL_TOP_BACK:
        if (open & 8u) break;
        cal_target(CAL_RETURN_Z, RAIL_Z, -(int32_t)lroundf(CAL_CLEAR_MM * cfg.spm[RAIL_Z]));
        return;
    case CAL_RETURN_Z:
        cal_seek(CAL_RIGHT, RAIL_X, -1, 2u, 12);
        return;
    case CAL_RIGHT:
        if (!cal_hit) break;
        measured_x = -axes[RAIL_X].position / cfg.spm[RAIL_X];
        if (measured_x <= 2 * CAL_MARGIN_MM + 10) break;
        cal_start(CAL_RIGHT_BACK, RAIL_X, 1, CAL_CLEAR_MM, 10, 0, 2u);
        return;
    case CAL_RIGHT_BACK:
        if (open & 2u) break;
        cal_target(CAL_RETURN_X, RAIL_X, -(int32_t)lroundf(CAL_CLEAR_MM * cfg.spm[RAIL_X]));
        return;
    case CAL_RETURN_X:
        cfg.max_mm[RAIL_X] = measured_x - CAL_MARGIN_MM;
        cfg.max_mm[RAIL_Z] = measured_z - CAL_MARGIN_MM;
        cal_phase = CAL_IDLE;
        cal_expected = cal_allowed = 0;
        homed = true;
        copy(result, sizeof(result), "done");
        save_calibration = true;
        return;
    case CAL_IDLE:
        return;
    }
    settle_stopped((cal_phase == CAL_TOP || cal_phase == CAL_RIGHT) && cal_hit ? "size_invalid"
                   : cal_phase == CAL_BOTTOM_BACK || cal_phase == CAL_BOTTOM_CLEAR
                     || cal_phase == CAL_LEFT_BACK || cal_phase == CAL_LEFT_CLEAR
                     || cal_phase == CAL_TOP_BACK || cal_phase == CAL_RIGHT_BACK
                     ? "switch_open" : "home_timeout");
}

void rail_motion_tick(float seconds)
{
    rail_hal_lock();
    check_stall();
    if (!stopping) {
        check_pulse(seconds);
    }
#if RAIL_NOLOAD_CHECK
    if (!stopping) {
        check_noload(seconds);
    }
#endif
    if (cal_phase != CAL_IDLE && !any_running()) {
        cal_advance();
    }
    for (int axis = 0; axis < RAIL_AXES; axis++) {
        axis_t *a = &axes[axis];
        if (!a->running || follower(axis)) {
            continue;
        }
        float accel = a->accel;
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
    if (line.on && axes[line.leader].running) {
        /* để việc phát hiện kẹt biết trục theo đang chạy nhanh cỡ nào */
        axes[1 - line.leader].hz = axes[line.leader].hz * (float)line.part / (float)line.whole;
    }
    bool want = any_running() || (cfg.hold && !manual && hold_ok);
    if (want != enabled) {
        set_enabled(want);
    }
    rail_hal_unlock();
    if (save_calibration) {
        save_calibration = false;
        rail_hal_save_calibration();
    }
}

unsigned RAIL_ISR rail_motion_mask(int axis)
{
    unsigned mask = axes[axis].mask;
    if (line.on && axis == line.leader && line.error + line.part >= line.whole) {
        mask |= axes[1 - axis].mask;
    }
    return mask;
}

bool RAIL_ISR rail_motion_step(int axis)
{
    axis_t *a = &axes[axis];
    a->position += a->sign;
    if (a->done < ENDLESS - 1) {
        a->done++;
    }
    if (line.on && axis == line.leader) {
        line.error += line.part;
        if (line.error >= line.whole) {
            axis_t *other = &axes[1 - axis];
            line.error -= line.whole;
            other->position += other->sign;
            other->done++;
        }
    }
    return a->done < a->target;
}

void RAIL_ISR rail_motion_finished(int axis)
{
    axes[axis].running = false;
    axes[axis].mask = 0;
    if (line.on && axis == line.leader) {
        line.on = false;
        axes[1 - axis].running = false;
        axes[1 - axis].mask = 0;
    }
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
