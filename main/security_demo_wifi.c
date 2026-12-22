/* SPDX-License-Identifier: Apache-2.0 */
#include "app.h"
#include "security_demo_lwip_hooks.h"

#include "bootloader_random.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "jr_ble/jr_ble.h"
#include "jr_core/security_net.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#define DEMO_SSID "JARVIS-" CONFIG_JR_SECURITY_WIFI_NAME "-DEMO"
#define DEMO_DHCP_CAPTURE_MS 15000U

_Static_assert(JR_SECURITY_NET_TEXT_CAP == sizeof ((jr_display_security_wifi_t *)0)->hostname &&
               JR_SECURITY_NET_TEXT_CAP == sizeof ((jr_display_security_wifi_t *)0)->vendor_class &&
               JR_SECURITY_NET_TEXT_CAP == sizeof ((jr_display_security_wifi_t *)0)->language,
               "the display must fit each projected field");
#define BOOTP_CHADDR_OFFSET 28U

static portMUX_TYPE s_join_mux = portMUX_INITIALIZER_UNLOCKED;
static _Atomic bool s_capture_enabled;
static _Atomic bool s_network_activity;
static struct {
    bool joined, opened;
    uint32_t generation, since_ms;
    uint8_t mac[6];
    jr_security_dhcp_facts_t dhcp;
    jr_security_http_facts_t http;
} s_join;
static esp_netif_t *s_demo_ap;
static char s_demo_host[16];

static uint32_t wifi_demo_now(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* s_join_mux is held, or the event loop and all services have stopped. */
static void clear_join(void)
{
    const uint32_t next = s_join.generation + 1U;
    explicit_bzero(&s_join, sizeof s_join);
    s_join.generation = next;
}

void security_demo_dhcp_observe(const void *packet, size_t length)
{
    /* Also linked into normal provisioning. In that boot never inspect data. */
    if (!atomic_load(&s_capture_enabled) || length < BOOTP_CHADDR_OFFSET + sizeof s_join.mac) return;
    const uint8_t *mac = (const uint8_t *)packet + BOOTP_CHADDR_OFFSET;
    portENTER_CRITICAL(&s_join_mux);
    const bool wanted = s_join.joined && !memcmp(s_join.mac, mac, sizeof s_join.mac) &&
        wifi_demo_now() - s_join.since_ms < DEMO_DHCP_CAPTURE_MS;
    const uint32_t generation = s_join.generation;
    portEXIT_CRITICAL(&s_join_mux);
    if (!wanted) return;

    jr_security_dhcp_facts_t facts;
    if (jr_security_dhcp_facts(packet, length, &facts)) {
        portENTER_CRITICAL(&s_join_mux);
        if (s_join.joined && s_join.generation == generation) {
            if (!s_join.dhcp.hostname[0]) memcpy(s_join.dhcp.hostname, facts.hostname, sizeof facts.hostname);
            if (!s_join.dhcp.vendor_class[0]) memcpy(s_join.dhcp.vendor_class, facts.vendor_class, sizeof facts.vendor_class);
        }
        portEXIT_CRITICAL(&s_join_mux);
    }
    explicit_bzero(&facts, sizeof facts);
}

static void demo_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    portENTER_CRITICAL(&s_join_mux);
    if (atomic_load(&s_capture_enabled) && id == WIFI_EVENT_AP_STACONNECTED) {
        const wifi_event_ap_staconnected_t *event = data;
        clear_join();
        s_join.joined = true;
        s_join.since_ms = wifi_demo_now();
        memcpy(s_join.mac, event->mac, sizeof s_join.mac);
        atomic_store(&s_network_activity, true);
    } else if (id == WIFI_EVENT_AP_STOP ||
               (id == WIFI_EVENT_AP_STADISCONNECTED &&
                !memcmp(((const wifi_event_ap_stadisconnected_t *)data)->mac, s_join.mac, sizeof s_join.mac))) {
        clear_join();
    }
    portEXIT_CRITICAL(&s_join_mux);
}

static bool demo_http_joined(httpd_req_t *req, uint32_t *generation)
{
    esp_netif_pair_mac_ip_t station = {0};
    portENTER_CRITICAL(&s_join_mux);
    const bool joined = s_join.joined;
    if (joined) {
        memcpy(station.mac, s_join.mac, sizeof station.mac);
        *generation = s_join.generation;
    }
    portEXIT_CRITICAL(&s_join_mux);
    if (!joined || esp_netif_dhcps_get_clients_by_mac(s_demo_ap, 1, &station) != ESP_OK || !station.ip.addr) return false;

    struct sockaddr_storage peer;
    socklen_t len = sizeof peer;
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&peer, &len) != 0) return false;
    if (peer.ss_family == AF_INET) return ((const struct sockaddr_in *)&peer)->sin_addr.s_addr == station.ip.addr;
