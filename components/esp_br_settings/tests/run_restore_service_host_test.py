#!/usr/bin/env python3
"""Compile the live restore-service functions against a fresh-NVS host backend."""
from pathlib import Path
import argparse
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[3]
SRC = ROOT / "components/esp_br_settings/src/esp_br_settings.c"
source = SRC.read_text()
BOARD_SRC = ROOT / "examples/common/thread_border_router/src/dongle_m_settings.c"
board_source = BOARD_SRC.read_text()

def extract_from(text, signature):
    start = text.index(signature)
    opening = text.index("{", start)
    depth = 0
    in_string = in_char = line_comment = block_comment = escape = False
    for pos in range(opening, len(text)):
        ch = text[pos]
        nxt = text[pos + 1] if pos + 1 < len(text) else ""
        if line_comment:
            if ch == "\n": line_comment = False
            continue
        if block_comment:
            if ch == "*" and nxt == "/": block_comment = False
            continue
        if in_string or in_char:
            if escape: escape = False
            elif ch == "\\": escape = True
            elif (in_string and ch == '"') or (in_char and ch == "'"):
                in_string = in_char = False
            continue
        if ch == "/" and nxt == "*": block_comment = True; continue
        if ch == "/" and nxt == "/": line_comment = True; continue
        if ch == '"': in_string = True; continue
        if ch == "'": in_char = True; continue
        if ch == "{": depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0: return text[start:pos + 1]
    raise RuntimeError(f"unterminated function: {signature}")

def extract(signature):
    return extract_from(source, signature)

functions = [
    "static int find_setting(", "static esp_err_t read_persisted_settings(",
    "static esp_err_t persist_setting_value(", "static esp_err_t persist_setting(",
    "static esp_err_t load_settings(", "static cJSON *value_to_json(",
    "static bool json_to_value(", "static bool update_settings(",
    "static bool persist_settings_for_restart(",
    "static cJSON *saved_advanced_settings(",
    "esp_err_t esp_br_settings_management_restore_readiness(",
    "static esp_err_t snapshot_wifi_configuration(",
    "static esp_err_t restore_wifi_snapshot(",
    "static bool backup_section_included(", "static bool backup_section_flags_valid(",
    "static bool restore_option_enabled(", "static esp_err_t restore_reply(",
    "static void restore_set_diagnostic(", "static bool restore_json_shape_valid(",
    "static bool restore_json_keys_unique(", "static esp_err_t restore_execute(",
    "esp_err_t esp_br_settings_management_restore_json(",
]

