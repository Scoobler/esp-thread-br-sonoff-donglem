#include <assert.h>
#include <stddef.h>
#include "../../esp_ot_br_server/include/esp_br_http_security.h"

int main(void)
{
    assert(esp_br_settings_http_origin_allowed(NULL, "dongle.local", NULL));
    assert(esp_br_settings_http_origin_allowed(NULL, "192.168.1.2:80", NULL));
    assert(esp_br_settings_http_origin_allowed("http://DONGLE.local", "dongle.local:80", "same-origin"));
    assert(esp_br_settings_http_origin_allowed("http://192.168.1.2:8080", "192.168.1.2:8080", NULL));
    assert(esp_br_settings_http_origin_allowed("http://[fd00::1]:80", "[FD00::1]", "same-origin"));
    assert(!esp_br_settings_http_origin_allowed("null", "dongle.local", NULL));
    assert(!esp_br_settings_http_origin_allowed("http://evil.local", "dongle.local", NULL));
    assert(!esp_br_settings_http_origin_allowed("https://dongle.local", "dongle.local", NULL));
    assert(!esp_br_settings_http_origin_allowed("http://dongle.local/path", "dongle.local", NULL));
    assert(!esp_br_settings_http_origin_allowed("http://dongle.local:81", "dongle.local:80", NULL));
    assert(!esp_br_settings_http_origin_allowed("http://dongle.local:99999999999999999999", "dongle.local", NULL));
    assert(!esp_br_settings_http_origin_allowed("http://[fd00::1]junk", "[fd00::1]", NULL));
    assert(!esp_br_settings_http_origin_allowed("http://dongle.local", "dongle.local", "same-site"));
    assert(!esp_br_settings_http_origin_allowed("http://dongle.local", "dongle.local", "cross-site"));
    assert(esp_br_settings_http_json_content_type("application/json"));
    assert(esp_br_settings_http_json_content_type(" Application/JSON ; charset=utf-8"));
    assert(!esp_br_settings_http_json_content_type("text/plain"));
    assert(!esp_br_settings_http_json_content_type("application/jsonp"));
    assert(!esp_br_settings_http_json_content_type("application/json;"));
    return 0;
}
