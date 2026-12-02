/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>
#include "esp_wifi.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_http_server.h"
#include "dns_server.h"
#include "wifi_store.h"

static const char *TAG = "NCM_configuration";
static httpd_handle_t s_web_server = NULL;
static EventGroupHandle_t *s_flags = NULL;
static int s_success_bit;

/* Query values are still percent-encoded; each byte may expand to three (%XX) */
#define WIFI_QUERY_VAL_ENCODED_MAX (MAX_PASSPHRASE_LEN * 3 + 1)
#define SCAN_MAX_AP   20
#define PAGE_BUF_SIZE 4096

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

/* Reads one query parameter from the request, decoded. Returns false if it is missing. */
static bool get_query_param(httpd_req_t *req, const char *key, char *out, size_t out_len)
{
    bool found = false;
    size_t buf_len = httpd_req_get_url_query_len(req) + 1;
    if (buf_len > 1) {
        char *buf = malloc(buf_len);
        if (buf && httpd_req_get_url_query_str(req, buf, buf_len) == ESP_OK) {
            char encoded[WIFI_QUERY_VAL_ENCODED_MAX];
            if (httpd_query_key_value(buf, key, encoded, sizeof(encoded)) == ESP_OK) {
                url_decode(encoded);
                strncpy(out, encoded, out_len - 1);
                out[out_len - 1] = '\0';
                found = true;
            }
        }
        free(buf);
    }
    return found;
}

/* Appends formatted text to a bounded buffer */
static void append(char *buf, size_t *len, size_t cap, const char *fmt, ...)
{
    if (*len >= cap) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *len, cap - *len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        *len = (size_t)n < cap - *len ? *len + (size_t)n : cap - 1;
    }
}

/* Escapes text for HTML: & < > " ' */
static void html_escape(const char *src, char *dst, size_t dst_len)
{
    size_t d = 0;
    for (; *src && d + 6 < dst_len; src++) {
        const char *rep = NULL;
        switch (*src) {
        case '&': rep = "&amp;"; break;
        case '<': rep = "&lt;"; break;
        case '>': rep = "&gt;"; break;
        case '"': rep = "&quot;"; break;
        case '\'': rep = "&#39;"; break;
        default: break;
        }
        if (rep) {
            size_t n = strlen(rep);
            memcpy(dst + d, rep, n);
            d += n;
        } else {
            dst[d++] = *src;
        }
    }
    dst[d] = '\0';
}

/* Escapes text for a JSON string: " and \ and control characters */
static void json_escape(const char *src, char *dst, size_t dst_len)
{
    size_t d = 0;
    for (; *src && d + 7 < dst_len; src++) {
        unsigned char c = (unsigned char)*src;
        if (c == '"' || c == '\\') {
            dst[d++] = '\\';
            dst[d++] = (char)c;
        } else if (c < 0x20) {
            dst[d++] = ' ';
        } else {
            dst[d++] = (char)c;
        }
    }
    dst[d] = '\0';
}

bool is_provisioned(void)
{
    if (wifi_store_count() > 0) {
        return true;
    }

    /* Migrate a single network saved by the earlier firmware */
    wifi_config_t wifi_cfg;
    if (esp_wifi_get_config(WIFI_IF_STA, &wifi_cfg) == ESP_OK && wifi_cfg.sta.ssid[0] != '\0') {
        char ssid[WIFI_STORE_SSID_MAX + 1] = {0};
        char pass[WIFI_STORE_PASS_MAX + 1] = {0};
        memcpy(ssid, wifi_cfg.sta.ssid, sizeof(wifi_cfg.sta.ssid));
        memcpy(pass, wifi_cfg.sta.password, sizeof(wifi_cfg.sta.password));
        return wifi_store_add(ssid, pass) == ESP_OK;
    }

    return false;
}

