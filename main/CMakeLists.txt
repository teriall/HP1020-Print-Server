idf_component_register(SRCS "printserver.c" "portal.c" "ipp.c" "raster.c" "jbig/jbig.c" "jbig/jbig_ar.c"
                       EMBED_TXTFILES "index.html"
                       PRIV_REQUIRES app_update bootloader_support esp_hw_support esp_timer mbedtls esp_http_server esp_event esp_netif esp_wifi lwip nvs_flash
                       EMBED_FILES "sihp1020.dl")
