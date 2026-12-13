#include "bt_remote.hpp"
#include "bt_media_report.hpp"

#include <atomic>
#include <cinttypes>
#include <cstring>
#include "esp_hidd.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs_flash.h"
extern "C" {
#include "host/ble_hs.h"
#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_sm.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "host/util/util.h"
void ble_store_config_init(void);
}

namespace bt_remote {
namespace {
constexpr char kTag[] = "bt_remote";
using media_report::kReportId;
using media_report::kReportMap;
esp_hid_raw_report_map_t s_maps[] = {{kReportMap, sizeof(kReportMap)}};
esp_hidd_dev_t *s_device = nullptr;
std::atomic<bool> s_started{false}, s_synced{false}, s_active{false};
std::atomic<bool> s_connected{false}, s_encrypted{false}, s_subscribed{false};
std::atomic<bool> s_suspended{false}, s_report_mode{true};
std::atomic<uint16_t> s_connection{BLE_HS_CONN_HANDLE_NONE}, s_report_handle{0};
std::atomic<uint32_t> s_connection_generation{0};
std::atomic<int> s_error{0};
std::atomic<uint32_t> s_notifications{0}, s_notification_errors{0};
uint8_t s_own_address_type = BLE_OWN_ADDR_PUBLIC;
bool s_attempted = false;
bool s_release_pending = false;
int64_t s_release_at_ms = 0, s_last_adv_attempt_ms = -1000;
uint32_t s_release_generation = 0, s_sent = 0;
const ble_uuid16_t kHidUuid = BLE_UUID16_INIT(0x1812);
const ble_uuid16_t kReportUuid = BLE_UUID16_INIT(0x2A4D);
const ble_uuid16_t kReportReferenceUuid = BLE_UUID16_INIT(0x2908);
int64_t now_ms() { return esp_timer_get_time() / 1000; }

bool ready() {
    return s_started && s_connected && s_encrypted && s_subscribed &&
           s_report_mode && !s_suspended && s_report_handle != 0;
}

int gap_event(ble_gap_event *event, void *) {
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            s_connection = event->connect.conn_handle;
            ++s_connection_generation;
            s_connected = true;
            s_encrypted = false;
            s_subscribed = false;
            s_suspended = false;
            s_report_mode = true;
            ESP_LOGI(kTag, "Host connected; securing BLE HID link");
            const int rc = ble_gap_security_initiate(event->connect.conn_handle);
            if (rc != 0 && rc != BLE_HS_EALREADY)
                ESP_LOGW(kTag, "Security initiation: rc=%d", rc);
        } else {
            ESP_LOGW(kTag, "Connection failed: status=%d", event->connect.status);
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        s_connected = false;
        s_encrypted = false;
        s_subscribed = false;
        s_connection = BLE_HS_CONN_HANDLE_NONE;
        ++s_connection_generation;
        ESP_LOGI(kTag, "Host disconnected: reason=%d", event->disconnect.reason);
        break;
    case BLE_GAP_EVENT_ENC_CHANGE: {
        ble_gap_conn_desc desc = {};
        s_encrypted = event->enc_change.status == 0 &&
            ble_gap_conn_find(event->enc_change.conn_handle, &desc) == 0 && desc.sec_state.encrypted;
        ESP_LOGI(kTag, "BLE encryption %s (status=%d)",
                 s_encrypted ? "ready" : "not ready", event->enc_change.status);
        break;
    }
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == s_report_handle) {
            s_subscribed = event->subscribe.cur_notify != 0;
            ESP_LOGI(kTag, "Media notifications %s", s_subscribed ? "enabled" : "disabled");
        }
        break;
    case BLE_GAP_EVENT_NOTIFY_TX:
        if (event->notify_tx.attr_handle == s_report_handle && !event->notify_tx.indication) {
            if (event->notify_tx.status == 0) ++s_notifications;
            else ++s_notification_errors;
            // This is stack TX status, NOT an acknowledgement from Android or a player.
            ESP_LOGI(kTag, "Media notification TX: status=%d, total=%" PRIu32 ", errors=%" PRIu32,
                     event->notify_tx.status, s_notifications.load(), s_notification_errors.load());
        }
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        // Only replace this peer's old bond while the user has opened BT_REMOTE.
        // Never clear Wi-Fi settings or all NVS just to repair a Bluetooth bond.
        if (!s_active) return BLE_GAP_REPEAT_PAIRING_IGNORE;
        ble_gap_conn_desc desc = {};
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) != 0)
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        if (ble_store_util_delete_peer(&desc.peer_id_addr) != 0)
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    default:
        break;
    }
    return 0;
}