preamble = r'''#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"

typedef int esp_err_t;
typedef int otError;
typedef struct otInstance { int ready; } otInstance;
typedef enum { OT_DEVICE_ROLE_DISABLED, OT_DEVICE_ROLE_DETACHED, OT_DEVICE_ROLE_CHILD, OT_DEVICE_ROLE_ROUTER, OT_DEVICE_ROLE_LEADER } otDeviceRole;
typedef struct httpd_req httpd_req_t;
typedef int nvs_handle_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_NO_MEM 0x103
#define ESP_ERR_INVALID_STATE 0x104
#define ESP_ERR_NOT_SUPPORTED 0x105
#define ESP_ERR_NVS_NOT_FOUND 0x1102
#define NVS_READONLY 0
#define NVS_READWRITE 1
#define OT_ERROR_NONE 0
#define OT_ERROR_INVALID_ARGS 1
#define OT_ERROR_FAILED 2
#define BACKUP_FORMAT "dongle-m-backup"
#define BACKUP_VERSION 1
#define NVS_NAMESPACE "br_settings"
#define NVS_NETMODE "net_mode"
#define NVS_HOSTNAME "hostname"
#define HOSTNAME_MAX_LEN 32
#define DEFAULT_HOSTNAME "esp-ot-br"
#define CONFIG_ESP_BR_DONGLE_M_HOSTNAME "esp-ot-br"
#define CONFIG_ESP_BR_DONGLE_M_NETMODE_DEFAULT_ETHERNET 0
#define CONFIG_ESP_BR_DONGLE_M_NETMODE_DEFAULT_WIFI 0
#define WIFI_SSID_MAX_LEN 31
#define WIFI_PASSWORD_MAX_LEN 63
#define NUM_SETTINGS 1
#define CONFIG_OPENTHREAD_RADIO_TREL 1
#define CONFIG_ESP_BR_SETTINGS 1
#define ESP_BR_SETTINGS_RESTORE_MAX_JSON_BYTES 32768u
#define TAG "host_restore"
#define ESP_RETURN_ON_ERROR(expr, tag, msg) do { (void)(tag); (void)(msg); esp_err_t _e=(expr); if (_e != ESP_OK) return _e; } while (0)
typedef enum { SETTING_BOOL, SETTING_INT, SETTING_ENUM } setting_type_t;
typedef struct { const char *key, *nvs_key; setting_type_t type; int32_t min,max; const char *const *options; bool requires_restart; } setting_def_t;
static const setting_def_t s_settings[NUM_SETTINGS] = {{"router_eligible", "router_elig", SETTING_BOOL, 0, 1, NULL, true}};
static bool s_has_override[NUM_SETTINGS], s_settings_loaded, s_booted;
static atomic_bool s_settings_ot_ready;
static int32_t s_override[NUM_SETTINGS], s_default[NUM_SETTINGS];
static bool s_has_default[NUM_SETTINGS];
static otError s_apply_error[NUM_SETTINGS];
static otInstance *s_instance;
static bool s_lock_available;
static bool fail_wifi_password_once;
static const char *fail_readonly_namespace;
typedef enum { DONGLE_M_NETMODE_AUTO, DONGLE_M_NETMODE_ETHERNET, DONGLE_M_NETMODE_WIFI } dongle_m_netmode_t;
static const char *const k_netmode_names[] = {"auto", "ethernet", "wifi"};
static char s_hostname[HOSTNAME_MAX_LEN + 1];
static bool s_custom_hostname;
typedef esp_err_t (*device_restore_fn)(const cJSON *, cJSON *, bool);
typedef esp_err_t (*device_backup_fn)(cJSON *);
typedef esp_err_t (*device_snapshot_fn)(cJSON *);
static device_restore_fn s_device_restore;
static device_backup_fn s_device_backup;
static device_snapshot_fn s_device_snapshot;
static const char *err_name(esp_err_t e) { return e == ESP_OK ? "ESP_OK" : e == ESP_ERR_NVS_NOT_FOUND ? "ESP_ERR_NVS_NOT_FOUND" : e == ESP_ERR_INVALID_ARG ? "ESP_ERR_INVALID_ARG" : e == ESP_ERR_INVALID_STATE ? "ESP_ERR_INVALID_STATE" : "ESP_FAIL"; }
#define esp_err_to_name err_name

#define NS_MAX 8
static char namespaces[NS_MAX][16], handle_namespaces[NS_MAX][16];
static struct { char ns[16], key[16], value[96]; bool used; } nvs[NS_MAX];
static bool namespace_exists(const char *ns) { for (int i=0;i<NS_MAX;i++) if (namespaces[i][0] && !strcmp(namespaces[i],ns)) return true; return false; }
static int slot(const char *ns,const char *key) { for (int i=0;i<NS_MAX;i++) if (nvs[i].used && !strcmp(nvs[i].ns,ns) && !strcmp(nvs[i].key,key)) return i; return -1; }
static esp_err_t nvs_open(const char *ns,int mode,nvs_handle_t *h) { if(mode==NVS_READONLY&&fail_readonly_namespace&&!strcmp(ns,fail_readonly_namespace))return ESP_FAIL;int id=0;while(id<NS_MAX&&strcmp(handle_namespaces[id],ns))id++;if(id==NS_MAX){if(mode==NVS_READONLY)return ESP_ERR_NVS_NOT_FOUND;id=0;while(id<NS_MAX&&namespaces[id][0])id++;if(id==NS_MAX)return ESP_FAIL;strcpy(namespaces[id],ns);strcpy(handle_namespaces[id],ns);}if(!namespace_exists(ns)){if(mode==NVS_READONLY)return ESP_ERR_NVS_NOT_FOUND;strcpy(namespaces[id],ns);}*h=id;return ESP_OK; }
static void nvs_close(nvs_handle_t h) {(void)h;}
static esp_err_t nvs_commit(nvs_handle_t h) {(void)h;return ESP_OK;}
static esp_err_t alloc_key(const char *ns,const char *key) {int i=slot(ns,key);if(i>=0)return i;for(i=0;i<NS_MAX&&nvs[i].used;i++){}if(i==NS_MAX)return -1;nvs[i].used=true;strcpy(nvs[i].ns,ns);strcpy(nvs[i].key,key);return i;}
static esp_err_t nvs_get_i32(nvs_handle_t h,const char *key,int32_t *v) {int i=slot(handle_namespaces[h],key);if(i<0)return ESP_ERR_NVS_NOT_FOUND;*v=(int32_t)strtol(nvs[i].value,NULL,10);return ESP_OK;}
static esp_err_t nvs_set_i32(nvs_handle_t h,const char *key,int32_t v) {int i=alloc_key(handle_namespaces[h],key);if(i<0)return ESP_FAIL;snprintf(nvs[i].value,sizeof(nvs[i].value),"%d",v);return ESP_OK;}
static esp_err_t nvs_get_u8(nvs_handle_t h,const char *key,uint8_t *v) {int i=slot(handle_namespaces[h],key);if(i<0)return ESP_ERR_NVS_NOT_FOUND;*v=(uint8_t)strtol(nvs[i].value,NULL,10);return ESP_OK;}
static esp_err_t nvs_set_u8(nvs_handle_t h,const char *key,uint8_t v) {int i=alloc_key(handle_namespaces[h],key);if(i<0)return ESP_FAIL;snprintf(nvs[i].value,sizeof(nvs[i].value),"%u",v);return ESP_OK;}
static esp_err_t nvs_erase_key(nvs_handle_t h,const char *key) {int i=slot(handle_namespaces[h],key);if(i<0)return ESP_ERR_NVS_NOT_FOUND;nvs[i].used=false;return ESP_OK;}
static esp_err_t nvs_get_str(nvs_handle_t h,const char *key,char *v,size_t *len) {int i=slot(handle_namespaces[h],key);if(i<0)return ESP_ERR_NVS_NOT_FOUND;size_t need=strlen(nvs[i].value)+1;if(*len<need)return ESP_FAIL;memcpy(v,nvs[i].value,need);*len=need;return ESP_OK;}
static esp_err_t nvs_set_str(nvs_handle_t h,const char *key,const char *v) {int i=alloc_key(handle_namespaces[h],key);if(i<0)return ESP_FAIL;strcpy(nvs[i].value,v);return ESP_OK;}
static esp_err_t nvs_set_str_generic(const char *ns,const char *key,const char *v) {nvs_handle_t h;esp_err_t e=nvs_open(ns,NVS_READWRITE,&h);return e==ESP_OK?nvs_set_str(h,key,v):e;}
static otInstance *esp_openthread_get_instance(void) {return s_instance;}
static bool esp_br_settings_openthread_lock_acquire(otInstance **i) {if(!s_instance||!s_lock_available){if(i)*i=NULL;return false;}*i=s_instance;return true;}
static bool otDatasetIsCommissioned(otInstance *i) {(void)i;return false;}
static otDeviceRole otThreadGetDeviceRole(otInstance *i) {(void)i;return OT_DEVICE_ROLE_DISABLED;}
static void esp_openthread_lock_acquire(int t) {(void)t;}
static void esp_openthread_lock_release(void) {}
static otError apply_setting(otInstance *i,size_t n,bool boot) {(void)i;(void)n;(void)boot;return OT_ERROR_NONE;}
static const char *otThreadErrorToString(otError e) {(void)e;return "OT_ERROR";}
static esp_err_t esp_ot_wifi_config_set_ssid(const char *v) {return nvs_set_str_generic("wifi_config","ssid",v);}
static esp_err_t esp_ot_wifi_config_set_password(const char *v) {if(fail_wifi_password_once){fail_wifi_password_once=false;return ESP_FAIL;}return nvs_set_str_generic("wifi_config","password",v);}
typedef struct {uint8_t bytes[254];} otOperationalDatasetTlvs;
typedef struct {int valid;} otOperationalDataset;
static bool esp_br_settings_parse_dataset_tlvs(const char *s,otOperationalDatasetTlvs *t) {(void)t;return s&&strlen(s)>=4;}
static bool esp_br_settings_valid_dataset(const otOperationalDatasetTlvs *t,otOperationalDataset *d) {(void)t;d->valid=1;return true;}
static otError esp_br_settings_apply_dataset_locked(otInstance *i,const otOperationalDatasetTlvs *t,const char **r) {(void)i;(void)t;*r="applied";return OT_ERROR_NONE;}
static cJSON *envelope(int error,cJSON *result,const char *message) {cJSON *r=cJSON_CreateObject();cJSON_AddNumberToObject(r,"error",error);cJSON_AddStringToObject(r,"message",message);cJSON_AddItemToObject(r,"result",result);return r;}
static esp_err_t send_json(httpd_req_t *req,const char *status,cJSON *root) {(void)req;(void)status;cJSON_Delete(root);return ESP_OK;}
static cJSON *read_json_body(httpd_req_t *req) {(void)req;return NULL;}
static void secure_delete_json(cJSON *j) {cJSON_Delete(j);}
static esp_err_t apply_mdns_hostname(const char *hostname) {(void)hostname;return ESP_OK;}
static esp_err_t restore_wifi_snapshot(bool ssid_configured,const char *ssid,bool password_configured,const char *password);
'''

