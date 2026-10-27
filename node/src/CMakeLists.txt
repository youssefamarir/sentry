idf_component_register(
    SRCS "main.c" "board_io.c" "bme68x.c" "camera.c" "face.cpp"
    INCLUDE_DIRS "." "bsec"
    REQUIRES driver esp_adc esp_timer nvs_flash esp_http_server esp_http_client esp_netif esp_eth esp_event esp_wifi lwip mqtt esp-tls mbedtls esp32-camera esp_partition human_face_detect human_face_recognition esp-dl
)
# Bosch BSEC 2 (precompiled for the ESP32-S3) - turns BME688 gas readings into an IAQ index
target_link_libraries(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/bsec/libalgobsec.a" m)
