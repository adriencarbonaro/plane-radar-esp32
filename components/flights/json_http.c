#include <esp_check.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <string.h>

#include "flights_internal.h"

static const char* TAG = "http";

#define USER_AGENT "ESP32-Plane-Radar"

/** Feeds the body to the parser until the JSON document is complete. */
static esp_err_t stream_body(esp_http_client_handle_t client,
                             lwjson_stream_parser_t* parser,
                             int timeout_ms)
{
    static char buf[512];  // only the fetch task makes requests
    const int64_t deadline_us =
        esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    size_t total = 0;
    for (;;)
    {
        if (esp_timer_get_time() >= deadline_us)
        {
            return ESP_ERR_TIMEOUT;
        }
        // Handles Transfer-Encoding: chunked by itself.
        const int n = esp_http_client_read(client, buf, sizeof(buf));
        if (n <= 0)
        {
            ESP_LOGW(TAG,
                     "%s after %u bytes",
                     n == 0 ? "body ended" : "read error",
                     (unsigned)total);
            return ESP_ERR_INVALID_SIZE;
        }
        total += (size_t)n;
        for (int i = 0; i < n; ++i)
        {
            const lwjsonr_t res = lwjson_stream_parse(parser, buf[i]);
            if (res == lwjsonSTREAMDONE)
            {
                return ESP_OK;
            }
            if (res != lwjsonSTREAMINPROG && res != lwjsonSTREAMWAITFIRSTCHAR)
            {
                ESP_LOGW(TAG, "JSON error %d at byte %u", res, (unsigned)total);
                return ESP_ERR_INVALID_RESPONSE;
            }
        }
    }
}

esp_err_t http_get_json(const char* url,
                        int timeout_ms,
                        lwjson_stream_parser_t* parser,
                        int* status)
{
    *status = 0;
    const esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = timeout_ms,
        .user_agent = USER_AGENT,
        // Unlike the original (setInsecure), the certificate is verified.
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    ESP_RETURN_ON_FALSE(client, ESP_ERR_NO_MEM, TAG, "client init failed");

    esp_err_t err = esp_http_client_open(client, 0);
    if (err == ESP_OK && esp_http_client_fetch_headers(client) < 0)
    {
        err = ESP_FAIL;
    }
    if (err == ESP_OK)
    {
        *status = esp_http_client_get_status_code(client);
        if (*status != 200)
        {
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (err == ESP_OK)
    {
        err = stream_body(client, parser, timeout_ms);
    }
    esp_http_client_cleanup(client);
    return err;
}

const char* json_string(const lwjson_stream_parser_t* jsp)
{
    // Chunked: total length differs from the length of the last chunk.
    if (!jsp->data.str.is_last ||
        jsp->data.str.buff_total_pos != jsp->data.str.buff_pos)
    {
        return NULL;
    }
    return jsp->data.str.buff;
}

const char* json_key_at(const lwjson_stream_parser_t* jsp, size_t pos)
{
    if (pos >= jsp->stack_pos || jsp->stack[pos].type != LWJSON_STREAM_TYPE_KEY)
    {
        return NULL;
    }
    return jsp->stack[pos].meta.name;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/** \uXXXX at `p` (after the backslash): code point, or -1. */
static long unicode_escape(const char* p)
{
    long cp = 0;
    for (int i = 1; i <= 4; ++i)
    {
        const int d = hex_digit(p[i]);
        if (d < 0)
        {
            return -1;
        }
        cp = (cp << 4) | d;
    }
    return cp;
}

/** Appends the UTF-8 encoding of `cp` (BMP only); false when full. */
static bool put_utf8(long cp, char* out, size_t* n, size_t cap)
{
    unsigned char b[3];
    size_t len = 0;
    if (cp < 0x80)
    {
        b[len++] = (unsigned char)cp;
    }
    else if (cp < 0x800)
    {
        b[len++] = (unsigned char)(0xC0 | (cp >> 6));
        b[len++] = (unsigned char)(0x80 | (cp & 0x3F));
    }
    else if (cp < 0xD800 || cp > 0xDFFF)  // surrogates: dropped
    {
        b[len++] = (unsigned char)(0xE0 | (cp >> 12));
        b[len++] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        b[len++] = (unsigned char)(0x80 | (cp & 0x3F));
    }
    if (*n + len >= cap)
    {
        return false;
    }
    memcpy(out + *n, b, len);
    *n += len;
    return true;
}

/** JSON escapes to UTF-8. */
static void unescape(const char* raw, char* out, size_t cap)
{
    size_t n = 0;
    for (const char* p = raw; *p != '\0';)
    {
        long cp = (unsigned char)*p;
        size_t used = 1;
        if (*p == '\\' && p[1] != '\0')
        {
            used = 2;
            switch (p[1])
            {
                case 'u':
                    cp = unicode_escape(p + 1);
                    used = cp < 0 ? 2 : 6;
                    break;
                case 'n':
                case 'r':
                case 't':
                case 'b':
                case 'f':
                    cp = ' ';
                    break;
                default:  // \" \\ \/
                    cp = (unsigned char)p[1];
                    break;
            }
        }
        p += used;
        if (cp < 0)
        {
            continue;  // malformed \u: dropped
        }
        if (used == 6)
        {
            if (!put_utf8(cp, out, &n, cap))
            {
                break;
            }
            continue;
        }
        if (n + 1 >= cap)
        {
            break;
        }
        out[n++] = (char)cp;  // ASCII, or a raw UTF-8 byte
    }
    out[n] = '\0';
}

/** UTF-8 to ASCII: accented Latin letters lose the accent, others go. */
static void fold_ascii(const char* in, char* out, size_t out_len)
{
    // Letters U+00C0..U+00FF ('?' = dropped)
    static const char latin1[] =
        "AAAAAAACEEEEIIIIDNOOOOO?OUUUUY?saaaaaaaceeeeiiiidnooooo?ouuuuy?y";
    // Letters U+0100..U+017F
    static const char latin_a[] =
        "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlLlL"
        "lNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
    size_t n = 0;
    const unsigned char* p = (const unsigned char*)in;
    while (*p != 0 && n + 1 < out_len)
    {
        const unsigned char c = *p++;
        if (c < 0x80)
        {
            if (c >= 0x20)
            {
                out[n++] = (char)c;
            }
            continue;
        }
        if (c >= 0xC3 && c <= 0xC5 && (*p & 0xC0) == 0x80)
        {
            const unsigned cp = ((c & 0x1Fu) << 6) | (*p & 0x3Fu);
            const char r = cp < 0x100 ? latin1[cp - 0xC0] : latin_a[cp - 0x100];
            if (r != '?')
            {
                out[n++] = r;
            }
        }
        while ((*p & 0xC0) == 0x80)
        {
            ++p;
        }
    }
    while (n > 0 && out[n - 1] == ' ')
    {
        --n;
    }
    out[n] = '\0';
}

void json_text_ascii(const char* raw, char* out, size_t out_len)
{
    if (out_len == 0)
    {
        return;
    }
    char utf8[LWJSON_CFG_STREAM_STRING_MAX_LEN + 1];
    unescape(raw, utf8, sizeof(utf8));
    fold_ascii(utf8, out, out_len);
}
