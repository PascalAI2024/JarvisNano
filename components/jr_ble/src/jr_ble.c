/* SPDX-License-Identifier: Apache-2.0 */
/* The NimBLE host owns every GAP/GATT operation. A boot is either Local
 * mode (revocable session), a passive room observer, or Wi-Fi (BLE released). */
#include "jr_ble/jr_ble.h"

#include <stdatomic.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_bt.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_hs_id.h"
#include "host/ble_hs_mbuf.h"
#include "host/ble_sm.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#if !CONFIG_BT_NIMBLE_SM_SC || CONFIG_BT_NIMBLE_SM_LEGACY || \
    CONFIG_BT_NIMBLE_SM_SC_DEBUG_KEYS || CONFIG_BT_NIMBLE_NVS_PERSIST || \
    CONFIG_BT_NIMBLE_MAX_CONNECTIONS != 1
#error "Local BLE requires one connection, secure connections only, no debug keys or persisted bonds"
#endif

#define DEVICE_NAME "JarvisNano"
#define RX_DEPTH 12U
#define PAIR_TIMEOUT_MS 45000U
#define SEND_TIMEOUT_MS 60U

/* Android BleConstants.kt, in ATT wire order. */
static const ble_uuid128_t s_service = BLE_UUID128_INIT(
    0x57,0x97,0xc5,0x66,0x5b,0x0f,0xb1,0xa8,0x97,0x57,0xc7,0x4b,0xcd,0x85,0xc1,0x1e);
static const ble_uuid128_t s_state = BLE_UUID128_INIT(
    0xbf,0x42,0xf7,0x1d,0x51,0x9d,0xc9,0xac,0x25,0x5f,0x5d,0x91,0xd4,0xc3,0xb5,0xda);
static const ble_uuid128_t s_control = BLE_UUID128_INIT(
    0x2a,0xcf,0xd7,0x52,0x97,0x36,0xf9,0xa8,0x02,0x58,0x07,0x4b,0xf2,0xc0,0x14,0x2e);

static uint16_t s_state_handle, s_control_handle;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint32_t s_generation;
static bool s_paired, s_addr_set;
static struct ble_npl_callout s_timer;
static atomic_flag s_boot_claimed = ATOMIC_FLAG_INIT;
static _Atomic int32_t s_passkey = -1;
static _Atomic uint32_t s_session;
static _Atomic uint32_t s_mtu = BLE_ATT_MTU_DFLT;

static portMUX_TYPE s_rx_lock = portMUX_INITIALIZER_UNLOCKED;
static unsigned s_head, s_count;
typedef struct {
    uint16_t len;
    uint8_t data[JR_BLE_PACKET_MAX];
} packet_t;
static packet_t *s_rx;

static int on_gap(struct ble_gap_event *event, void *arg);

int32_t jr_ble_passkey(void) { return atomic_load(&s_passkey); }
uint32_t jr_ble_session(void) { return atomic_load(&s_session); }
bool jr_ble_ready(void) { return jr_ble_session() != 0; }
uint16_t jr_ble_mtu(void) { return (uint16_t)atomic_load(&s_mtu); }

/* Called on the host task only. Never accept a restoration of a previous
 * bond. This connection must have completed its own display passkey flow. */
static bool link_secure(void)
{
    struct ble_gap_conn_desc desc;
    return s_conn != BLE_HS_CONN_HANDLE_NONE &&
           ble_gap_conn_find(s_conn, &desc) == 0 &&
           desc.sec_state.authenticated && desc.sec_state.encrypted &&
           desc.sec_state.key_size == 16;
}

static void revoke(void)
{
    portENTER_CRITICAL(&s_rx_lock);
    atomic_store(&s_session, 0);
    s_head = s_count = 0;
    portEXIT_CRITICAL(&s_rx_lock);
}

size_t jr_ble_receive_for(uint32_t session, uint8_t *out, size_t cap)
{
    if (!session || !out) return 0;
    size_t len = 0;
    portENTER_CRITICAL(&s_rx_lock);
    if (session == jr_ble_session() && s_count && s_rx[s_head].len <= cap) {
        len = s_rx[s_head].len;
        memcpy(out, s_rx[s_head].data, len);
        s_head = (s_head + 1) % RX_DEPTH;
        --s_count;
    }
    portEXIT_CRITICAL(&s_rx_lock);
    return len;
}

size_t jr_ble_receive(uint8_t *out, size_t cap)
{
    return jr_ble_receive_for(jr_ble_session(), out, cap);
}

