#pragma once

#include <functional>
#include <utility>

#include "esphome/components/uart/uart_component.h"
#include "esphome/core/component.h"

namespace esphome::haspone_uart {

class HASPoneUART final : public uart::UARTComponent, public Component {
 public:
  void setup() override;
  void dump_config() override;
  float get_setup_priority() const override {
    // In auto mode the D6 GPIO switch must power the panel before we send a probe.
    return this->auto_baud_ ? setup_priority::HARDWARE - 10 : setup_priority::BUS;
  }

  void set_auto_baud() { this->auto_baud_ = true; }
  bool uses_auto_baud() const { return this->auto_baud_; }
  static bool is_supported_baud(uint32_t rate);
  // Call with the display awake and its command queue drained.
  bool change_panel_baud_rate(uint32_t rate);

  void write_array(const uint8_t *data, size_t len) override;
  bool peek_byte(uint8_t *data) override;
  bool read_array(uint8_t *data, size_t len) override;
  size_t available() override;
  size_t available_for_write() override;
  bool is_connected() override { return !this->is_failed() && !this->transfer_active_; }
  uart::UARTFlushResult flush() override;
  void load_settings(bool dump_config) override;

  using Observer = std::function<void(const uint8_t *, size_t)>;
  void set_rx_observer(Observer observer) { this->rx_observer_ = std::move(observer); }

  bool begin_transfer();
  void end_transfer() { this->transfer_active_ = false; }
  size_t transfer_write(const uint8_t *data, size_t len);
  int transfer_read();

 protected:
  // Serial logging is rejected during configuration validation.
  void check_logger_conflict() override {}
  bool transfer_active_{false};
  Observer rx_observer_;

 private:
  void detect_baud_();
  bool probe_baud_(uint32_t rate);
  void apply_baud_();
  bool auto_baud_{false};
};

}  // namespace esphome::haspone_uart
