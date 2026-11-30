# LwJSON (vendored)

Streaming JSON parser used by the `flights` component, so ADS-B responses are
parsed while they download instead of being held in RAM.

- Upstream: https://github.com/MaJerle/lwjson
- Version: v1.9.0 (commit 3fab8e2e8852e27786f6d9f6db8dfdb2f25b4ed4), unmodified
- License: MIT (see `LICENSE`)
- Only the stream parser (`src/lwjson_stream.c`) and its headers are kept.
  Options: `include/lwjson_opts.h`.
