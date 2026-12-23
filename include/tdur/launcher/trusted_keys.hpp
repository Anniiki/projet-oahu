#pragma once

// The channel and the public keys compiled into a launcher build. A public
// build follows the public channel only; its table never holds a test key.

#include "tdur/launcher/envelope.hpp"
#include "tdur/launcher/manifest.hpp"

#include <span>

namespace tdur::launcher {

ChannelPolicy compiled_channel();
std::span<const TrustedKey> compiled_keys();

} // namespace tdur::launcher
