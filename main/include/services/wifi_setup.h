#pragma once

/** true when the station is connected with an IP. Safe from any task. */
bool wifiIsConnected();
/** Initializes netif, the Wi-Fi driver and mDNS. Call once, after NVS. */
void wifiInit();
/** True when the next boot should show the setup screen first (after credential
 * reset). */
bool wifiShowsSetupScreenOnBoot();
void wifiResetCredentialsAndReboot();
/** Boot flow: connect with UI, open portal only if saved creds fail. */
bool wifiSetupConnect();
/** Reconnect using saved creds; never opens the captive portal. */
bool wifiReconnect();
/**
 * Applies settings received from the LAN portal; call every loop iteration.
 * Returns true after switching networks (the connecting screen was shown, the
 * radar needs a redraw). Display changes are announced by SETTINGS_EVENT.
 */
bool wifiLoop();
