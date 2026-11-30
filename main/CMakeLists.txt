# 2026-11-29 20:55 (+07): thêm chuyển động theo mm, phần cứng và camera.
# 2026-11-30 22:43 (+07): thêm TMC2209 qua UART (phát hiện kẹt).
idf_component_register(SRCS "rail_cam_controller.c" "rail_net.c" "json_field.c"
                            "rail_motion.c" "rail_hw.c" "rail_camera.c"
                            "rail_tmc.c" "rail_tmc_frame.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_driver_gpio esp_driver_gptimer esp_driver_jpeg
                             esp_timer esp_http_server esp_http_client
                             esp_wifi nvs_flash esp_event esp_netif esp_driver_uart)
