#include "audio_resource.hpp"

#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "AudioResource";

static SemaphoreHandle_t s_lock;
static StaticSemaphore_t s_lock_buf;
static char s_tx_owner[24];
static char s_rx_owner[24];

static SemaphoreHandle_t lock_handle(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
    }
    return s_lock;
}

static bool same_owner(const char *a, const char *b)
{
    return a && b && a[0] && strcmp(a, b) == 0;
}

static void set_owner(char *slot, size_t slot_size, const char *owner)
{
    strlcpy(slot, owner ? owner : "unknown", slot_size);
}

bool audio_resource_acquire(const char *owner, audio_resource_mask_t mask, uint32_t timeout_ms)
{
    SemaphoreHandle_t lock = lock_handle();
    if (!lock) return false;
    if (xSemaphoreTake(lock, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        ESP_LOGW(TAG, "%s acquire timeout", owner ? owner : "unknown");
        return false;
    }

    bool tx_busy = (mask & AUDIO_RESOURCE_TX) && s_tx_owner[0] && !same_owner(s_tx_owner, owner);
    bool rx_busy = (mask & AUDIO_RESOURCE_RX) && s_rx_owner[0] && !same_owner(s_rx_owner, owner);
    if (tx_busy || rx_busy) {
        ESP_LOGW(TAG, "%s blocked: TX=%s RX=%s",
                 owner ? owner : "unknown",
                 s_tx_owner[0] ? s_tx_owner : "-",
                 s_rx_owner[0] ? s_rx_owner : "-");
        xSemaphoreGive(lock);
        return false;
    }

    if (mask & AUDIO_RESOURCE_TX) set_owner(s_tx_owner, sizeof(s_tx_owner), owner);
    if (mask & AUDIO_RESOURCE_RX) set_owner(s_rx_owner, sizeof(s_rx_owner), owner);
    ESP_LOGI(TAG, "%s acquired TX=%d RX=%d",
             owner ? owner : "unknown",
             !!(mask & AUDIO_RESOURCE_TX), !!(mask & AUDIO_RESOURCE_RX));
    xSemaphoreGive(lock);
    return true;
}

void audio_resource_release(const char *owner, audio_resource_mask_t mask)
{
    SemaphoreHandle_t lock = lock_handle();
    if (!lock) return;
    if (xSemaphoreTake(lock, pdMS_TO_TICKS(100)) != pdTRUE) return;

    if ((mask & AUDIO_RESOURCE_TX) && same_owner(s_tx_owner, owner)) s_tx_owner[0] = '\0';
    if ((mask & AUDIO_RESOURCE_RX) && same_owner(s_rx_owner, owner)) s_rx_owner[0] = '\0';
    ESP_LOGI(TAG, "%s released TX=%d RX=%d",
             owner ? owner : "unknown",
             !!(mask & AUDIO_RESOURCE_TX), !!(mask & AUDIO_RESOURCE_RX));
    xSemaphoreGive(lock);
}

const char *audio_resource_tx_owner(void)
{
    return s_tx_owner[0] ? s_tx_owner : nullptr;
}

const char *audio_resource_rx_owner(void)
{
    return s_rx_owner[0] ? s_rx_owner : nullptr;
}
