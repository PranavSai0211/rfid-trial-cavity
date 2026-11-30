# STR-02 / SReader Hardware Communication Protocol Reference

This document records the **STR-02 / General UHF RFID Reader Module** operations used by this firmware, extracted from the supplied vendor SDK. It is not a replacement for a complete vendor protocol specification.

---

## 1. Physical Layer & UART Settings
- **Interface:** RS-485 / UART
- **Baud Rate:** `115200 bps`
- **Data Bits:** `8`
- **Parity:** `None`
- **Stop Bits:** `1`
- **Direction Control Pin:** GPIO 4 (DE/RE RS-485 Direction)

---

## 2. Packet Frame Structure

All frames sent to and received from the RFID reader follow this exact binary structure:

| Field | Size (Bytes) | Description |
| :--- | :--- | :--- |
| `Length` | 1 | Total payload length (Length byte itself not included) |
| `Address` | 1 | Reader address. The supplied SDK sends the broadcast address `0xFF`. |
| `Command` | 1 | Opcode command identifier |
| `Data` | N | Optional command parameters / response payload |
| `CRC LSB` | 1 | CRC-16 Checksum (Least Significant Byte) |
| `CRC MSB` | 1 | CRC-16 Checksum (Most Significant Byte) |

### CRC Calculation Algorithm
- **CRC Standard:** CRC-16 LSB (Reflected)
- **Polynomial:** `0x8408`
- **Preset/Initial Value:** `0xFFFF`

---

## 3. Command Opcode Reference Table

| Opcode | Hex | Description | Request Example (Bytes) |
| :--- | :--- | :--- | :--- |
| **Inventory** | `0x04` | EPC inventory (Q and Gen2 session supplied) | `06 FF 04 04 00 C3 CA` (Q=4, session S0) |
| **Set RF Power** | `0x2F` | Set RF power output (0-30 dBm) | `05 FF 2F 1E 81 F2` (30 dBm) |
| **Set Antenna** | `0x3F` | Active antenna selection | `05 FF 3F 01 66 8F` (antenna 1) |
| **Set Read Mode** | `0x76` | Reader mode: `0` command-response, `1` real-time | `05 FF 76 00 91 0F` |
| **Buzzer / Beep** | `0x33` | Control reader buzzer/LED (`ActiveT`, `SilentT`, `Times`) | `07 FF 33 02 00 01 CRC` (100ms beep) |

---

## 4. ESP32 C++ Driver Implementation

The ESP32 firmware driver for this module is fully implemented in:
- Header: `TagidTrialCavity/main/rfid_reader/rfid_reader.h`
- Source: `TagidTrialCavity/main/rfid_reader/rfid_reader.cpp`
