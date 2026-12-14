#pragma once

#include <stdbool.h>

#include "openthread/dataset.h"

bool otIp6IsEnabled(otInstance *instance);
otError otIp6SetEnabled(otInstance *instance, bool enabled);
