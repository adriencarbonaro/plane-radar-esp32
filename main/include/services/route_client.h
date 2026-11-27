#pragma once

namespace services::route
{

enum class Status
{
    kPending,  // no answer yet
    kFound,
    kUnknown,  // adsbdb does not know this callsign
};

struct Airport
{
    char code[5];  // IATA, or ICAO if missing
    char city[40];
};

struct Route
{
    Status status;
    char airline[40];
    Airport origin;
    Airport destination;
};

/** Call once before the other functions. */
void init();

/**
 * Cache read, no network. A callsign missing from the cache is queued and
 * resolved later by processPending().
 */
Route lookup(const char* callsign);

/** Blocking HTTPS request for the queued callsign (network task). */
void processPending();

}  // namespace services::route
