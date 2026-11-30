#pragma once

#include <esp_err.h>

/** Catch-all DNS: every A query resolves to PORTAL_AP_IP. Idempotent. */
esp_err_t captive_dns_start(void);
/** Returns once the server task has exited. Idempotent. */
void captive_dns_stop(void);
