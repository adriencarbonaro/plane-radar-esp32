#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "flights_internal.h"

static const char* TAG = "route";

#define API_BASE "https://api.adsbdb.com/v0/callsign/"
#define TIMEOUT_MS 5000
#define CACHE_SIZE 12
#define RETRY_AFTER_ERROR_US (30LL * 1000 * 1000)
/** Routes change from day to day: limited lifetime. */
#define TTL_US (60LL * 60 * 1000 * 1000)

typedef struct
{
    char callsign[9];
    route_t route;
    int64_t stored_us;
} entry_t;

/** Guards everything below; held only for short copies. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static entry_t s_cache[CACHE_SIZE];
static size_t s_next_slot;
/** Callsign waiting for a lookup (the latest one asked for). */
static char s_pending[9];
/** Callsign being looked up: not queued again meanwhile. */
static char s_in_flight[9];
/** Lookups paused until then after an error (0: not paused). */
static int64_t s_retry_at_us;

static entry_t* find(const char* callsign)
{
    for (size_t i = 0; i < CACHE_SIZE; ++i)
    {
        if (s_cache[i].callsign[0] != '\0' &&
            strcmp(s_cache[i].callsign, callsign) == 0)
        {
            return &s_cache[i];
        }
    }
    return NULL;
}

/** It ends up in a URL: alphanumerics only. */
static bool valid_callsign(const char* s)
{
    size_t n = 0;
    for (; s[n] != '\0'; ++n)
    {
        if (!isalnum((unsigned char)s[n]))
        {
            return false;
        }
    }
    return n >= 3 && n <= 8;
}

route_t flights_route(const char* callsign)
{
    route_t result = {.status = ROUTE_UNKNOWN};
    if (!valid_callsign(callsign))
    {
        return result;
    }
    const int64_t now_us = esp_timer_get_time();
    bool requested = false;
    taskENTER_CRITICAL(&s_lock);
    const entry_t* e = find(callsign);
    if (e != NULL)
    {
        result = e->route;
    }
    else
    {
        result.status = ROUTE_PENDING;
    }
    // Missing or expired (the stale route is still shown meanwhile).
    if ((e == NULL || now_us - e->stored_us >= TTL_US) &&
        strcmp(s_pending, callsign) != 0 && strcmp(s_in_flight, callsign) != 0)
    {
        strlcpy(s_pending, callsign, sizeof(s_pending));
        requested = true;
    }
    taskEXIT_CRITICAL(&s_lock);
    if (requested)
    {
        flights_wake();
    }
    return result;
}

bool route_next_request(char callsign[9], int64_t* wake_at_us)
{
    *wake_at_us = FLIGHTS_NO_DEADLINE;
    const int64_t now_us = esp_timer_get_time();
    bool take = false;
    taskENTER_CRITICAL(&s_lock);
    if (s_pending[0] != '\0')
    {
        if (now_us < s_retry_at_us)
        {
            *wake_at_us = s_retry_at_us;
        }
        else
        {
            strlcpy(callsign, s_pending, 9);
            strlcpy(s_in_flight, s_pending, sizeof(s_in_flight));
            s_pending[0] = '\0';
            take = true;
        }
    }
    taskEXIT_CRITICAL(&s_lock);
    return take;
}

typedef struct
{
    route_t* out;
    char iata[2][5];  // origin, destination
    char icao[2][5];
} parse_ctx_t;

/**
 * Response: {"response": {"flightroute": {"airline": {"name": ...},
 * "origin": {"iata_code", "icao_code", "municipality"}, "destination": ...}}}.
 * Stack of a field: keys at 1, 3, 5 and 7.
 */
