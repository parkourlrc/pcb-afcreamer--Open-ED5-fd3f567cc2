# Sources are listed explicitly rather than globbed with SRC_DIRS, because the
# OTA files must not be compiled into the SIM profile: it builds with
# CONFIG_ZB_ENABLED=n (no 802.15.4 radio in Wokwi), so the ezbee headers that
# ota.c and ota_file_parser.c include do not exist there.
set(door_entry_srcs "door_entry.c" "diag.c")

if(CONFIG_ZB_ENABLED)
    list(APPEND door_entry_srcs "ota.c" "ota_file_parser.c" "diag_zb.c" "zbtime.c")
endif()

idf_component_register(SRCS ${door_entry_srcs}
                       PRIV_INCLUDE_DIRS "."
                       PRIV_REQUIRES vfs nvs_flash driver esp_timer esp_pm alarm_timer
                                     esp_system esp_app_format esp_hw_support
                                     app_update esp_partition)
