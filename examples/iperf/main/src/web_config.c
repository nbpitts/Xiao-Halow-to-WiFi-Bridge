/*
 * Copyright 2023 Morse Micro
 * SPDX-License-Identifier: Apache-2.0
 *
 * Web interface to view and change HaLow / 2.4GHz AP settings. Connect to the device's AP
 * and open http://192.168.4.1
 *
 *   GET  /        settings page (live status refreshed from /status, without reloading the form)
 *   GET  /status  JSON link status
 *   POST /save    save settings (optionally reboot)
 *   POST /reboot  reboot
 *
 * If an admin password is set, every page requires HTTP Basic auth (any user name).
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>
#include <stdint.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include "sdkconfig.h"
#include "mmipal.h"
#include "settings.h"
#include "mm_app_common.h"
#include "nat_router.h"

static const char *TAG = "web_config";

#define MAX_FORM_BODY    2048
#define MAX_FORM_FIELD   SETTINGS_MAX_PASS
#define REBOOT_DELAY_US  (1000 * 1000)

/** UI strings per language (English, Spanish, Chinese). Must not contain ' or " (used in JS). */
struct lang_strings {
    const char *title;
    const char *label_lang;
    const char *status;
    const char *st_link;
    const char *st_up;
    const char *st_down;
    const char *st_rssi;
    const char *st_ip;
    const char *st_clients;
    const char *st_uptime;
    const char *sec_halow;
    const char *sec_ap;
    const char *sec_advanced;
    const char *label_halow_ssid;
    const char *label_halow_pass;
    const char *label_ap_ssid;
    const char *label_ap_pass;
    const char *hint_keep_pass;
    const char *hint_ap_pass;
    const char *label_country;
    const char *label_channel;
    const char *label_max_conn;
    const char *label_security;
    const char *label_dns;
    const char *hint_dns;
    const char *label_admin;
    const char *hint_admin;
    const char *label_admin_clear;
    const char *label_tcp_buf;
    const char *btn_save;
    const char *btn_save_reboot;
    const char *btn_reboot;
    const char *confirm_reboot;
    const char *saved_msg;
    const char *error_msg;
    const char *save_failed;
    const char *rebooting;
    const char *hint_factory;
    const char *credit_prefix;   /* "Built by " before link to GitHub */
};