static void on_json(lwjson_stream_parser_t* jsp, lwjson_stream_type_t type)
{
    if (type != LWJSON_STREAM_TYPE_STRING || jsp->stack_pos != 8)
    {
        return;
    }
    const char* k1 = json_key_at(jsp, 1);
    const char* k3 = json_key_at(jsp, 3);
    const char* group = json_key_at(jsp, 5);
    const char* field = json_key_at(jsp, 7);
    const char* value = json_string(jsp);
    if (k1 == NULL || k3 == NULL || group == NULL || field == NULL ||
        value == NULL || strcmp(k1, "response") != 0 ||
        strcmp(k3, "flightroute") != 0)
    {
        return;
    }
    parse_ctx_t* ctx = lwjson_stream_get_user_data(jsp);
    if (strcmp(group, "airline") == 0)
    {
        if (strcmp(field, "name") == 0)
        {
            json_text_ascii(value,
                            ctx->out->airline,
                            sizeof(ctx->out->airline));
        }
        return;
    }
    const int side = strcmp(group, "origin") == 0        ? 0
                     : strcmp(group, "destination") == 0 ? 1
                                                         : -1;
    if (side < 0)
    {
        return;
    }
    route_airport_t* airport =
        side == 0 ? &ctx->out->origin : &ctx->out->destination;
    if (strcmp(field, "iata_code") == 0)
    {
        json_text_ascii(value, ctx->iata[side], sizeof(ctx->iata[side]));
    }
    else if (strcmp(field, "icao_code") == 0)
    {
        json_text_ascii(value, ctx->icao[side], sizeof(ctx->icao[side]));
    }
    else if (strcmp(field, "municipality") == 0)
    {
        json_text_ascii(value, airport->city, sizeof(airport->city));
    }
}

/** true if the answer is usable (found or unknown); false: retry later. */
static bool fetch_route(const char* callsign, route_t* out)
{
    char url[96];
    snprintf(url, sizeof(url), API_BASE "%s", callsign);

    static lwjson_stream_parser_t parser;  // only the fetch task parses
    parse_ctx_t ctx = {.out = out};
    lwjson_stream_init(&parser, on_json);
    lwjson_stream_set_user_data(&parser, &ctx);

    int status = 0;
    const esp_err_t err = http_get_json(url, TIMEOUT_MS, &parser, &status);
    if (status == 404)
    {
        out->status = ROUTE_UNKNOWN;
        return true;
    }
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG,
                 "%s: %s, HTTP %d",
                 callsign,
                 esp_err_to_name(err),
                 status);
        return false;
    }
    for (int side = 0; side < 2; ++side)
    {
        route_airport_t* airport = side == 0 ? &out->origin : &out->destination;
        strlcpy(airport->code,
                ctx.iata[side][0] != '\0' ? ctx.iata[side] : ctx.icao[side],
                sizeof(airport->code));
    }
    out->status =
        out->origin.code[0] != '\0' && out->destination.code[0] != '\0'
            ? ROUTE_FOUND
            : ROUTE_UNKNOWN;
    return true;
}

void route_request(const char* callsign)
{
    route_t route = {0};
    const bool ok = fetch_route(callsign, &route);
    const int64_t now_us = esp_timer_get_time();

    taskENTER_CRITICAL(&s_lock);
    s_in_flight[0] = '\0';
    if (!ok)
    {
        // flights_route() asks again; the request waits until then.
        s_retry_at_us = now_us + RETRY_AFTER_ERROR_US;
        taskEXIT_CRITICAL(&s_lock);
        return;
    }
    s_retry_at_us = 0;
    entry_t* e = find(callsign);
    if (e == NULL)
    {
        e = &s_cache[s_next_slot];
        s_next_slot = (s_next_slot + 1) % CACHE_SIZE;
    }
    strlcpy(e->callsign, callsign, sizeof(e->callsign));
    e->route = route;
    e->stored_us = now_us;
    taskEXIT_CRITICAL(&s_lock);

    ESP_LOGI(TAG,
             "%s: %s > %s",
             callsign,
             route.status == ROUTE_FOUND ? route.origin.code : "?",
             route.status == ROUTE_FOUND ? route.destination.code : "?");
}
