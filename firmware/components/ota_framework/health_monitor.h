/*
 * health_monitor — runs the application's health_check_cb on a dedicated
 * task with a hard timeout. Returns the verdict to the orchestrator, which
 * then marks the running image valid or triggers an automatic rollback.
 *
 * Not thread-safe.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "ota_framework.h" /* ota_health_cb_t */

/**
 * @brief Run the application health check synchronously, with a hard timeout.
 *
 * Spawns an internal FreeRTOS task to invoke @p cb, then blocks the
 * caller up to @p timeout_s seconds waiting for it to return ESP_OK. If
 * the callback returns any other value, or fails to return within the
 * window, this function returns false. The internal task is cleaned up
 * before this function returns regardless of outcome.
 *
 * @param cb          Application callback.
 * @param ctx         Opaque pointer forwarded to cb.
 * @param timeout_s   Hard timeout in seconds.
 *
 * @return true if cb returned ESP_OK within the window; false otherwise.
 */
bool health_monitor_run(ota_health_cb_t cb, void *ctx, uint32_t timeout_s);
