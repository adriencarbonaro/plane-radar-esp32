#pragma once

/** true when the station is connected with an IP. Safe from any task. */
bool wifiIsConnected();
/**
 * Initializes netif, the Wi-Fi driver and mDNS, and listens for the button long
 * press (Wi-Fi reset). Call once, after NVS and the default event loop.
 */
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
 * Applies settings received from the LAN portal and a pending Wi-Fi reset
 * (button long press); call every loop iteration.
 * Returns true after switching networks (the connecting screen was shown, the
 * radar needs a redraw). Display changes are announced by SETTINGS_EVENT.
 */
bool wifiLoop();
