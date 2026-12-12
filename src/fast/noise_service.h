#pragma once
#include "noise_dsp.h"

bool noise_start();                 // PDM mic + задача захвата
void noise_stop();
bool noise_read(noise::Out &out);   // последний блок; false пока нет данных
void noise_reset();
