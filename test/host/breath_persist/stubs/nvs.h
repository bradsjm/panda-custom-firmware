/** Host stub of nvs.h: an in-memory blob store with failure injection and a namespace log. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
typedef uint32_t nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h);
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len);
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *data, size_t len);
esp_err_t nvs_commit(nvs_handle_t h);
void nvs_close(nvs_handle_t h);
/* Test controls. Keys are the bare record names, as the store uses one namespace. */
extern int fake_nvs_fail_writes;    /* Failures still to inject; counts down. */
extern int fake_nvs_write_count;    /* Number of successful blob writes. */
extern int fake_nvs_attempt_count;  /* Number of set_blob attempts. */
extern char fake_nvs_opened[8][16]; /* Every namespace opened, in order. */
extern int fake_nvs_opened_n;       /* Number of entries. */
void fake_nvs_seed(const char *key, const void *data, size_t len);
size_t fake_nvs_read(const char *key, void *out, size_t cap);
void fake_nvs_reset(void);
