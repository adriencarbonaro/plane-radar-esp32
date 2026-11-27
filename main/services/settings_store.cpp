#include "services/settings_store.h"

#include <esp_log.h>

namespace services
{

Settings::Settings(const char* ns, bool read_only)
{
    // Read-only: a namespace that does not exist yet is not an error.
    open_ = nvs_open(ns, read_only ? NVS_READONLY : NVS_READWRITE, &handle_) ==
            ESP_OK;
}

Settings::~Settings()
{
    if (!open_)
    {
        return;
    }
    if (dirty_ && nvs_commit(handle_) != ESP_OK)
    {
        ESP_LOGE("settings", "nvs_commit failed");
    }
    nvs_close(handle_);
}

uint8_t Settings::getU8(const char* key, uint8_t fallback) const
{
    uint8_t v = 0;
    return open_ && nvs_get_u8(handle_, key, &v) == ESP_OK ? v : fallback;
}

bool Settings::getBool(const char* key, bool fallback) const
{
    return getU8(key, fallback ? 1 : 0) != 0;
}

double Settings::getDouble(const char* key, double fallback) const
{
    double v = 0.0;
    size_t len = sizeof(v);
    return open_ && nvs_get_blob(handle_, key, &v, &len) == ESP_OK &&
                   len == sizeof(v)
               ? v
               : fallback;
}

void Settings::putU8(const char* key, uint8_t value)
{
    if (open_ && nvs_set_u8(handle_, key, value) == ESP_OK)
    {
        dirty_ = true;
    }
}

void Settings::putBool(const char* key, bool value)
{
    putU8(key, value ? 1 : 0);
}

void Settings::putDouble(const char* key, double value)
{
    if (open_ && nvs_set_blob(handle_, key, &value, sizeof(value)) == ESP_OK)
    {
        dirty_ = true;
    }
}

void Settings::remove(const char* key)
{
    if (open_ && nvs_erase_key(handle_, key) == ESP_OK)
    {
        dirty_ = true;
    }
}

}  // namespace services
