/* Plane Radar options for LwJSON (see lwjson/lwjson_opt.h). */
#ifndef LWJSON_OPTS_HDR_H
#define LWJSON_OPTS_HDR_H

/* Longer strings are delivered in chunks, which the clients ignore: the
 * values they read are short (callsigns, airport codes, city names). */
#define LWJSON_CFG_STREAM_STRING_MAX_LEN 128

#endif /* LWJSON_OPTS_HDR_H */
