idf_component_register(SRCS "rail_cam_controller.c" "rail_net.c" "json_field.c"
                    REQUIRES esp_driver_gpio esp_driver_gptimer
                             esp_http_server esp_http_client
                             esp_wifi nvs_flash esp_event esp_netif)