static const struct lang_strings lang_str[] = {
    [LANG_EN] = {
        .title            = "HaLow Bridge Settings",
        .label_lang       = "Language",
        .status           = "Status",
        .st_link          = "HaLow link",
        .st_up            = "Connected",
        .st_down          = "Not connected",
        .st_rssi          = "HaLow RSSI",
        .st_ip            = "HaLow IP / gateway",
        .st_clients       = "Wi-Fi clients",
        .st_uptime        = "Uptime",
        .sec_halow        = "HaLow network (upstream)",
        .sec_ap           = "2.4 GHz Wi-Fi (for your devices)",
        .sec_advanced     = "Advanced",
        .label_halow_ssid = "HaLow network name (SSID)",
        .label_halow_pass = "HaLow passphrase",
        .label_ap_ssid    = "Wi-Fi name (SSID)",
        .label_ap_pass    = "Wi-Fi password",
        .hint_keep_pass   = "Leave blank to keep the current password.",
        .hint_ap_pass     = "8 to 63 characters. Leave blank to keep the current password.",
        .label_country    = "HaLow country code (e.g. US)",
        .label_channel    = "Wi-Fi channel",
        .label_max_conn   = "Maximum Wi-Fi clients",
        .label_security   = "Wi-Fi security",
        .label_dns        = "Upstream DNS server",
        .hint_dns         = "Blank = use the HaLow network's DNS server.",
        .label_admin      = "Web page password",
        .hint_admin       = "Protects this page (any user name). Leave blank to keep. Forgot it? Hold BOOT for 5 s to factory reset.",
        .label_admin_clear = "Remove web page password",
        .label_tcp_buf    = "TCP buffer (set at build time)",
        .btn_save         = "Save",
        .btn_save_reboot  = "Save and reboot",
        .btn_reboot       = "Reboot device",
        .confirm_reboot   = "Reboot the bridge now?",
        .saved_msg        = "Settings saved. Reboot to apply changes.",
        .error_msg        = "Not saved. Please check:",
        .save_failed      = "Saving failed (storage error).",
        .rebooting        = "Rebooting... Reconnect to the Wi-Fi in about 30 seconds.",
        .hint_factory     = "Factory reset: hold the BOOT button for 5 seconds.",
        .credit_prefix    = "Built by ",
    },
    [LANG_ES] = {
        .title            = "Configuración Puente HaLow",
        .label_lang       = "Idioma",
        .status           = "Estado",
        .st_link          = "Enlace HaLow",
        .st_up            = "Conectado",
        .st_down          = "Sin conexión",
        .st_rssi          = "RSSI HaLow",
        .st_ip            = "IP / puerta de enlace HaLow",
        .st_clients       = "Clientes Wi-Fi",
        .st_uptime        = "Tiempo activo",
        .sec_halow        = "Red HaLow (enlace)",
        .sec_ap           = "Wi-Fi 2.4 GHz (para sus dispositivos)",
        .sec_advanced     = "Avanzado",
        .label_halow_ssid = "Nombre de red HaLow (SSID)",
        .label_halow_pass = "Contraseña HaLow",
        .label_ap_ssid    = "Nombre Wi-Fi (SSID)",
        .label_ap_pass    = "Contraseña Wi-Fi",
        .hint_keep_pass   = "Déjelo en blanco para mantener la contraseña actual.",
        .hint_ap_pass     = "De 8 a 63 caracteres. Déjelo en blanco para mantener la actual.",
        .label_country    = "Código de país HaLow (ej. US)",
        .label_channel    = "Canal Wi-Fi",
        .label_max_conn   = "Máximo de clientes Wi-Fi",
        .label_security   = "Seguridad Wi-Fi",
        .label_dns        = "Servidor DNS",
        .hint_dns         = "En blanco = usar el DNS de la red HaLow.",
        .label_admin      = "Contraseña de esta página",
        .hint_admin       = "Protege esta página (cualquier usuario). En blanco = mantener. ¿La olvidó? Mantenga BOOT 5 s para restablecer.",
        .label_admin_clear = "Quitar contraseña de la página",
        .label_tcp_buf    = "Búfer TCP (fijado al compilar)",
        .btn_save         = "Guardar",
        .btn_save_reboot  = "Guardar y reiniciar",
        .btn_reboot       = "Reiniciar dispositivo",
        .confirm_reboot   = "¿Reiniciar el puente ahora?",
        .saved_msg        = "Configuración guardada. Reinicie para aplicar cambios.",
        .error_msg        = "No se guardó. Revise:",
        .save_failed      = "Error al guardar (almacenamiento).",
        .rebooting        = "Reiniciando... Vuelva a conectarse al Wi-Fi en unos 30 segundos.",
        .hint_factory     = "Restablecer: mantenga pulsado BOOT durante 5 segundos.",
        .credit_prefix    = "Creado por ",
    },
    [LANG_ZH] = {
        .title            = "HaLow 桥接设置",
        .label_lang       = "语言",
        .status           = "状态",
        .st_link          = "HaLow 连接",
        .st_up            = "已连接",
        .st_down          = "未连接",
        .st_rssi          = "HaLow RSSI",
        .st_ip            = "HaLow IP / 网关",
        .st_clients       = "Wi-Fi 客户端",
        .st_uptime        = "运行时间",
        .sec_halow        = "HaLow 网络（上游）",
        .sec_ap           = "2.4 GHz Wi-Fi（供您的设备使用）",
        .sec_advanced     = "高级",
        .label_halow_ssid = "HaLow 网络名称 (SSID)",
        .label_halow_pass = "HaLow 密码",
        .label_ap_ssid    = "Wi-Fi 名称 (SSID)",
        .label_ap_pass    = "Wi-Fi 密码",
        .hint_keep_pass   = "留空则保留当前密码。",
        .hint_ap_pass     = "8 至 63 个字符。留空则保留当前密码。",
        .label_country    = "HaLow 国家代码（如 US）",
        .label_channel    = "Wi-Fi 信道",
        .label_max_conn   = "最大 Wi-Fi 客户端数",
        .label_security   = "Wi-Fi 安全",
        .label_dns        = "上游 DNS 服务器",
        .hint_dns         = "留空 = 使用 HaLow 网络的 DNS 服务器。",
        .label_admin      = "本页面密码",
        .hint_admin       = "保护本页面（用户名任意）。留空则保留。忘记了？按住 BOOT 5 秒恢复出厂设置。",
        .label_admin_clear = "移除本页面密码",
        .label_tcp_buf    = "TCP 缓冲区（编译时设定）",
        .btn_save         = "保存",
        .btn_save_reboot  = "保存并重启",
        .btn_reboot       = "重启设备",
        .confirm_reboot   = "现在重启桥接器？",
        .saved_msg        = "设置已保存。重启后生效。",
        .error_msg        = "未保存。请检查：",
        .save_failed      = "保存失败（存储错误）。",
        .rebooting        = "正在重启……约 30 秒后请重新连接 Wi-Fi。",
        .hint_factory     = "恢复出厂设置：按住 BOOT 按钮 5 秒。",
        .credit_prefix    = "作者 ",
    },
};

