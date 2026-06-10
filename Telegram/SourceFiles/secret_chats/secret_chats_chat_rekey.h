#pragma once

#include "base/basic_types.h"

namespace SecretChats {

constexpr auto kRekeyAfterUses = 100;
constexpr auto kRekeyAfterAge = TimeId(7 * 24 * 60 * 60);
constexpr auto kRekeyInboundFallback = 120;
constexpr auto kRekeyMinLayer = 20;

} // namespace SecretChats