harness = r'''
static void run_case_mode(const char *name,const char *json,bool instance_visible,bool lock_available,bool booted,const char *expected) { cJSON *response=NULL; s_instance=instance_visible?(otInstance*)1:NULL; s_lock_available=lock_available; s_booted=booted; atomic_store(&s_settings_ot_ready,booted); esp_err_t e=esp_br_settings_management_restore_json(json,strlen(json),&response); assert(e==ESP_OK&&response); cJSON *result=cJSON_GetObjectItemCaseSensitive(response,"result"); cJSON *out=cJSON_GetObjectItemCaseSensitive(result,"outcome"); if(!out||strcmp(out->valuestring,expected)){char *p=cJSON_PrintUnformatted(response);fprintf(stderr,"%s: %s\n",name,p);abort();} cJSON_Delete(response); }
static void run_case(const char *name,const char *json,bool ready,const char *expected) {run_case_mode(name,json,ready,ready,ready,expected);}
static void assert_snapshot_error(const char *json,const char *section) {
 cJSON *response=NULL; s_instance=NULL; assert(esp_br_settings_management_restore_json(json,strlen(json),&response)==ESP_OK);
 const cJSON *result=cJSON_GetObjectItemCaseSensitive(response,"result");
 const cJSON *out=cJSON_GetObjectItemCaseSensitive(result,"outcome");
 const cJSON *diagnostic=cJSON_GetObjectItemCaseSensitive(result,"diagnostic");
 assert(out&&!strcmp(out->valuestring,"rejected_before_mutation"));
 assert(diagnostic&&!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(diagnostic,"phase")),"snapshot"));
 assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(diagnostic,"section")),section));
 assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(diagnostic,"code")),"ESP_FAIL"));
 cJSON_Delete(response);
}
int main(void) {
 s_device_restore=dongle_m_settings_restore; s_device_snapshot=dongle_m_settings_snapshot;
 const char *dev="{\"format\":\"dongle-m-backup\",\"version\":1,\"sections\":{\"device\":{\"netmode\":\"auto\",\"hostname\":\"dongle-m\"}}}";
 const char *adv="{\"format\":\"dongle-m-backup\",\"version\":1,\"sections\":{\"advanced_thread\":{\"router_eligible\":true}}}";
 const char *wifi="{\"format\":\"dongle-m-backup\",\"version\":1,\"sections\":{\"wifi\":{\"included\":true,\"ssid\":\"ThreadNet\",\"password\":\"not-a-real-secret\"}}}";
 run_case("device with no prior keys",dev,false,"applied"); memset(nvs,0,sizeof(nvs)); memset(namespaces,0,sizeof(namespaces)); memset(handle_namespaces,0,sizeof(handle_namespaces)); s_settings_loaded=false;
 run_case("advanced settings with missing namespace",adv,false,"applied"); assert(slot(NVS_NAMESPACE,"router_elig")>=0); memset(nvs,0,sizeof(nvs)); memset(namespaces,0,sizeof(namespaces)); memset(handle_namespaces,0,sizeof(handle_namespaces)); s_settings_loaded=false;
 /* ESP-IDF returns its singleton instance address before esp_openthread_init;
  * the lock mutexes are absent while Dongle-M waits in SoftAP provisioning. */
 s_settings_loaded=false;
 run_case_mode("singleton visible before OpenThread lock initialization",adv,true,false,false,"applied");
 assert(slot(NVS_NAMESPACE,"router_elig")>=0);
 cJSON *readiness=cJSON_CreateObject(); assert(esp_br_settings_management_restore_readiness(readiness)==ESP_OK);
 assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(readiness,"openthread_state")),"not_initialized"));
 assert(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(readiness,"dataset_write_ready"))); cJSON_Delete(readiness);
 memset(nvs,0,sizeof(nvs)); memset(namespaces,0,sizeof(namespaces)); memset(handle_namespaces,0,sizeof(handle_namespaces)); s_settings_loaded=false;
 run_case_mode("OpenThread lock exists before settings application",adv,true,true,false,"applied");
 assert(slot(NVS_NAMESPACE,"router_elig")>=0);
 memset(nvs,0,sizeof(nvs)); memset(namespaces,0,sizeof(namespaces)); memset(handle_namespaces,0,sizeof(handle_namespaces)); s_settings_loaded=false;
 run_case("advanced settings with a genuinely absent OpenThread instance",adv,false,"applied");
 memset(nvs,0,sizeof(nvs)); memset(namespaces,0,sizeof(namespaces)); memset(handle_namespaces,0,sizeof(handle_namespaces)); s_settings_loaded=false;
 fail_readonly_namespace="br_settings"; assert_snapshot_error(adv,"advanced_thread"); fail_readonly_namespace=NULL; assert(slot(NVS_NAMESPACE,"router_elig")<0);
 const char *device_only="{\"format\":\"dongle-m-backup\",\"version\":1,\"sections\":{\"device\":{\"netmode\":\"wifi\"}}}";
 fail_readonly_namespace="br"; assert_snapshot_error(device_only,"device"); fail_readonly_namespace=NULL; assert(slot("br","net_mode")<0);
 run_case("wifi with missing namespace",wifi,false,"applied"); assert(slot("wifi_config","ssid")>=0&&slot("wifi_config","password")>=0); memset(nvs,0,sizeof(nvs)); s_settings_loaded=false;
 fail_wifi_password_once=true; run_case("wifi rollback retains absent old keys",wifi,false,"failed_rolled_back"); assert(slot("wifi_config","ssid")<0&&slot("wifi_config","password")<0); memset(nvs,0,sizeof(nvs)); s_settings_loaded=false;
 const char *stage1="{\"format\":\"dongle-m-backup\",\"version\":1,\"sections\":{\"device\":{\"netmode\":\"wifi\",\"hostname\":\"mesh-node\"},\"advanced_thread\":{\"router_eligible\":true},\"wifi\":{\"included\":true,\"ssid\":\"ThreadNet\",\"password\":\"not-a-real-secret\"},\"active_thread_dataset\":{\"included\":false}}}";
 memset(nvs,0,sizeof(nvs)); memset(namespaces,0,sizeof(namespaces)); memset(handle_namespaces,0,sizeof(handle_namespaces)); memset(s_has_override,0,sizeof(s_has_override)); s_settings_loaded=false;
 fail_wifi_password_once=true; run_case("Stage 1 rollback preserves absent device, advanced and Wi-Fi keys",stage1,false,"failed_rolled_back");
 assert(slot("br","net_mode")<0&&slot("br","hostname")<0&&slot(NVS_NAMESPACE,"router_elig")<0&&slot("wifi_config","ssid")<0&&slot("wifi_config","password")<0);
 memset(nvs,0,sizeof(nvs)); memset(namespaces,0,sizeof(namespaces)); memset(handle_namespaces,0,sizeof(handle_namespaces)); memset(s_has_override,0,sizeof(s_has_override)); s_settings_loaded=false;
 run_case("all non-dataset Stage 1 sections under provisioning SoftAP",stage1,false,"applied"); assert(slot("br","net_mode")>=0&&slot("br","hostname")>=0&&slot(NVS_NAMESPACE,"router_elig")>=0&&slot("wifi_config","ssid")>=0);
 const char *stage2="{\"format\":\"dongle-m-backup\",\"version\":1,\"sections\":{\"active_thread_dataset\":{\"included\":true,\"tlvs\":\"00112233\"}}}";
 run_case("Stage 2 after readiness",stage2,true,"applied");
 memset(nvs,0,sizeof(nvs)); memset(namespaces,0,sizeof(namespaces)); memset(handle_namespaces,0,sizeof(handle_namespaces)); s_settings_loaded=false;
 run_case("advanced settings with operational OpenThread",adv,true,"applied"); assert(slot(NVS_NAMESPACE,"router_elig")>=0);
 readiness=cJSON_CreateObject(); assert(esp_br_settings_management_restore_readiness(readiness)==ESP_OK);
 assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(readiness,"openthread_state")),"ready")); cJSON_Delete(readiness);
 memset(nvs,0,sizeof(nvs)); memset(namespaces,0,sizeof(namespaces)); memset(handle_namespaces,0,sizeof(handle_namespaces)); s_settings_loaded=false;
 s_instance=(otInstance*)1; s_lock_available=false; s_booted=true; atomic_store(&s_settings_ot_ready,true);
 cJSON *contended=NULL; assert(esp_br_settings_management_restore_json(stage1,strlen(stage1),&contended)==ESP_OK);
 const cJSON *contended_result=cJSON_GetObjectItemCaseSensitive(contended,"result");
 const cJSON *contended_out=cJSON_GetObjectItemCaseSensitive(contended_result,"outcome");
 const cJSON *contended_diag=cJSON_GetObjectItemCaseSensitive(contended_result,"diagnostic");
 assert(contended_out&&!strcmp(contended_out->valuestring,"rejected_before_mutation"));
 assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(contended_diag,"phase")),"validation"));
 assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(contended_diag,"section")),"advanced_thread"));
 assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(contended_diag,"reason")),"thread_lock_unavailable"));
 assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(contended_diag,"code")),"ESP_ERR_INVALID_STATE"));
 assert(slot(NVS_NAMESPACE,"router_elig")<0&&slot("br","net_mode")<0&&slot("wifi_config","ssid")<0); cJSON_Delete(contended);
 readiness=cJSON_CreateObject(); assert(esp_br_settings_management_restore_readiness(readiness)==ESP_OK);
 assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(readiness,"openthread_state")),"lock_unavailable")); cJSON_Delete(readiness);
 puts("production restore-service host tests passed (live board callbacks, absent-key rollback, three Stage 1 sections, then Stage 2)"); return 0;
}
'''