static const struct lang_strings *lang_for(const bridge_settings_t *s)
{
    return &lang_str[s->lang <= LANG_ZH ? s->lang : LANG_EN];
}

static const char *field_label(const struct lang_strings *L, int f)
{
    switch (f) {
    case SETTING_HALOW_SSID:  return L->label_halow_ssid;
    case SETTING_HALOW_PASS:  return L->label_halow_pass;
    case SETTING_AP_SSID:     return L->label_ap_ssid;
    case SETTING_AP_PASS:     return L->hint_ap_pass;
    case SETTING_COUNTRY:     return L->label_country;
    case SETTING_DNS:         return L->label_dns;
    case SETTING_ADMIN_PASS:  return L->label_admin;
    case SETTING_AP_CHANNEL:  return L->label_channel;
    case SETTING_AP_MAX_CONN: return L->label_max_conn;
    case SETTING_AP_SECURITY: return L->label_security;
    case SETTING_LANG:        return L->label_lang;
    default:                  return "?";
    }
}

/* Escape string for HTML text or attribute value (replace & " ' < >) */
static void html_escape(const char *in, char *out, size_t out_size)
{
    size_t n = 0;
    while (*in && n + 7 < out_size) {
        switch (*in) {
        case '&':  n += snprintf(out + n, out_size - n, "&amp;");  break;
        case '"':  n += snprintf(out + n, out_size - n, "&quot;"); break;
        case '\'': n += snprintf(out + n, out_size - n, "&#39;");  break;
        case '<':  n += snprintf(out + n, out_size - n, "&lt;");   break;
        case '>':  n += snprintf(out + n, out_size - n, "&gt;");   break;
        default:   out[n++] = *in; break;
        }
        in++;
    }
    out[n] = '\0';
}

