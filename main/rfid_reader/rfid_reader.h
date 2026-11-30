#ifndef RFID_READER_H
#define RFID_READER_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "driver/uart.h"  // Retained for compatibility with existing Trial Cavity config structures.
#include "freertos/FreeRTOS.h"

#define RFID_MAX_EPC_BYTES 32
#define RFID_MAX_EPC_STRING_LENGTH ((RFID_MAX_EPC_BYTES * 2) + 1)

typedef enum {
    RFID_READER_TYPE_STR02 = 0,
    RFID_READER_TYPE_DR90X = 1,
    RFID_READER_TYPE_IDT88 = 2
} rfid_reader_model_t;

typedef enum {
    RFID_TAG_TYPE_UNKNOWN = 0,
    RFID_TAG_TYPE_EPC_96,
    RFID_TAG_TYPE_EPC_128,
    RFID_TAG_TYPE_EPC_256
} rfid_tag_type_t;

typedef struct {
    uint8_t frame_length;
    uint8_t reader_address;
    uint8_t work_mode;
    uint8_t command;
    uint8_t status;
    uint8_t epc[RFID_MAX_EPC_BYTES];
    size_t epc_length;
    char epc_string[RFID_MAX_EPC_STRING_LENGTH];
    uint8_t ant;
    int8_t rssi;
    uint8_t crc_bytes[2];
    uint16_t crc_received;
    uint16_t crc_calculated;
    bool crc_valid;
    rfid_tag_type_t tag_type;
} rfid_tag_data_t;

typedef struct {
    uint32_t total_scanned_count;
    uint32_t unique_scanned_count;
    char last_scanned_epc[RFID_MAX_EPC_STRING_LENGTH];
    char last_scanned_time[32];
} rfid_telemetry_t;

#define RFID_RECENT_TAGS_MAX 10

typedef struct {
    char epc[RFID_MAX_EPC_STRING_LENGTH];
    char time[32];
    bool matched;
} rfid_recent_tag_t;

size_t rfid_reader_get_recent_tags(rfid_recent_tag_t *out_tags, size_t max_count);

typedef struct {
    // Legacy UART fields are retained so the existing Trial Cavity configuration UI/API
    // remains source-compatible. The STR-02 transport is now ESP32-S3 native USB Host.
    uart_port_t uart_port;
    int tx_gpio;
    int rx_gpio;
    int rs485_direction_gpio;
    int baud_rate;

    size_t uart_rx_buffer_size;
    size_t uart_tx_buffer_size;
    TickType_t uart_read_timeout_ticks;
    TickType_t uart_write_timeout_ticks;

    uint8_t default_power_dbm;
    uint16_t ant_mask;
    uint8_t q_value;
    uint8_t session;

    bool enable_crc_validation;
    bool enable_duplicate_filter;
    uint32_t duplicate_timeout_ms;
    size_t tag_queue_length;
} rfid_reader_config_t;

rfid_reader_config_t rfid_reader_get_default_config(void);
esp_err_t rfid_reader_init(const rfid_reader_config_t *config);
/* Duplicate EPC report interval: 0 disables time-based suppression; maximum 86400 seconds. */
uint32_t rfid_reader_get_duplicate_interval_seconds(void);
esp_err_t rfid_reader_set_duplicate_interval_seconds(uint32_t seconds);
esp_err_t rfid_reader_start(void);
esp_err_t rfid_reader_stop(void);
esp_err_t rfid_reader_set_reader_type(uint8_t reader_type);
rfid_reader_model_t rfid_reader_get_reader_type(void);
esp_err_t rfid_reader_process(void);
esp_err_t rfid_reader_send_command(const uint8_t *command, size_t command_length);
esp_err_t rfid_reader_send_inventory_command(void);
esp_err_t rfid_reader_set_power(uint8_t power_dbm);
esp_err_t rfid_reader_set_antenna(uint16_t ant_mask);
esp_err_t rfid_reader_set_work_mode(uint8_t work_mode);
esp_err_t rfid_reader_set_buzzer_enable(uint8_t enable);
esp_err_t rfid_reader_beep(uint8_t active_time_50ms, uint8_t silent_time_50ms, uint8_t times);
bool rfid_reader_is_connected(void);
bool rfid_reader_get_tag(rfid_tag_data_t *tag, TickType_t timeout_ticks);
esp_err_t rfid_reader_decode_packet(const uint8_t *packet, size_t packet_length, rfid_tag_data_t *decoded_tag);
esp_err_t rfid_reader_hex_string_to_bytes(const char *hex_string, uint8_t *output, size_t output_capacity, size_t *output_length);
const char *rfid_reader_tag_type_to_string(rfid_tag_type_t tag_type);
rfid_telemetry_t rfid_reader_get_telemetry(void);

#ifdef __cplusplus
}
#endif

#endif // RFID_READER_H
