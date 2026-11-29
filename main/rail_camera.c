/*
 * 2026-11-29 20:55 (+07): đọc liên tục khung hình từ OV5647 để tự chỉnh sáng, khi có yêu cầu
 * thì bỏ vài khung cũ rồi nén khung tiếp theo thành JPEG bằng bộ nén phần cứng.
 */
#include "rail_camera.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "driver/jpeg_encode.h"
#include "esp_log.h"
#include "esp_video_device.h"
#include "esp_video_init.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "linux/videodev2.h"
#include "sdkconfig.h"

#define BUFFERS       3
#define SKIP_FRAMES   8          /* bỏ khung chụp trước khi khung ray đứng yên hoặc đèn bật */
#define JPEG_QUALITY  85
#define WAIT_MS       6000

static const char *TAG = "rail_cam";

static int fd = -1;
static uint8_t *buffers[BUFFERS];
static uint32_t width;
static uint32_t height;
static jpeg_encoder_handle_t encoder;
static uint8_t *jpeg;
static size_t jpeg_room;
static uint32_t jpeg_size;
static esp_err_t jpeg_result;
static SemaphoreHandle_t user_lock;    /* một người dùng ảnh tại một thời điểm */
static SemaphoreHandle_t state_lock;
static SemaphoreHandle_t picture_ready;
static int wanted;                     /* 0: không ai chờ; n: lấy khung thứ n */
static volatile bool ready;

static void encode(const uint8_t *frame)
{
    jpeg_encode_cfg_t config = {
        .width = width,
        .height = height,
        .src_type = JPEG_ENCODE_IN_FORMAT_RGB565,
        .sub_sample = JPEG_DOWN_SAMPLING_YUV422,
        .image_quality = JPEG_QUALITY,
    };
    jpeg_result = jpeg_encoder_process(encoder, &config, frame, width * height * 2,
                                       jpeg, jpeg_room, &jpeg_size);
}

static void camera_task(void *arg)
{
    (void)arg;
    while (1) {
        struct v4l2_buffer buffer = {
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
            .memory = V4L2_MEMORY_MMAP,
        };
        if (ioctl(fd, VIDIOC_DQBUF, &buffer) != 0) {
            ESP_LOGE(TAG, "mat khung hinh");
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        xSemaphoreTake(state_lock, portMAX_DELAY);
        if (wanted > 0 && (buffer.flags & V4L2_BUF_FLAG_DONE) && --wanted == 0) {
            encode(buffers[buffer.index]);
            xSemaphoreGive(picture_ready);
        }
        xSemaphoreGive(state_lock);
        if (ioctl(fd, VIDIOC_QBUF, &buffer) != 0) {
            ESP_LOGE(TAG, "khong tra duoc khung hinh");
        }
    }
}

static esp_err_t open_stream(void)
{
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    struct v4l2_format format = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
    struct v4l2_requestbuffers request = {
        .count = BUFFERS,
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .memory = V4L2_MEMORY_MMAP,
    };

    fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
    if (fd < 0 || ioctl(fd, VIDIOC_G_FMT, &format) != 0) {
        return ESP_ERR_NOT_FOUND;
    }
    width = format.fmt.pix.width;
    height = format.fmt.pix.height;
    format.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB565;
    if (ioctl(fd, VIDIOC_S_FMT, &format) != 0 || ioctl(fd, VIDIOC_REQBUFS, &request) != 0) {
        return ESP_FAIL;
    }
    for (int i = 0; i < BUFFERS; i++) {
        struct v4l2_buffer buffer = {
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
            .memory = V4L2_MEMORY_MMAP,
            .index = i,
        };
        if (ioctl(fd, VIDIOC_QUERYBUF, &buffer) != 0) {
            return ESP_FAIL;
        }
        buffers[i] = mmap(NULL, buffer.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, buffer.m.offset);
        if (buffers[i] == NULL || buffers[i] == MAP_FAILED || ioctl(fd, VIDIOC_QBUF, &buffer) != 0) {
            return ESP_ERR_NO_MEM;
        }
    }
    return ioctl(fd, VIDIOC_STREAMON, &type) == 0 ? ESP_OK : ESP_FAIL;
}

static esp_err_t start(void)
{
    static const esp_video_init_csi_config_t csi = {
        .sccb_config = {
            .init_sccb = true,
            .i2c_config = {
                .port = 0,
                .scl_pin = CONFIG_RAIL_CAMERA_SCL_GPIO,
                .sda_pin = CONFIG_RAIL_CAMERA_SDA_GPIO,
            },
            .freq = 100000,
        },
        .reset_pin = -1,
        .pwdn_pin = -1,
    };
    static const esp_video_init_config_t video = { .csi = &csi };
    jpeg_encode_engine_cfg_t engine = { .timeout_ms = 1000 };
    jpeg_encode_memory_alloc_cfg_t memory = { .buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER };

    esp_err_t err = esp_video_init(&video);
    if (err != ESP_OK) {
        return err;
    }
    err = open_stream();
    if (err != ESP_OK) {
        return err;
    }
    err = jpeg_new_encoder_engine(&engine, &encoder);
    if (err != ESP_OK) {
        return err;
    }
    jpeg = jpeg_alloc_encoder_mem((size_t)width * height / 2, &memory, &jpeg_room);
    if (jpeg == NULL) {
        return ESP_ERR_NO_MEM;
    }
    user_lock = xSemaphoreCreateMutex();
    state_lock = xSemaphoreCreateMutex();
    picture_ready = xSemaphoreCreateBinary();
    if (user_lock == NULL || state_lock == NULL || picture_ready == NULL
            || xTaskCreate(camera_task, "camera", 4096, NULL, 6, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/* Camera lỗi thì mạch vẫn chạy động cơ; lệnh chụp trả lỗi. */
void rail_camera_start(void)
{
    esp_err_t err = start();
    ready = err == ESP_OK;
    if (ready) {
        ESP_LOGI(TAG, "camera %" PRIu32 "x%" PRIu32, width, height);
    } else {
        ESP_LOGE(TAG, "khong mo duoc camera: %s. Kiem tra cap CSI va chan SCL %d, SDA %d",
                 esp_err_to_name(err), CONFIG_RAIL_CAMERA_SCL_GPIO, CONFIG_RAIL_CAMERA_SDA_GPIO);
    }
}

bool rail_camera_ready(void)
{
    return ready;
}

esp_err_t rail_camera_capture(const uint8_t **out, size_t *size)
{
    if (!ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(user_lock, pdMS_TO_TICKS(WAIT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    xSemaphoreTake(state_lock, portMAX_DELAY);
    xSemaphoreTake(picture_ready, 0);
    wanted = SKIP_FRAMES;
    xSemaphoreGive(state_lock);

    esp_err_t err = ESP_ERR_TIMEOUT;
    if (xSemaphoreTake(picture_ready, pdMS_TO_TICKS(WAIT_MS)) == pdTRUE) {
        err = jpeg_result;
    }
    if (err != ESP_OK) {
        xSemaphoreTake(state_lock, portMAX_DELAY);
        wanted = 0;
        xSemaphoreGive(state_lock);
        xSemaphoreGive(user_lock);
        return err;
    }
    *out = jpeg;
    *size = jpeg_size;
    return ESP_OK;
}

void rail_camera_release(void)
{
    xSemaphoreGive(user_lock);
}
