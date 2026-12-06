#pragma once

#include <array>
#include <memory>
#include <string>

#include "esphome/components/haspone_uart/haspone_uart.h"
#include "esphome/components/http_request/http_request.h"
#include "esphome/components/ota/ota_backend.h"
#include "esphome/components/switch/switch.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/core/component.h"

namespace esphome::haspone_tft {

class HASPoneTFT final : public Component, public AsyncWebHandler {
 public:
  void set_uart(haspone_uart::HASPoneUART *uart) { this->uart_ = uart; }
  void set_http(http_request::HttpRequestComponent *http) { this->http_ = http; }
  void set_power_switch(switch_::Switch *power) { this->power_ = power; }
  void set_model(const char *model) { this->configured_model_ = model; }

  void setup() override;
  void loop() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }
  bool is_busy() const;
  bool start_download(std::string url);

  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;
  void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) override;

 private:
  enum class Phase : uint8_t {
    IDLE, FETCH, RECEIVE, BLOCK_READY, WAKE, IDENTIFY, START_ACK, SEND, BLOCK_ACK, COMPLETE, FAILED
  };

  static constexpr size_t BLOCK_SIZE = 4096;
  static constexpr size_t MAX_TFT_SIZE = 16 * 1024 * 1024;
  static constexpr uint32_t INPUT_TIMEOUT = 30000;
  static constexpr uint32_t ACK_TIMEOUT = 5000;

  void start_(AsyncWebServerRequest *request, bool from_url);
  void start_transfer_(size_t size, std::string url);
  void accept_block_(AsyncWebServerRequest *request);
  void status_(AsyncWebServerRequest *request) const;
  bool matches_session_(AsyncWebServerRequest *request) const;
  size_t expected_block_size_() const;
  void enter_(Phase phase);
  void fetch_();
  void read_download_();
  void close_download_();
  void prepare_panel_();
  void read_identity_();
  void send_command_(const char *command);
  void wait_ack_(bool starting);
  void acknowledge_block_();
  void fail_(const char *message);
  void reboot_(bool cycle_panel);

  haspone_uart::HASPoneUART *uart_{nullptr};
  http_request::HttpRequestComponent *http_{nullptr};
  switch_::Switch *power_{nullptr};
  const char *configured_model_{nullptr};
  const char *model_{nullptr};
  ota::UpdateLock update_lock_;
  std::shared_ptr<http_request::HttpContainer> response_;
  std::string url_;
  std::array<uint8_t, BLOCK_SIZE> block_{};
  std::array<char, 128> reply_{};
  AsyncWebServerRequest *receiving_request_{nullptr};
  const char *error_{""};
  Phase phase_{Phase::IDLE};
  uint32_t token_{0};
  uint32_t timer_{0};
  size_t total_{0};
  size_t committed_{0};
  size_t loaded_{0};
  size_t written_{0};
  size_t reply_size_{0};
  bool from_url_{false};
  bool uart_reserved_{false};
  bool panel_upload_started_{false};
  bool cancel_requested_{false};
  bool reboot_pending_{false};
};

}  // namespace esphome::haspone_tft