/** printf one chunk of the response (each call must produce < 1 KB). */
static esp_err_t sendf(httpd_req_t *req, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return ESP_FAIL;
    }
    if (n >= (int)sizeof(buf)) {
        n = sizeof(buf) - 1;
    }
    return httpd_resp_send_chunk(req, buf, n);
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Parse one application/x-www-form-urlencoded field into buf. Returns true if the field exists. */
static bool parse_form_field(const char *form, const char *name, char *buf, size_t buf_len)
{
    size_t name_len = strlen(name);
    const char *p = form;
    buf[0] = '\0';
    while (*p) {
        if (strncmp(p, name, name_len) == 0 && p[name_len] == '=') {
            p += name_len + 1;
            size_t i = 0;
            while (*p && *p != '&' && i < buf_len - 1) {
                int hi, lo;
                if (*p == '%' && (hi = hex_val(p[1])) >= 0 && (lo = hex_val(p[2])) >= 0) {
                    buf[i++] = (char)(hi * 16 + lo);
                    p += 3;
                } else if (*p == '+') {
                    buf[i++] = ' ';
                    p++;
                } else {
                    buf[i++] = *p++;
                }
            }
            buf[i] = '\0';
            return true;
        }
        while (*p && *p != '&') p++;
        if (*p == '&') p++;
    }
    return false;
}

/** Parse a small integer field. Out-of-range values become 255, which every setting rejects. */
static void parse_u8_field(const char *form, const char *name, uint8_t *out)
{
    char tmp[8];
    if (parse_form_field(form, name, tmp, sizeof(tmp))) {
        char *end;
        long v = strtol(tmp, &end, 10);
        *out = (end != tmp && *end == '\0' && v >= 0 && v < 255) ? (uint8_t)v : 255;
    }
}

/* ---------------------------- Auth / request checks ---------------------------- */

/** True if no admin password is set, or the request carries it via HTTP Basic auth. */
static bool check_auth(httpd_req_t *req, const bridge_settings_t *s)
{
    if (s->admin_pass[0] == '\0') {
        return true;
    }
    char hdr[160];
    char decoded[128];
    size_t dlen = 0;
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) == ESP_OK &&
        strncmp(hdr, "Basic ", 6) == 0 &&
        mbedtls_base64_decode((unsigned char *)decoded, sizeof(decoded) - 1, &dlen,
                              (const unsigned char *)hdr + 6, strlen(hdr + 6)) == 0) {
        decoded[dlen] = '\0';
        const char *colon = strchr(decoded, ':');
        if (colon != NULL) {
            /* Compare without early exit */
            const char *given = colon + 1;
            size_t glen = strlen(given), plen = strlen(s->admin_pass);
            unsigned diff = (unsigned)(glen ^ plen);
            for (size_t i = 0; i < plen; i++) {
                diff |= (unsigned)(s->admin_pass[i] ^ (i < glen ? given[i] : 0));
            }
            if (diff == 0) {
                return true;
            }
        }
    }
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"HaLow Bridge\", charset=\"UTF-8\"");
    httpd_resp_sendstr(req, "Password required");
    return false;
}

/** Reject cross-site form posts: if the browser sent an Origin header, it must match Host. */
static bool same_origin(httpd_req_t *req)
{
    char origin[96], host[64];
    if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK) {
        return true;   /* not a browser cross-site request (or a very old browser) */
    }
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) {
        return false;
    }
    const char *o = strstr(origin, "://");
    o = o ? o + 3 : origin;
    if (strcmp(o, host) == 0) {
        return true;
    }
    httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Cross-site request blocked");
    return false;
}

/* ---------------------------- Pages ---------------------------- */

static void restart_cb(void *arg)
{
    (void)arg;
    esp_restart();
}

static void schedule_reboot(void)
{
    static esp_timer_handle_t t = NULL;
    if (t == NULL) {
        const esp_timer_create_args_t args = { .callback = restart_cb, .name = "reboot" };
        if (esp_timer_create(&args, &t) != ESP_OK) {
            esp_restart();
        }
    }
    esp_timer_start_once(t, REBOOT_DELAY_US);
}

static esp_err_t send_reboot_page(httpd_req_t *req, const struct lang_strings *L)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    sendf(req, "<!DOCTYPE html><html><head><meta charset=\"UTF-8\">"
               "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
               "<title>%s</title></head>"
               "<body style=\"font-family:sans-serif;max-width:460px;margin:2em auto;padding:0 1em\">"
               "<p>%s</p><script>setTimeout(function(){location.href='/'},30000)</script>"
               "</body></html>", L->title, L->rebooting);
    httpd_resp_send_chunk(req, NULL, 0);
    ESP_LOGI(TAG, "Reboot requested via web");
    schedule_reboot();
    return ESP_OK;
}

