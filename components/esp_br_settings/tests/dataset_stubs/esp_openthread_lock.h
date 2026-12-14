#pragma once

#include <stdbool.h>
#include <stdint.h>

bool esp_openthread_lock_acquire(uint32_t timeout);
void esp_openthread_lock_release(void);
