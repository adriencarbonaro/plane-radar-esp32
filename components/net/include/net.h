#pragma once

/**
 * Network manager: joins the saved Wi-Fi network, keeps it up, and opens the
 * setup access point (captive portal) when needed. All of it runs in one task,
 * driven by Wi-Fi events, portal submissions and timeouts; the public functions
 * only read state or queue a request, so they never block.
 *
 * Every state change is posted as NET_EVENT_STATE_CHANGED. Tasks that need the
 * network wait on NET_CONNECTED_BIT of net_event_group().
 */

#include <esp_err.h>
#include <esp_event.h>
#include <esp_netif_ip_addr.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

ESP_EVENT_DECLARE_BASE(NET_EVENT);

typedef enum
{
    /** Event data: net_status_t. */
    NET_EVENT_STATE_CHANGED,
} net_event_id_t;

typedef enum
{
    NET_STATE_STARTING,    // before net_start()
    NET_STATE_CONNECTING,  // joining status.ssid
    NET_STATE_CONNECTED,   // status.ip is valid
    NET_STATE_LOST,        // link dropped, short grace period before retrying
    NET_STATE_PORTAL,      // setup access point status.ssid is open
    NET_STATE_FAILED,      // boot connection failed, no access point; retrying
    NET_STATE_RESETTING,   // credentials erased, restarting
} net_state_t;

typedef struct
{
    net_state_t state;
    char ssid[33];
    esp_ip4_addr_t ip;
} net_status_t;

/** Set in net_event_group() while connected with an IP. */
#define NET_CONNECTED_BIT BIT0

/**
 * Initializes netif, the Wi-Fi driver and mDNS, and starts the manager task.
 * Call once, after NVS and the default event loop.
 */
esp_err_t net_init(void);

/** Connects to the saved network, or opens the setup portal. */
esp_err_t net_start(void);

/**
 * Erases the Wi-Fi credentials, makes the next boot open the setup portal, and
 * restarts the device after a short delay.
 */
esp_err_t net_reset(void);

void net_get_status(net_status_t* out);
bool net_is_connected(void);
EventGroupHandle_t net_event_group(void);

#ifdef __cplusplus
}
#endif