static void send_text_input(httpd_req_t *req, const char *label, const char *name,
                            const char *value, int maxlen, const char *extra)
{
    char esc[SETTINGS_MAX_PASS * 6];
    html_escape(value, esc, sizeof(esc));
    sendf(req, "<label>%s<input name=\"%s\" value=\"%s\" maxlength=\"%d\"%s></label>",
          label, name, esc, maxlen, extra ? extra : "");
}

static void send_password_input(httpd_req_t *req, const char *label, const char *name,
                                const char *hint, int minlen)
{
    char extra[24] = "";
    if (minlen > 0) {
        snprintf(extra, sizeof(extra), " minlength=\"%d\"", minlen);
    }
    sendf(req, "<label>%s<input type=\"password\" name=\"%s\" maxlength=\"63\"%s"
               " autocomplete=\"new-password\"></label><p class=\"hint\">%s</p>",
          label, name, extra, hint);
}

/**
 * Render the settings page for @p s. @p msg_class / @p msg add a message box ("msg" or "err").
 */
static esp_err_t render_page(httpd_req_t *req, const bridge_settings_t *s,
                             const char *msg_class, const char *msg)
{
    const struct lang_strings *L = lang_for(s);
    int lang = s->lang <= LANG_ZH ? s->lang : LANG_EN;

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    sendf(req, "<!DOCTYPE html><html><head><meta charset=\"UTF-8\">"
               "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
               "<title>%s</title>", L->title);
    httpd_resp_sendstr_chunk(req,
        "<style>"
        "body{font-family:sans-serif;max-width:460px;margin:1em auto;padding:0 1em;color:#222;background:#fff}"
        "h1{font-size:1.25em}h2{font-size:1em;margin:1.4em 0 .2em;border-bottom:1px solid #ddd}"
        "label{display:block;margin-top:.7em}"
        "input,select{display:block;width:100%;box-sizing:border-box;padding:.45em;margin-top:.2em;font-size:1em}"
        "input[type=checkbox]{display:inline;width:auto;margin-right:.4em}"
        ".msg{background:#dfd;padding:.6em;border-radius:4px}.err{background:#fdd;padding:.6em;border-radius:4px}"
        "button{margin:1em .5em 0 0;padding:.55em 1em;font-size:1em}"
        ".hint{font-size:.85em;color:#666;margin:.2em 0 0}"
        "table{border-collapse:collapse;width:100%}td{padding:.2em 0}td:last-child{text-align:right}"
        ".up{color:#080}.down{color:#b00}"
        ".credit{font-size:.85em;color:#888;margin-top:1.5em}"
        "@media(prefers-color-scheme:dark){body{background:#181818;color:#ddd}"
        "input,select{background:#222;color:#ddd;border:1px solid #555}.msg{background:#264d26}.err{background:#5a2323}"
        "h2{border-color:#444}.hint{color:#999}.up{color:#5c5}.down{color:#f66}}"
        "</style></head><body>");

    sendf(req, "<h1>%s</h1>"
               "<form method=\"post\" action=\"/save\">"
               "<label>%s<select name=\"lang\" onchange=\"this.form.submit()\">"
               "<option value=\"0\"%s>English</option>"
               "<option value=\"1\"%s>Español</option>"
               "<option value=\"2\"%s>中文</option>"
               "</select></label></form>",
          L->title, L->label_lang,
          lang == LANG_EN ? " selected" : "", lang == LANG_ES ? " selected" : "",
          lang == LANG_ZH ? " selected" : "");

    if (msg != NULL) {
        sendf(req, "<p class=\"%s\">%s</p>", msg_class, msg);
    }

    /* Live status (filled in by JS from /status) */
    sendf(req, "<h2>%s</h2><table>"
               "<tr><td>%s</td><td id=\"link\">-</td></tr>"
               "<tr><td>%s</td><td id=\"rssi\">-</td></tr>"
               "<tr><td>%s</td><td id=\"ip\">-</td></tr>"
               "<tr><td>%s</td><td id=\"clients\">-</td></tr>"
               "<tr><td>%s</td><td id=\"uptime\">-</td></tr>"
               "<tr><td>%s</td><td>%u / %u B</td></tr></table>",
          L->status, L->st_link, L->st_rssi, L->st_ip, L->st_clients, L->st_uptime,
          L->label_tcp_buf, (unsigned)CONFIG_LWIP_TCP_SND_BUF_DEFAULT,
          (unsigned)CONFIG_LWIP_TCP_WND_DEFAULT);

    /* Settings form */
    sendf(req, "<form method=\"post\" action=\"/save\">"
               "<input type=\"hidden\" name=\"lang\" value=\"%d\"><h2>%s</h2>", lang, L->sec_halow);
    send_text_input(req, L->label_halow_ssid, "halow_ssid", s->halow_ssid, 32, " required");
    send_password_input(req, L->label_halow_pass, "halow_pass", L->hint_keep_pass, 0);
    send_text_input(req, L->label_country, "country", s->country, 2,
                    " required pattern=\"[A-Za-z]{2}\" style=\"width:5em\"");

    sendf(req, "<h2>%s</h2>", L->sec_ap);
    send_text_input(req, L->label_ap_ssid, "ap_ssid", s->ap_ssid, 32, " required");
    send_password_input(req, L->label_ap_pass, "ap_pass", L->hint_ap_pass, 8);

    sendf(req, "<label>%s<select name=\"ap_channel\">", L->label_channel);
    for (int ch = AP_CHANNEL_MIN; ch <= AP_CHANNEL_MAX; ch++) {
        sendf(req, "<option%s>%d</option>", ch == s->ap_channel ? " selected" : "", ch);
    }
    sendf(req, "</select></label>"
               "<label>%s<input type=\"number\" name=\"ap_max_conn\" min=\"%d\" max=\"%d\" value=\"%u\"></label>"
               "<label>%s<select name=\"ap_security\">"
               "<option value=\"0\"%s>WPA2</option>"
               "<option value=\"1\"%s>WPA2 / WPA3</option></select></label>",
          L->label_max_conn, AP_MAX_CONN_MIN, AP_MAX_CONN_MAX, (unsigned)s->ap_max_conn,
          L->label_security,
          s->ap_security == AP_SEC_WPA2 ? " selected" : "",
          s->ap_security == AP_SEC_WPA2_WPA3 ? " selected" : "");

    sendf(req, "<h2>%s</h2>", L->sec_advanced);
    send_text_input(req, L->label_dns, "dns", s->dns_upstream, 15, " placeholder=\"auto\"");
    sendf(req, "<p class=\"hint\">%s</p>", L->hint_dns);
    send_password_input(req, L->label_admin, "admin_pass", L->hint_admin, 0);
    if (s->admin_pass[0]) {
        sendf(req, "<label><input type=\"checkbox\" name=\"admin_clear\" value=\"1\">%s</label>",
              L->label_admin_clear);
    }

    sendf(req, "<button type=\"submit\" name=\"action\" value=\"save\">%s</button>"
               "<button type=\"submit\" name=\"action\" value=\"reboot\">%s</button></form>"
               "<form method=\"post\" action=\"/reboot\" onsubmit=\"return confirm('%s')\">"
               "<button type=\"submit\">%s</button></form>"
               "<p class=\"hint\">%s</p>"
               "<p class=\"credit\">%s<a href=\"https://github.com/gtgreenw\" target=\"_blank\" "
               "rel=\"noopener\">Gavin Greenwood</a> &middot; " __DATE__ "</p>",
          L->btn_save, L->btn_save_reboot, L->confirm_reboot, L->btn_reboot,
          L->hint_factory, L->credit_prefix);

    sendf(req, "<script>"
               "function $(i){return document.getElementById(i)}"
               "function up(s){var h=Math.floor(s/3600),m=Math.floor(s%%3600/60);"
               "return (h>23?Math.floor(h/24)+'d ':'')+(h%%24)+'h '+m+'m'}"
               "function u(){fetch('/status').then(function(r){return r.json()}).then(function(d){"
               "var l=$('link');l.textContent=d.link?'%s':'%s';l.className=d.link?'up':'down';"
               "$('rssi').textContent=d.rssi===null?'-':d.rssi+' dBm';"
               "$('ip').textContent=d.ip?d.ip+' / '+d.gw:'-';"
               "$('clients').textContent=d.clients<0?'-':d.clients;"
               "$('uptime').textContent=up(d.uptime)}).catch(function(){})}"
               "u();setInterval(u,5000);"
               "</script></body></html>",
          L->st_up, L->st_down);

    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t get_handler(httpd_req_t *req)
{
    bridge_settings_t s;
    settings_load(&s);
    if (!check_auth(req, &s)) {
        return ESP_OK;
    }

    const char *msg = NULL;
    char query[16];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        strstr(query, "saved=1") != NULL) {
        msg = lang_for(&s)->saved_msg;
    }
    return render_page(req, &s, "msg", msg);
}