static const char page_head[] =
    "<!DOCTYPE html><html lang='zh-CN'><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>WiFi 配置</title><style>"
    "body{font-family:system-ui,sans-serif;background:#f4f6f8;margin:0;padding:24px;}"
    ".card{max-width:440px;margin:24px auto;background:#fff;border-radius:12px;"
    "box-shadow:0 2px 12px rgba(0,0,0,.1);padding:24px;}"
    "h2{margin:0 0 6px;font-size:20px;}h3{margin:22px 0 8px;font-size:16px;}"
    "p.tip{color:#666;font-size:13px;margin:0 0 12px;}"
    "label{display:block;font-size:14px;margin:12px 0 6px;color:#333;}"
    "input{width:100%;box-sizing:border-box;padding:10px;font-size:15px;"
    "border:1px solid #ccc;border-radius:8px;}"
    "button,.btn{display:block;box-sizing:border-box;margin-top:12px;width:100%;padding:12px;"
    "font-size:15px;border:0;border-radius:8px;background:#1a73e8;color:#fff;cursor:pointer;"
    "text-align:center;text-decoration:none;}"
    "button.sec{background:#eef3fb;color:#1a73e8;}"
    ".btn.ok{background:#1e8e3e;}"
    "#list button{margin:6px 0;background:#f7f9fc;color:#333;border:1px solid #dde3ea;text-align:left;}"
    "ol.saved{padding-left:20px;margin:0;}ol.saved li{margin:6px 0;}"
    "ol.saved a{color:#d93025;font-size:13px;margin-left:8px;}"
    "</style></head><body><div class='card'>"
    "<h2>配置 WiFi</h2>"
    "<p class='tip'>可以保存多个网络，设备会按下面的顺序依次尝试连接。"
    "此页面不加密，仅用于初次配置。</p>";

static const char page_tail[] =
    "<script>"
    "function scan(){"
    "var box=document.getElementById('list');box.textContent='扫描中...';"
    "fetch('/scan').then(function(r){return r.json();}).then(function(list){"
    "box.textContent='';"
    "if(!list.length){box.textContent='未发现网络';return;}"
    "list.forEach(function(a){"
    "var b=document.createElement('button');b.type='button';"
    "b.textContent=a.ssid+'  ('+a.rssi+' dBm)'+(a.open?'':'  加密');"
    "b.onclick=function(){document.getElementById('ssid').value=a.ssid;document.getElementById('password').focus();};"
    "box.appendChild(b);});"
    "}).catch(function(){box.textContent='扫描失败';});}"
    "</script></body></html>";

static esp_err_t redirect_root(httpd_req_t *req)
{
    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", "/");
    return httpd_resp_send(req, NULL, 0);
}

/* GET /  : configuration page with the saved list */
static esp_err_t root_get_handler(httpd_req_t *req)
{
    char *buf = malloc(PAGE_BUF_SIZE);
    if (buf == NULL) {
        return httpd_resp_send_500(req);
    }
    size_t len = 0;
    append(buf, &len, PAGE_BUF_SIZE, "%s", page_head);

    uint8_t count = wifi_store_count();
    append(buf, &len, PAGE_BUF_SIZE, "<h3>已保存的网络（按顺序尝试）</h3>");
    if (count == 0) {
        append(buf, &len, PAGE_BUF_SIZE, "<p class='tip'>暂无已保存的网络</p>");
    } else {
        append(buf, &len, PAGE_BUF_SIZE, "<ol class='saved'>");
        for (uint8_t i = 0; i < count; i++) {
            wifi_net_t net;
            if (wifi_store_get(i, &net) != ESP_OK) {
                continue;
            }
            char esc[WIFI_STORE_SSID_MAX * 6 + 1];
            html_escape(net.ssid, esc, sizeof(esc));
            append(buf, &len, PAGE_BUF_SIZE,
                   "<li>%s<a href='/del?i=%d'>删除</a></li>", esc, i);
        }
        append(buf, &len, PAGE_BUF_SIZE, "</ol>");
    }

    append(buf, &len, PAGE_BUF_SIZE,
           "<h3>添加网络</h3>"
           "<button type='button' class='sec' onclick='scan()'>扫描附近网络</button>"
           "<div id='list'></div>"
           "<form action='/save' method='get'>"
           "<label for='ssid'>WiFi 名称 (SSID)</label>"
           "<input type='text' id='ssid' name='ssid' required>"
           "<label for='password'>密码（开放网络可留空）</label>"
           "<input type='password' id='password' name='password'>"
           "<button type='submit'>添加到列表</button>"
           "</form>"
           "<h3>完成</h3>"
           "<a class='btn ok' href='/done'>保存并重启连接</a>");

    append(buf, &len, PAGE_BUF_SIZE, "%s", page_tail);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, buf, len);
    free(buf);
    return ESP_OK;
}