int verify_report_reference() {
    uint16_t handle = 0;
    int rc = ble_gatts_find_dsc(&kHidUuid.u, &kReportUuid.u, &kReportReferenceUuid.u, &handle);
    if (rc != 0) return rc;
    os_mbuf *buffer = nullptr;
    rc = ble_att_svr_read_local(handle, &buffer);
    if (rc != 0) return rc;
    uint8_t reference[2] = {};
    uint16_t length = 0;
    rc = ble_hs_mbuf_to_flat(buffer, reference, sizeof(reference), &length);
    os_mbuf_free_chain(buffer);
    if (rc == 0 && (length != sizeof(reference) || reference[0] != kReportId ||
                    reference[1] != ESP_HID_REPORT_TYPE_INPUT))
        rc = BLE_HS_EINVAL;
    return rc;
}

int initialize_report_value(uint16_t handle) {
    // IDF v6.1 esp_hid leaves this GATT input value empty. Initialize it BEFORE
    // advertising, so the host's initial read returns a correctly sized release.
    // The SDK write callback also schedules a notification; therefore do not
    // combine writes with notify_custom during key presses (that would duplicate).
    const uint8_t released[media_report::kReportBytes] = {};
    os_mbuf *buffer = ble_hs_mbuf_from_flat(released, sizeof(released));
    if (!buffer) return BLE_HS_ENOMEM;
    int rc = ble_att_svr_write_local(handle, buffer);  // Consumes the buffer.
    if (rc != 0) return rc;
    buffer = nullptr;
    rc = ble_att_svr_read_local(handle, &buffer);
    if (rc != 0) return rc;
    uint8_t value[media_report::kReportBytes] = {};
    uint16_t length = 0;
    rc = ble_hs_mbuf_to_flat(buffer, value, sizeof(value), &length);
    os_mbuf_free_chain(buffer);
    if (rc == 0 && (length != sizeof(value) || value[0] != 0)) rc = BLE_HS_EINVAL;
    return rc;
}

void on_sync() {
    int rc = ble_hs_util_ensure_addr(0);
    if (rc == 0) rc = ble_hs_id_infer_auto(0, &s_own_address_type);
    uint16_t handle = 0;
    if (rc == 0) rc = ble_gatts_find_chr(&kHidUuid.u, &kReportUuid.u, nullptr, &handle);
    if (rc == 0 && handle != 0) rc = verify_report_reference();
    if (rc == 0 && handle != 0) rc = initialize_report_value(handle);
    if (rc != 0 || handle == 0) {
        s_error = rc ? rc : ESP_FAIL;
        ESP_LOGE(kTag, "HID synchronization failed: rc=%d", rc);
        return;
    }
    s_report_handle = handle;
    s_error = 0;
    s_synced = true;
    ESP_LOGI(kTag, "BLE HID v1.1 synchronized; report ID=%u, bytes=%u, handle=%u; device: %s",
             kReportId, media_report::kReportBytes, handle, kDeviceName);
}

void on_reset(int reason) {
    s_synced = false;
    s_connected = false;
    s_encrypted = false;
    s_subscribed = false;
    ++s_connection_generation;
    ESP_LOGW(kTag, "BLE host reset: reason=%d", reason);
}

void hid_event(void *, esp_event_base_t, int32_t id, void *data) {
    const auto *event = static_cast<esp_hidd_event_data_t *>(data);
    if (id == ESP_HIDD_PROTOCOL_MODE_EVENT && event) {
        s_report_mode = event->protocol_mode.protocol_mode == ESP_HID_PROTOCOL_MODE_REPORT;
        ESP_LOGI(kTag, "HID protocol: %s", s_report_mode ? "REPORT" : "BOOT (media disabled)");
    }
    if (id == ESP_HIDD_CONTROL_EVENT && event) {
        s_suspended = event->control.control == ESP_HID_CONTROL_SUSPEND;
        ESP_LOGI(kTag, "HID power: %s", s_suspended ? "SUSPENDED" : "ACTIVE");
    }
}

void host_task(void *) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

int advertise() {
    ble_hs_adv_fields fields = {};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    // esp_hid's own report parser uses KEYBOARD appearance for Consumer Control.
    // No ordinary typing-key reports are added to the descriptor.
    fields.appearance = ESP_HID_APPEARANCE_KEYBOARD;
    fields.appearance_is_present = 1;
    fields.uuids16 = &kHidUuid;
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) return rc;
    // Name is in the scan response so the 31-byte advertising limit isn't exceeded.
    ble_hs_adv_fields response = {};
    response.name = reinterpret_cast<const uint8_t *>(kDeviceName);
    response.name_len = strlen(kDeviceName);
    response.name_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&response);
    if (rc != 0) return rc;
    ble_gap_adv_params parameters = {};
    parameters.conn_mode = BLE_GAP_CONN_MODE_UND;
    parameters.disc_mode = BLE_GAP_DISC_MODE_GEN;
    parameters.itvl_min = BLE_GAP_ADV_ITVL_MS(40);
    parameters.itvl_max = BLE_GAP_ADV_ITVL_MS(60);
    return ble_gap_adv_start(s_own_address_type, nullptr, BLE_HS_FOREVER,
                             &parameters, gap_event, nullptr);
}

