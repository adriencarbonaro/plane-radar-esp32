#include "net.h"

#include <esp_check.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <mdns.h>
#include <nvs.h>

#include <stdint.h>
#include <string.h>

#include "portal.h"

ESP_EVENT_DEFINE_BASE(NET_EVENT);

static const char* TAG = "net";

#define CONNECT_ATTEMPTS 3
#define ATTEMPT_MS 15000  // wait for an IP, per attempt
#define RADIO_OFF_MS 400  // radio off between attempts
/** The browser gets the reply page before the radio changes. */
#define REPLY_DELAY_MS 500
/** The driver reconnects by itself first; then a full reconnect. */
#define LOST_GRACE_MS 4000
#define RETRY_MS 15000        // between rounds of attempts after a failure
#define RESTART_DELAY_MS 800  // the reset screen stays visible
/** 8.5 dBm (unit: 0.25 dBm). C3 Super Mini boards connect poorly at full power.
 */
#define TX_POWER_QUARTER_DBM 34

// Same as the C++ version: a reset flag survives the update.
#define NVS_NAMESPACE "wifi"
#define NVS_KEY_FORCE_PORTAL "portal"  // u8, set by net_reset()

#if CONFIG_PLANE_RADAR_SETUP_AP
#define SETUP_AP true
#else
#define SETUP_AP false
#endif

#define QUEUE_LEN 8
#define TASK_STACK 4096
#define TASK_PRIORITY 4
#define NO_DEADLINE INT64_MAX

typedef enum
{
    MSG_START,
    MSG_RESET,
    MSG_GOT_IP,
    MSG_LOST_IP,
    MSG_DISCONNECTED,
    MSG_CREDENTIALS,
} msg_type_t;

typedef struct
{
    msg_type_t type;
    union
    {
        esp_ip4_addr_t ip;
        struct
        {
            uint8_t reason;
            int8_t rssi;
        } disconnected;
        portal_credentials_t creds;
    };
} msg_t;

/** What happens when the deadline is reached. */
typedef enum
{
    STEP_IDLE,         // nothing, no deadline
    STEP_RADIO_OFF,    // start the radio and connect
    STEP_LINK_WAIT,    // the connection attempt failed
    STEP_REPLY_DELAY,  // act on the network entered on the page
    STEP_GRACE,        // the link did not come back: reconnect from scratch
    STEP_RETRY_WAIT,   // next round of attempts
    STEP_RESTART,      // esp_restart()
} step_t;

/** Owned by the manager task. */
static struct
{
    net_state_t state;
    char ssid[33];
    esp_ip4_addr_t ip;
    step_t step;
    int64_t deadline_us;
    uint8_t attempt;
    /** First connection since boot: a failure opens the setup portal. */
    bool boot;
    /** Setup access point running (captive portal). */
    bool ap_up;
    /** Reconnect when the driver reports a disconnection. */
    bool auto_reconnect;
    /** Network entered on the page, acted on after the reply delay. */
    portal_credentials_t pending;
    /** Network restored if a new one entered on the LAN page fails. */
    bool has_fallback;
    wifi_config_t fallback;
} s_mgr;

static QueueHandle_t s_queue;
static EventGroupHandle_t s_event_group;
/** Copy of the public part of s_mgr, for other tasks. */
static net_status_t s_status;
static portMUX_TYPE s_status_lock = portMUX_INITIALIZER_UNLOCKED;

static const char* state_name(net_state_t state)
{
    static const char* const names[] = {
        "starting",
        "connecting",
        "connected",
        "lost",
        "portal",
        "failed",
        "resetting",
    };
    return names[state];
}

/** Updates the public status; posts an event when it changed. */
static void publish(net_state_t state)
{
    s_mgr.state = state;
    if (state != NET_STATE_CONNECTED)
    {
        s_mgr.ip.addr = 0;
    }
    net_status_t status;
    memset(&status, 0, sizeof(status));  // padding too: compared with memcmp
    status.state = state;
    status.ip = s_mgr.ip;
    strlcpy(status.ssid, s_mgr.ssid, sizeof(status.ssid));

    taskENTER_CRITICAL(&s_status_lock);
    const bool changed = memcmp(&status, &s_status, sizeof(status)) != 0;
    s_status = status;
    taskEXIT_CRITICAL(&s_status_lock);

    if (state == NET_STATE_CONNECTED)
    {
        xEventGroupSetBits(s_event_group, NET_CONNECTED_BIT);
    }
    else
    {
        xEventGroupClearBits(s_event_group, NET_CONNECTED_BIT);
    }
    if (!changed)
    {
        return;
    }
    ESP_LOGI(TAG, "%s %s", state_name(state), status.ssid);
    const esp_err_t err = esp_event_post(NET_EVENT,
                                         NET_EVENT_STATE_CHANGED,
                                         &status,
                                         sizeof(status),
                                         pdMS_TO_TICKS(100));
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "state event not posted: %s", esp_err_to_name(err));
    }
}

