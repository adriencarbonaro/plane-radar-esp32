#pragma once

/**
 * Aircraft around the radar (adsb.fi) and their routes (adsbdb), fetched by one
 * background task so that two TLS sessions never run at once (limited RAM).
 *
 * The task sleeps while there is no network (net component), fetches aircraft
 * every few seconds, right away when the location or the range changes, and
 * looks up the routes requested with flights_route() in between.
 */

#include <esp_err.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FLIGHTS_MAX_AIRCRAFT 64

typedef struct
{
    float lat;
    float lon;
    float nose_deg;
    float track_deg;
    float gs_knots;
    /** Age of the position fix at fetch time (ms), from the feed's seen_pos.
     *  Added to the elapsed time when dead-reckoning so the drawn position
     *  reflects the estimated current location, not the already-stale fix. */
    uint32_t pos_age_ms;
    char callsign[9];
    char type[5];
    char alt[12];  // "12000 ft", "GND" or empty
} aircraft_t;

typedef enum
{
    ROUTE_PENDING,  // not known yet, requested
    ROUTE_FOUND,
    ROUTE_UNKNOWN,  // adsbdb does not know this callsign
} route_status_t;

typedef struct
{
    char code[5];  // IATA, or ICAO if missing
    char city[40];
} route_airport_t;

typedef struct
{
    route_status_t status;
    char airline[40];
    route_airport_t origin;
    route_airport_t destination;
} route_t;

typedef struct
{
    /** Radius of the area to fetch (km). Called from the fetch task. */
    float (*radius_km)(void);
} flights_config_t;

/**
 * Starts the fetch task. Call once, after settings_init() and net_init().
 * `config` is copied.
 */
esp_err_t flights_start(const flights_config_t* config);

/**
 * Copies the aircraft of the last successful fetch into `out` and returns
 * their number. *fetched_us: esp_timer time of that fetch (0 before the
 * first); positions are as of that time, dead-reckon them from track_deg and
 * gs_knots. Safe from any task.
 */
size_t flights_snapshot(aircraft_t* out, size_t max_out, int64_t* fetched_us);

/**
 * Cached route of a callsign, no network access. A missing or expired one is
 * requested in the background. Safe from any task.
 */
route_t flights_route(const char* callsign);

#ifdef __cplusplus
}
#endif
