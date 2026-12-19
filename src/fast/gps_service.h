#pragma once
#include "gps_speed.h"

void gps_app_start();
void gps_app_stop();
void gps_power_tick();  // добить выключение рельсов, если I2C был занят
void gps_app_tick();                 // читает UART, двигает сессию
const gps::GpsSession &gps_session();
void gps_debug_report();             // состояние UART/скорости для !P