#if CONFIG_LWIP_IPV6
    if (peer.ss_family == AF_INET6) {
        const struct in6_addr *addr = &((const struct sockaddr_in6 *)&peer)->sin6_addr;
        return IN6_IS_ADDR_V4MAPPED(addr) && !memcmp(&addr->s6_addr[12], &station.ip.addr, 4);
    }
#endif
    return false;
}

static size_t demo_header(httpd_req_t *req, const char *name, char *dst, size_t cap)
{
    if (httpd_req_get_hdr_value_str(req, name, dst, cap) != ESP_OK) return 0;
    return strlen(dst);
}

static esp_err_t demo_page(httpd_req_t *req)
{
    char host[sizeof s_demo_host];
    if (req->content_len || httpd_req_get_hdr_value_len(req, "Transfer-Encoding") ||
        !demo_header(req, "Host", host, sizeof host) ||
        !jr_security_http_page_target(req->uri, host, s_demo_host)) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
    }
    uint32_t generation;
    if (demo_http_joined(req, &generation)) {
        char ua[JR_SECURITY_HTTP_UA_CAP], lang[JR_SECURITY_HTTP_LANG_CAP];
        const size_t ua_len = demo_header(req, "User-Agent", ua, sizeof ua);
        const size_t lang_len = demo_header(req, "Accept-Language", lang, sizeof lang);
        jr_security_http_facts_t facts = jr_security_http_facts(ua, ua_len, lang, lang_len);
        explicit_bzero(ua, sizeof ua);
        explicit_bzero(lang, sizeof lang);
        portENTER_CRITICAL(&s_join_mux);
        if (s_join.joined && s_join.generation == generation && !s_join.opened) {
            s_join.http = facts;
            s_join.opened = true;
            atomic_store(&s_network_activity, true);
        }
        portEXIT_CRITICAL(&s_join_mux);
        explicit_bzero(&facts, sizeof facts);
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Security-Policy", "default-src 'none'; form-action 'none'");
    return httpd_resp_sendstr(req, jr_security_http_page());
}

static httpd_handle_t demo_ap_start(char *key)
{
    /* The glass atlas renders uppercase. Do not broadcast an SSID that
     * cannot be entered exactly as displayed, even with a custom label. */
    for (const char *p = CONFIG_JR_SECURITY_WIFI_NAME; *p; ++p) {
        if (!(*p >= 'A' && *p <= 'Z') && !(*p >= '0' && *p <= '9') && *p != '-') return NULL;
    }
    /* Enable the hardware entropy source before RF starts. The demo board
     * does not start ADC, I2S or any other radio in this boot. */
    static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    const size_t key_len = JR_DISPLAY_SECURITY_WIFI_KEY_CAP - 1U;
    _Static_assert(sizeof alphabet == 33, "32 equiprobable symbols");
    uint8_t bytes[JR_DISPLAY_SECURITY_WIFI_KEY_CAP - 1U];
    bootloader_random_enable();
    esp_fill_random(bytes, sizeof bytes);
    bootloader_random_disable();
    for (size_t i = 0; i < key_len; ++i) key[i] = alphabet[bytes[i] & 31U];
    key[key_len] = '\0';
    explicit_bzero(bytes, sizeof bytes);

    if (jr_ble_release_for_wifi() != ESP_OK || esp_netif_init() != ESP_OK ||
        esp_event_loop_create_default() != ESP_OK) return NULL;
    s_demo_ap = esp_netif_create_default_wifi_ap();
    esp_netif_ip_info_t ip;
    uint8_t off = 0;
    if (esp_netif_get_ip_info(s_demo_ap, &ip) != ESP_OK ||
        esp_netif_dhcps_option(s_demo_ap, ESP_NETIF_OP_SET, ESP_NETIF_ROUTER_SOLICITATION_ADDRESS, &off, sizeof off) != ESP_OK ||
        esp_netif_dhcps_option(s_demo_ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &off, sizeof off) != ESP_OK) return NULL;
    snprintf(s_demo_host, sizeof s_demo_host, IPSTR, IP2STR(&ip.ip));

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = 0;
    if (esp_wifi_init(&init) != ESP_OK || esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK ||
        esp_wifi_set_mode(WIFI_MODE_AP) != ESP_OK ||
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, demo_wifi_event, NULL) != ESP_OK) return NULL;
    _Static_assert(sizeof DEMO_SSID - 1 <= sizeof ((wifi_config_t *)0)->ap.ssid, "demo SSID is too long");
    wifi_config_t ap = {.ap = {
        .ssid = DEMO_SSID, .ssid_len = sizeof DEMO_SSID - 1, .channel = 1,
        .authmode = WIFI_AUTH_WPA2_PSK, .max_connection = 1, .pmf_cfg = {.capable = true},
    }};
    memcpy(ap.ap.password, key, key_len + 1U);
    const esp_err_t configured = esp_wifi_set_config(WIFI_IF_AP, &ap);
    explicit_bzero(&ap, sizeof ap);
    if (configured != ESP_OK) return NULL;

    /* This is the only server of this boot. There is no STA or routing, no
     * DNS override, and no capture of requests addressed to other hosts. */
    httpd_handle_t server = NULL;
    httpd_config_t http = HTTPD_DEFAULT_CONFIG();
    http.max_uri_handlers = 1;
    http.max_open_sockets = 2;
    http.recv_wait_timeout = 2;
    http.send_wait_timeout = 2;
    http.lru_purge_enable = true;
    if (httpd_start(&server, &http) != ESP_OK) return NULL;
    const httpd_uri_t root = {.uri = "/", .method = HTTP_GET, .handler = demo_page};
    atomic_store(&s_capture_enabled, true);
    if (httpd_register_uri_handler(server, &root) != ESP_OK || esp_wifi_start() != ESP_OK) {
        atomic_store(&s_capture_enabled, false);
        (void)esp_wifi_stop();
        (void)httpd_stop(server);
        return NULL;
    }
    return server;
}

