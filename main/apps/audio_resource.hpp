#pragma once

#include <stdint.h>

enum audio_resource_mask_t : uint8_t {
    AUDIO_RESOURCE_TX = 1 << 0,
    AUDIO_RESOURCE_RX = 1 << 1,
    AUDIO_RESOURCE_TX_RX = AUDIO_RESOURCE_TX | AUDIO_RESOURCE_RX,
};

bool audio_resource_acquire(const char *owner, audio_resource_mask_t mask, uint32_t timeout_ms);
void audio_resource_release(const char *owner, audio_resource_mask_t mask);
const char *audio_resource_tx_owner(void);
const char *audio_resource_rx_owner(void);