static esp_err_t status_handler(httpd_req_t *req)
{
    bridge_settings_t s;
    settings_load(&s);
    if (!check_auth(req, &s)) {
        return ESP_OK;
    }

    bool link = halow_link_is_up();
    int32_t rssi = get_halow_rssi();
    char rssi_str[12] = "null";
    if (link && rssi != INT32_MIN) {
        snprintf(rssi_str, sizeof(rssi_str), "%ld", (long)rssi);
    }
    struct mmipal_ip_config ip_cfg;
    bool have_ip = link && mmipal_get_ip_config(&ip_cfg) == MMIPAL_SUCCESS;

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    sendf(req, "{\"link\":%s,\"rssi\":%s,\"ip\":\"%s\",\"gw\":\"%s\",\"clients\":%d,\"uptime\":%lu}",
          link ? "true" : "false", rssi_str,
          have_ip ? ip_cfg.ip_addr : "", have_ip ? ip_cfg.gateway_addr : "",
          nat_router_client_count(), (unsigned long)(esp_timer_get_time() / 1000000));
    return httpd_resp_send_chunk(req, NULL, 0);
}

/** Read the whole request body into a malloc'd, NUL-terminated buffer (caller frees). */
static char *recv_body(httpd_req_t *req)
{
    if (req->content_len == 0 || req->content_len > MAX_FORM_BODY) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Bad request");
        return NULL;
    }
    char *buf = malloc(req->content_len + 1);
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return NULL;
    }
    size_t got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, buf + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            free(buf);
            return NULL;
        }
        got += r;
    }
    buf[got] = '\0';
    return buf;
}

