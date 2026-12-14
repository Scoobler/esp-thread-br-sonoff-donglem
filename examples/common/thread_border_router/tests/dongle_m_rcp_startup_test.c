/* Exercises the exact adapter called by Dongle-M app_main with host RCP/NVS substitutes. */

#include <assert.h>
#include <string.h>

#include "dongle_m_embedded_rcp.h"
#include "dongle_m_rcp_manager.h"
#include "dongle_m_rcp_manager_nvs.h"
#include "dongle_m_rcp_probe.h"
#include "dongle_m_rcp_startup.h"

static const char k_target[] = "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4";
static const dongle_m_embedded_rcp_t k_bundle = {
    .sha256 = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
    .spinel_version = k_target,
    .runtime_baud = 115200,
};
static bool s_have_record;
static dongle_m_rcp_transaction_t s_record;
static esp_err_t s_probe_error;
static uint32_t s_probe_baud;
static const char *s_probe_version;
static uint32_t s_after_install_baud;
static const char *s_after_install_version;
static unsigned s_probe_calls, s_install_calls, s_save_calls;

const dongle_m_embedded_rcp_t *dongle_m_embedded_rcp_get(void) { return &k_bundle; }
esp_err_t dongle_m_embedded_rcp_validate(void) { return ESP_OK; }

esp_err_t dongle_m_rcp_manager_nvs_load(void *context, dongle_m_rcp_transaction_t *record)
{
    (void)context;
    if (!s_have_record) return ESP_ERR_NOT_FOUND;
    *record = s_record;
    return ESP_OK;
}

esp_err_t dongle_m_rcp_manager_nvs_save(void *context, const dongle_m_rcp_transaction_t *record)
{
    (void)context;
    ++s_save_calls;
    s_record = *record;
    s_have_record = true;
    return ESP_OK;
}

esp_err_t dongle_m_rcp_probe_version(uint32_t *baud, char *version, size_t version_size)
{
    ++s_probe_calls;
    esp_err_t result = s_probe_error;
    const char *selected_version = s_probe_version;
    uint32_t selected_baud = s_probe_baud;
    if (s_install_calls != 0) {
        selected_version = s_after_install_version;
        selected_baud = s_after_install_baud;
        result = selected_version == NULL ? ESP_ERR_NOT_FOUND : ESP_OK;
    }
    if (result == ESP_OK) {
        assert(selected_version != NULL && strlen(selected_version) < version_size);
        strcpy(version, selected_version);
        *baud = selected_baud;
    }
    return result;
}

esp_err_t dongle_m_rcp_update_from_embedded(void)
{
    ++s_install_calls;
    return ESP_OK;
}

static esp_err_t old_shape_validate(void *context, char sha256[65])
{
    (void)context;
    memset(sha256, 'a', 64);
    sha256[64] = '\0';
    return ESP_OK;
}

static esp_err_t old_shape_probe(void *context, dongle_m_rcp_observation_t *observation)
{
    (void)context;
    return dongle_m_rcp_probe_version(&observation->baud, observation->version, sizeof(observation->version));
}

static esp_err_t old_shape_install(void *context)
{
    (void)context;
    return dongle_m_rcp_update_from_embedded();
}

static void reset_fake(void)
{
    s_have_record = false;
    memset(&s_record, 0, sizeof(s_record));
    s_probe_error = ESP_OK;
    s_probe_baud = 115200;
    s_probe_version = "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4; EFR32; May 1 2026";
    s_after_install_baud = 115200;
    s_after_install_version = "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4; EFR32; May 1 2026";
    s_probe_calls = s_install_calls = s_save_calls = 0;
}

static void test_startup_retains_compatible_244_115200(void)
{
    reset_fake();
    dongle_m_rcp_observation_t observation;
    assert(dongle_m_rcp_startup_run(&observation) == ESP_OK);
    assert(observation.operational && observation.baud == 115200);
    assert(s_probe_calls == 1 && s_install_calls == 0 && s_save_calls == 0);
}

static void test_startup_retains_compatible_245_460800(void)
{
    reset_fake();
    s_probe_baud = 460800;
    s_probe_version = "SL-OPENTHREAD/2.4.5.0_GitHub-797150858; EFR32; Aug 3 2026";
    dongle_m_rcp_observation_t observation;
    assert(dongle_m_rcp_startup_run(&observation) == ESP_OK);
    assert(observation.operational && observation.baud == 460800);
    assert(s_probe_calls == 1 && s_install_calls == 0 && s_save_calls == 0);
}

static void test_startup_recovers_when_no_compatible_rcp(void)
{
    reset_fake();
    s_probe_error = ESP_ERR_NOT_FOUND;
    dongle_m_rcp_observation_t observation;
    assert(dongle_m_rcp_startup_run(&observation) == ESP_OK);
    assert(observation.operational && observation.baud == 115200);
    assert(s_probe_calls == 2 && s_install_calls == 1);
    assert(s_record.attempts == 1 && s_record.phase == DONGLE_M_RCP_TRANSACTION_COMPLETE);
}

/* The old app_main initializer omitted these required fields.  The manager
 * rejected it before probe; the production adapter above is the regression fix. */
static void test_missing_target_configuration_fails_before_probe(void)
{
    reset_fake();
    dongle_m_rcp_manager_ops_t old_app_main_shape = {
        .load = dongle_m_rcp_manager_nvs_load,
        .save = dongle_m_rcp_manager_nvs_save,
        .validate_bundle = old_shape_validate,
        .probe = old_shape_probe,
        .install = old_shape_install,
    };
    dongle_m_rcp_observation_t observation;
    assert(dongle_m_rcp_manager_start(&old_app_main_shape, &observation) == ESP_ERR_INVALID_ARG);
    assert(s_probe_calls == 0);
}

int main(void)
{
    test_missing_target_configuration_fails_before_probe();
    test_startup_retains_compatible_244_115200();
    test_startup_retains_compatible_245_460800();
    test_startup_recovers_when_no_compatible_rcp();
    return 0;
}
