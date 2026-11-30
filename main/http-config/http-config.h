#ifndef HTTP_CONFIG_H
#define HTTP_CONFIG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "rfid_reader/rfid_reader.h"

/**
 * @brief Initialize the HTTP Push module.
 *        Spawns the background task to process the tag queue.
 */
void http_push_init(void);
uint32_t http_push_get_batch_size(void);
bool http_push_set_batch_size(uint32_t batch_size);

/**
 * @brief Enqueue a newly scanned tag to be transmitted via HTTP POST.
 * 
 * @param tag_data Pointer to the RFID tag data structure.
 * @return true if enqueued successfully, false if the queue is full.
 */
bool http_push_enqueue(const rfid_tag_data_t *tag_data);

/**
 * @brief Notify the HTTP push task that network has reconnected so it can resume queue flushing.
 */
void http_push_notify_reconnect(void);

/**
 * @brief Clear / flush all pending EPCs from RAM and SPIFFS persistent queue.
 * 
 * @return true if cleared successfully, false otherwise.
 */
bool http_push_clear_queue(void);

/**
 * @brief Get total number of pending records in queue (RAM batch + SPIFFS).
 * 
 * @return Number of pending records.
 */
uint32_t http_push_get_queue_count(void);

/** Serialize non-queue SPIFFS access with the persistent RFID queue. */
bool http_push_spiffs_lock(uint32_t timeout_ms);
void http_push_spiffs_unlock(void);

/** Find the newest pending-queue occurrence for each EPC. Position 1 is next to upload; 0 means not found in persistent queue. */
void http_push_get_epc_queue_positions(const char *const epcs[], size_t count, uint32_t *positions);
/* Returns 1 only for EPCs recorded after successful HTTP response and queue commit. */
void http_push_get_epc_pushed_statuses(const char *const epcs[], size_t count, uint8_t *pushed);

#ifdef __cplusplus
}
#endif

#endif // HTTP_CONFIG_H