bool report(uint8_t keys) {
    if (!ready()) return false;
    const uint8_t bytes[] = {keys};
    static_assert(sizeof(bytes) == media_report::kReportBytes);
    os_mbuf *buffer = ble_hs_mbuf_from_flat(bytes, sizeof(bytes));
    if (!buffer) return false;
    // NimBLE owns/frees buffer, including failure paths. Avoid assertion-based allocation.
    const int rc = ble_gatts_notify_custom(s_connection, s_report_handle, buffer);
    if (rc != 0) ESP_LOGW(kTag, "Media report failed: rc=%d", rc);
    else ESP_LOGI(kTag, "Media %s queued: report_id=%u data=0x%02X",
                  keys ? "PRESS" : "RELEASE", kReportId, keys);
    return rc == 0;
}
}  // namespace

bool start() {
    if (s_started) return true;
    if (s_attempted) return false;
    s_attempted = true;
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        s_error = err;
        ESP_LOGE(kTag, "NVS unavailable; Bluetooth disabled: %s", esp_err_to_name(err));
        return false;
    }
    err = nimble_port_init();  // Includes controller init in ESP-IDF v6.1.
    if (err != ESP_OK) {
        s_error = err;
        ESP_LOGE(kTag, "NimBLE init failed: %s", esp_err_to_name(err));
        return false;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;  // Just Works: encrypted bonding, no passkey entry required.
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_store_config_init();
    esp_hid_device_config_t config = {};
    config.vendor_id = 0x303A;
    config.product_id = 0x4001;
    config.version = 0x0101;
    config.device_name = kDeviceName;
    config.manufacturer_name = "ESP32 Desktop Terminal";
    config.serial_number = "DESKTOP-MEDIA-1";
    config.report_maps = s_maps;
    config.report_maps_len = 1;
    err = esp_hidd_dev_init(&config, ESP_HID_TRANSPORT_BLE, hid_event, &s_device);
    if (err != ESP_OK) {
        s_error = err;
        nimble_port_deinit();
        ESP_LOGE(kTag, "HID profile init failed: %s", esp_err_to_name(err));
        return false;
    }
    ble_svc_gap_device_name_set(kDeviceName);
    ble_svc_gap_device_appearance_set(ESP_HID_APPEARANCE_KEYBOARD);
    esp_hidd_dev_battery_set(s_device, 100);  // USB powered, not a measured battery.
    s_started = true;
    nimble_port_freertos_init(host_task);
    ESP_LOGI(kTag, "BLE media remote started; free heap=%" PRIu32, esp_get_free_heap_size());
    return true;
}

void set_active(bool active) { s_active = active; }

void service() {
    if (!s_started || !s_synced) return;
    if (s_release_pending && now_ms() >= s_release_at_ms) {
        if (s_connection_generation != s_release_generation || !s_connected ||
            (ready() && report(0)))
            s_release_pending = false;
        // Keep the release pending across temporary TX failure, suspend or subscription
        // changes. Finish it on resume; discard only after that connection has ended.
    }
    if (!s_active) {
        if (ble_gap_adv_active()) ble_gap_adv_stop();
    } else if (!s_connected && !ble_gap_adv_active() && now_ms() - s_last_adv_attempt_ms >= 1000) {
        s_last_adv_attempt_ms = now_ms();
        const int rc = advertise();
        if (rc == 0) ESP_LOGI(kTag, "Advertising as %s", kDeviceName);
        else ESP_LOGW(kTag, "Advertising failed: rc=%d", rc);
    }
}

bool send(Command command) {
    if (!s_active || !ready()) return false;
    if (s_release_pending && !report(0)) return false;
    const uint8_t keys = media_report::encode(command);
    if (keys == 0 || !report(keys)) return false;
    s_release_pending = true;
    s_release_at_ms = now_ms() + 80;
    s_release_generation = s_connection_generation;
    ++s_sent;
    ESP_LOGI(kTag, "Sent %s (#%" PRIu32 ")", command_name(command), s_sent);
    return true;
}

State snapshot() {
    State state;
    state.started = s_started;
    state.advertising = s_synced && ble_gap_adv_active();
    state.connected = s_connected;
    state.encrypted = s_encrypted;
    state.ready = ready();
    state.error = s_error;
    state.sent = s_sent;
    state.notifications = s_notifications;
    state.notification_errors = s_notification_errors;
    return state;
}

const char *command_name(Command command) {
    switch (command) {
    case Command::Previous: return "PREVIOUS";
    case Command::PlayPause: return "PLAY/PAUSE";
    case Command::Next: return "NEXT";
    case Command::VolumeDown: return "VOLUME DOWN";
    case Command::VolumeUp: return "VOLUME UP";
    }
    return "UNKNOWN";
}
}  // namespace bt_remote
