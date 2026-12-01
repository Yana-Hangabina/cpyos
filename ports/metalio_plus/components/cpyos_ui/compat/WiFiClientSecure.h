#pragma once

#include "WiFiClient.h"

// TLS client for the Plus port, implemented on IDF esp_tls/mbedTLS in
// compat/WiFiClient.cpp. The HTTPS stack the readers, the OTA updater, the
// in-image browser and KOReader sync actually use is freeink::SecureClient,
// implemented on the same esp_tls in components/cpyos_ui/SecureClient_port.cpp;
// neither links wolfSSL, so TLS 1.3 availability follows
// CONFIG_MBEDTLS_SSL_PROTO_TLS1_3.
//
// connect() runs a real handshake and validates against esp_crt_bundle.
// setInsecure() is the only thing that skips that check; setCACert(),
// setCertificate() and setPrivateKey() are accepted and ignored.
struct esp_tls;

class WiFiClientSecure : public Client {
 public:
  WiFiClientSecure() = default;
  ~WiFiClientSecure() override;

  void setInsecure() { insecure_ = true; }
  void setCACert(const char* /*rootCA*/) {}
  void setCertificate(const char* /*clientCert*/) {}
  void setPrivateKey(const char* /*clientKey*/) {}
  void setHandshakeTimeout(unsigned long /*seconds*/) {}

  int connect(IPAddress ip, uint16_t port) override;
  int connect(const char* host, uint16_t port) override;
  size_t write(uint8_t b) override;
  size_t write(const uint8_t* buf, size_t size) override;
  int available() override;
  int read() override;
  int read(uint8_t* buf, size_t size) override;
  int peek() override;
  void flush() override;
  void stop() override;
  uint8_t connected() override;
  operator bool() override { return connected() != 0; }

 private:
  esp_tls* tls_ = nullptr;
  bool insecure_ = false;
  bool open_ = false;
  int pushback_ = -1;
};
