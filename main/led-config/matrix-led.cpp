#include "matrix-led.h"

#include <stdint.h>
#include <string.h>

#include "Arduino.h"
#include "WiFi.h"

#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "driver/rmt_encoder.h"

#include "esp_err.h"
#include "esp_log.h"
#include "esp_rom_sys.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "http-config/http-config.h"
#include "rfid_reader/rfid_reader.h"

// Hardware configuration
#define MATRIX_GPIO GPIO_NUM_4
#define MATRIX_COUNT 16
#define MATRIX_BRIGHTNESS 20

// A fresh reader report keeps garment presence active.
// No report for this duration means the tag has left the read range.
#define TAG_PRESENCE_LOSS_TIMEOUT_MS 1800U

#define MATRIX_REFRESH_MS 60U

// EPC notification: 5 flashes, 100 ms ON and 100 ms OFF.
#define EPC_FLASH_DURATION_MS 1000U
#define EPC_FLASH_ON_MS 500U

// Reader/Wi-Fi disconnected blink.
#define STATUS_BLINK_MS 300U

// Queue progression: four stages, 500 ms per stage.
#define QUEUE_STAGE_MS 500U
#define QUEUE_STAGE_ON_MS 250U

// Successful upload: 3 orange flashes, one second apart.
#define PUSH_FLASH_COUNT 3U
#define PUSH_FLASH_PERIOD_MS 1500U
#define PUSH_FLASH_ON_MS 250U
#define PUSH_FLASH_DURATION_MS (((PUSH_FLASH_COUNT - 1U) * PUSH_FLASH_PERIOD_MS) + PUSH_FLASH_ON_MS)

static const char *TAG = "MATRIX_LED";

static rmt_channel_handle_t channel = NULL;
static rmt_encoder_handle_t encoder = NULL;

static uint8_t frame[MATRIX_COUNT * 3] = {};
static bool matrix_ready = false;

// Event synchronization
static portMUX_TYPE event_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t pending_tag_flashes = 0;
static uint32_t push_event_sequence = 0;

// Tag presence synchronization
static portMUX_TYPE presence_lock = portMUX_INITIALIZER_UNLOCKED;
static bool tag_presence_active = false;
static uint32_t tag_presence_last_seen_ms = 0;


// Preserve the existing physical serpentine row mapping.
static const uint8_t row_map[4][4] = {
    {0, 1, 2, 3},
    {7, 6, 5, 4},
    {8, 9, 10, 11},
    {15, 14, 13, 12}
};

// ----------------------------------------------------------
// EVENT NOTIFICATIONS
// ----------------------------------------------------------


void matrix_led_notify_tag_seen(void)
{
    const uint32_t now = millis();

    portENTER_CRITICAL(&presence_lock);

    tag_presence_active = true;
    tag_presence_last_seen_ms = now;

    portEXIT_CRITICAL(&presence_lock);
}

void matrix_led_notify_tag_scanned(void)
{
    // Called only after the RFID cooldown filter accepts an EPC
    // and the EPC is submitted to the HTTP queue.
    portENTER_CRITICAL(&event_lock);

    ++pending_tag_flashes;

    portEXIT_CRITICAL(&event_lock);
}

void matrix_led_notify_batch_pushed(uint32_t count)
{
    if (count == 0) return;

    portENTER_CRITICAL(&event_lock);

    ++push_event_sequence;

    portEXIT_CRITICAL(&event_lock);

    ESP_LOGI(TAG,
             "Successful batch committed: %u EPCs",
             (unsigned)count);
}

// ----------------------------------------------------------
// PIXEL / FRAME HELPERS
// ----------------------------------------------------------

static void pixel(
    int row,
    int col,
    uint8_t red,
    uint8_t green,
    uint8_t blue)
{
    if (row < 0 || row >= 4 || col < 0 || col >= 4) return;

    const int index = row_map[row][col];

    // WS2812 GRB colour order.
    frame[index * 3]     = green;
    frame[index * 3 + 1] = red;
    frame[index * 3 + 2] = blue;
}

static void clear_frame(void)
{
    memset(frame, 0, sizeof(frame));
}

static void fill_matrix(
    uint8_t red,
    uint8_t green,
    uint8_t blue)
{
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            pixel(row, col, red, green, blue);
        }
    }
}

static void fill_row(
    int row,
    uint8_t red,
    uint8_t green,
    uint8_t blue)
{
    for (int col = 0; col < 4; ++col) {
        pixel(row, col, red, green, blue);
    }
}

static void fill_row_prefix(
    int row,
    int count,
    uint8_t red,
    uint8_t green,
    uint8_t blue)
{
    if (count < 0) count = 0;
    if (count > 4) count = 4;

    for (int col = 0; col < count; ++col) {
        pixel(row, col, red, green, blue);
    }
}