static int on_access(uint16_t conn, uint16_t attr,
                     struct ble_gatt_access_ctxt *ctx, void *arg)
{
    (void)arg;
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_READ_NOT_PERMITTED;
    if (attr != s_control_handle) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    if (conn != s_conn || !jr_ble_ready() || !link_secure()) {
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    }
    if (ctx->offset) return BLE_ATT_ERR_INVALID_OFFSET;

    packet_t p;
    if (ble_hs_mbuf_to_flat(ctx->om, p.data, sizeof(p.data), &p.len) ||
        !p.len || p.len + 3 > jr_ble_mtu()) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    int rc = BLE_ATT_ERR_INSUFFICIENT_RES;
    portENTER_CRITICAL(&s_rx_lock);
    if (s_count < RX_DEPTH) {
        packet_t *dst = &s_rx[(s_head + s_count) % RX_DEPTH];
        dst->len = p.len;
        memcpy(dst->data, p.data, p.len);
        ++s_count;
        rc = 0;
    }
    portEXIT_CRITICAL(&s_rx_lock);
    return rc;
}

static const struct ble_gatt_chr_def s_chars[] = {
    {
        .uuid = &s_state.u,
        .val_handle = &s_state_handle,
        .access_cb = on_access,
        .flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC |
                 BLE_GATT_CHR_F_NOTIFY_INDICATE_AUTHEN,
    }, {
        .uuid = &s_control.u,
        .val_handle = &s_control_handle,
        .access_cb = on_access,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC |
                 BLE_GATT_CHR_F_WRITE_AUTHEN,
        .min_key_size = 16,
    }, {0}
};
static const struct ble_gatt_svc_def s_services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_service.u,
        .characteristics = s_chars,
    }, {0}
};

/* A single reusable handoff. Serialize notification submission with GAP events
 * so a disconnect/reconnect cannot reuse a handle between validation and send.
 * A timed-out sender leaves the slot owned by the host until it releases it. */
static atomic_flag s_writer = ATOMIC_FLAG_INIT;
static StaticSemaphore_t s_done_mem;
static SemaphoreHandle_t s_done;
static struct ble_npl_event s_tx_event;
static struct {
    uint32_t session;
    int64_t deadline;
    packet_t packet;
    esp_err_t result;
} s_tx;

static void on_tx(struct ble_npl_event *event)
{
    (void)event;
    esp_err_t result = ESP_ERR_INVALID_STATE;
    if (s_tx.session == jr_ble_session() && link_secure()) {
        if (esp_timer_get_time() > s_tx.deadline) {
            result = ESP_ERR_TIMEOUT;
        } else if (s_tx.packet.len + 3 > jr_ble_mtu()) {
            result = ESP_ERR_INVALID_SIZE;
        } else {
            struct os_mbuf *om = ble_hs_mbuf_from_flat(s_tx.packet.data, s_tx.packet.len);
            /* notify_custom consumes the mbuf even when it fails. */
            int rc = om ? ble_gatts_notify_custom(s_conn, s_state_handle, om) : BLE_HS_ENOMEM;
            result = !rc ? ESP_OK : rc == BLE_HS_ENOMEM ? ESP_ERR_NO_MEM : ESP_FAIL;
        }
    }
    s_tx.result = result;
    xSemaphoreGive(s_done);
}

esp_err_t jr_ble_send_for(uint32_t session, const uint8_t *data, size_t len)
{
    if (!data || !len) return ESP_ERR_INVALID_ARG;
    if (!session || session != jr_ble_session()) return ESP_ERR_INVALID_STATE;
    if (len > JR_BLE_PACKET_MAX || len + 3 > jr_ble_mtu()) return ESP_ERR_INVALID_SIZE;
    if (atomic_flag_test_and_set(&s_writer)) return ESP_ERR_INVALID_STATE;
    esp_err_t result = ESP_ERR_TIMEOUT;
    if (xSemaphoreTake(s_done, 0) == pdTRUE) {
        s_tx.session = session;
        s_tx.deadline = esp_timer_get_time() + SEND_TIMEOUT_MS * 1000;
        s_tx.packet.len = (uint16_t)len;
        memcpy(s_tx.packet.data, data, len);
        ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_tx_event);
        if (xSemaphoreTake(s_done, pdMS_TO_TICKS(SEND_TIMEOUT_MS)) == pdTRUE) {
            result = s_tx.result;
            xSemaphoreGive(s_done);
        }
    }
    atomic_flag_clear(&s_writer);
    return result;
}

esp_err_t jr_ble_send(const uint8_t *data, size_t len)
{
    return jr_ble_send_for(jr_ble_session(), data, len);
}

static int arm_timer(uint32_t ms)
{
    return ble_npl_callout_reset(&s_timer, ble_npl_time_ms_to_ticks32(ms));
}