static esp_err_t save_post_handler(httpd_req_t *req)
{
    bridge_settings_t s;
    settings_load(&s);
    if (!check_auth(req, &s) || !same_origin(req)) {
        return ESP_OK;
    }
    char *buf = recv_body(req);
    if (buf == NULL) {
        return ESP_FAIL;
    }

    /* Fields missing from the form keep their current value; blank passwords keep theirs.
     * A value too long for its field is rejected rather than silently truncated. */
    int result = SETTING_OK;
    char tmp[MAX_FORM_FIELD + 1];
#define TAKE(name, dst, field, keep_if_blank)                                   \
    if (parse_form_field(buf, name, tmp, sizeof(tmp)) && !(keep_if_blank && !tmp[0])) { \
        if (strlen(tmp) >= sizeof(dst)) {                                       \
            if (result == SETTING_OK) result = field;                           \
        } else {                                                                \
            strcpy(dst, tmp);                                                   \
        }                                                                       \
    }
    TAKE("halow_ssid", s.halow_ssid, SETTING_HALOW_SSID, false);
    TAKE("halow_pass", s.halow_pass, SETTING_HALOW_PASS, true);
    TAKE("ap_ssid", s.ap_ssid, SETTING_AP_SSID, false);
    TAKE("ap_pass", s.ap_pass, SETTING_AP_PASS, true);
    TAKE("country", s.country, SETTING_COUNTRY, false);
    TAKE("dns", s.dns_upstream, SETTING_DNS, false);
    TAKE("admin_pass", s.admin_pass, SETTING_ADMIN_PASS, true);
#undef TAKE
    for (char *c = s.country; *c; c++) {
        *c = (char)toupper((unsigned char)*c);
    }
    if (parse_form_field(buf, "admin_clear", tmp, sizeof(tmp)) && strcmp(tmp, "1") == 0) {
        s.admin_pass[0] = '\0';
    }
    parse_u8_field(buf, "ap_channel", &s.ap_channel);
    parse_u8_field(buf, "ap_max_conn", &s.ap_max_conn);
    parse_u8_field(buf, "ap_security", &s.ap_security);
    parse_u8_field(buf, "lang", &s.lang);
    bool reboot = parse_form_field(buf, "action", tmp, sizeof(tmp)) && strcmp(tmp, "reboot") == 0;
    free(buf);

    if (result == SETTING_OK) {
        result = settings_save(&s);
    }
    if (result != SETTING_OK) {
        /* Show the form again with what was entered (passwords are never echoed) */
        bridge_settings_t shown = s;
        if (shown.lang > LANG_ZH) {
            shown.lang = LANG_EN;
        }
        const struct lang_strings *L = lang_for(&shown);
        char msg[256];
        if (result < 0) {
            snprintf(msg, sizeof(msg), "%s", L->save_failed);
        } else {
            snprintf(msg, sizeof(msg), "%s %s", L->error_msg, field_label(L, result));
        }
        ESP_LOGW(TAG, "Settings not saved (field %d)", result);
        return render_page(req, &shown, "err", msg);
    }
    ESP_LOGI(TAG, "Settings saved via web");

    if (reboot) {
        return send_reboot_page(req, lang_for(&s));
    }
    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", "/?saved=1");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t reboot_handler(httpd_req_t *req)
{
    bridge_settings_t s;
    settings_load(&s);
    if (!check_auth(req, &s) || !same_origin(req)) {
        return ESP_OK;
    }
    return send_reboot_page(req, lang_for(&s));
}

static const httpd_uri_t uri_get = {
    .uri       = "/",
    .method    = HTTP_GET,
    .handler   = get_handler,
};

static const httpd_uri_t uri_status = {
    .uri       = "/status",
    .method    = HTTP_GET,
    .handler   = status_handler,
};

static const httpd_uri_t uri_save = {
    .uri       = "/save",
    .method    = HTTP_POST,
    .handler   = save_post_handler,
};

static const httpd_uri_t uri_reboot = {
    .uri       = "/reboot",
    .method    = HTTP_POST,
    .handler   = reboot_handler,
};

httpd_handle_t start_web_config_server(void)
{
    static httpd_handle_t server = NULL;
    if (server != NULL) {
        return server;
    }

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 8;
    cfg.stack_size = 6144;          /* page rendering uses ~2.5 KB of stack */
    cfg.lru_purge_enable = true;    /* don't run out of sockets when phones leave connections open */

    if (httpd_start(&server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTP server");
        server = NULL;
        return NULL;
    }
    httpd_register_uri_handler(server, &uri_get);
    httpd_register_uri_handler(server, &uri_status);
    httpd_register_uri_handler(server, &uri_save);
    httpd_register_uri_handler(server, &uri_reboot);

    ESP_LOGI(TAG, "Web config: http://192.168.4.1");
    return server;
}
