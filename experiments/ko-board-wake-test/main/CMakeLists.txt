idf_component_register(
    SRCS "wake_test.cc" "../../../main/audio/wake_words/korean_wake_word.cc"
    INCLUDE_DIRS "../../../main/audio/wake_words"
    EMBED_FILES "../../../main/audio/wake_words/models/openclaw_wake_word.tflite"
    PRIV_REQUIRES esp_driver_gpio esp_driver_i2s esp_psram esp_timer
)
