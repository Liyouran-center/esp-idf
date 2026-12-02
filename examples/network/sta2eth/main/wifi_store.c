/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "wifi_store.h"

static const char *TAG = "wifi_store";

#define STORE_NAMESPACE     "sta2eth"
#define STORE_KEY_NETWORKS  "wifi_list"
#define STORE_KEY_BOOT_CNT  "boot_cnt"

/* Power on the device this many times in a row to enter provisioning */
#define POWER_CYCLE_THRESHOLD   3
/* The counter is cleared once the device has been running this long */
#define POWER_CYCLE_STABLE_US   (10ULL * 1000 * 1000)

typedef struct {
    uint8_t count;
    wifi_net_t nets[WIFI_STORE_MAX_NETWORKS];
} wifi_store_t;

static esp_err_t store_load(wifi_store_t *s)
{
    memset(s, 0, sizeof(*s));
    nvs_handle_t h;
    esp_err_t err = nvs_open(STORE_NAMESPACE, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return err;
    }
    size_t len = sizeof(*s);
    err = nvs_get_blob(h, STORE_KEY_NETWORKS, s, &len);
    nvs_close(h);
    if (err != ESP_OK) {
        memset(s, 0, sizeof(*s));
        return err;
    }
    if (len != sizeof(*s) || s->count > WIFI_STORE_MAX_NETWORKS) {
        memset(s, 0, sizeof(*s));
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

static esp_err_t store_save(const wifi_store_t *s)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(STORE_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(h, STORE_KEY_NETWORKS, s, sizeof(*s));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

uint8_t wifi_store_count(void)
{
    wifi_store_t s;
    if (store_load(&s) != ESP_OK) {
        return 0;
    }
    return s.count;
}

esp_err_t wifi_store_get(uint8_t index, wifi_net_t *out)
{
    wifi_store_t s;
    esp_err_t err = store_load(&s);
    if (err != ESP_OK) {
        return err;
    }
    if (index >= s.count) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = s.nets[index];
    return ESP_OK;
}

esp_err_t wifi_store_add(const char *ssid, const char *password)
{
    if (ssid == NULL || ssid[0] == '\0' || strlen(ssid) > WIFI_STORE_SSID_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (password == NULL || strlen(password) > WIFI_STORE_PASS_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_store_t s;
    if (store_load(&s) != ESP_OK) {
        memset(&s, 0, sizeof(s));
    }

    for (uint8_t i = 0; i < s.count; i++) {
        if (strcmp(s.nets[i].ssid, ssid) == 0) {
            strcpy(s.nets[i].password, password);
            ESP_LOGI(TAG, "Updated saved network '%s'", ssid);
            return store_save(&s);
        }
    }

    if (s.count == WIFI_STORE_MAX_NETWORKS) {
        /* Drop the oldest entry to make room */
        memmove(&s.nets[0], &s.nets[1], sizeof(wifi_net_t) * (WIFI_STORE_MAX_NETWORKS - 1));
        s.count--;
    }
    strcpy(s.nets[s.count].ssid, ssid);
    strcpy(s.nets[s.count].password, password);
    s.count++;
    ESP_LOGI(TAG, "Saved network '%s' (%d total)", ssid, s.count);
    return store_save(&s);
}

esp_err_t wifi_store_remove(uint8_t index)
{
    wifi_store_t s;
    esp_err_t err = store_load(&s);
    if (err != ESP_OK) {
        return err;
    }
    if (index >= s.count) {
        return ESP_ERR_INVALID_ARG;
    }
    memmove(&s.nets[index], &s.nets[index + 1], sizeof(wifi_net_t) * (s.count - index - 1));
    s.count--;
    memset(&s.nets[s.count], 0, sizeof(wifi_net_t));
    return store_save(&s);
}

/* Writes the boot counter. Used both from app_main and from the timer callback. */
static void boot_count_write(uint8_t value)
{
    nvs_handle_t h;
    if (nvs_open(STORE_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_u8(h, STORE_KEY_BOOT_CNT, value);
    nvs_commit(h);
    nvs_close(h);
}

static void boot_count_clear_cb(void *arg)
{
    ESP_LOGI(TAG, "Device stable, power-on counter cleared");
    boot_count_write(0);
}

bool power_cycle_check(void)
{
    uint8_t cnt = 0;
    nvs_handle_t h;
    if (nvs_open(STORE_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, STORE_KEY_BOOT_CNT, &cnt);
        nvs_close(h);
    }

    cnt++;
    bool force = cnt >= POWER_CYCLE_THRESHOLD;
    ESP_LOGI(TAG, "Power-on count: %d / %d", cnt, POWER_CYCLE_THRESHOLD);

    if (force) {
        ESP_LOGW(TAG, "Power cycled %d times in a row, entering provisioning", cnt);
        boot_count_write(0);
        return true;
    }

    boot_count_write(cnt);

    /* Clear the counter only if the device keeps running, so that quick
     * power cycles add up while a normal long run does not. */
    esp_timer_handle_t timer;
    const esp_timer_create_args_t args = {
        .callback = boot_count_clear_cb,
        .name = "boot_clear",
    };
    if (esp_timer_create(&args, &timer) == ESP_OK) {
        esp_timer_start_once(timer, POWER_CYCLE_STABLE_US);
    }
    return false;
}
