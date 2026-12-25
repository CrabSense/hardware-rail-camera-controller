/*
 * 2026-11-29 20:59 (+07): thử phần chuyển động trên máy tính với phần cứng giả.
 * 2026-11-30 22:45 (+07): thêm chỉnh tay, tốc độ phần trăm, phát hiện kẹt.
 *   gcc -Wall -Wextra -Imain test/test_rail_motion.c main/rail_motion.c -lm -o /tmp/rail_test && /tmp/rail_test
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "rail_motion.h"

void rail_hal_save_calibration(void) {}

static struct {
    int running;
    uint32_t hz;
    uint32_t peak;
    uint32_t first;
    double due;
    long pulses[RAIL_MOTORS];
    int level[RAIL_MOTORS];
    int enabled;
    int locked;
} hw;
static int axis_running[RAIL_AXES];
static uint32_t axis_hz[RAIL_AXES];
static double axis_due[RAIL_AXES];

void rail_hal_lock(void) { assert(!hw.locked); hw.locked = 1; }
void rail_hal_unlock(void) { assert(hw.locked); hw.locked = 0; }
void rail_hal_direction(int motor_index, int level) { hw.level[motor_index] = level; }
void rail_hal_start(int axis, uint32_t hz)
{
    assert(!axis_running[axis]);
    axis_running[axis] = 1;
    axis_hz[axis] = hz;
    axis_due[axis] = 0;
    hw.first = hz;
}
void rail_hal_speed(int axis, uint32_t hz)
{
    axis_hz[axis] = hz;
    if (hz > hw.peak) {
        hw.peak = hz;
    }
}
void rail_hal_abort(int axis) { axis_running[axis] = 0; }
void rail_hal_enable(bool on) { hw.enabled = on; }
static unsigned stalls;
static bool drivers_ok = true;
unsigned rail_hal_stalls(void) { unsigned hit = stalls; stalls = 0; return hit; }
bool rail_hal_drivers_ready(void) { return drivers_ok; }
static int fake_load = -1;
int rail_hal_load(int motor_index) { (void)motor_index; return fake_load; }
static bool fake_limits_enabled;
static unsigned fake_limit_open;
bool rail_hal_limits_enabled(void) { return fake_limits_enabled; }
unsigned rail_hal_limit_state(void) { return fake_limit_open; }

/* Chạy mô phỏng tối đa seconds giây, dừng sớm khi mọi trục đã đứng. */
/* 2026-12-01 10:29 (+07): độ lệch khỏi đường thẳng lớn nhất (tính bằng bước) đo sau mỗi nhịp. */
static struct {
    int on;
    float start[RAIL_AXES], span[RAIL_AXES];   /* mm */
    float worst;                               /* mm */
} path;

static void watch_path(void)
{
    rail_status_t s;
    float x, z, along, off;
    if (!path.on) {
        return;
    }
    rail_motion_status(&s);
    x = s.x - path.start[RAIL_X];
    z = s.z - path.start[RAIL_Z];
    along = (x * path.span[RAIL_X] + z * path.span[RAIL_Z])
            / (path.span[RAIL_X] * path.span[RAIL_X] + path.span[RAIL_Z] * path.span[RAIL_Z]);
    off = hypotf(x - along * path.span[RAIL_X], z - along * path.span[RAIL_Z]);
    if (off > path.worst) {
        path.worst = off;
    }
}

static double run(double seconds)
{
    double t = 0;
    while (t < seconds) {
        for (int axis = 0; axis < RAIL_AXES; axis++) {
            if (!axis_running[axis]) {
                continue;
            }
            axis_due[axis] += axis_hz[axis] * 0.005;
            while (axis_due[axis] >= 1 && axis_running[axis]) {
                unsigned mask = rail_motion_mask(axis);
                axis_due[axis] -= 1;
                for (int i = 0; i < RAIL_MOTORS; i++) {
                    if (mask & (1u << i)) {
                        hw.pulses[i]++;
                    }
                }
                if (!rail_motion_step(axis)) {
                    axis_running[axis] = 0;
                    rail_motion_finished(axis);
                }
            }
        }
        rail_motion_tick(0.005f);
        watch_path();
        t += 0.005;
        if (!axis_running[0] && !axis_running[1]) {
            break;
        }
    }
    return t;
}