static void wait_for(step_t step, uint32_t ms)
{
    s_mgr.step = step;
    s_mgr.deadline_us = esp_timer_get_time() + (int64_t)ms * 1000;
}

static void idle(void)
{
    s_mgr.step = STEP_IDLE;
    s_mgr.deadline_us = NO_DEADLINE;
}

// --- Wi-Fi driver ---------------------------------------------------------

static void radio_start(wifi_mode_t mode)
{
    ESP_ERROR_CHECK(esp_wifi_set_mode(mode));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_max_tx_power(TX_POWER_QUARTER_DBM);
    esp_wifi_set_ps(WIFI_PS_NONE);
}

static void radio_stop(void)
{
    s_mgr.auto_reconnect = false;
    esp_wifi_disconnect();
    esp_wifi_stop();
}

/** Credentials stored by ESP-IDF in its own NVS area. */
static wifi_config_t stored_config(void)
{
    wifi_config_t conf = {0};
    esp_wifi_get_config(WIFI_IF_STA, &conf);
    return conf;
}

/** A 32-byte SSID has no terminating zero. */
static void copy_ssid(const wifi_config_t* conf, char* out, size_t out_len)
{
    const size_t n =
        strnlen((const char*)conf->sta.ssid, sizeof(conf->sta.ssid));
    const size_t len = n < out_len - 1 ? n : out_len - 1;
    memcpy(out, conf->sta.ssid, len);
    out[len] = '\0';
}

/** true if `creds` is another network, or a new password. */
static bool wants_new(const portal_credentials_t* creds)
{
    const wifi_config_t conf = stored_config();
    const bool same_ssid = strncmp(creds->ssid,
                                   (const char*)conf.sta.ssid,
                                   sizeof(conf.sta.ssid)) == 0;
    return !same_ssid || creds->pass[0] != '\0';
}

static bool store(const portal_credentials_t* creds)
{
    wifi_config_t conf = {
        .sta =
            {
                .scan_method = WIFI_ALL_CHANNEL_SCAN,
                .sort_method = WIFI_CONNECT_AP_BY_SIGNAL,
                .sae_pwe_h2e = WPA3_SAE_PWE_BOTH,
            },
    };
    memcpy(conf.sta.ssid,
           creds->ssid,
           strnlen(creds->ssid, sizeof(conf.sta.ssid)));
    memcpy(conf.sta.password,
           creds->pass,
           strnlen(creds->pass, sizeof(conf.sta.password)));
    const esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &conf);
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "set_config: %s", esp_err_to_name(err));
    }
    return err == ESP_OK;
}

/** Build-time credentials (menuconfig), used only when none are saved. */
static void apply_build_time_credentials(void)
{
    if (CONFIG_PLANE_RADAR_WIFI_SSID[0] == '\0' ||
        stored_config().sta.ssid[0] != '\0')
    {
        return;
    }
    portal_credentials_t creds = {0};
    strlcpy(creds.ssid, CONFIG_PLANE_RADAR_WIFI_SSID, sizeof(creds.ssid));
    strlcpy(creds.pass, CONFIG_PLANE_RADAR_WIFI_PASSWORD, sizeof(creds.pass));
    if (store(&creds))
    {
        ESP_LOGI(TAG, "using build-time network %s", creds.ssid);
    }
}

/** Reads and clears the flag set by net_reset(). */
static bool take_force_portal_flag(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK)
    {
        return false;
    }
    uint8_t flag = 0;
    nvs_get_u8(handle, NVS_KEY_FORCE_PORTAL, &flag);
    if (nvs_erase_key(handle, NVS_KEY_FORCE_PORTAL) == ESP_OK)
    {
        nvs_commit(handle);
    }
    nvs_close(handle);
    return flag != 0;
}

static void set_force_portal_flag(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK)
    {
        err = nvs_set_u8(handle, NVS_KEY_FORCE_PORTAL, 1);
        if (err == ESP_OK)
        {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "portal flag not saved: %s", esp_err_to_name(err));
    }
}

// --- States ---------------------------------------------------------------

