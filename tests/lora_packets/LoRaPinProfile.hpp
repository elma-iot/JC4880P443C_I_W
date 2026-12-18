#pragma once

// LoRaMeshTypes.hpp also declares board settings. The host has no GPIOs.
namespace jc4880::lora_mesh::pin_profile {
inline constexpr int kSpiMisoGpio = -1, kSpiMosiGpio = -1, kSpiSckGpio = -1;
inline constexpr int kSpiNssGpio = -1, kBusyGpio = -1, kDio1Gpio = -1;
}
