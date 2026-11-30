cmake_minimum_required(VERSION 3.16)

list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components")

set(custom_comp_list
    ArduinoJson
    ESPAsyncWebServer
    AsyncTCP
    RTClib
    DallasTemperature
    OneWire
    Adafruit_I2CDevice
)

foreach(comp ${custom_comp_list})
    foreach(root "$ENV{IDF_PATH}" "/home/smartiam/Downloads/esp-idf-v5.1.4" "/home/smartiam/Desktop/esp-idf-v5.1.4")
        if(EXISTS "${root}/components/${comp}")
            list(APPEND EXTRA_COMPONENT_DIRS "${root}/components/${comp}")
        endif()
    endforeach()
endforeach()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# VCP components use C++ exception paths.
add_compile_options(-fexceptions)

project(STR02_TrialCavity_USB)
