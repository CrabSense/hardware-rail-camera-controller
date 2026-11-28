#pragma once

void rail_net_start(void);
void rail_save_wifi(const char *ssid, const char *password);
void rail_save_kiosk(const char *url);
bool motor_exec(int motor_number, const char *cmd, int hz);
int motor_running(int motor_number);