static void open_portal(void)
{
    radio_stop();
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    wifi_config_t ap = {
        .ap =
            {
                .ssid_len = strlen(CONFIG_PLANE_RADAR_AP_SSID),
                .channel = 1,
                .max_connection = 4,
                .authmode = WIFI_AUTH_OPEN,
            },
    };
    strlcpy((char*)ap.ap.ssid, CONFIG_PLANE_RADAR_AP_SSID, sizeof(ap.ap.ssid));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    radio_start(WIFI_MODE_APSTA);
    s_mgr.ap_up = true;
    portal_set_captive(true);
    ESP_LOGI(TAG,
             "setup portal: join %s, open http://%s.local or http://%s",
             CONFIG_PLANE_RADAR_AP_SSID,
             CONFIG_PLANE_RADAR_HOSTNAME,
             PORTAL_AP_IP);
    strlcpy(s_mgr.ssid, CONFIG_PLANE_RADAR_AP_SSID, sizeof(s_mgr.ssid));
    idle();
    publish(NET_STATE_PORTAL);
}

static void close_portal(void)
{
    portal_set_captive(false);
    esp_wifi_set_mode(WIFI_MODE_STA);  // turns the access point off
    s_mgr.ap_up = false;
}

static void begin_attempt(void)
{
    if (s_mgr.attempt > 1)
    {
        ESP_LOGI(TAG, "connect retry %d/%d", s_mgr.attempt, CONNECT_ATTEMPTS);
    }
    radio_stop();
    publish(NET_STATE_CONNECTING);
    wait_for(STEP_RADIO_OFF, RADIO_OFF_MS);
}

/** All attempts failed (or nothing to connect to). */
static void connect_failed(void)
{
    if (s_mgr.boot && SETUP_AP)
    {
        open_portal();
        return;
    }
    ESP_LOGW(TAG, "connection failed - retrying in %d s", RETRY_MS / 1000);
    if (s_mgr.boot)
    {
        publish(NET_STATE_FAILED);
    }
    s_mgr.boot = false;
    wait_for(STEP_RETRY_WAIT, RETRY_MS);
}

/** Up to CONNECT_ATTEMPTS attempts on the saved network. */
static void connect_saved(bool boot)
{
    s_mgr.boot = boot;
    const wifi_config_t conf = stored_config();
    if (conf.sta.ssid[0] == '\0')
    {
        connect_failed();
        return;
    }
    copy_ssid(&conf, s_mgr.ssid, sizeof(s_mgr.ssid));
    s_mgr.attempt = 1;
    begin_attempt();
}

static void attempt_failed(void)
{
    if (s_mgr.ap_up)
    {
        // Network entered on the setup page: one attempt, then back to it.
        s_mgr.auto_reconnect = false;
        esp_wifi_disconnect();
        strlcpy(s_mgr.ssid, CONFIG_PLANE_RADAR_AP_SSID, sizeof(s_mgr.ssid));
        publish(NET_STATE_PORTAL);
        return;
    }
    if (s_mgr.attempt < CONNECT_ATTEMPTS)
    {
        ++s_mgr.attempt;
        begin_attempt();
        return;
    }
    radio_stop();
    if (s_mgr.has_fallback)
    {
        ESP_LOGW(TAG, "new network failed - restoring the previous one");
        s_mgr.has_fallback = false;
        esp_wifi_set_config(WIFI_IF_STA, &s_mgr.fallback);
        connect_saved(false);
        return;
    }
    connect_failed();
}

static void lost(void)
{
    publish(NET_STATE_LOST);
    if (s_mgr.step != STEP_REPLY_DELAY)  // a network switch reconnects anyway
    {
        wait_for(STEP_GRACE, LOST_GRACE_MS);
    }
}

/** Acts on the network entered on the page, once the reply is sent. */
static void apply_pending(void)
{
    if (s_mgr.ap_up)
    {
        // Setup portal: try it with the access point still up.
        strlcpy(s_mgr.ssid, s_mgr.pending.ssid, sizeof(s_mgr.ssid));
        publish(NET_STATE_CONNECTING);
        esp_wifi_scan_stop();
        esp_wifi_connect();
        wait_for(STEP_LINK_WAIT, ATTEMPT_MS);
        return;
    }
    // Home network: switch, and come back to the current one on failure.
    s_mgr.fallback = stored_config();
    s_mgr.has_fallback = true;
    radio_stop();
    if (!store(&s_mgr.pending))
    {
        esp_wifi_set_config(WIFI_IF_STA, &s_mgr.fallback);
        s_mgr.has_fallback = false;
    }
    connect_saved(false);
}

