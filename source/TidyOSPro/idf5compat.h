// TidyOS Pro - small shims so the same code builds on ESP-IDF 4 (core 2.0.17, the S3 boards) and
// ESP-IDF 5 (core 3.x, the ESP32-P4). Included at the end of config.h.
#pragma once
#include "esp_idf_version.h"
#if ESP_IDF_VERSION_MAJOR >= 5
  // mbedTLS 3: the "_ret" names are gone (the plain names now return the error code)
  #define mbedtls_md5_starts_ret     mbedtls_md5_starts
  #define mbedtls_md5_update_ret     mbedtls_md5_update
  #define mbedtls_md5_finish_ret     mbedtls_md5_finish
  #define mbedtls_sha1_ret           mbedtls_sha1
  #define mbedtls_sha256_starts_ret  mbedtls_sha256_starts
  #define mbedtls_sha256_update_ret  mbedtls_sha256_update
  #define mbedtls_sha256_finish_ret  mbedtls_sha256_finish
  #define mbedtls_sha256_ret         mbedtls_sha256
  #include "esp_mac.h"               // esp_read_mac() moved here
  typedef uint8_t tidy_dhcps_offer_t;
#else
  #define tidy_dhcps_offer_t dhcps_offer_t     // (lwIP's own name, declared later in the files that use it)
#endif