// ----------------------------------------------------------
// RMT TRANSMISSION
// ----------------------------------------------------------

static void transmit_frame(void)
{
    if (!matrix_ready) return;

    rmt_transmit_config_t tx_config = {};

    esp_err_t err = rmt_transmit(
        channel,
        encoder,
        frame,
        sizeof(frame),
        &tx_config
    );

    if (err != ESP_OK) {
        ESP_LOGE(TAG,
                 "RMT transmit failed: %s",
                 esp_err_to_name(err));
        return;
    }

    err = rmt_tx_wait_all_done(channel, 1000);

    if (err != ESP_OK) {
        ESP_LOGE(TAG,
                 "RMT transmission wait failed: %s",
                 esp_err_to_name(err));
    }

    // WS2812 reset/latch time.
    esp_rom_delay_us(300);
}

// ----------------------------------------------------------
// WIFI SIGNAL STRENGTH
// ----------------------------------------------------------

static int wifi_signal_bars(void)
{
    if (WiFi.status() != WL_CONNECTED) {
        return 0;
    }

    const int rssi = WiFi.RSSI();

    // RSSI thresholds in dBm.
    if (rssi <= -75) return 1;  // Bad
    if (rssi <= -65) return 2;  // Good
    if (rssi <= -55) return 3;  // Very good

    return 4;                   // Excellent
}

// ----------------------------------------------------------
// TAG PRESENCE
// ----------------------------------------------------------

static bool update_tag_presence(uint32_t now)
{
    bool present;

    portENTER_CRITICAL(&presence_lock);

    if (tag_presence_active &&
        (uint32_t)(now - tag_presence_last_seen_ms) >=
            TAG_PRESENCE_LOSS_TIMEOUT_MS) {

        tag_presence_active = false;
    }

    present = tag_presence_active;

    portEXIT_CRITICAL(&presence_lock);

    return present;
}

// ----------------------------------------------------------
// MATRIX TASK
// One task owns the complete LED frame.
// ----------------------------------------------------------

static void matrix_task(void *arg)
{
    (void)arg;

    uint32_t seen_push_sequence = 0;

    bool epc_flash_active = false;
    uint32_t epc_flash_start_ms = 0;

    bool push_flash_active = false;
    uint32_t push_flash_start_ms = 0;

    ESP_LOGI(TAG, "New 4x4 LED status engine started");

    while (true) {

        const uint32_t now = millis();

        // Read upload events safely.
        uint32_t current_push_sequence;

        portENTER_CRITICAL(&event_lock);
        current_push_sequence = push_event_sequence;
        portEXIT_CRITICAL(&event_lock);

        // Play every queued distinct EPC event individually.
        if (!epc_flash_active) {
            bool start_next_epc_flash = false;

            portENTER_CRITICAL(&event_lock);

            if (pending_tag_flashes > 0) {
                --pending_tag_flashes;
                start_next_epc_flash = true;
            }

            portEXIT_CRITICAL(&event_lock);

            if (start_next_epc_flash) {
                epc_flash_active = true;
                epc_flash_start_ms = now;
            }
        }

        // Successfully committed upload batch:
        // start three maroon flashes.
        if (current_push_sequence != seen_push_sequence) {

            seen_push_sequence = current_push_sequence;

            push_flash_active = true;
            push_flash_start_ms = now;
        }

        clear_frame();

        // --------------------------------------------------
        // PRIORITY 1: ALL 16 LEDS WHITE FOR ONE SECOND
        // 100 ms ON / 100 ms OFF = 5 white flashes.
        // --------------------------------------------------

        const uint32_t epc_elapsed =
            (uint32_t)(now - epc_flash_start_ms);

        if (epc_flash_active &&
            epc_elapsed < EPC_FLASH_DURATION_MS) {

            if (epc_elapsed < EPC_FLASH_ON_MS) {
                fill_matrix(
                    MATRIX_BRIGHTNESS,
                    MATRIX_BRIGHTNESS,
                    MATRIX_BRIGHTNESS
                );
            }

        } else {

            epc_flash_active = false;

            // --------------------------------------------------
            // ROW 1: WIFI / READER STATUS
            // --------------------------------------------------

            if (!rfid_reader_is_connected()) {

                // Reader disconnected overrides Wi-Fi:
                // all four LEDs blink purple.
                if ((now / STATUS_BLINK_MS) % 2U == 0U) {
                    fill_row(
                        0,
                        15,   // Red
                        0,    // Green
                        20    // Blue
                    );
                }

            } else if (WiFi.status() == WL_CONNECTED) {

                // Reader connected: display actual Wi-Fi strength.
                const int bars = wifi_signal_bars();

                fill_row_prefix(
                    0,
                    bars,
                    0,
                    0,
                    MATRIX_BRIGHTNESS
                );

            } else {

                // Wi-Fi disconnected: first LED blinks blue.
                if ((now / STATUS_BLINK_MS) % 2U == 0U) {
                    pixel(
                        0,
                        0,
                        0,
                        0,
                        MATRIX_BRIGHTNESS
                    );
                }
            }

            // --------------------------------------------------
            // ROW 2: QUEUE / HTTP PUSH STATUS
            // --------------------------------------------------

            if (push_flash_active) {

                const uint32_t push_elapsed =
                    (uint32_t)(now - push_flash_start_ms);

                if (push_elapsed < PUSH_FLASH_DURATION_MS) {

                    // Maroon pulse at 0, 1500 and 3000 ms.
                    if ((push_elapsed % PUSH_FLASH_PERIOD_MS) <
                        PUSH_FLASH_ON_MS) {

                        fill_row(
                            1,
                            MATRIX_BRIGHTNESS, // Red: maroon
                            0,                  // Green
                            0                   // Blue
                        );
                    }

                } else {

                    push_flash_active = false;
                }
            }

            // When orange animation is not active, show the
            // progressive yellow queue animation.
            if (!push_flash_active) {

                const uint32_t queued =
                    http_push_get_queue_count();

                if (queued > 0) {

                    const uint32_t queue_phase = now % 2000U;

                    const int stage =
                        (int)(queue_phase / QUEUE_STAGE_MS);

                    const bool stage_on =
                        (queue_phase % QUEUE_STAGE_MS) <
                        QUEUE_STAGE_ON_MS;

                    if (stage_on) {
                        fill_row_prefix(
                            1,
                            stage + 1,
                            20,   // Red
                            15,   // Green
                            0     // Blue
                        );
                    }
                }
            }

            // --------------------------------------------------
            // ROWS 3 AND 4: TAG PRESENCE
            // --------------------------------------------------

            const bool tag_present =
                update_tag_presence(now);

            if (tag_present) {

                // Tag detected: both rows solid red.
                fill_row(2, 20, 0, 0);
                fill_row(3, 20, 0, 0);

            } else {

                // No recent RFID report: both rows solid green.
                fill_row(2, 0, 20, 0);
                fill_row(3, 0, 20, 0);
            }
        }

        transmit_frame();

        vTaskDelay(pdMS_TO_TICKS(MATRIX_REFRESH_MS));
    }
}