// --- Messages -------------------------------------------------------------

static void on_start(void)
{
    const bool force_portal = take_force_portal_flag();
    apply_build_time_credentials();
    if (force_portal && SETUP_AP)
    {
        open_portal();
    }
    else
    {
        connect_saved(true);
    }
}

static void on_reset(void)
{
    if (s_mgr.state == NET_STATE_RESETTING)
    {
        return;
    }
    set_force_portal_flag();
    radio_stop();
    esp_wifi_restore();  // erases the credentials
    ESP_LOGI(TAG, "Wi-Fi credentials cleared, restarting");
    s_mgr.ssid[0] = '\0';
    publish(NET_STATE_RESETTING);
    wait_for(STEP_RESTART, RESTART_DELAY_MS);
}

static void on_got_ip(esp_ip4_addr_t ip)
{
    if (s_mgr.state == NET_STATE_RESETTING)
    {
        return;
    }
    if (s_mgr.ap_up)
    {
        close_portal();
    }
    s_mgr.ip = ip;
    s_mgr.boot = false;
    s_mgr.auto_reconnect = true;
    s_mgr.has_fallback = false;
    const wifi_config_t conf = stored_config();
    copy_ssid(&conf, s_mgr.ssid, sizeof(s_mgr.ssid));
    ESP_LOGI(TAG,
             "IP " IPSTR " - http://%s.local",
             IP2STR(&ip),
             CONFIG_PLANE_RADAR_HOSTNAME);
    if (s_mgr.step != STEP_REPLY_DELAY)
    {
        idle();
    }
    publish(NET_STATE_CONNECTED);
}

static void on_disconnected(uint8_t reason, int8_t rssi)
{
    ESP_LOGW(TAG, "disconnected, reason %u, rssi %d", reason, rssi);
    if (s_mgr.auto_reconnect)
    {
        esp_wifi_connect();
    }
    if (s_mgr.state == NET_STATE_CONNECTED)
    {
        lost();
    }
}

static void on_credentials(const portal_credentials_t* creds)
{
    if (s_mgr.state == NET_STATE_RESETTING)
    {
        return;
    }
    if (s_mgr.ap_up)
    {
        // Setup portal: the saved network is retried too.
        if (wants_new(creds) && !store(creds))
        {
            return;
        }
    }
    else if (!wants_new(creds))
    {
        return;  // same network: the page only changed display settings
    }
    s_mgr.pending = *creds;
    wait_for(STEP_REPLY_DELAY, REPLY_DELAY_MS);
}

static void on_message(const msg_t* msg)
{
    switch (msg->type)
    {
        case MSG_START:
            on_start();
            break;
        case MSG_RESET:
            on_reset();
            break;
        case MSG_GOT_IP:
            on_got_ip(msg->ip);
            break;
        case MSG_LOST_IP:
            if (s_mgr.state == NET_STATE_CONNECTED)
            {
                lost();
            }
            break;
        case MSG_DISCONNECTED:
            on_disconnected(msg->disconnected.reason, msg->disconnected.rssi);
            break;
        case MSG_CREDENTIALS:
            on_credentials(&msg->creds);
            break;
    }
}

static void on_deadline(step_t step)
{
    switch (step)
    {
        case STEP_IDLE:
            break;
        case STEP_RADIO_OFF:
            radio_start(WIFI_MODE_STA);
            s_mgr.auto_reconnect = true;
            esp_wifi_connect();
            wait_for(STEP_LINK_WAIT, ATTEMPT_MS);
            break;
        case STEP_LINK_WAIT:
            attempt_failed();
            break;
        case STEP_REPLY_DELAY:
            apply_pending();
            break;
        case STEP_GRACE:
            ESP_LOGI(TAG, "link not back - reconnecting");
            connect_saved(false);
            break;
        case STEP_RETRY_WAIT:
            connect_saved(false);
            break;
        case STEP_RESTART:
            esp_restart();
            break;
    }
}

/** Rounded up, so the deadline has passed on wake-up. */
static TickType_t ticks_until(int64_t deadline_us)
{
    if (deadline_us == NO_DEADLINE)
    {
        return portMAX_DELAY;
    }
    const int64_t left_us = deadline_us - esp_timer_get_time();
    if (left_us <= 0)
    {
        return 0;
    }
    return pdMS_TO_TICKS((left_us + 999) / 1000) + 1;
}