static void close_link(void)
{
    revoke();
    s_paired = false;
    atomic_store(&s_passkey, -1);
    if (s_conn != BLE_HS_CONN_HANDLE_NONE) {
        ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
    }
}

static void advertise(void)
{
    if (s_conn != BLE_HS_CONN_HANDLE_NONE || ble_gap_adv_active()) return;
    /* A fresh random static identity per boot. Only the service UUID and
     * generic discovery name are public. Never advertise application data. */
    if (!s_addr_set) {
        ble_addr_t addr;
        if (ble_hs_id_gen_rnd(0, &addr) || ble_hs_id_set_rnd(addr.val)) {
            arm_timer(1000);
            return;
        }
        s_addr_set = true;
    }
    const struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .uuids128 = &s_service,
        .num_uuids128 = 1,
        .uuids128_is_complete = 1,
    };
    const struct ble_hs_adv_fields rsp = {
        .name = (const uint8_t *)DEVICE_NAME,
        .name_len = sizeof(DEVICE_NAME) - 1,
        .name_is_complete = 1,
    };
    const struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
    };
    if (ble_gap_adv_set_fields(&fields) || ble_gap_adv_rsp_set_fields(&rsp) ||
        ble_gap_adv_start(BLE_OWN_ADDR_RANDOM, NULL, BLE_HS_FOREVER, &params, on_gap, NULL)) {
        arm_timer(1000);
    }
}

static void on_timeout(struct ble_npl_event *event)
{
    (void)event;
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) advertise();
    else if (!jr_ble_ready()) close_link();
}

static void on_reset(int reason)
{
    (void)reason;
    ble_npl_callout_stop(&s_timer);
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    s_addr_set = false;
    atomic_store(&s_mtu, BLE_ATT_MTU_DFLT);
    close_link();
}

static int on_gap(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT: {
        if (event->connect.status) {
            advertise();
            break;
        }
        s_conn = event->connect.conn_handle;
        int rc = ble_gap_security_initiate(s_conn);
        if ((rc && rc != BLE_HS_EALREADY) || arm_timer(PAIR_TIMEOUT_MS)) close_link();
        break;
    }
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        if (event->passkey.conn_handle != s_conn) break;
        if (event->passkey.params.action != BLE_SM_IOACT_DISP || s_paired) {
            close_link();
            break;
        }
        struct ble_sm_io io = {
            .action = BLE_SM_IOACT_DISP,
            .passkey = 100000U + esp_random() % 900000U,
        };
        atomic_store(&s_passkey, (int32_t)io.passkey);
        if (ble_sm_inject_io(s_conn, &io)) close_link();
        break;
    }
    case BLE_GAP_EVENT_ENC_CHANGE:
        if (event->enc_change.conn_handle != s_conn) break;
        if (event->enc_change.status || !link_secure() ||
            atomic_exchange(&s_passkey, -1) < 0) {
            close_link();
        } else {
            s_paired = true;
        }
        break;
    case BLE_GAP_EVENT_MTU:
        if (event->mtu.conn_handle == s_conn) {
            uint16_t mtu = ble_att_mtu(s_conn);
            if (mtu >= BLE_ATT_MTU_DFLT) atomic_store(&s_mtu, mtu);
        }
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.conn_handle != s_conn ||
            event->subscribe.attr_handle != s_state_handle ||
            event->subscribe.reason != BLE_GAP_SUBSCRIBE_REASON_WRITE) break;
        if (!event->subscribe.cur_notify) {
            revoke();
            if (arm_timer(PAIR_TIMEOUT_MS)) close_link();
        } else if (!s_paired || !link_secure()) {
            close_link();
        } else if (!jr_ble_ready()) {
            ble_npl_callout_stop(&s_timer);
            if (!++s_generation) ++s_generation;
            atomic_store(&s_session, s_generation);
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        if (event->disconnect.conn.conn_handle != s_conn) break;
        ble_npl_callout_stop(&s_timer);
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        close_link();
        atomic_store(&s_mtu, BLE_ATT_MTU_DFLT);
        advertise();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        return BLE_GAP_REPEAT_PAIRING_IGNORE;
    default:
        break;
    }
    return 0;
}

