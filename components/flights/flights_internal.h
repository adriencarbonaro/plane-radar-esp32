#pragma once

/** Shared by the files of the flights component; not part of its API. */

#include <esp_err.h>
#include <lwjson/lwjson.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "flights.h"

#define FLIGHTS_NO_DEADLINE INT64_MAX

/** Wakes the fetch task (a route was requested). */
void flights_wake(void);

/**
 * HTTPS GET of `url`, streaming a 200 response through `parser` (initialized
 * with its callback). *status: HTTP status, 0 without a response. ESP_OK once
 * the whole JSON document was parsed.
 */
esp_err_t http_get_json(const char* url,
                        int timeout_ms,
                        lwjson_stream_parser_t* parser,
                        int* status);

/**
 * Current string value of the parser (key or value, quotes excluded), or NULL
 * when it was too long and delivered in several chunks.
 */
const char* json_string(const lwjson_stream_parser_t* jsp);

/** Name of the key at stack position `pos`, or NULL if that is not a key. */
const char* json_key_at(const lwjson_stream_parser_t* jsp, size_t pos);

/**
 * Decodes the JSON escapes of a raw string and folds it to printable ASCII
 * (the display font has no accents: "Zurich" for "Zürich"). Trailing
 * spaces are removed.
 */
void json_text_ascii(const char* raw, char* out, size_t out_len);

/** Aircraft within radius_km of lat/lon from adsb.fi; false on error. */
bool adsb_fetch(double lat,
                double lon,
                float radius_km,
                aircraft_t* out,
                size_t max_out,
                size_t* count);

/**
 * Callsign to look up now, if any. When one is waiting but requests are
 * paused after an error, *wake_at_us is when to ask again (otherwise
 * FLIGHTS_NO_DEADLINE).
 */
bool route_next_request(char callsign[9], int64_t* wake_at_us);

/** Blocking lookup on adsbdb; the result goes to the cache. */
void route_request(const char* callsign);
