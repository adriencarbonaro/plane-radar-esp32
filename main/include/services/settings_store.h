#pragma once

#include <nvs.h>

#include <cstdint>

namespace services
{

/** Small NVS wrapper (replaces Arduino Preferences). Closes automatically. */
class Settings
{
   public:
    Settings(const char* ns, bool read_only);
    ~Settings();
    Settings(const Settings&) = delete;
    Settings& operator=(const Settings&) = delete;

    uint8_t getU8(const char* key, uint8_t fallback) const;
    bool getBool(const char* key, bool fallback) const;
    double getDouble(const char* key, double fallback) const;

    void putU8(const char* key, uint8_t value);
    void putBool(const char* key, bool value);
    void putDouble(const char* key, double value);
    void remove(const char* key);

   private:
    nvs_handle_t handle_ = 0;
    bool open_ = false;
    bool dirty_ = false;
};

}  // namespace services