/* GET /scan : nearby networks as JSON */
static esp_err_t scan_get_handler(httpd_req_t *req)
{
    wifi_scan_config_t scan_cfg = {0};
    if (esp_wifi_scan_start(&scan_cfg, true) != ESP_OK) {
        return httpd_resp_send_500(req);
    }

    uint16_t num = SCAN_MAX_AP;
    wifi_ap_record_t *recs = calloc(SCAN_MAX_AP, sizeof(wifi_ap_record_t));
    if (recs == NULL) {
        return httpd_resp_send_500(req);
    }
    esp_wifi_scan_get_ap_records(&num, recs);

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_sendstr_chunk(req, "[");
    bool first = true;
    for (uint16_t i = 0; i < num; i++) {
        if (recs[i].ssid[0] == '\0') {
            continue; /* hidden network */
        }
        bool dup = false;
        for (uint16_t j = 0; j < i; j++) {
            if (strcmp((char *)recs[i].ssid, (char *)recs[j].ssid) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        char esc[80];
        json_escape((char *)recs[i].ssid, esc, sizeof(esc));
        char item[160];
        snprintf(item, sizeof(item), "%s{\"ssid\":\"%s\",\"rssi\":%d,\"open\":%s}",
                 first ? "" : ",", esc, recs[i].rssi,
                 recs[i].authmode == WIFI_AUTH_OPEN ? "true" : "false");
        httpd_resp_sendstr_chunk(req, item);
        first = false;
    }
    httpd_resp_sendstr_chunk(req, "]");
    httpd_resp_sendstr_chunk(req, NULL);
    free(recs);
    return ESP_OK;
}

/* GET /save?ssid=..&password=.. : add a network to the list */
static esp_err_t save_get_handler(httpd_req_t *req)
{
    char ssid[WIFI_QUERY_VAL_ENCODED_MAX] = {0};
    char password[WIFI_QUERY_VAL_ENCODED_MAX] = {0};

    if (!get_query_param(req, "ssid", ssid, sizeof(ssid)) || ssid[0] == '\0') {
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        return httpd_resp_send(req, "<meta charset='utf-8'><h1>请输入 WiFi 名称</h1><a href='/'>返回</a>", HTTPD_RESP_USE_STRLEN);
    }
    get_query_param(req, "password", password, sizeof(password));

    if (wifi_store_add(ssid, password) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to save network '%s'", ssid);
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        return httpd_resp_send(req, "<meta charset='utf-8'><h1>保存失败</h1><p>SSID 最长 32 字节，密码最长 64 字节。</p><a href='/'>返回</a>", HTTPD_RESP_USE_STRLEN);
    }
    return redirect_root(req);
}

/* GET /del?i=N : remove one network from the list */
static esp_err_t del_get_handler(httpd_req_t *req)
{
    char idx[8] = {0};
    if (get_query_param(req, "i", idx, sizeof(idx))) {
        wifi_store_remove((uint8_t)atoi(idx));
    }
    return redirect_root(req);
}

/* GET /done : finish provisioning and restart into bridge mode */
static esp_err_t done_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    if (wifi_store_count() == 0) {
        return httpd_resp_send(req, "<meta charset='utf-8'><h1>请先添加至少一个网络</h1><a href='/'>返回</a>", HTTPD_RESP_USE_STRLEN);
    }

    const char msg[] = "<meta charset='utf-8'><h1>已保存</h1>"
                       "<p>设备将重启，并按列表顺序尝试连接。可以关闭此页面。</p>";
    httpd_resp_send(req, msg, HTTPD_RESP_USE_STRLEN);
    ESP_LOGI(TAG, "Provisioning finished, restarting");
    if (s_flags) {
        xEventGroupSetBits(*s_flags, s_success_bit);
    }
    return ESP_OK;
}

static const httpd_uri_t uri_root = { .uri = "/", .method = HTTP_GET, .handler = root_get_handler };
static const httpd_uri_t uri_scan = { .uri = "/scan", .method = HTTP_GET, .handler = scan_get_handler };
static const httpd_uri_t uri_save = { .uri = "/save", .method = HTTP_GET, .handler = save_get_handler };
static const httpd_uri_t uri_del = { .uri = "/del", .method = HTTP_GET, .handler = del_get_handler };
static const httpd_uri_t uri_done = { .uri = "/done", .method = HTTP_GET, .handler = done_get_handler };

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
        httpd_register_uri_handler(s_web_server, &uri_root);
        httpd_register_uri_handler(s_web_server, &uri_scan);
        httpd_register_uri_handler(s_web_server, &uri_save);
        httpd_register_uri_handler(s_web_server, &uri_del);
        httpd_register_uri_handler(s_web_server, &uri_done);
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