static rail_status_t status(void)
{
    rail_status_t s;
    rail_motion_status(&s);
    return s;
}

static void same_at(const char *got, const char *want, int line)
{
    if (want == NULL ? got != NULL : got == NULL || strcmp(got, want) != 0) {
        printf("line %d: got %s want %s\n", line, got ? got : "NULL", want ? want : "NULL");
        fflush(stdout);
        assert(0);
    }
}
#define same(got, want) same_at((got), (want), __LINE__)

static void fresh(void)
{
    rail_config_t c;
    memset(&hw, 0, sizeof(hw));
    memset(axis_running, 0, sizeof(axis_running));
    fake_limits_enabled = false;
    fake_limit_open = 0;
    rail_motion_defaults(&c);
    rail_motion_init(&c);
}

int main(void)
{
    rail_status_t s;

    /* chưa đặt gốc thì không đi tới vị trí tuyệt đối */
    fresh();
    rail_motion_tick(0.005f);
    assert(!hw.enabled);
    same(rail_motion_move("a", 10, 10, 0, 0, 0), "no_origin");

    /* 2026-12-01 21:56 (+07): giữ hộ bốn góc, khởi động lại là mất, chuỗi lạ bị từ chối */
    assert(strcmp(status().corners, ";;;") == 0);
    same(rail_motion_set_corners("0,0;0,450;630.5,450;"), NULL);
    assert(strcmp(status().corners, "0,0;0,450;630.5,450;") == 0);
    same(rail_motion_set_corners("\"}"), "bad_request");
    same(rail_motion_set_corners("0,0"), "bad_request");
    same(rail_motion_set_corners(""), "bad_request");
    rail_motion_forget_zero();                    /* bỏ gốc không xóa góc */
    assert(strcmp(status().corners, "0,0;0,450;630.5,450;") == 0);
    fresh();
    assert(strcmp(status().corners, ";;;") == 0);
    rail_motion_tick(0.005f);
    same(rail_motion_home("a", 0), "no_origin");

    /* đi tới đúng vị trí, hai động cơ đứng nhận cùng số xung, tăng tốc từ chậm */
    same(rail_motion_set_zero(), NULL);
    assert(hw.enabled);
    same(rail_motion_move("m1", 120.5f, 40, 50, 800, 600), NULL);
    assert(status().moving && status().result[0] == 0);
    assert(hw.first == 200);
    same(rail_motion_move("m2", 1, 1, 0, 0, 0), "busy");
    same(rail_motion_move("m1", 120.5f, 40, 50, 800, 600), NULL);
    double took = run(60);
    s = status();
    assert(!s.moving && s.homed);
    same(s.result, "done");
    same(s.last_id, "m1");
    /* 2026-12-01 20:01 (+07): lệnh move nhận tọa độ màn hình, vị trí controller là số đối. */
    assert(fabsf(s.x + 120.5f) < 0.001f && fabsf(s.z + 40) < 0.001f);
    assert(hw.pulses[0] == 9640 && hw.pulses[1] == 16000 && hw.pulses[2] == 16000);
    assert(hw.peak <= 50 * 200);
    assert(took > 2.4 && took < 8);
    assert(hw.enabled);                          /* giữ lực khi đã đặt gốc */

    /* lệnh trùng mã không chạy thêm, kể cả khi đã xong */
    same(rail_motion_move("m1", 0, 0, 0, 0, 0), NULL);
    assert(!status().moving && fabsf(status().x + 120.5f) < 0.001f);

    /* giới hạn mềm, máy chủ gửi kèm lệnh */
    same(rail_motion_move("l1", 801, 0, 0, 800, 600), "limit");
    same(rail_motion_move("l2", -1, 0, 0, 800, 600), "limit");
    same(rail_motion_move("l3", 0, 601, 0, 800, 600), "limit");
    same(rail_motion_move("l4", NAN, 0, 0, 0, 0), "bad_request");
    same(rail_motion_jog("j0", RAIL_X, -1001, 0, 800, 600), "limit");
    assert(!status().moving);

    /* tại chỗ thì xong ngay */
    same(rail_motion_move("s1", 120.5f, 40, 0, 0, 0), NULL);
    assert(!status().moving);
    same(status().result, "done");

    /* về gốc */
    same(rail_motion_home("h1", 50), NULL);
    run(60);
    s = status();
    same(s.result, "done");
    assert(s.x == 0 && s.z == 0);

    /* dừng giữa đường: có phanh, vẫn còn gốc */
    same(rail_motion_move("m3", 500, 0, 100, 800, 600), NULL);
    run(2);
    float before = status().x;
    rail_motion_stop(NULL);
    run(10);
    s = status();
    same(s.result, "stopped");
    assert(s.homed && s.x <= before && s.x > -500 && before - s.x < 60);

    /* mất Wi-Fi: báo lỗi */
    same(rail_motion_move("m4", 500, 100, 100, 800, 600), NULL);
    run(1);
    rail_motion_stop("wifi");
    run(10);
    s = status();
    same(s.result, "error");
    same(s.error, "wifi");

    /* dừng ngay khi vừa chạy */
    same(rail_motion_move("m5", 0, 0, 100, 800, 600), NULL);
    rail_motion_stop(NULL);
    run(10);
    same(status().result, "stopped");

    /* chưa đặt gốc chỉ được đi từng đoạn ngắn; xong vẫn giữ lực */
    fresh();
    same(rail_motion_jog("j1", RAIL_X, 1001, 0, 0, 0), "limit");
    same(rail_motion_jog("j2", 2, 5, 0, 0, 0), "bad_request");
    /* NVS jog_max cũ 100 mm không được kẹp lệnh 255 mm. */
    {
        rail_config_t nvs;
        rail_motion_get_config(&nvs);
        nvs.jog_max = 100;
        same(rail_motion_set_config(&nvs), NULL);
    }
    same(rail_motion_jog("j255", RAIL_X, 255, 0, 800, 600), NULL);
    run(30);
    rail_motion_stop(NULL);
    run(10);
    float before_jog = status().x;
    same(rail_motion_jog("j3", RAIL_X, -20, 0, 0, 0), NULL);
    assert(hw.level[0] == 1);
    run(30);
    assert(fabsf(status().x - (before_jog - 20)) < 0.001f && !status().homed);
    rail_motion_tick(0.005f);
    assert(hw.enabled);

    /* chạy thử từng động cơ làm mất gốc; hai động cơ đứng chung nhịp */
    fresh();
    rail_motion_set_zero();
    same(rail_motion_motor(2, 1), NULL);
    assert(!status().homed && status().motor_on[1] && !status().motor_on[2]);
    same(rail_motion_motor(3, 1), NULL);
    assert(status().motor_on[2]);
    same(rail_motion_motor(1, -1), NULL);
    same(rail_motion_move("x", 1, 1, 0, 0, 0), "busy");
    run(1);
    same(rail_motion_motor(2, 0), NULL);
    assert(!status().motor_on[1] && status().motor_on[2]);
    rail_motion_motor_hz(3, 800);
    run(1);
    assert(axis_hz[RAIL_Z] == 800);
    same(rail_motion_motor(3, 0), NULL);
    same(rail_motion_motor(1, 0), NULL);
    run(10);
    assert(!status().moving && hw.enabled);
    same(rail_motion_motor(4, 1), "bad_request");

    /* đang chạy theo mm thì không chạy thử; dừng một động cơ là dừng cả lượt */
    fresh();
    rail_motion_set_zero();
    same(rail_motion_move("m6", 300, 300, 40, 800, 600), NULL);
    same(rail_motion_motor(2, 1), "busy");
    run(1);
    same(rail_motion_motor(1, 0), NULL);
    run(10);
    s = status();
    same(s.result, "stopped");
    assert(s.x > -300 && s.z > -300 && s.homed);

    /* đảo chiều làm mất gốc; số vô lý bị thay bằng mặc định; hold = 0 thì thả động cơ */
    rail_config_t c;
    rail_motion_get_config(&c);
    c.invert[0] = true;
    same(rail_motion_set_config(&c), NULL);
    assert(!status().homed);
    c.spm[RAIL_X] = -5;
    c.hold = false;
    same(rail_motion_set_config(&c), NULL);
    rail_motion_get_config(&c);
    assert(c.spm[RAIL_X] == 80);
    rail_motion_set_zero();
    same(rail_motion_move("m7", 10, 0, 0, 0, 0), NULL);
    assert(hw.level[0] == 0);
    same(rail_motion_set_config(&c), "busy");
    same(rail_motion_set_zero(), "busy");
    run(30);
    rail_motion_tick(0.005f);
    assert(!hw.enabled);

    /* 2026-11-30 17:03 (+07): mất Wi-Fi hoặc kiosk gửi unzero thì bỏ gốc, phải setzero mới đi tiếp; vẫn giữ lực */
    fresh();
    rail_motion_set_zero();
    rail_motion_forget_zero();
    assert(!status().homed);
    rail_motion_tick(0.005f);
    assert(hw.enabled);
    same(rail_motion_move("u1", 10, 10, 0, 0, 0), "no_origin");
    same(rail_motion_home("u2", 0), "no_origin");
    same(rail_motion_jog("u3", RAIL_X, -50, 0, 0, 0), NULL);
    run(30);
    assert(fabsf(status().x + 50) < 0.001f);
    same(rail_motion_set_zero(), NULL);
    assert(status().homed && status().x == 0);

    /* đang chạy mà mất Wi-Fi: vẫn báo lỗi wifi, mất gốc, không nhận lệnh về gốc */
    same(rail_motion_move("u4", 500, 0, 100, 800, 600), NULL);
    run(1);
    rail_motion_stop("wifi");
    rail_motion_forget_zero();
    run(10);
    s = status();
    same(s.result, "error");
    same(s.error, "wifi");
    assert(!s.moving && !s.homed);
    same(rail_motion_home("u5", 0), "no_origin");

    /* 2026-11-30 17:10 (+07): khóa vùng an toàn, lệnh gửi giới hạn lớn hơn cũng không vượt được */
    fresh();
    rail_motion_get_config(&c);
    c.safe_mm[RAIL_X] = 300;
    c.safe_mm[RAIL_Z] = 200;
    same(rail_motion_set_config(&c), NULL);
    same(rail_motion_motor(1, 1), "limit");
    rail_motion_set_zero();
    same(rail_motion_move("z1", 301, 0, 0, 800, 600), "limit");
    same(rail_motion_move("z2", 0, 201, 0, 800, 600), "limit");
    same(rail_motion_jog("z3", RAIL_X, 801, 0, 800, 600), "limit");
    same(rail_motion_jog("z4", RAIL_X, -1, 0, 800, 600), NULL);
    run(30);
    same(rail_motion_move("z5", 300, 200, 100, 800, 600), NULL);
    run(60);
    assert(fabsf(status().x + 300) < 0.001f && fabsf(status().z + 200) < 0.001f);
    /* máy chủ gửi giới hạn nhỏ hơn thì theo số nhỏ hơn */
    same(rail_motion_move("z6", 280, 0, 0, 250, 600), "limit");
    same(rail_motion_motor(1, 0), NULL);
    rail_motion_get_config(&c);
    c.safe_mm[RAIL_X] = 0;
    c.safe_mm[RAIL_Z] = -3;
    same(rail_motion_set_config(&c), NULL);
    rail_motion_get_config(&c);
    assert(c.safe_mm[RAIL_Z] == 0);
    same(rail_motion_move("z7", 700, 0, 0, 800, 600), NULL);
    run(60);

    /* Boot không bật EN. Chỉnh tay thì nhả, mất gốc, không nhận lệnh chạy. */
    fresh();
    assert(!hw.enabled && !status().manual);
    rail_motion_set_zero();
    same(rail_motion_manual(true), NULL);
    assert(!hw.enabled && status().manual && !status().homed);
    rail_motion_tick(0.005f);
    assert(!hw.enabled);
    same(rail_motion_move("h1", 10, 10, 0, 0, 0), "manual");
    same(rail_motion_home("h2", 0), "manual");
    same(rail_motion_jog("h3", RAIL_X, 5, 0, 0, 0), "manual");
    same(rail_motion_motor(1, 1), "manual");
    same(rail_motion_manual(false), NULL);
    assert(hw.enabled && !status().manual && !status().homed);
    same(rail_motion_manual(true), NULL);
    same(rail_motion_set_zero(), NULL);
    assert(hw.enabled && !status().manual && status().homed);
    same(rail_motion_move("h4", 200, 0, 50, 800, 600), NULL);
    same(rail_motion_manual(true), "busy");
    run(60);

    /* tốc độ phần trăm: mỗi trục theo mức tối đa của chính nó */
    fresh();
    rail_motion_set_zero();
    hw.peak = 0;
    same(rail_motion_move("p1", 0, 100, RAIL_PERCENT(50), 800, 600), NULL);
    run(60);
    assert(hw.peak == RAIL_MAX_HZ / 2);
    hw.peak = 0;
    same(rail_motion_move("p2", 600, 100, RAIL_PERCENT(100), 800, 600), NULL);
    run(60);
    assert(hw.peak == RAIL_MAX_HZ);
    hw.peak = 0;
    same(rail_motion_move("p3", 590, 100, RAIL_PERCENT(250), 800, 600), NULL);
    run(60);
    assert(hw.peak <= RAIL_MAX_HZ);
    same(rail_motion_move("p4", 589, 100, RAIL_PERCENT(1), 800, 600), NULL);
    assert(hw.first == RAIL_MAX_HZ / 100);
    run(60);
    same(status().result, "done");

    /* phát hiện kẹt: tắt thì bỏ qua; bật thì dừng ngay, mất gốc, báo lỗi */
    fresh();
    rail_motion_set_zero();
    same(rail_motion_move("k0", 100, 0, 50, 800, 600), NULL);
    run(1);
    stalls = 1;
    run(60);
    same(status().result, "done");
    rail_motion_set_stall(true, 600);
    same(rail_motion_move("k1", 500, 300, 50, 800, 600), NULL);
    stalls = 1;                                   /* vừa chạy, đang lấy đà: bỏ qua */
    run(0.02);
    assert(status().moving && status().homed);
    run(1.5);
    stalls = 0x1u << 2;                           /* một động cơ đứng kẹt */
    float at_x = status().x;
    run(0.05);
    s = status();
    assert(!s.moving && !s.homed && s.x - at_x < 5);
    same(s.result, "error");
    same(s.error, "stall");
    assert(hw.enabled);
    /* động cơ của trục không chạy thì không tính; chạy quá chậm cũng không tính */
    rail_motion_set_zero();
    same(rail_motion_jog("k2", RAIL_X, -100, 50, 800, 600), NULL);
    run(1);
    stalls = 0x6;
    run(60);
    same(status().result, "done");
    same(rail_motion_jog("k3", RAIL_X, -40, 5, 800, 600), NULL);
    run(3);
    stalls = 1;
    run(60);
    same(status().result, "done");

    /* driver không trả lời thì không chạy, mã lệnh không bị ghi nhận */
    drivers_ok = false;
    same(rail_motion_jog("d1", RAIL_X, 5, 0, 800, 600), "driver");
    same(rail_motion_motor(1, 1), "driver");
    assert(!status().moving && strcmp(status().last_id, "d1") != 0);
    drivers_ok = true;
    same(rail_motion_jog("d1", RAIL_X, 5, 0, 800, 600), NULL);
    run(60);

    /* 2026-12-01 10:29 (+07): đổi cả X và Z thì chạy một đường thẳng, hai trục cùng tới đích. */
    {
        const float goals[][2] = { {100, 50}, {200, 3}, {3, 150}, {80, 80}, {0.5f, 120}, {300, 0.1f} };
        for (unsigned n = 0; n < sizeof(goals) / sizeof(goals[0]); n++) {
            float x = goals[n][0], z = goals[n][1];
            float speeds[] = { RAIL_PERCENT(100), RAIL_PERCENT(10), 0 };
            for (unsigned k = 0; k < 3; k++) {
                fresh();
                same(rail_motion_set_zero(), NULL);
                same(rail_motion_move("line", x, z, speeds[k], 500, 500), NULL);
                /* chỉ một bộ định thời chạy: trục nhiều bước hơn dẫn */
                assert(axis_running[RAIL_X] + axis_running[RAIL_Z] == 1);
                memset(&path, 0, sizeof(path));
                path.on = 1;
                path.span[RAIL_X] = -x;
                path.span[RAIL_Z] = -z;
                run(200);
                path.on = 0;
                s = status();
                assert(!s.moving && strcmp(s.result, "done") == 0);
                assert(fabsf(s.x + x) < 0.03f && fabsf(s.z + z) < 0.01f);
                assert(path.worst < 0.05f);       /* không quá một bước */
                assert(hw.pulses[0] == lroundf(x * 80) && hw.pulses[1] == lroundf(z * 400));
                assert(hw.pulses[1] == hw.pulses[2]);
                assert(hw.peak <= RAIL_MAX_HZ);
            }
        }

        /* đi chéo ngược về gốc vẫn thẳng, dừng giữa đường thì cả hai dừng trên đường đó */
        fresh();
        same(rail_motion_set_zero(), NULL);
        same(rail_motion_move("go", 200, 100, RAIL_PERCENT(50), 500, 500), NULL);
        run(200);
        same(rail_motion_home("back", RAIL_PERCENT(50)), NULL);
        memset(&path, 0, sizeof(path));
        path.on = 1;
        path.start[RAIL_X] = -200;
        path.start[RAIL_Z] = -100;
        path.span[RAIL_X] = 200;
        path.span[RAIL_Z] = 100;
        run(1.0);
        rail_motion_stop(NULL);
        run(200);
        path.on = 0;
        s = status();
        assert(!s.moving && s.homed && strcmp(s.result, "stopped") == 0);
        assert(s.x < -1 && s.x > -199 && path.worst < 0.05f);
        assert(fabsf(s.x - 2 * s.z) < 0.05f);

        /* kẹt ở động cơ của trục theo cũng dừng cả hai */
        fresh();
        rail_motion_set_stall(true, 100);
        same(rail_motion_set_zero(), NULL);
        same(rail_motion_move("jam", 400, 100, RAIL_PERCENT(50), 500, 500), NULL);  /* Z dẫn */
        run(1.0);
        stalls = 1;                                   /* động cơ ngang, trục theo */
        run(5);
        s = status();
        assert(!s.moving && !s.homed && strcmp(s.error, "stall") == 0);
        assert(s.x > -399);
    }

    /* hết xung: tick mà ISR không tăng done */
    rail_motion_set_zero();
    same(rail_motion_jog("p1", RAIL_X, -80, 50, 800, 600), NULL);
    assert(status().moving);
    for (int i = 0; i < 40; i++) {
        rail_motion_tick(0.005f);
    }
    s = status();
    assert(!s.moving && !s.homed);
    same(s.result, "error");
    same(s.error, "pulse");

#if RAIL_NOLOAD_CHECK
    /* TMC báo không tải khi SG gần max liên tục */
    fake_load = 1000;
    rail_motion_set_zero();
    same(rail_motion_jog("n1", RAIL_X, 200, 50, 800, 600), NULL);
    run(60);
    s = status();
    assert(!s.moving && !s.homed);
    same(s.result, "error");
    same(s.error, "noload");
    fake_load = -1;
#endif

    /* 2026-12-01 11:05 (+07): đi chéo mà một trục chỉ nhích rất ít: trục theo lâu mới có một bước, không phải hết xung. */
    fresh();
    rail_motion_set_zero();
    same(rail_motion_move("f1", 300, 0.1f, 10, 800, 600), NULL);
    run(60);
    s = status();
    assert(!s.moving && s.homed);
    same(s.result, "done");
    same(rail_motion_move("f2", 299.9f, 300, 5, 800, 600), NULL);
    run(120);
    s = status();
    assert(!s.moving && s.homed);
    same(s.result, "done");
    /* hết xung giữa lượt chạy chéo: lượt sau không còn kéo theo trục kia */
    same(rail_motion_move("f3", 100, 100, 10, 800, 600), NULL);
    for (int i = 0; i < 40; i++) {
        rail_motion_tick(0.005f);
    }
    same(status().error, "pulse");
    {
        float x = status().x, z = status().z;
        same(rail_motion_motor(2, 1), NULL);
        for (int i = 0; i < 200; i++) {
            if (axis_running[RAIL_Z]) {
                rail_motion_step(RAIL_Z);
            }
            if (axis_running[RAIL_X]) {
                rail_motion_step(RAIL_X);
            }
        }
        assert(status().x == x && status().z != z);
        rail_motion_stop(NULL);
        run(10);
    }

    /* Declared dimensions remain authoritative even with NC protection enabled. */
    fresh();
    fake_limits_enabled = true;
    same(rail_motion_jog("declared-size", RAIL_X, -5, 0, 900, 700), NULL);
    {
        rail_config_t declared;
        rail_motion_get_config(&declared);
        assert(declared.max_mm[RAIL_X] == 900 && declared.max_mm[RAIL_Z] == 700);
    }
    rail_motion_stop(NULL);
    run(10);

    /* Short closed pulses do not erase an open interval; stable closure resets it. */
    for (int edge = 0; edge < 4; edge++) {
        fresh();
        fake_limits_enabled = true;
        unsigned bit = 1u << edge;
        rail_motion_set_zero();

        same(rail_motion_jog("test-limit", axis, (edge % 2) ? -10 : 10, 0, 0, 0), NULL);
        assert(!rail_motion_limit_sample(bit, axis, 0));
        assert(!rail_motion_limit_sample(0, axis, 40000));
        assert(!rail_motion_limit_sample(0, axis, 60000));
        assert(!rail_motion_limit_sample(bit, axis, 70000));
        assert(!rail_motion_limit_sample(0, axis, 100000));
        assert(!rail_motion_limit_sample(bit, axis, 101000));
        assert(!rail_motion_limit_sample(bit, axis, 169999));
        assert(rail_motion_limit_sample(bit, axis, 170000));
        axis_running[axis] = 0;
        rail_motion_finished(axis);
        run(1.5);
        assert(!status().moving && status().homed);
        same(status().result, "error");
        same(status().error, ((const char *[]){"limit_left", "limit_right", "limit_bottom", "limit_top"})[edge]);
        same(rail_motion_jog("test-limit", axis, 10, 0, 0, 0), NULL);
        assert(!status().moving);
    }

    fresh();
    fake_limits_enabled = true;
    same(rail_motion_home("home-limit", 10), NULL);
    assert(!rail_motion_limit_sample(1, RAIL_X, 0));
    assert(rail_motion_limit_sample(1, RAIL_X, 100000));
    axis_running[RAIL_X] = 0;
    rail_motion_finished(RAIL_X);
    rail_motion_tick(0.005f);
    assert(status().moving && !status().homed);
    assert(!axis_running[RAIL_X] && axis_running[RAIL_Z]);
    assert(!rail_motion_limit_sample(1u | 2u | 8u, RAIL_Z, 110000));
    assert(!rail_motion_limit_sample(1u | 4u, RAIL_Z, 120000));
    assert(rail_motion_limit_sample(1u | 4u, RAIL_Z, 220000));
    axis_running[RAIL_Z] = 0;
    rail_motion_finished(RAIL_Z);
    rail_motion_tick(0.005f);
    assert(!status().moving && status().homed && status().x == 0 && status().z == 0);
    assert(!axis_running[RAIL_X] && !axis_running[RAIL_Z]);

    fresh();
    fake_limits_enabled = true;
    fake_limit_open = 1u;
    same(rail_motion_home("left-already-open", 10), NULL);
    assert(!axis_running[RAIL_X] && axis_running[RAIL_Z] && !status().homed);

    fresh();
    fake_limits_enabled = true;
    fake_limit_open = 5u;
    same(rail_motion_home("left-and-bottom-already-open", 10), NULL);
    assert(!axis_running[RAIL_X] && !axis_running[RAIL_Z]);
    assert(status().homed && status().x == 0 && status().z == 0);
    same(status().result, "done");

    fresh();
    fake_limits_enabled = true;
    fake_limit_open = 4u;
    same(rail_motion_home("bottom-already-open", 10), NULL);
    assert(axis_running[RAIL_X] && !axis_running[RAIL_Z]);
    fake_limit_open = 5u;
    assert(!rail_motion_limit_sample(fake_limit_open, RAIL_X, 0));
    assert(rail_motion_limit_sample(fake_limit_open, RAIL_X, 100000));
    axis_running[RAIL_X] = 0;
    rail_motion_finished(RAIL_X);
    rail_motion_tick(0.005f);
    assert(!axis_running[RAIL_X] && !axis_running[RAIL_Z] && status().homed);

    puts("rail motion OK");
    return 0;
}