/** Blocks on the queue until a message or the deadline of the current step. */
static void net_task(void* arg)
{
    (void)arg;
    for (;;)
    {
        if (esp_timer_get_time() >= s_mgr.deadline_us)
        {
            const step_t step = s_mgr.step;
            idle();
            on_deadline(step);
            continue;
        }
        msg_t msg;
        if (xQueueReceive(s_queue, &msg, ticks_until(s_mgr.deadline_us)) ==
            pdTRUE)
        {
            on_message(&msg);
        }
    }
}

// --- Public API -----------------------------------------------------------

static esp_err_t send_message(const msg_t* msg)
{
    ESP_RETURN_ON_FALSE(s_queue, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    return xQueueSend(s_queue, msg, pdMS_TO_TICKS(100)) == pdTRUE
               ? ESP_OK
               : ESP_ERR_TIMEOUT;
}

/** Runs on the event loop task: forwards to the manager task. */
static void on_event(void* arg, esp_event_base_t base, int32_t id, void* data)
{
    (void)arg;
    msg_t msg = {0};
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
    {
        const wifi_event_sta_disconnected_t* event = data;
        msg.type = MSG_DISCONNECTED;
        msg.disconnected.reason = event->reason;
        msg.disconnected.rssi = event->rssi;
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
    {
        msg.type = MSG_GOT_IP;
        msg.ip = ((const ip_event_got_ip_t*)data)->ip_info.ip;
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP)
    {
        msg.type = MSG_LOST_IP;
    }
    else if (base == PORTAL_EVENT && id == PORTAL_EVENT_CREDENTIALS)
    {
        msg.type = MSG_CREDENTIALS;
        memcpy(&msg.creds, data, sizeof(msg.creds));
    }
    else
    {
        return;
    }
    if (send_message(&msg) != ESP_OK)
    {
        ESP_LOGW(TAG, "event %ld dropped", (long)id);
    }
}

esp_err_t net_init(void)
{
    ESP_RETURN_ON_FALSE(s_queue == NULL, ESP_ERR_INVALID_STATE, TAG, "twice");
    idle();
    s_event_group = xEventGroupCreate();
    s_queue = xQueueCreate(QUEUE_LEN, sizeof(msg_t));
    ESP_RETURN_ON_FALSE(s_event_group && s_queue, ESP_ERR_NO_MEM, TAG, "alloc");

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif");
    esp_netif_t* sta = esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();  // default IP: PORTAL_AP_IP
    ESP_RETURN_ON_ERROR(
        esp_netif_set_hostname(sta, CONFIG_PLANE_RADAR_HOSTNAME),
        TAG,
        "hostname");

    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "wifi init");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode");

    const struct
    {
        esp_event_base_t base;
        int32_t id;
    } events[] = {
        {WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED},
        {IP_EVENT, IP_EVENT_STA_GOT_IP},
        {IP_EVENT, IP_EVENT_STA_LOST_IP},
        {PORTAL_EVENT, PORTAL_EVENT_CREDENTIALS},
    };
    for (size_t i = 0; i < sizeof(events) / sizeof(events[0]); ++i)
    {
        ESP_RETURN_ON_ERROR(esp_event_handler_register(events[i].base,
                                                       events[i].id,
                                                       on_event,
                                                       NULL),
                            TAG,
                            "register");
    }

    if (mdns_init() == ESP_OK)
    {
        mdns_hostname_set(CONFIG_PLANE_RADAR_HOSTNAME);
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    }
    else
    {
        ESP_LOGW(TAG, "mDNS unavailable");
    }

    ESP_RETURN_ON_FALSE(
        xTaskCreate(net_task, "net", TASK_STACK, NULL, TASK_PRIORITY, NULL) ==
            pdPASS,
        ESP_ERR_NO_MEM,
        TAG,
        "no task");
    return ESP_OK;
}

esp_err_t net_start(void)
{
    const msg_t msg = {.type = MSG_START};
    return send_message(&msg);
}

esp_err_t net_reset(void)
{
    const msg_t msg = {.type = MSG_RESET};
    return send_message(&msg);
}

void net_get_status(net_status_t* out)
{
    taskENTER_CRITICAL(&s_status_lock);
    *out = s_status;
    taskEXIT_CRITICAL(&s_status_lock);
}

bool net_is_connected(void)
{
    return s_event_group != NULL &&
           (xEventGroupGetBits(s_event_group) & NET_CONNECTED_BIT) != 0;
}

EventGroupHandle_t net_event_group(void) { return s_event_group; }
