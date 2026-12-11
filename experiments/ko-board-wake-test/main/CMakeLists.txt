idf_component_register(
    SRCS "wake_test.cc"
    EMBED_FILES "models/openclaw_wake_word.tflite"
    PRIV_REQUIRES esp_driver_gpio esp_driver_i2s esp_psram esp_timer
)
