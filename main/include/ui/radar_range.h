#pragma once

#include <cstddef>
#include <cstdint>

#include "settings.h"

namespace ui::radar
{

/** Current range: ring 3 is labelled, ring 4 is the outer ring. */
struct RangePreset
{
    /** Distance shown on ring 3 (¾ of outer radius), always in km. */
    float ring3_km;
    float outer_km;
};

constexpr float kRing3ToOuterKm = 4.0f / 3.0f;

/** Preset of the current range setting. */
RangePreset rangeCurrent();
/** ADSB fetch radius (km): scaled to screen edge so beyond-ring dots have data.
 */
float fetchRadiusKm();

bool useMiles();
bool showRunways();
void formatCurrentRing3Label(char* buf, size_t len);

}  // namespace ui::radar
