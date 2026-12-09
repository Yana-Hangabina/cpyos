# Audio file playback for the Metalio E-INK4 Plus.
#
# Decodes WAV / OGG-Opus / MP3 to the BH1098's fixed 16 kHz mono link and feeds
# the shared output engine in cpyos_metalio_bsp. The UI activity lives in the
# shared src/activities tree behind CROSSPOINT_PLUS_PORT.
idf_component_register(
    SRCS
        "plus_media_player.cpp"
        "plus_media_decoder.cpp"
    INCLUDE_DIRS
        "include"
        "third_party"
    REQUIRES
        cpyos_metalio_bsp
    PRIV_REQUIRES
        78__esp-opus-encoder
        78__esp-opus
        fatfs
        vfs
        heap
        esp_psram
        freertos
        log
        esp_timer)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-parameter)