// Adds nvs_erase_key to the settings-suite nvs stub: the power family settings store calls it in the factory reset.
#pragma once
#include_next <nvs.h>
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key);
