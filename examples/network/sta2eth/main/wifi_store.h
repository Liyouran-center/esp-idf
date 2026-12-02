/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define WIFI_STORE_MAX_NETWORKS 5
#define WIFI_STORE_SSID_MAX     32
#define WIFI_STORE_PASS_MAX     64

typedef struct {
    char ssid[WIFI_STORE_SSID_MAX + 1];
    char password[WIFI_STORE_PASS_MAX + 1];
} wifi_net_t;

/* Saved WiFi networks, kept in saving order. They are tried in this order when connecting. */
uint8_t wifi_store_count(void);
esp_err_t wifi_store_get(uint8_t index, wifi_net_t *out);
/* Adds a network, or updates the password if the SSID is already saved.
 * When the list is full, the oldest entry is dropped. */
esp_err_t wifi_store_add(const char *ssid, const char *password);
esp_err_t wifi_store_remove(uint8_t index);

/* Counts this power-on. Returns true when the device was powered on
 * POWER_CYCLE_THRESHOLD times in a row, meaning provisioning should be entered. */
bool power_cycle_check(void);
