#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_br_settings.h"
#include "esp_openthread_lock.h"
#include "openthread/dataset.h"
#include "openthread/thread.h"

struct otInstance { int marker; };
static struct otInstance instance;
static bool instance_available;
static bool lock_available;
static bool active_dataset_available;
static bool ip6_enabled;
static uint32_t lock_timeout;
static unsigned lock_calls;
static unsigned lock_releases;
static unsigned dataset_set_calls;
static unsigned thread_set_calls;

otInstance *esp_openthread_get_instance(void)
{
    return instance_available ? &instance : NULL;
}

bool esp_openthread_lock_acquire(uint32_t timeout)
{
    lock_calls++;
    lock_timeout = timeout;
    return lock_available;
}

void esp_openthread_lock_release(void)
{
    lock_releases++;
}

otError otDatasetParseTlvs(const otOperationalDatasetTlvs *tlvs, otOperationalDataset *dataset)
{
    if (!tlvs || !tlvs->mLength) return OT_ERROR_NOT_FOUND;
    memset(dataset, 0, sizeof(*dataset));
    dataset->mComponents.mIsNetworkKeyPresent = true;
    dataset->mComponents.mIsChannelPresent = true;
    dataset->mComponents.mIsPanIdPresent = true;
    dataset->mComponents.mIsExtendedPanIdPresent = true;
    dataset->mComponents.mIsActiveTimestampPresent = true;
    memcpy(dataset->mNetworkName.m8, "HostTest", sizeof("HostTest"));
    dataset->mChannel = 15;
    dataset->mPanId = 0x1234;
    return OT_ERROR_NONE;
}

otError otDatasetGetActiveTlvs(otInstance *ins, otOperationalDatasetTlvs *tlvs)
{
    assert(ins == &instance);
    if (!active_dataset_available) return OT_ERROR_NOT_FOUND;
    memset(tlvs, 0, sizeof(*tlvs));
    tlvs->mLength = 3;
    memcpy(tlvs->mTlvs, "old", 3);
    return OT_ERROR_NONE;
}

otError otDatasetSetActiveTlvs(otInstance *ins, const otOperationalDatasetTlvs *tlvs)
{
    assert(ins == &instance);
    assert(tlvs && tlvs->mLength);
    dataset_set_calls++;
    return OT_ERROR_NONE;
}

otDeviceRole otThreadGetDeviceRole(otInstance *ins)
{
    assert(ins == &instance);
    return OT_DEVICE_ROLE_DISABLED;
}

otError otThreadSetEnabled(otInstance *ins, bool enabled)
{
    assert(ins == &instance);
    (void)enabled;
    thread_set_calls++;
    return OT_ERROR_NONE;
}

bool otIp6IsEnabled(otInstance *ins)
{
    assert(ins == &instance);
    return ip6_enabled;
}

otError otIp6SetEnabled(otInstance *ins, bool enabled)
{
    assert(ins == &instance);
    ip6_enabled = enabled;
    return OT_ERROR_NONE;
}

const char *otThreadErrorToString(otError error)
{
    (void)error;
    return "host-error";
}

static cJSON *request_with_dataset(void)
{
    cJSON *request = cJSON_CreateObject();
    assert(request);
    assert(cJSON_AddStringToObject(request, "tlvs", "010203") != NULL);
    return request;
}

static void reset_state(void)
{
    instance_available = false;
    lock_available = false;
    active_dataset_available = false;
    ip6_enabled = false;
    lock_timeout = 0;
    lock_calls = 0;
    lock_releases = 0;
    dataset_set_calls = 0;
    thread_set_calls = 0;
}

static void test_dataset_set_rejects_missing_instance_before_mutation(void)
{
    reset_state();
    cJSON *request = request_with_dataset();
    cJSON *result = cJSON_CreateObject();
    assert(esp_br_settings_management_dataset_set(request, result) == ESP_ERR_INVALID_STATE);
    assert(lock_calls == 0);
    assert(dataset_set_calls == 0 && thread_set_calls == 0);
    assert(cJSON_GetArraySize(result) == 0);
    cJSON_Delete(request);
    cJSON_Delete(result);
}

static void test_dataset_set_rejects_lock_timeout_before_mutation(void)
{
    reset_state();
    instance_available = true;
    lock_available = false;
    cJSON *request = request_with_dataset();
    cJSON *result = cJSON_CreateObject();
    assert(esp_br_settings_management_dataset_set(request, result) == ESP_ERR_INVALID_STATE);
    assert(lock_calls == 1 && lock_timeout == 1000);
    assert(lock_releases == 0);
    assert(dataset_set_calls == 0 && thread_set_calls == 0);
    assert(cJSON_GetArraySize(result) == 0);
    cJSON_Delete(request);
    cJSON_Delete(result);
}

static void test_dataset_set_executes_apply_after_bounded_lock(void)
{
    reset_state();
    instance_available = true;
    lock_available = true;
    cJSON *request = request_with_dataset();
    cJSON *result = cJSON_CreateObject();
    assert(esp_br_settings_management_dataset_set(request, result) == ESP_OK);
    assert(lock_calls == 1 && lock_timeout == 1000 && lock_releases == 1);
    assert(dataset_set_calls == 1 && thread_set_calls == 1);
    assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(result, "status")), "applied") == 0);
    cJSON_Delete(request);
    cJSON_Delete(result);
}

static void test_dataset_get_uses_the_same_bounded_availability_guard(void)
{
    reset_state();
    instance_available = true;
    lock_available = false;
    cJSON *result = cJSON_CreateObject();
    assert(esp_br_settings_management_dataset_get(result) == ESP_ERR_INVALID_STATE);
    assert(lock_calls == 1 && lock_timeout == 1000 && lock_releases == 0);
    assert(cJSON_GetArraySize(result) == 0);
    cJSON_Delete(result);
}

int main(void)
{
    test_dataset_set_rejects_missing_instance_before_mutation();
    test_dataset_set_rejects_lock_timeout_before_mutation();
    test_dataset_set_executes_apply_after_bounded_lock();
    test_dataset_get_uses_the_same_bounded_availability_guard();
    puts("production dataset management host tests passed");
    return 0;
}