// ----------------------------------------------------------
// INITIALIZATION
// ----------------------------------------------------------

void matrix_led_init(void)
{
    ESP_LOGI(TAG,
             "Initializing new 4x4 WS2812 matrix on GPIO4");

    rmt_tx_channel_config_t channel_config = {};

    channel_config.gpio_num = MATRIX_GPIO;
    channel_config.clk_src = RMT_CLK_SRC_DEFAULT;
    channel_config.resolution_hz = 20000000;
    channel_config.mem_block_symbols = 64;
    channel_config.trans_queue_depth = 2;
    channel_config.flags.invert_out = false;
    channel_config.flags.with_dma = false;

    ESP_ERROR_CHECK(
        rmt_new_tx_channel(&channel_config, &channel)
    );

    rmt_bytes_encoder_config_t encoder_config = {};

    // Preserve the previously tested 20 MHz WS2812 timings.
    // Bit 0: 350 ns HIGH, 900 ns LOW.
    // Bit 1: 700 ns HIGH, 550 ns LOW.

    encoder_config.bit0.duration0 = 7;
    encoder_config.bit0.level0 = 1;
    encoder_config.bit0.duration1 = 18;
    encoder_config.bit0.level1 = 0;

    encoder_config.bit1.duration0 = 14;
    encoder_config.bit1.level0 = 1;
    encoder_config.bit1.duration1 = 11;
    encoder_config.bit1.level1 = 0;

    encoder_config.flags.msb_first = 1;

    ESP_ERROR_CHECK(
        rmt_new_bytes_encoder(
            &encoder_config,
            &encoder
        )
    );

    ESP_ERROR_CHECK(rmt_enable(channel));

    matrix_ready = true;

    clear_frame();
    transmit_frame();

    BaseType_t result = xTaskCreate(
        matrix_task,
        "matrix_status_task",
        4096,
        NULL,
        2,
        NULL
    );

    if (result != pdPASS) {

        matrix_ready = false;

        ESP_LOGE(TAG,
                 "Failed to create matrix status task");

        return;
    }

    ESP_LOGI(TAG,
             "New 4x4 LED matrix initialized successfully");
}
