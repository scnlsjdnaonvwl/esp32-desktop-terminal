idf_component_register(
    SRCS "lights_control.cpp" "main.cpp" "display.cpp" "message_board.cpp" "music_stream.cpp" "bt_remote.cpp" "xiaozhi_chat.cpp"
    INCLUDE_DIRS "."
    EMBED_FILES "han16.bin"
    EMBED_TXTFILES "lights.html" "chat.html"
    PRIV_REQUIRES esp_driver_gpio esp_driver_i2c esp_driver_rmt esp_timer esp_rom
                  esp_hw_support
                  esp_wifi esp_event esp_netif esp_http_server nvs_flash spi_flash lwip bt esp_hid
                  esp_http_client esp_websocket_client cjson mbedtls
)
