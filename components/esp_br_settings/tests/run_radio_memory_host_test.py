#!/usr/bin/env python3
"""Exercise the production Radio memory handler against IDF's OpenThread headers."""

import json
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/esp_br_settings.c").read_text()
start = source.index("typedef struct {\n    multi_heap_info_t internal;")
end = source.index("static esp_err_t status_get_handler(", start)
handler = source[start:source.index("\n}", end) + 2]

stubs = r'''
#include "cJSON.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <openthread/message.h>

typedef int esp_err_t;
typedef struct { int status; } httpd_req_t;
typedef struct { size_t total_free_bytes, largest_free_block, minimum_free_bytes; } multi_heap_info_t;
#define JSON_CONTENT_TYPE "application/json"
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_SPIRAM 4
#define HTTPD_500_INTERNAL_SERVER_ERROR 500
static bool locked, external, unavailable;
static bool esp_br_settings_openthread_lock_acquire(otInstance **ins) {
    assert(!locked);
    *ins = NULL;
    return locked = !unavailable;
}
static void esp_openthread_lock_release(void) { assert(locked); locked = false; }
uint64_t otInstanceGetUptime(otInstance *ins) { assert(locked); return 5000000123ULL; }
void otMessageGetBufferInfo(otInstance *ins, otBufferInfo *b) {
    assert(locked);
    *b = (otBufferInfo){512, 384, 512,
        {1,2,3}, {2,3,4}, {3,4,5}, {4,5,6}, {5,6,7}, {6,7,8}, {7,8,9}, {8,9,UINT32_MAX}};
    if (!external) memset(b, 0xff, sizeof(*b));
}
static int64_t esp_timer_get_time(void) { return 6000000000000LL; }
static size_t heap_caps_get_total_size(unsigned caps) { assert(caps == 4); return external ? 2097152 : 0; }
static void heap_caps_get_info(multi_heap_info_t *info, unsigned caps) {
    assert(!locked && (caps == 3 || caps == 4));
    *info = caps == 3 ? (multi_heap_info_t){100, 50, 40} :
        external ? (multi_heap_info_t){2000000, 1500000, 900000} : (multi_heap_info_t){0};
}
#define OT_ERROR_NONE 0
#define httpd_resp_send_err(req, code, msg) (-1)
#define status_node(i) cJSON_CreateString("existing")
#define status_radio(i) cJSON_CreateObject()
#define status_mac_counters(i) cJSON_CreateObject()
#define status_mle_counters(i) cJSON_CreateObject()
#define status_neighbors(i) cJSON_CreateArray()
#define status_routers(i) cJSON_CreateArray()
#define status_children(i) cJSON_CreateArray()
#define status_trel(i) cJSON_CreateObject()
#define status_border_routing(i) cJSON_CreateObject()
#define status_services(i) cJSON_CreateObject()
#define envelope(error, result, msg) (result)
static int send_error(httpd_req_t *req, const char *status, const char *msg, cJSON *details) {
    assert(!locked && atoi(status) == 503);
    return 503;
}
static int send_json(httpd_req_t *req, const char *status, cJSON *result) {
    assert(!locked && atoi(status) == 200);
    char *json = cJSON_PrintUnformatted(result);
    assert(json);
    puts(json);
    cJSON_free(json);
    cJSON_Delete(result);
    return 0;
}
'''

main = r'''
int main(void) {
    httpd_req_t req = {200};
    external = true;
    assert(!status_get_handler(&req));
    external = false;
    assert(!status_get_handler(&req));
    unavailable = true;
    assert(status_get_handler(&req) == 503);
    char tiny[10];
    status_memory_t sample = {0};
    cJSON *result = cJSON_CreateObject();
    add_status_memory(result, &sample, tiny, sizeof(tiny));
    assert(!cJSON_GetObjectItem(result, "memory"));
    cJSON_Delete(result);
}
'''

with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp) / "probe"
    include = Path(os.environ["IDF_PATH"]) / "components/openthread/openthread/include"
    cjson = Path(os.environ["IDF_PATH"]) / "components/json/cJSON"
    subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Werror", "-I", include,
                    "-I", cjson, cjson / "cJSON.c", "-x", "c", "-", "-lm", "-o", binary], input=stubs + handler + main, text=True, check=True)
    normal, absent = map(json.loads, subprocess.check_output([binary]).splitlines())

result = normal["memory"]
assert normal["node"] == absent["node"] == "existing"
assert result["system_uptime_s"] == 6000000 and result["ot_uptime_s"] == 5000000
assert result["internal"] == dict(free=100, largest=50, minimum=40)
assert result["psram"] == dict(available=True, free=2000000, largest=1500000, minimum=900000)
assert result["buffers"] == dict(total=512, free=384, peak_used=512)
for i, key in enumerate("6lo_send 6lo_reassembly ipv6 mpl mle coap coap_secure application_coap".split(), 1):
    assert result["queues"][key] == dict(messages=i, buffers=i+1, bytes=i+2 if i < 8 else 4294967295)
assert absent["memory"]["psram"]["available"] is False
assert all(q["bytes"] == 4294967295 for q in absent["memory"]["queues"].values())
print("Radio memory handler passed")
