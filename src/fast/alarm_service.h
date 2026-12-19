// alarm_service.h — NVS + platform bridge for the jetalarm::Engine/alarmui::App.
#pragma once
#include <stdint.h>
#include <time.h>

#include "alarm_app.h"  // alarmui::Input, jetalarm::Config, jetalarm::Engine

// Hooks supplied by main_fast.cpp: wake the panel and leave the alarm screen.
void alarm_set_ui_hooks(void (*wake_display)(), void (*leave)());

bool alarm_begin();
void alarm_loop(const alarmui::Input &in);
void alarm_open();
void alarm_close();
void alarm_draw(float dy = 0);
bool alarm_visible();
bool alarm_modal();
bool alarm_ringing();

uint16_t alarm_minutes();
uint8_t alarm_days();
uint8_t alarm_snooze_min();
bool alarm_enabled();
int64_t alarm_snoozed_until();
int alarm_snooze_count();
int32_t alarm_minutes_until();
void alarm_debug_report();

void alarm_set_minutes(uint16_t m);
void alarm_set_enabled(bool on);
void alarm_set_days(uint8_t days);
void alarm_set_snooze(uint8_t minutes);
void alarm_flush();
void alarm_dismiss();
void alarm_force_ring();