board_functions = [
    "static dongle_m_netmode_t default_netmode(",
    "static bool hostname_valid(const char *hostname)\n{",
    "static esp_err_t stored_netmode_read(",
    "static esp_err_t stored_hostname_read(",
    "static esp_err_t store_netmode(",
    "static esp_err_t reset_netmode(",
    "static esp_err_t store_hostname(",
    "esp_err_t dongle_m_settings_snapshot(cJSON *section)\n{",
    "esp_err_t dongle_m_settings_restore(const cJSON *section, cJSON *warnings, bool apply)\n{",
]
board_text = "\n\n".join(extract_from(board_source, sig) for sig in board_functions)
board_text = re.sub(r"\bNVS_NAMESPACE\b", '"br"', board_text)
functions_text = "\n\n".join(extract(sig) for sig in functions) + "\n\n" + board_text

usb_adapter = r'''
esp_err_t test_production_restore_json(const char *json, size_t length, cJSON **response) {
    s_device_restore = dongle_m_settings_restore;
    s_device_snapshot = dongle_m_settings_snapshot;
    return esp_br_settings_management_restore_json(json, length, response);
}
'''
def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cjson-dir", type=Path, required=True,
                        help="directory containing cJSON.c and cJSON.h")
    parser.add_argument("--cc", default="cc", help="host C compiler")
    parser.add_argument("--generate-usb-service", type=Path, metavar="PATH",
                        help="write the extracted service source for the USB harness")
    args = parser.parse_args()
    cjson = args.cjson_dir
    if not (cjson / "cJSON.c").is_file() or not (cjson / "cJSON.h").is_file():
        parser.error(f"cJSON sources not found in {cjson}")

    if args.generate_usb_service:
        usb_functions = [signature for signature in functions
                         if signature != "esp_err_t esp_br_settings_management_restore_readiness("]
        usb_functions_text = "\n\n".join(extract(sig) for sig in usb_functions) + "\n\n" + board_text
        args.generate_usb_service.write_text(preamble + "\n#define esp_br_settings_management_restore_json test_actual_restore_json\n" + usb_functions_text + "\n" + usb_adapter)
        return

    with tempfile.TemporaryDirectory(prefix="restore-service-host-") as td:
        td = Path(td)
        unit = td / "restore_service_host.c"
        unit.write_text(preamble + "\n" + functions_text + "\n" + harness)
        binary = td / "restore_service_host"
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-variable", "-fsanitize=address,undefined", f"-I{cjson}", str(unit), str(cjson / "cJSON.c"), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
