idf_component_register(SRCS "main.c" "board.c"
                       INCLUDE_DIRS "."
                       REQUIRES crepe esp_driver_gpio esp_timer)
# crepe bind before main/ compiles: rpc_table.c here, rpc_manifest.json above
crepe_bind()
