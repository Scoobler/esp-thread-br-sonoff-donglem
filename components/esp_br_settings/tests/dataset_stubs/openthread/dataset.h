#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "openthread/instance.h"

#define OT_OPERATIONAL_DATASET_MAX_LENGTH 254
#define OT_EXT_PAN_ID_SIZE 8

typedef enum { OT_ERROR_NONE = 0, OT_ERROR_NOT_FOUND = 23 } otError;

typedef struct {
    uint8_t mTlvs[OT_OPERATIONAL_DATASET_MAX_LENGTH];
    uint8_t mLength;
} otOperationalDatasetTlvs;

typedef struct {
    bool mIsNetworkKeyPresent;
    bool mIsChannelPresent;
    bool mIsPanIdPresent;
    bool mIsExtendedPanIdPresent;
    bool mIsActiveTimestampPresent;
} otOperationalDatasetComponents;

typedef struct {
    otOperationalDatasetComponents mComponents;
    struct { char m8[17]; } mNetworkName;
    uint8_t mChannel;
    uint16_t mPanId;
    struct { uint8_t m8[OT_EXT_PAN_ID_SIZE]; } mExtendedPanId;
} otOperationalDataset;

otError otDatasetParseTlvs(const otOperationalDatasetTlvs *tlvs, otOperationalDataset *dataset);
otError otDatasetGetActiveTlvs(otInstance *instance, otOperationalDatasetTlvs *tlvs);
otError otDatasetSetActiveTlvs(otInstance *instance, const otOperationalDatasetTlvs *tlvs);
