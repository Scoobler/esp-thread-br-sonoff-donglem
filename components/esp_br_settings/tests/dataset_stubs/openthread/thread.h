#pragma once

#include <stdbool.h>

#include "openthread/dataset.h"

typedef enum { OT_DEVICE_ROLE_DISABLED = 0, OT_DEVICE_ROLE_DETACHED = 1 } otDeviceRole;

otDeviceRole otThreadGetDeviceRole(otInstance *instance);
otError otThreadSetEnabled(otInstance *instance, bool enabled);
const char *otThreadErrorToString(otError error);
