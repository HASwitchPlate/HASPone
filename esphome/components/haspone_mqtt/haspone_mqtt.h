#pragma once

#include <array>
#include <deque>
#include <string>

#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/haspone_tft/haspone_tft.h"
#include "esphome/components/haspone_uart/haspone_uart.h"
#include "esphome/components/nextion/nextion.h"
#include "esphome/components/output/binary_output.h"
#include "esphome/components/switch/switch.h"
#include "esphome/core/component.h"
#include "esphome/core/preferences.h"

namespace esphome::haspone_mqtt {

class HASPoneMQTT final : public Component {
 public:
  void set_uart(haspone_uart::HASPoneUART *uart) { this->uart_ = uart; }
  void set_display(nextion::Nextion *display) { this->display_ = display; }
  void set_tft(haspone_tft::HASPoneTFT *tft) { this->tft_ = tft; }
  void set_power(switch_::Switch *power) { this->power_ = power; }
  void set_motion(binary_sensor::BinarySensor *motion) { this->motion_ = motion; }
  void set_beeper(output::BinaryOutput *beeper, bool keypress_beep) {
    this->beeper_ = beeper;
    this->keypress_beep_ = keypress_beep;
  }
  void set_names(const char *node, const char *group, const char *discovery_prefix);
  void set_last_page(uint8_t last_page) { this->last_page_ = last_page; }
  void take_over_legacy_birth() { this->take_over_legacy_birth_ = true; }

  void setup() override;
  void loop() override;
  // Run after the UART's auto-baud probe and before the stock Nextion display starts.
  float get_setup_priority() const override { return setup_priority::HARDWARE - 20; }

 private:
  class QueryReceiver final : public nextion::NextionComponentBase {
   public:
    explicit QueryReceiver(HASPoneMQTT &owner) : owner_(owner) {}
    nextion::NextionQueueType get_queue_type() const override { return this->type; }
    void set_state_from_int(int value, bool publish, bool send_to_nextion) override;
    void set_state_from_string(const std::string &value, bool publish, bool send_to_nextion) override;

    nextion::NextionQueueType type{nextion::NextionQueueType::SENSOR};

   private:
    HASPoneMQTT &owner_;
  };

  struct Command {
    std::string wire;
    std::string reply;
    uint32_t change_baud{0};
    bool delayed_reboot{false};
  };
  struct BaudPreference {
    uint32_t configured;
    uint32_t active;
  };

  enum class Availability : uint8_t {
    DISCONNECTED,
    ANNOUNCE_OFFLINE,
    WAIT_FOR_OFFLINE,
    WAIT_FOR_PANEL,
    ANNOUNCE_ONLINE_EVENT,
    ONLINE,
  };

  void enqueue_(std::string wire, std::string reply = {}, uint32_t change_baud = 0, bool delayed_reboot = false);
  void enqueue_batch_(const std::string &payload);
  void queue_command_(Command command);
  void command_(const std::string &suffix, const std::string &payload);
  void next_command_();
  void receive_(const uint8_t *data, size_t len);
  void query_result_(const std::string &value, bool numeric);
  void panel_page_(uint8_t page);
  void touch_(uint8_t page, uint8_t object, bool pressed);
  void coordinates_();
  void beep_command_(const std::string &payload);
  void beep_(uint32_t on, uint32_t off, uint32_t repeats);
  bool publish_(const std::string &suffix, const std::string &value, bool retain = false) const;
  void publish_state_(const std::string &event, const std::string &value, bool numeric) const;
  void publish_discovery_();
  bool publish_discovery_step_(uint8_t step) const;
  bool publish_status_() const;
  bool publish_backlight_() const;
  void update_availability_(bool panel_ready);

  haspone_uart::HASPoneUART *uart_{nullptr};
  nextion::Nextion *display_{nullptr};
  haspone_tft::HASPoneTFT *tft_{nullptr};
  switch_::Switch *power_{nullptr};
  binary_sensor::BinarySensor *motion_{nullptr};
  output::BinaryOutput *beeper_{nullptr};
  std::string node_;
  std::string group_;
  std::string discovery_prefix_;
  std::string root_;
  std::string legacy_id_;
  std::string pending_reply_;
  std::deque<Command> queue_;
  ESPPreferenceObject baud_preference_;
  BaudPreference baud_{};
  QueryReceiver receiver_{*this};
  // Only the header and coordinate bytes are needed from the stream observed by the bridge.
  std::array<uint8_t, 6> frame_{};
  size_t frame_size_{0};
  size_t queued_bytes_{0};
  size_t command_offset_{0};
  uint8_t frame_end_{0};
  uint8_t fixed_size_{0};
  bool reply_observed_{false};
  uint32_t query_sent_at_{0};
  uint32_t next_send_{0};
  uint32_t offline_sent_at_{0};
  uint32_t last_status_{0};
  uint8_t last_page_{11};
  uint8_t discovery_step_{0};
  uint8_t brightness_{100};
  uint32_t lcd_version_{0};
  bool backlight_on_{true};
  bool ignore_touch_when_off_{false};
  Availability availability_{Availability::DISCONNECTED};
  bool take_over_legacy_birth_{false};
  bool keypress_beep_{false};
};

}  // namespace esphome::haspone_mqtt
