idf_component_register(
    SRCS "main.cpp"
    "./led-config/matrix-led.cpp"
    "./chip-info/chip-info.cpp"
    "./eeprom-conf/eeprom-conf.cpp"
    "./wifi-config/wifi-config.cpp"
    "./network-config/network-config.cpp"
    "./timer-config/timer-config.cpp"
    "./led-config/led-config.cpp"
    "./input-config/input-config.cpp"
    "./async-webserver/async-webserver.cpp"
    "./async-webserver/dev-set-async-webserver.cpp"
    "./ota-server/ota-server.cpp"
    "./output-config/output-config.cpp"
    "./rfid_reader/rfid_reader.cpp"
    "./http-config/http-config.cpp"
    INCLUDE_DIRS "."
    REQUIRES arduino ESPAsyncWebServer AsyncTCP ArduinoJson RTClib DallasTemperature OneWire Adafruit_I2CDevice
             usb_host_cdc_acm usb_host_vcp usb_host_cp210x_vcp nvs_flash driver
    )
