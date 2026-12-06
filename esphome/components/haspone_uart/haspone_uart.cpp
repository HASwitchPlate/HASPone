#include "haspone_uart.h"

#include <algorithm>
#include <cstdio>
#include <HardwareSerial.h>
#include <string_view>

#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::haspone_uart {

static const char *const TAG = "haspone_uart";
static constexpr uint32_t DEFAULT_BAUD = 115200;
// Try the common HASPone speeds first, followed by the Nextion factory speed and other supported rates.
static constexpr uint32_t PROBE_RATES[] = {115200, 921600, 9600, 57600, 38400, 19200, 230400,
                                          250000, 256000, 512000, 31250, 4800, 2400};
static constexpr uint8_t END_COMMAND[] = {0xff, 0xff, 0xff};
static constexpr uint8_t PROBE_COMMAND[] = {0xff, 0xff, 0xff, 'c', 'o', 'n', 'n', 'e', 'c', 't', 0xff, 0xff, 0xff};

bool HASPoneUART::is_supported_baud(uint32_t rate) {
  return std::find(std::begin(PROBE_RATES), std::end(PROBE_RATES), rate) != std::end(PROBE_RATES);
}

void HASPoneUART::setup() {
  if (this->auto_baud_)
    this->baud_rate_ = DEFAULT_BAUD;
  Serial.setRxBufferSize(256);
  Serial.begin(this->baud_rate_, SERIAL_8N1, SERIAL_RX_ONLY);
  if (!Serial.swap()) {
    ESP_LOGE(TAG, "Could not route UART0 RX to GPIO13");
    this->mark_failed();
    return;
  }

  Serial1.begin(this->baud_rate_, SERIAL_8N1, SERIAL_TX_ONLY);
  if (!Serial1.isTxEnabled()) {
    ESP_LOGE(TAG, "Could not start UART1 TX on GPIO2");
    this->mark_failed();
    return;
  }
  if (this->auto_baud_)
    this->detect_baud_();
}

void HASPoneUART::detect_baud_() {
  // Give the panel time to power up. A second sweep also covers slower panel starts.
  delay(350);
  for (int sweep = 0; sweep < 2; ++sweep) {
    for (uint32_t rate : PROBE_RATES) {
      if (this->probe_baud_(rate)) {
        ESP_LOGI(TAG, "Detected Nextion at %u baud", static_cast<unsigned>(rate));
        return;
      }
    }
  }
  this->baud_rate_ = DEFAULT_BAUD;
  this->load_settings(false);
  ESP_LOGW(TAG, "Nextion did not answer baud detection; using %u baud", static_cast<unsigned>(DEFAULT_BAUD));
}

bool HASPoneUART::probe_baud_(uint32_t rate) {
  this->baud_rate_ = rate;
  this->apply_baud_();
  for (int remaining = 256; remaining > 0 && Serial.read() >= 0; --remaining) {
  }
  Serial1.write(PROBE_COMMAND, sizeof(PROBE_COMMAND));
  Serial1.flush();

  char reply[128];
  size_t length = 0;
  uint8_t terminators = 0;
  // Allow time for roughly 100 bytes at this speed as well as the panel's response latency.
  const uint32_t timeout = 150 + 1000000UL / rate;
  const uint32_t started = millis();
  while (millis() - started < timeout) {
    for (int remaining = 128; remaining > 0; --remaining) {
      const int byte = Serial.read();
      if (byte < 0)
        break;
      if (length < sizeof(reply))
        reply[length++] = static_cast<char>(byte);
      terminators = byte == 0xff ? terminators + 1 : 0;
      if (terminators != 3)
        continue;
      const std::string_view response(reply, length);
      const auto prefix = response.find("comok ");
      if (prefix != std::string_view::npos && response.find(',', prefix) != std::string_view::npos)
        return true;
      length = 0;
      terminators = 0;
    }
    App.feed_wdt();
    delay(2);
  }
  return false;
}

