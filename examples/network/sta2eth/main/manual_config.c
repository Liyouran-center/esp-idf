/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include "esp_wifi.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_http_server.h"
#include "dns_server.h"

static const char *TAG = "NCM_configuration";
static httpd_handle_t s_web_server = NULL;
static EventGroupHandle_t *s_flags = NULL;
static int s_success_bit;

/* Query values are still percent-encoded; each byte may expand to three (%XX) */
#define WIFI_QUERY_VAL_ENCODED_MAX (MAX_PASSPHRASE_LEN * 3 + 1)

/* Decodes '+' as space and %XX as the corresponding byte, in place */
static void url_decode(char *str)
{
    char *dst = str;
    while (*str) {
        if (*str == '+') {
            *dst++ = ' ';
            str++;
        } else if (*str == '%' && isxdigit((unsigned char)str[1]) && isxdigit((unsigned char)str[2])) {
            char hex[3] = { str[1], str[2], '\0' };
            *dst++ = (char) strtol(hex, NULL, 16);
            str += 3;
        } else {
            *dst++ = *str++;
        }
    }
    *dst = '\0';
}

bool is_provisioned(void)
{
    wifi_config_t wifi_cfg;
    if (esp_wifi_get_config(WIFI_IF_STA, &wifi_cfg) != ESP_OK) {
        return false;
    }

    if (strnlen((const char *) wifi_cfg.sta.ssid, sizeof(wifi_cfg.sta.ssid)) > 0) {
        return true;
    }

    return false;
}

static esp_err_t http_get_handler(httpd_req_t *req)
{
    const char page[] =
        "<!DOCTYPE html><html lang='zh-CN'><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>WiFi 配置</title><style>"
        "body{font-family:system-ui,sans-serif;background:#f4f6f8;margin:0;padding:24px;}"
        ".card{max-width:420px;margin:40px auto;background:#fff;border-radius:12px;"
        "box-shadow:0 2px 12px rgba(0,0,0,.1);padding:28px;}"
        "h2{margin:0 0 6px;font-size:20px;}"
        "p.tip{color:#666;font-size:13px;margin:0 0 20px;}"
        "label{display:block;font-size:14px;margin:14px 0 6px;color:#333;}"
        "input{width:100%;box-sizing:border-box;padding:10px;font-size:15px;"
        "border:1px solid #ccc;border-radius:8px;}"
        "button{margin-top:22px;width:100%;padding:12px;font-size:16px;border:0;"
        "border-radius:8px;background:#1a73e8;color:#fff;cursor:pointer;}"
        "</style></head><body><div class='card'>"
        "<h2>配置 WiFi</h2>"
        "<p class='tip'>输入路由器的 SSID 和密码。开放网络可留空密码。"
        "此页面不加密，仅用于初次配置。</p>"
        "<form action='/' method='get'>"
        "<label for='ssid'>WiFi 名称 (SSID)</label>"
        "<input type='text' id='ssid' name='ssid' required>"
        "<label for='password'>密码</label>"
        "<input type='password' id='password' name='password'>"
        "<button type='submit'>连接</button>"
        "</form></div></body></html>";
    char  *buf = NULL;
    size_t buf_len;
    buf_len = httpd_req_get_url_query_len(req) + 1;
    if (buf_len > 1) {
        buf = malloc(buf_len);
        if (httpd_req_get_url_query_str(req, buf, buf_len) == ESP_OK) {
            ESP_LOGI(TAG, "Found URL query => %s", buf);
            char param[WIFI_QUERY_VAL_ENCODED_MAX];
            wifi_config_t wifi_cfg = {0};

            if (httpd_query_key_value(buf, "ssid", param, sizeof(param)) == ESP_OK) {
                url_decode(param);
                ESP_LOGI(TAG, "ssid=%s", param);
                size_t ssid_len = strlen(param);
                if (ssid_len > 0 && ssid_len <= sizeof(wifi_cfg.sta.ssid)) {
                    memcpy(wifi_cfg.sta.ssid, param, ssid_len);
                }
            }
            if (httpd_query_key_value(buf, "password", param, sizeof(param)) == ESP_OK) {
                url_decode(param);
                ESP_LOGI(TAG, "password=%s", param);
                size_t pass_len = strlen(param);
                if (pass_len > 0 && pass_len <= sizeof(wifi_cfg.sta.password)) {
                    memcpy(wifi_cfg.sta.password, param, pass_len);
                }
            }

            if (strnlen((char *)wifi_cfg.sta.ssid, sizeof(wifi_cfg.sta.ssid)) > 0) {
                httpd_resp_set_type(req, "text/html; charset=utf-8");
                esp_wifi_set_mode(WIFI_MODE_STA);
                if (esp_wifi_set_storage(WIFI_STORAGE_FLASH) == ESP_OK &&
                        esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg) == ESP_OK) {
                    const char wifi_configured[] = "<meta charset='utf-8'><h1>正在连接...</h1><p>设备将尝试连接 WiFi，请查看串口日志。</p>";
                    ESP_LOGI(TAG, "WiFi settings accepted!");
                    httpd_resp_send(req, wifi_configured, strlen(wifi_configured));
                } else {
                    const char wifi_config_failed[] = "<meta charset='utf-8'><h1>WiFi 配置失败</h1>";
                    ESP_LOGE(TAG, "Failed to set WiFi config to flash");
                    httpd_resp_send(req, wifi_config_failed, strlen(wifi_config_failed));
                }

                free(buf);
                if (s_flags) {
                    xEventGroupSetBits(*s_flags, s_success_bit);
                }
                return ESP_OK;
            }
        }
        free(buf);
    }

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, page, strlen(page));

    return ESP_OK;
}

static const httpd_uri_t root = {
    .uri = "/",
    .method = HTTP_GET,
    .handler = http_get_handler,
};

static void start_webserver(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_open_sockets = 3;
    config.lru_purge_enable = true;

    // Start the httpd server
    ESP_LOGI(TAG, "Starting server on port: '%d'", config.server_port);
    if (httpd_start(&s_web_server, &config) == ESP_OK) {
        // Set URI handlers
        ESP_LOGI(TAG, "Registering URI handlers");
        httpd_register_uri_handler(s_web_server, &root);
    }
}

esp_err_t start_provisioning(EventGroupHandle_t *flags, int success_bit, int fail_bit)
{
    start_webserver();
    // Start the DNS server that will reply to "wifi.settings" with "usb" network interface address
    dns_server_config_t config = DNS_SERVER_CONFIG_SINGLE("wifi.settings" /* name */, "wired" /* USB netif ID */);
    start_dns_server(&config);

    s_flags = flags;
    s_success_bit = success_bit;
    return ESP_OK;
}
