// OpenSL ES emulation on SDL audio (audio.c).
#pragma once
#include "rt_host.h"
void audio_init(void);    // after rt_init and android_init: binds slCreateEngine, opens the audio device