void security_demo_wifi_run(const jr_input_t *input)
{
    jr_display_security_wifi_t view = {.phase = JR_DISPLAY_SECURITY_WIFI_STARTING};
    char key[JR_DISPLAY_SECURITY_WIFI_KEY_CAP] = {0};
    const uint32_t start = wifi_demo_now();
    jr_security_wifi_lifetime_t session = {.started_ms = start, .active_ms = start};
    httpd_handle_t server = demo_ap_start(key);
    for (;;) {
        bool touched;
        if (security_demo_input(input, &touched, false) != JR_INPUT_DIRECTION_NONE) break;
        const bool activity = atomic_exchange(&s_network_activity, false) || touched;
        if (jr_security_wifi_expired(&session, wifi_demo_now(), CONFIG_JR_SECURITY_WIFI_IDLE_S * 1000U,
                                     CONFIG_JR_SECURITY_WIFI_MAX_S * 1000U, activity)) break;
        if (server) {
            portENTER_CRITICAL(&s_join_mux);
            view = (jr_display_security_wifi_t){.phase = s_join.joined ?
                JR_DISPLAY_SECURITY_WIFI_JOINED : JR_DISPLAY_SECURITY_WIFI_WAITING};
            view.opened = s_join.opened;
            memcpy(view.hostname, s_join.dhcp.hostname, sizeof view.hostname);
            memcpy(view.vendor_class, s_join.dhcp.vendor_class, sizeof view.vendor_class);
            memcpy(view.language, s_join.http.language, sizeof view.language);
            view.system = s_join.http.system;
            view.browser = s_join.http.browser;
            portEXIT_CRITICAL(&s_join_mux);
            memcpy(view.ssid, DEMO_SSID, sizeof DEMO_SSID);
            memcpy(view.key, key, sizeof key);
            memcpy(view.host, s_demo_host, sizeof view.host);
        } else {
            view.phase = JR_DISPLAY_SECURITY_WIFI_ERROR;
        }
        jr_display_security_wifi_set(&view);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    atomic_store(&s_capture_enabled, false);
    portENTER_CRITICAL(&s_join_mux);
    clear_join();
    portEXIT_CRITICAL(&s_join_mux);
    jr_display_security_wifi_set(NULL);
    explicit_bzero(&view, sizeof view);
    explicit_bzero(key, sizeof key);
    if (server) {
        (void)esp_wifi_stop();
        (void)httpd_stop(server);
        (void)esp_wifi_deinit();
    }
}
