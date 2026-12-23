set(srcs)
set(embed)
if(CONFIG_ESP_BR_SETTINGS)
    list(APPEND srcs "src/esp_br_settings.c" "src/esp_br_settings_dataset.c")
    list(APPEND embed
         "web/settings.html"
         "web/radio.html"
         "web/extension.js"
         "web/backup_crypto.js"
         "web/crypto/noble-ciphers/aes.js"
         "web/crypto/noble-ciphers/_polyval.js"
         "web/crypto/noble-ciphers/cipher_utils.js"
         "web/crypto/noble-hashes/pbkdf2.js"
         "web/crypto/noble-hashes/hmac.js"
         "web/crypto/noble-hashes/sha2.js"
         "web/crypto/noble-hashes/_md.js"
         "web/crypto/noble-hashes/_u64.js"
         "web/crypto/noble-hashes/hash_utils.js")
endif()

set(priv_requires esp_event esp_timer esp_http_server esp_ot_br_server esp_ot_cli_extension esp_app_format esp_system nvs_flash openthread lwip)
# For IDF < 6.0, use IDF's built-in json component; for IDF >= 6.0 use managed cJSON component
if("${IDF_VERSION_MAJOR}" VERSION_LESS "6")
    list(APPEND priv_requires json)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES ${priv_requires}
                       EMBED_TXTFILES ${embed})
