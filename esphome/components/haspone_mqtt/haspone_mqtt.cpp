#include "haspone_mqtt.h"

#include <cstdlib>
#include <string_view>
#include <ESP8266WiFi.h>

#include "esphome/components/json/json_util.h"
#include "esphome/components/mqtt/mqtt_client.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "esphome/core/version.h"

namespace esphome::haspone_mqtt {

static const char *const TAG = "haspone_mqtt";
static constexpr uint32_t BAUD_PREFERENCE = 0x48535042;
static constexpr size_t MAX_QUEUE = 128;
static constexpr size_t MAX_COMMAND_BYTES = 512;
static constexpr size_t MAX_QUEUED_BYTES = 12288;
static constexpr uint32_t OFFLINE_RETRY_MS = 1000;

static bool read_unsigned(const std::string &text, uint32_t &value) {
  if (text.empty())
    return false;
  value = 0;
  for (char digit : text) {
    if (digit < '0' || digit > '9' || value > (UINT32_MAX - unsigned(digit - '0')) / 10U)
      return false;
    value = value * 10U + unsigned(digit - '0');
  }
  return true;
}

static bool mqtt_json(const std::string &topic, const json::json_build_t &build, bool retain = false) {
  return mqtt::global_mqtt_client->publish_json(topic, build, retain ? 1 : 0, retain);
}

void HASPoneMQTT::set_names(const char *node, const char *group, const char *discovery_prefix) {
  this->node_ = node;
  this->group_ = group;
  this->discovery_prefix_ = discovery_prefix;
  this->root_ = "hasp/" + this->node_;
}

void HASPoneMQTT::setup() {
  uint8_t mac[6]{};
  WiFi.macAddress(mac);
  // Match the original firmware's unpadded lowercase hexadecimal MAC suffix.
  char suffix[13];
  snprintf(suffix, sizeof(suffix), "%x%x%x%x%x%x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  this->legacy_id_ = this->node_ + "-" + suffix;

  this->baud_.configured = this->uart_->get_baud_rate();
  this->baud_.active = this->baud_.configured;
  if (!this->uart_->uses_auto_baud()) {
    this->baud_preference_ = global_preferences->make_preference<BaudPreference>(BAUD_PREFERENCE);
    BaudPreference saved;
    if (this->baud_preference_.load(&saved) && saved.configured == this->baud_.configured &&
        haspone_uart::HASPoneUART::is_supported_baud(saved.active)) {
      this->baud_.active = saved.active;
      this->uart_->set_baud_rate(saved.active);
      this->uart_->load_settings(false);
    }
  }

  this->uart_->set_rx_observer([this](const uint8_t *data, size_t len) { this->receive_(data, len); });
  this->display_->add_touch_event_callback([this](uint8_t page, uint8_t component, bool pressed) {
    this->touch_(page, component, pressed);
  });
  this->display_->add_new_page_callback([this](uint8_t page) { this->panel_page_(page); });
  // The stock driver's startup commands can still have acknowledgments in flight after setup.
  this->display_->add_setup_state_callback([this]() { this->next_send_ = millis() + 200; });

  auto subscribe = [this](const std::string &prefix, const std::string &filter) {
    mqtt::global_mqtt_client->subscribe(prefix + filter, [this, prefix](const std::string &topic, const std::string &payload) {
      if (topic.starts_with(prefix) && !this->tft_->is_busy())
        this->command_(topic.substr(prefix.size()), payload);
    });
  };
  // ESPHome's MQTT matcher does not match the parent of a /# subscription.
  subscribe(this->root_, "/command");
  subscribe(this->root_, "/command/+");
  if (this->group_ != this->node_) {
    subscribe("hasp/" + this->group_, "/command");
    subscribe("hasp/" + this->group_, "/command/+");
  }
  subscribe(this->root_, "/light/switch");
  subscribe(this->root_, "/brightness/set");
  mqtt::global_mqtt_client->subscribe(this->discovery_prefix_ + "/status", [this](const std::string &, const std::string &state) {
    if (state == "online")
      this->publish_discovery_();
  });
  // Keep old YAML working while reserving the legacy status topic for the panel-ready announcement.
  if (this->take_over_legacy_birth_)
    mqtt::global_mqtt_client->disable_birth_message();
  // Register after the command subscriptions. Receiving OFF proves the broker has
  // processed those subscriptions and put the legacy offline state on the wire.
  mqtt::global_mqtt_client->subscribe(this->root_ + "/status", [this](const std::string &, const std::string &state) {
    if (this->availability_ == Availability::WAIT_FOR_OFFLINE && state == "OFF")
      this->availability_ = Availability::WAIT_FOR_PANEL;
  }, 1);
  if (this->motion_ != nullptr) {
    this->motion_->add_on_state_callback([this](bool active) { this->publish_("/motion/state", active ? "ON" : "OFF", true); });
  }

  this->enqueue_("get dim", "@dim");
  this->enqueue_("get p[0].b[2].val", "@version");
  this->enqueue_("sendme");
}

void HASPoneMQTT::enqueue_(std::string wire, std::string reply, uint32_t change_baud, bool delayed_reboot) {
  if (wire.size() > MAX_COMMAND_BYTES || wire.find('\0') != std::string::npos) {
    ESP_LOGW(TAG, "Invalid Nextion command length or embedded NUL");
    return;
  }
  this->queue_command_({std::move(wire), std::move(reply), change_baud, delayed_reboot});
}

void HASPoneMQTT::enqueue_batch_(const std::string &payload) {
  auto document = json::parse_json(payload);
  const auto instructions = document.as<JsonArrayConst>();
  if (instructions.isNull()) {
    ESP_LOGW(TAG, "Nextion command batch must be a JSON array");
    return;
  }

  // Home Assistant sends several setup batches as soon as the plate comes online.
  // Store each batch in one queue entry and keep its instructions in wire order.
  std::string batch;
  for (JsonVariantConst element : instructions) {
    const char *instruction = element.as<const char *>();
    if (instruction == nullptr || *instruction == '\0')
      continue;
    const std::string_view wire(instruction);
    if (wire.size() > MAX_COMMAND_BYTES || batch.size() + wire.size() + 1 > MAX_QUEUED_BYTES) {
      ESP_LOGW(TAG, "Nextion command batch exceeds the command or buffer size limit");
      return;
    }
    batch.append(wire);
    batch.push_back('\0');
  }
  if (!batch.empty())
    this->queue_command_({std::move(batch), {}});
}

void HASPoneMQTT::queue_command_(Command command) {
  const size_t bytes = command.wire.size() + command.reply.size();
  if (this->queue_.size() >= MAX_QUEUE || this->queued_bytes_ + bytes > MAX_QUEUED_BYTES) {
    ESP_LOGW(TAG, "Nextion queue full, rejected %u bytes", static_cast<unsigned>(bytes));
    return;
  }
  this->queued_bytes_ += bytes;
  this->queue_.push_back(std::move(command));
}

void HASPoneMQTT::command_(const std::string &suffix, const std::string &payload) {
  uint32_t value;
  if (suffix == "/light/switch") {
    if (payload == "OFF") {
      this->enqueue_("dim=0");
      this->backlight_on_ = false;
    } else if (payload == "ON") {
      this->enqueue_("sleep=0");
      this->enqueue_("dim=" + std::to_string(this->brightness_));
      this->backlight_on_ = true;
    }
    this->publish_backlight_();
  } else if (suffix == "/brightness/set") {
    if (read_unsigned(payload, value) && value <= 100) {
      this->brightness_ = value;
      this->backlight_on_ = value != 0;
      this->enqueue_("dim=" + payload);
      this->enqueue_("dims=dim");
      this->publish_backlight_();
    }
  } else if (suffix == "/command") {
    if (payload.empty())
      this->publish_status_();
    else
      this->enqueue_(payload);
  } else if (suffix == "/command/json") {
    this->enqueue_batch_(payload);
  } else if (suffix == "/command/page") {
    if (payload.empty())
      this->enqueue_("sendme");
    else if (read_unsigned(payload, value) && value <= this->last_page_)
      this->enqueue_("page " + payload);
  } else if (suffix == "/command/statusupdate") {
    this->publish_status_();
  } else if (suffix == "/command/discovery") {
    this->publish_discovery_();
  } else if (suffix == "/command/nextionmaxpages") {
    if (read_unsigned(payload, value) && value > 0 && value <= 255) {
      this->last_page_ = value;
      this->publish_discovery_();
    }
  } else if (suffix == "/command/nextionbaud") {
    if (read_unsigned(payload, value) && haspone_uart::HASPoneUART::is_supported_baud(value))
      this->enqueue_("", {}, value);
  } else if (suffix == "/command/debugserialenabled") {
    // Legacy Core setup sends this alongside a baud setting. ESPHome logs stay on the network.
    ESP_LOGD(TAG, "Serial logging remains reserved for the panel");
  } else if (suffix == "/command/ignoretouchwhenoff") {
    this->ignore_touch_when_off_ = payload == "true";
  } else if (suffix == "/command/beepenabled") {
    this->keypress_beep_ = payload == "true";
  } else if (suffix == "/command/beep") {
    this->beep_command_(payload);
  } else if (suffix == "/command/reboot" || suffix == "/command/lcdreboot") {
    const bool reboot = suffix == "/command/reboot";
    if (!reboot)
      this->enqueue_("rest");
    // Let Core setup's queued commands reach the panel before the controller reboots.
    this->enqueue_("", {}, 0, true);
  } else if (suffix == "/command/lcdupdate") {
    if (!this->tft_->start_download(payload))
      ESP_LOGW(TAG, "Nextion update requires a file URL and an idle updater");
  } else if (suffix.starts_with("/command/")) {
    std::string attribute = suffix.substr(9);
    if (!attribute.empty() && attribute.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.[]") ==
                                  std::string::npos) {
      if (payload.empty())
        this->enqueue_("get " + attribute, attribute);
      else
        this->enqueue_(attribute + "=" + payload);
    }
  }
}

void HASPoneMQTT::next_command_() {
  if (!this->display_->is_setup())
    return;
  if (this->next_send_ != 0 && int32_t(millis() - this->next_send_) < 0)
    return;
  this->next_send_ = 0;

  // A failed GET has no value callback. Once the stock queue is drained, its receiver can be reused.
  if (!this->pending_reply_.empty()) {
    if (this->display_->queue_size() != 0 || millis() - this->query_sent_at_ < 100)
      return;
    this->pending_reply_.clear();
  }
  if (this->queue_.empty())
    return;

  const auto &command = this->queue_.front();
  std::string_view remaining(command.wire);
  remaining.remove_prefix(this->command_offset_);
  const auto wire = remaining.substr(0, remaining.find('\0'));
  const bool reboot = command.delayed_reboot;
  const bool query = wire.starts_with("get ");
  const bool change_baud = command.change_baud != 0 && command.change_baud != this->uart_->get_baud_rate();
  // A legacy GET goes first in the stock response queue so the UART observation can identify its reply type.
  if ((query || change_baud || reboot) && this->display_->queue_size() != 0)
    return;

  if (query) {
    this->receiver_.set_variable_name(std::string(wire.substr(4)));
    this->receiver_.type = nextion::NextionQueueType::SENSOR;
    this->reply_observed_ = false;
    this->pending_reply_ = command.reply.empty() ? "@raw" : command.reply;
    this->query_sent_at_ = millis();
    this->display_->add_to_get_queue(&this->receiver_);
  } else if (change_baud) {
    if (!this->display_->is_sleeping() && this->uart_->change_panel_baud_rate(command.change_baud) &&
        !this->uart_->uses_auto_baud()) {
      // Fixed-baud configurations retain the legacy ESP8266 preference as well as the panel's speed.
      this->baud_.active = command.change_baud;
      this->baud_preference_.save(&this->baud_);
      global_preferences->sync();
    }
  } else if (wire == "sleep=0" && this->display_->is_sleeping()) {
    this->display_->sleep(false);
  } else if (!reboot && command.change_baud == 0 && !wire.starts_with("bkcmd=")) {
    // Stock Nextion uses its own bkcmd setting to keep native and MQTT commands in one queue.
    this->display_->send_command(wire.data());
  }

  this->command_offset_ += wire.size() + 1;
  if (this->command_offset_ >= command.wire.size()) {
    this->queued_bytes_ -= command.wire.size() + command.reply.size();
    this->queue_.pop_front();
    this->command_offset_ = 0;
  }

  if (reboot) {
    this->set_timeout("haspone-mqtt-reboot", 500, [this]() {
      if (!this->tft_->is_busy())
        App.safe_reboot();
    });
    this->next_send_ = millis() + 500;
    return;
  }
}

void HASPoneMQTT::receive_(const uint8_t *data, size_t len) {
  for (size_t index = 0; index < len; ++index) {
    const uint8_t byte = data[index];
    if (this->frame_size_ == 0) {
      switch (byte) {
        case 0x65: this->fixed_size_ = 7; break;
        case 0x66: this->fixed_size_ = 5; break;
        case 0x67:
        case 0x68: this->fixed_size_ = 9; break;
        case 0x71: this->fixed_size_ = 8; break;
        default: this->fixed_size_ = 0; break;
      }
    }
    if (this->frame_size_ < this->frame_.size())
      this->frame_[this->frame_size_] = byte;
    ++this->frame_size_;
    this->frame_end_ = byte == 0xff ? this->frame_end_ + 1 : 0;
    if (this->fixed_size_ ? this->frame_size_ == this->fixed_size_ : this->frame_end_ == 3) {
      const uint8_t code = this->frame_[0];
      if (this->frame_end_ >= 3 && this->frame_size_ >= 4) {
        if (code == 0x67 || code == 0x68)
          this->coordinates_();
        if (!this->pending_reply_.empty() && !this->reply_observed_ && (code == 0x70 || code == 0x71)) {
          // This is a copy of the RX bytes. The stock parser still delivers the result to its queued receiver.
          this->receiver_.type = code == 0x70 ? nextion::NextionQueueType::TEXT_SENSOR : nextion::NextionQueueType::SENSOR;
          this->reply_observed_ = true;
        }
      }
      this->frame_size_ = 0;
      this->frame_end_ = 0;
    }
  }
}

void HASPoneMQTT::panel_page_(uint8_t page) {
  if (page == 0)
    return;
  const auto value = std::to_string(page);
  this->publish_("/state/page", value);
  this->publish_state_("page", value, true);
}

void HASPoneMQTT::QueryReceiver::set_state_from_int(int value, bool publish, bool send_to_nextion) {
  this->owner_.query_result_(std::to_string(value), true);
}

void HASPoneMQTT::QueryReceiver::set_state_from_string(const std::string &value, bool publish, bool send_to_nextion) {
  this->owner_.query_result_(value, false);
}

void HASPoneMQTT::query_result_(const std::string &value, bool numeric) {
  std::string reply = std::move(this->pending_reply_);
  this->pending_reply_.clear();
  uint32_t raw;
  if (reply == "@dim") {
    if (numeric && read_unsigned(value, raw) && raw <= 100) {
      this->backlight_on_ = raw > 0;
      if (raw > 0)
        this->brightness_ = raw;
      this->publish_backlight_();
    }
    return;
  }
  if (reply == "@version") {
    if (numeric && read_unsigned(value, raw)) {
      this->lcd_version_ = raw;
      this->publish_status_();
    }
    return;
  }
  if (reply.empty() || reply == "@raw") {
    this->publish_("/state", value);
  } else {
    this->publish_("/state/" + reply, value);
    this->publish_state_(reply, value, numeric);
  }
}

void HASPoneMQTT::touch_(uint8_t page, uint8_t object, bool pressed) {
  const std::string field = "p[" + std::to_string(page) + "].b[" + std::to_string(object) + "]";
  const char *value = pressed ? "ON" : "OFF";
  const bool disabled = this->ignore_touch_when_off_ && !this->backlight_on_;
  if (pressed && this->keypress_beep_)
    this->beep_(500, 100, 1);
  if (!disabled)
    this->publish_("/state/" + field, value);
  mqtt_json(this->root_ + "/state/json", [&](JsonObject json) {
    if (disabled)
      json["event_type"] = pressed ? "button_press_disabled" : "button_release_disabled";
    else
      json["event_type"] = pressed ? "button_short_press" : "button_short_release";
    json["event"] = field;
    json["value"] = value;
  });
  if (!disabled && !pressed)
    this->enqueue_("get " + field + ".val", field + ".val");
}

void HASPoneMQTT::beep_command_(const std::string &payload) {
  const size_t first = payload.find(',');
  if (first == std::string::npos)
    return;
  const size_t second = payload.find(',', first + 1);
  uint32_t on, off, repeats;
  if (second != std::string::npos && read_unsigned(payload.substr(0, first), on) &&
      read_unsigned(payload.substr(first + 1, second - first - 1), off) &&
      read_unsigned(payload.substr(second + 1), repeats))
    this->beep_(on, off, repeats);
}

void HASPoneMQTT::beep_(uint32_t on, uint32_t off, uint32_t repeats) {
  if (this->beeper_ == nullptr || on > 60000 || off > 60000 || repeats > 255)
    return;
  this->cancel_timeout("haspone-beep");
  if (repeats == 0) {
    this->beeper_->turn_off();
    return;
  }
  this->beeper_->turn_on();
  this->set_timeout("haspone-beep", on, [this, on, off, repeats]() {
    this->beeper_->turn_off();
    if (repeats > 1)
      this->set_timeout("haspone-beep", off, [this, on, off, repeats]() { this->beep_(on, off, repeats - 1); });
  });
}

void HASPoneMQTT::coordinates_() {
  const auto x = std::to_string((uint16_t(this->frame_[1]) << 8) | this->frame_[2]);
  const auto y = std::to_string((uint16_t(this->frame_[3]) << 8) | this->frame_[4]);
  const bool pressed = this->frame_[5] == 1;
  this->publish_(pressed ? "/state/touchOn" : "/state/touchOff", x + "," + y);
  mqtt_json(this->root_ + "/state/json", [&](JsonObject json) {
    json["event_type"] = "button_short_press";
    json["event"] = "touchxy";
    json["touch_event"] = pressed ? "ON" : "OFF";
    json["touchx"] = x;
    json["touchy"] = y;
    json["screen_state"] = this->frame_[0] == 0x67 ? "awake" : "asleep";
  });
}

bool HASPoneMQTT::publish_(const std::string &suffix, const std::string &value, bool retain) const {
  return mqtt::global_mqtt_client->publish(this->root_ + suffix, value, retain ? 1 : 0, retain);
}

void HASPoneMQTT::publish_state_(const std::string &event, const std::string &value, bool numeric) const {
  mqtt_json(this->root_ + "/state/json", [&](JsonObject json) {
    json["event"] = event;
    if (numeric)
      json["value"] = strtol(value.c_str(), nullptr, 10);
    else
      json["value"] = value;
  });
}

bool HASPoneMQTT::publish_status_() const {
  return mqtt_json(this->root_ + "/sensor", [&](JsonObject json) {
    json["haspName"] = this->node_;
    json["haspClientID"] = this->legacy_id_;
    json["haspManufacturer"] = "HASwitchPlate";
    json["haspModel"] = "HASPone v1.0.0";
    json["haspIP"] = std::string(WiFi.localIP().toString().c_str());
    json["haspMac"] = std::string(WiFi.macAddress().c_str());
    json["espVersion"] = ESPHOME_VERSION;
    json["espUptime"] = millis() / 1000;
    json["signalStrength"] = WiFi.RSSI();
    json["heapFree"] = ESP.getFreeHeap();
    json["lcdConnected"] = this->display_->is_setup();
    json["lcdVersion"] = std::to_string(this->lcd_version_);
    json["heapFragmentation"] = ESP.getHeapFragmentation();
    json["heapMaxFreeBlockSize"] = ESP.getMaxFreeBlockSize();
    json["espCore"] = std::string(ESP.getCoreVersion().c_str());
    json["updateEspAvailable"] = false;
    json["updateLcdAvailable"] = false;
  }, true);
}

bool HASPoneMQTT::publish_backlight_() const {
  const bool state_sent = this->publish_("/light/state", this->backlight_on_ ? "ON" : "OFF", true);
  return this->publish_("/brightness/state", std::to_string(this->brightness_), true) && state_sent;
}

void HASPoneMQTT::publish_discovery_() {
  this->discovery_step_ = 0;
  // Yield between retained records so they share the connection with subscriptions and the startup burst.
  this->set_interval("haspone-discovery", 150, [this]() {
    if (mqtt::global_mqtt_client->is_connected() && this->publish_discovery_step_(this->discovery_step_))
      ++this->discovery_step_;
    if (this->discovery_step_ >= 9 || !mqtt::global_mqtt_client->is_connected())
      this->cancel_interval("haspone-discovery");
  });
}

bool HASPoneMQTT::publish_discovery_step_(uint8_t step) const {
  const auto publish_entity = [&](const char *domain, const std::string &topic_suffix, const char *name,
                                  const std::string &entity_suffix, const std::string &legacy_suffix,
                                  const json::json_build_t &fields) {
    return mqtt_json(this->discovery_prefix_ + "/" + domain + "/" + this->node_ + topic_suffix + "/config", [&](JsonObject json) {
      json["name"] = name;
      json["default_entity_id"] = std::string(domain) + "." + this->node_ + "_" + entity_suffix;
      json["unique_id"] = this->legacy_id_ + "-" + legacy_suffix;
      JsonObject device = json["device"].to<JsonObject>();
      device["identifiers"].to<JsonArray>().add(this->legacy_id_);
      device["name"] = this->node_;
      device["manufacturer"] = "HASwitchPlate";
      device["model"] = "HASPone v1.0.0";
      device["sw_version"] = ESPHOME_VERSION;
      device["configuration_url"] = std::string("http://") + WiFi.localIP().toString().c_str() + "/nextion";
      fields(json);
    }, true);
  };

  if (step == 0)
    return publish_entity("sensor", "", "sensor", "sensor", "sensor", [&](JsonObject json) {
    json["state_topic"] = this->root_ + "/status";
    json["json_attributes_topic"] = this->root_ + "/sensor";
  });
  if (step == 1)
    return publish_entity("number", "", "active page", "active_page", "page", [&](JsonObject json) {
    json["command_topic"] = this->root_ + "/command/page";
    json["state_topic"] = this->root_ + "/state/page";
    json["min"] = 0;
    json["max"] = this->last_page_;
    json["step"] = 1;
    json["retain"] = true;
    json["optimistic"] = true;
  });
  if (step == 2)
    return publish_entity("light", "", "backlight", "backlight", "backlight", [&](JsonObject json) {
    json["command_topic"] = this->root_ + "/light/switch";
    json["state_topic"] = this->root_ + "/light/state";
    json["brightness_command_topic"] = this->root_ + "/brightness/set";
    json["brightness_state_topic"] = this->root_ + "/brightness/state";
    json["brightness_scale"] = 100;
    json["availability_topic"] = this->root_ + "/status";
    json["payload_available"] = "ON";
    json["payload_not_available"] = "OFF";
  });

  struct ColorEntity { const char *topic; const char *entity; const char *name; };
  static const ColorEntity colors[] = {
      {"selectedforegroundcolor", "selected_foreground_color", "selected foreground color"},
      {"selectedbackgroundcolor", "selected_background_color", "selected background color"},
      {"unselectedforegroundcolor", "unselected_foreground_color", "unselected foreground color"},
      {"unselectedbackgroundcolor", "unselected_background_color", "unselected background color"},
  };
  if (step < 7) {
    const auto &color = colors[step - 3];
    return publish_entity("light", std::string("/") + color.topic, color.name, color.entity, color.topic, [&](JsonObject json) {
      const std::string topic = this->root_ + "/light/" + color.topic;
      json["command_topic"] = topic + "/switch";
      json["state_topic"] = this->root_ + "/alwayson";
      json["rgb_command_topic"] = topic + "/rgb";
      json["rgb_command_template"] = "{{(red|bitwise_and(248)*256)+(green|bitwise_and(252)*8)+(blue|bitwise_and(248)/8)|int }}";
      json["retain"] = true;
    });
  }
  if (step == 7)
    return mqtt::global_mqtt_client->publish(this->root_ + "/alwayson", "ON", 1, true);
  if (this->motion_ != nullptr) {
    const bool sent = publish_entity("binary_sensor", "-motion", "motion", "motion", "motion", [&](JsonObject json) {
      json["device_class"] = "motion";
      json["state_topic"] = this->root_ + "/motion/state";
      json["payload_on"] = "ON";
      json["payload_off"] = "OFF";
    });
    if (this->motion_->has_state())
      this->publish_("/motion/state", this->motion_->state ? "ON" : "OFF", true);
    return sent;
  }
  return true;
}

void HASPoneMQTT::update_availability_(bool panel_ready) {
  if (!mqtt::global_mqtt_client->is_connected()) {
    this->availability_ = Availability::DISCONNECTED;
    return;
  }
  if (this->availability_ == Availability::DISCONNECTED) {
    this->publish_discovery_();
    this->availability_ = Availability::ANNOUNCE_OFFLINE;
  }
  if (this->availability_ == Availability::ANNOUNCE_OFFLINE ||
      (this->availability_ == Availability::WAIT_FOR_OFFLINE && millis() - this->offline_sent_at_ >= OFFLINE_RETRY_MS)) {
    // ON-to-ON does not refresh a blueprint. Force an edge even when the
    // previous connection left a retained ON behind (for example after a reset).
    if (this->publish_("/status", "OFF", true)) {
      this->availability_ = Availability::WAIT_FOR_OFFLINE;
      this->offline_sent_at_ = millis();
    }
  }
  // sendme can leave an entry in the stock queue until its ACK timeout even
  // after the page reply. The bridge only needs its startup commands dispatched.
  if (this->availability_ == Availability::WAIT_FOR_PANEL && panel_ready && this->discovery_step_ >= 9 &&
      this->queue_.empty() && this->pending_reply_.empty()) {
    if (this->publish_backlight_() && this->publish_status_() && this->publish_("/status", "ON", true))
      this->availability_ = Availability::ANNOUNCE_ONLINE_EVENT;
  }
  if (this->availability_ == Availability::ANNOUNCE_ONLINE_EVENT &&
      this->publish_("/state/json", "{\"event_type\":\"hasp_device\",\"event\":\"online\"}")) {
    this->availability_ = Availability::ONLINE;
    this->last_status_ = millis();
  }
  if (this->availability_ == Availability::ONLINE && millis() - this->last_status_ >= 300000) {
    this->last_status_ = millis();
    this->publish_status_();
  }
}

void HASPoneMQTT::loop() {
  const bool panel_connected = this->power_->state && this->uart_->is_connected();
  const bool panel_idle = panel_connected && !this->tft_->is_busy();
  if (!panel_connected) {
    this->frame_size_ = 0;
    this->frame_end_ = 0;
  } else if (panel_idle) {
    this->next_command_();
  }
  this->update_availability_(panel_idle && this->display_->is_setup());
}

}  // namespace esphome::haspone_mqtt
