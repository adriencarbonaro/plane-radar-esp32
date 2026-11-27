#pragma once

#include <LovyanGFX.hpp>

#include "services/adsb_client.h"

namespace ui
{

/** Frame buffer shared by the views; nullptr if allocation failed. */
lgfx::LGFX_Sprite* frameSprite();

/** Estimated (dead-reckoned) aircraft position, in km east and north. */
void aircraftOffsetKm(const services::adsb::Aircraft& plane,
                      unsigned long base_ms,
                      float* dx_km,
                      float* dy_km);

/** Draw the static sonar/radar grid (black disc, green overlay, labels). */
void radarDisplayDraw();

/** Redraw aircraft only (blits cached grid; no full-screen clear). */
void radarDisplayRefreshAircraft();

}  // namespace ui
