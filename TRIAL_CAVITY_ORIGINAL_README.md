# Telemetry & Startup Flow Refactoring - Summary of Changes

This document lists all new/modified files, configuration changes, and architectural additions implemented to support local IST timezone-aligned HTTP Push telemetry, persistent SPIFFS circular caching, and coordinated sequential startup sequences.

---

## 1. New Files & Modules Created

### 📂 `TagidTrialCavity/main/http-config/`

#### 📄 `http-config.h`
* **Description**: Declares the public interface for the HTTP push module:
  * `http_push_init()`: Configures and initializes the collector/sender thread tasks.
  * `http_push_enqueue()`: Thread-safe tag injection from the RFID UART decoder daemon.

#### 📄 `http-config.cpp`
* **Description**: The core telemetry processor containing:
  * **SPIFFS Circular Cache (`/spiffs/queue.bin` & `queue_ptr.bin`)**: Implements atomic CRC-validated pointer updates and seeks to manage up to 30,000 flash-stored RFID records safely.
  * **3-Second Inactivity Batching**: Collects incoming tags in a local RAM buffer, flushing to flash/network only after 3 seconds of silence.
  * **Dynamic Relative Time Reconstruction**: Caches scans offline using device uptime timers, retroactively establishing exact times once NTP stabilizes.
  * **IST Timezone & Validation checks**: Sets system environment to `"IST-5:30"` and utilizes `localtime_r` to format JSON parameters (`created_time`, `updated_time`, `txn_time`) as timezone-naive IST timestamps (without offset suffix).
  * **Queue Holds**: Prevents sending unaligned timestamps (year < 2025) by keeping records in the queue until NTP is valid.

---

## 2. Modified Files & Infrastructure

### 📄 `TagidTrialCavity/main/main.cpp`
* Description: Coordinates startup flows, boot protection, and sanitization:
  * **Startup NTP Print**: Removes premature printLocalTime call on boot, logging "NTP: Waiting for Wi-Fi" initially instead.
  * **Asynchronous NTP sync**: Integrates check_ntp_status() in main thread loop to verify NTP states periodically in a non-blocking format.
  * **Boot Sanitization**: Auto-resolves corrupt garbage bytes on newly upgraded flash chips by restoring default Site ID (`12`), Device ID (`45`), and Header Config (`""`) strings.



### 📄 `TagidTrialCavity/main/eeprom-conf/eeprom-conf.h` & `eeprom-conf.cpp`
* Description: Incorporates HTTP and Header Config parameters:
  * Maps `MYCONF_HTTP_URL_COMMAND` (E_HTTP_URL), `MYCONF_SITE_ID_COMMAND` (E_SITE_ID), `MYCONF_DEVICE_ID_COMMAND` (E_DEVICE_ID), and `MYCONF_HEADER_CFG_COMMAND` (E_HEADER_CFG) inside NVS memory and saves them.
  * Extends table size `MAX_OTHER_PARA` to `50` to accommodate the new parameter map mapping.
  * Deactivates display flags for unused sensors/parameters.

### 📄 `TagidTrialCavity/main/async-webserver/async-webserver.cpp`
* Description: Refines settings portal and parses config inputs:
  * Adds `validate_header_config()` validation logic verifying that every configured prefix contains exactly 4 hexadecimal characters.
  * Returns validation error messages and prevents saving if validation fails.
  * Increases query string and URL stack buffer capacities from 32 bytes to 256 bytes to prevent overflow exceptions.
  * Silences redundant panels (like MQTT status panels) from the configuration web portal.

### 📄 `TagidTrialCavity/main/rfid_reader/rfid_reader.cpp`
* Description: Filters scanned tag EPCs at runtime:
  * Includes `eeprom-conf.h` to read active `MyConf.E_HEADER_CFG` prefixes.
  * Checks if Header Config is active (contains prefixes) and performs prefix matching.
  * Prints a formatted serial console log (EPC, Detected Time, and Header Match status) for all unique tags, regardless of match status.
  * Discards disallowed tags from HTTP Push and persistent SPIFFS enqueues while allowing matching tags to proceed.

### 📄 `TagidTrialCavity/main/partitions/partitions_16mb.csv`
* **Description**: Expands SPIFFS partition allocations from 1.5MB to 3.0MB block bounds, relocating core dump partitions safely up to `0x5f0000` to allocate room for 30,000+ cached index slots.

### 📄 `TagidTrialCavity/main/CMakeLists.txt` & `TagidTrialCavity/CMakeLists.txt`
* **Description**: Configures global builds: Adds new `http-config/http-config.cpp` context and links relative ESP-IDF dependencies dynamically based on localized firmware rules.

### 📄 `components/arduino/CMakeLists.txt`
* **Description**: Bypasses compile check version bounds to allow compilation under ESP-IDF version `v5.1.4`.
