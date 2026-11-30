#pragma once

#include <cstddef>
#include <cstdint>

#include "settings.h"

namespace ui::radar
{

/**
 * Range presets (label on ring 3 = ¾ of outer radius).
 *
 * Recommended for ADS-B on a 1.28″ display:
 *   5 km  — pattern / very local (airfield vicinity)
 *  10 km  — neighborhood spotting
 *  15 km  — wider local area
 *  25 km  — default; metro / regional picture
 *
 * Outer radius (for aircraft math) is ring-3 distance ÷ 0.75.
 */
struct RangePreset
{
    /** Distance shown on ring 3 (¾ of outer radius), always stored in km. */
    float ring3_km;
    float outer_km;
};

constexpr float kRing3ToOuterKm = 4.0f / 3.0f;

constexpr RangePreset kRangePresets[] = {
    {5.0f, 5.0f * kRing3ToOuterKm},
    {10.0f, 10.0f * kRing3ToOuterKm},
    {15.0f, 15.0f * kRing3ToOuterKm},
    {25.0f, 25.0f * kRing3ToOuterKm},
};

constexpr size_t kRangePresetCount =
    sizeof(kRangePresets) / sizeof(kRangePresets[0]);
static_assert(kRangePresetCount == SETTINGS_RANGE_COUNT,
              "settings validates range_index against SETTINGS_RANGE_COUNT");

/** Preset of the current range setting. */
const RangePreset& rangeCurrent();
/** ADSB fetch radius (km): scaled to screen edge so beyond-ring dots have data.
 */
float fetchRadiusKm();

bool useMiles();
bool showRunways();
void formatRing3Label(char* buf, size_t len, float ring3_km, bool use_miles);
void formatCurrentRing3Label(char* buf, size_t len);

}  // namespace ui::radar