bool HASPoneUART::change_panel_baud_rate(uint32_t rate) {
  if (!is_supported_baud(rate) || !this->is_connected())
    return false;
  const uint32_t previous = this->baud_rate_;
  if (!this->begin_transfer())
    return false;

  char command[20];
  const size_t len = snprintf(command, sizeof(command), "bauds=%u", static_cast<unsigned>(rate));
  if (this->transfer_write(reinterpret_cast<const uint8_t *>(command), len) != len ||
      this->transfer_write(END_COMMAND, sizeof(END_COMMAND)) != sizeof(END_COMMAND)) {
    this->end_transfer();
    return false;
  }
  Serial1.flush();
  // Let the panel apply and save bauds. Verify communication at the new rate before reporting success.
  delay(150);
  const bool confirmed = this->probe_baud_(rate) || this->probe_baud_(rate);
  if (confirmed) {
    ESP_LOGI(TAG, "Panel answered at the new speed of %u baud", static_cast<unsigned>(rate));
  } else {
    this->baud_rate_ = previous;
    this->apply_baud_();
    ESP_LOGW(TAG, "Panel did not answer at %u baud; UART returned to %u baud", static_cast<unsigned>(rate),
             static_cast<unsigned>(previous));
  }
  this->end_transfer();
  return confirmed;
}

void HASPoneUART::dump_config() {
  ESP_LOGCONFIG(TAG, "Nextion hardware UARTs: TX GPIO2 / UART1, RX GPIO13 / swapped UART0, %u baud (8N1, %s)",
                static_cast<unsigned>(this->baud_rate_), this->auto_baud_ ? "auto" : "configured");
}

void HASPoneUART::write_array(const uint8_t *data, size_t len) {
  if (!this->transfer_active_)
    Serial1.write(data, len);
}

bool HASPoneUART::peek_byte(uint8_t *data) {
  if (this->transfer_active_)
    return false;
  const int byte = Serial.peek();
  if (byte < 0)
    return false;
  *data = static_cast<uint8_t>(byte);
  return true;
}

bool HASPoneUART::read_array(uint8_t *data, size_t len) {
  if (this->transfer_active_ || !this->check_read_timeout_(len) || Serial.read(data, len) != len)
    return false;
  if (this->rx_observer_)
    this->rx_observer_(data, len);
  return true;
}

size_t HASPoneUART::available() { return this->transfer_active_ ? 0 : Serial.available(); }

size_t HASPoneUART::available_for_write() { return this->transfer_active_ ? 0 : Serial1.availableForWrite(); }

uart::UARTFlushResult HASPoneUART::flush() {
  if (this->transfer_active_ || !Serial1.isTxEnabled())
    return uart::UARTFlushResult::UART_FLUSH_RESULT_FAILED;
  Serial1.flush();
  return uart::UARTFlushResult::UART_FLUSH_RESULT_ASSUMED_SUCCESS;
}

void HASPoneUART::load_settings(bool dump_config) {
  if (this->transfer_active_)
    return;
  this->apply_baud_();
  if (dump_config)
    this->dump_config();
}

void HASPoneUART::apply_baud_() {
  // Drain the upload command at the previous baud before retiming both UARTs.
  // Updating the dividers in place keeps the pin swap and RX buffer intact.
  Serial1.flush();
  Serial.updateBaudRate(this->baud_rate_);
  Serial1.updateBaudRate(this->baud_rate_);
}

bool HASPoneUART::begin_transfer() {
  if (!this->is_connected())
    return false;
  this->transfer_active_ = true;
  Serial1.flush();
  return true;
}

size_t HASPoneUART::transfer_write(const uint8_t *data, size_t len) {
  return this->transfer_active_ ? Serial1.write(data, len) : 0;
}

int HASPoneUART::transfer_read() { return this->transfer_active_ ? Serial.read() : -1; }

}  // namespace esphome::haspone_uart
