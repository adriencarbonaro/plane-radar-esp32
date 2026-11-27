#pragma once

namespace services::dns
{

/** Catch-all DNS: every A query resolves to the portal IP (192.168.4.1). */
void start();
void stop();

}  // namespace services::dns