static void host_main(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static portMUX_TYPE s_room_mux = portMUX_INITIALIZER_UNLOCKED;
static jr_security_room_t *s_room;
static bool s_room_running;

static uint32_t room_now(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static int on_room_gap(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    if (event->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        portENTER_CRITICAL(&s_room_mux);
        s_room_running = false;
        portEXIT_CRITICAL(&s_room_mux);
    } else if (event->type == BLE_GAP_EVENT_DISC &&
               event->disc.event_type != BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP) {
        jr_security_kind_t kind;
        if (!jr_security_room_classify(event->disc.data, event->disc.length_data, &kind)) return 0;
        portENTER_CRITICAL(&s_room_mux);
        if (s_room) {
            jr_security_room_observe(s_room, room_now(), CONFIG_JR_SECURITY_ROOM_WINDOW_MS,
                                     event->disc.addr.type, event->disc.addr.val, kind);
        }
        portEXIT_CRITICAL(&s_room_mux);
    }
    return 0;
}

static void on_room_reset(int reason)
{
    (void)reason;
    portENTER_CRITICAL(&s_room_mux);
    s_room_running = false;
    if (s_room) memset(s_room, 0, sizeof *s_room);
    portEXIT_CRITICAL(&s_room_mux);
}

static void on_room_sync(void)
{
    portENTER_CRITICAL(&s_room_mux);
    const bool wanted = s_room != NULL;
    portEXIT_CRITICAL(&s_room_mux);
    if (!wanted) return;
    /* Passive mode does not send scan requests. Repeated reports refresh the
     * sliding window, so controller duplicate filtering must stay off. */
    const struct ble_gap_disc_params params = {
        .passive = 1,
        .filter_duplicates = 0,
    };
    int err = ble_gap_disc(BLE_OWN_ADDR_PUBLIC, BLE_HS_FOREVER, &params, on_room_gap, NULL);
    portENTER_CRITICAL(&s_room_mux);
    s_room_running = s_room && err == 0;
    portEXIT_CRITICAL(&s_room_mux);
}

esp_err_t jr_ble_room_start(void)
{
    if (atomic_flag_test_and_set(&s_boot_claimed)) return ESP_ERR_INVALID_STATE;
    s_room = heap_caps_calloc(1, sizeof *s_room, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_room) return ESP_ERR_NO_MEM;
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        free(s_room);
        s_room = NULL;
        return err;
    }
    ble_hs_cfg.reset_cb = on_room_reset;
    ble_hs_cfg.sync_cb = on_room_sync;
    nimble_port_freertos_init(host_main);
    return ESP_OK;
}

bool jr_ble_room_view(jr_security_room_view_t *out)
{
    portENTER_CRITICAL(&s_room_mux);
    const bool running = s_room_running;
    if (running) *out = jr_security_room_view(s_room, room_now(), CONFIG_JR_SECURITY_ROOM_WINDOW_MS);
    portEXIT_CRITICAL(&s_room_mux);
    return running;
}

void jr_ble_room_stop(void)
{
    portENTER_CRITICAL(&s_room_mux);
    jr_security_room_t *room = s_room;
    s_room = NULL;
    s_room_running = false;
    portEXIT_CRITICAL(&s_room_mux);
    (void)ble_gap_disc_cancel();
    if (room) {
        explicit_bzero(room, sizeof *room);
        free(room);
    }
}

esp_err_t jr_ble_release_for_wifi(void)
{
    /* IDF adds several separate regions. A partial release also makes
     * starting NimBLE unsafe, so never clear the claim on failure. */
    if (atomic_flag_test_and_set(&s_boot_claimed)) return ESP_ERR_INVALID_STATE;
    return esp_bt_mem_release(ESP_BT_MODE_BLE);
}

esp_err_t jr_ble_start(void)
{
    if (atomic_flag_test_and_set(&s_boot_claimed)) return ESP_ERR_INVALID_STATE;
    s_rx = heap_caps_calloc(RX_DEPTH, sizeof(*s_rx), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_rx) return ESP_ERR_NO_MEM;
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) goto fail;

    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = advertise;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY;
    ble_hs_cfg.sm_bonding = 0;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_sc_only = 1;
    ble_hs_cfg.sm_sec_lvl = 4;
    ble_hs_cfg.sm_our_key_dist = 0;
    ble_hs_cfg.sm_their_key_dist = 0;
    ble_svc_gap_init();
    ble_svc_gatt_init();

    err = ESP_FAIL;
    if (ble_svc_gap_device_name_set(DEVICE_NAME) ||
        ble_gatts_count_cfg(s_services) || ble_gatts_add_svcs(s_services)) goto deinit;
    s_done = xSemaphoreCreateBinaryStatic(&s_done_mem);
    xSemaphoreGive(s_done);
    ble_npl_event_init(&s_tx_event, on_tx, NULL);
    if (ble_npl_callout_init(&s_timer, nimble_port_get_dflt_eventq(), on_timeout, NULL)) {
        goto deinit;
    }

    err = esp_nimble_enable(host_main);
    if (err == ESP_OK) return ESP_OK;
    ble_npl_callout_deinit(&s_timer);
deinit:
    nimble_port_deinit();
fail:
    heap_caps_free(s_rx);
    s_rx = NULL;
    return err;
}
