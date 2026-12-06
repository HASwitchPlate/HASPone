#include "haspone_tft.h"
#include "nextion_page.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::haspone_tft {

static const char *const TAG = "haspone_tft";
static constexpr uint8_t END_COMMAND[] = {0xff, 0xff, 0xff};
// Match the device IDs in the TFT header against the model names reported by `connect`.
static constexpr struct {
  uint32_t id;
  const char *name;
} PANEL_MODELS[] = {
    {0xF59677A7, "NX3224T024"},
    {0x5B49C1BC, "NX3224F024"},
    {0x5C7E9301, "NX3224K024"},
};

static bool read_number(AsyncWebServerRequest *request, const char *key, uint32_t &number) {
  const auto *parameter = request->getParam(key);
  if (parameter == nullptr)
    return false;
  const char *text = parameter->value().c_str();
  if (*text == '\0')
    return false;
  number = 0;
  for (; *text != '\0'; ++text) {
    if (*text < '0' || *text > '9' || number > (UINT32_MAX - (*text - '0')) / 10U)
      return false;
    number = number * 10U + (*text - '0');
  }
  return true;
}

static uint32_t read_le32(const uint8_t *data) {
  return uint32_t(data[0]) | uint32_t(data[1]) << 8 | uint32_t(data[2]) << 16 | uint32_t(data[3]) << 24;
}

static bool valid_download_url(const std::string &url) {
  return url.size() <= 1024 && (url.starts_with("http://") || url.starts_with("https://")) &&
         url.find_first_of("\r\n\t ") == std::string::npos && url.find('\0') == std::string::npos;
}

void HASPoneTFT::setup() { web_server_base::global_web_server_base->add_handler(this); }

bool HASPoneTFT::canHandle(AsyncWebServerRequest *request) const {
  const auto &path = request->url();
  if (request->method() == HTTP_GET)
    return path == "/nextion" || path == "/nextion/status";
  if (request->method() == HTTP_POST)
    return path == "/nextion/start" || path == "/nextion/fetch" || path == "/nextion/block" || path == "/nextion/cancel";
  return false;
}

void HASPoneTFT::handleRequest(AsyncWebServerRequest *request) {
  const auto &path = request->url();
  if (path == "/nextion") {
    auto *response =
        request->beginResponse(200, "text/html; charset=utf-8", reinterpret_cast<const uint8_t *>(PAGE), sizeof(PAGE) - 1);
    response->addHeader("Cache-Control", "no-store");
    response->addHeader("Content-Security-Policy",
                        "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; "
                        "base-uri 'none'; frame-ancestors 'none'");
    request->send(response);
  } else if (path == "/nextion/status") {
    this->status_(request);
  } else if (!request->hasHeader("X-HASPone-TFT")) {
    request->send(403, "text/plain", "Open the Nextion update page first");
  } else if (path == "/nextion/block") {
    this->accept_block_(request);
  } else if (path == "/nextion/cancel") {
    if (!this->matches_session_(request) || !this->is_busy() || this->reboot_pending_) {
      request->send(409, "text/plain", "No matching active transfer");
      return;
    }
    this->cancel_requested_ = true;
    request->send(202);
  } else {
    this->start_(request, path == "/nextion/fetch");
  }
}

bool HASPoneTFT::is_busy() const {
  return this->reboot_pending_ ||
         (this->phase_ != Phase::IDLE && this->phase_ != Phase::COMPLETE && this->phase_ != Phase::FAILED);
}

bool HASPoneTFT::matches_session_(AsyncWebServerRequest *request) const {
  uint32_t token;
  return this->token_ != 0 && read_number(request, "token", token) && token == this->token_;
}

void HASPoneTFT::start_(AsyncWebServerRequest *request, bool from_url) {
  if (this->is_busy()) {
    request->send(409, "text/plain", "A Nextion update is already active");
    return;
  }

  uint32_t size = 0;
  std::string url;
  if (from_url) {
    const auto *parameter = request->getParam("url");
    if (parameter != nullptr)
      url.assign(parameter->value().c_str(), parameter->value().length());
    if (!valid_download_url(url)) {
      request->send(400, "text/plain", "Enter an HTTP or HTTPS file URL");
      return;
    }
  } else if (!read_number(request, "size", size) || size < BLOCK_SIZE || size > MAX_TFT_SIZE) {
    request->send(400, "text/plain", "TFT size must be between 4 KiB and 16 MiB");
    return;
  }

  if (!this->update_lock_.try_acquire()) {
    request->send(409, "text/plain", "An ESPHome firmware update is active");
    return;
  }

  this->start_transfer_(size, std::move(url));
  char json[48];
  snprintf(json, sizeof(json), "{\"token\":%lu}", static_cast<unsigned long>(this->token_));
  request->send(202, "application/json", json);
}

bool HASPoneTFT::start_download(std::string url) {
  if (this->is_busy() || !valid_download_url(url) || !this->update_lock_.try_acquire())
    return false;
  this->start_transfer_(0, std::move(url));
  return true;
}

void HASPoneTFT::start_transfer_(size_t size, std::string url) {
  if (++this->token_ == 0)
    ++this->token_;
  this->from_url_ = !url.empty();
  this->url_ = std::move(url);
  this->total_ = size;
  this->committed_ = 0;
  this->loaded_ = 0;
  this->written_ = 0;
  this->error_ = "";
  this->cancel_requested_ = false;
  this->enter_(this->from_url_ ? Phase::FETCH : Phase::RECEIVE);
}

void HASPoneTFT::status_(AsyncWebServerRequest *request) const {
  const char *state = "busy";
  switch (this->phase_) {
    case Phase::IDLE: state = "idle"; break;
    case Phase::RECEIVE: state = this->from_url_ ? "busy" : "ready"; break;
    case Phase::COMPLETE: state = "complete"; break;
    case Phase::FAILED: state = "failed"; break;
    default: break;
  }
  // error_ is always a fixed string from this component, never supplied by the client.
  char json[256];
  snprintf(json, sizeof(json), "{\"state\":\"%s\",\"token\":%lu,\"received\":%u,\"total\":%u,\"error\":\"%s\"}", state,
           static_cast<unsigned long>(this->token_), static_cast<unsigned>(this->committed_),
           static_cast<unsigned>(this->total_), this->error_);
  auto *response = request->beginResponse(200, "application/json", json);
  response->addHeader("Cache-Control", "no-store");
  request->send(response);
}

size_t HASPoneTFT::expected_block_size_() const { return std::min(BLOCK_SIZE, this->total_ - this->committed_); }

void HASPoneTFT::handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) {
  if (request->url() != "/nextion/block" || this->phase_ != Phase::RECEIVE || this->from_url_ || len == 0)
    return;
  if (index == 0) {
    uint32_t offset;
    if (this->receiving_request_ != nullptr || !request->hasHeader("X-HASPone-TFT") ||
        request->contentType() != "application/octet-stream" || !this->matches_session_(request) ||
        !read_number(request, "offset", offset) || offset != this->committed_ || total != this->expected_block_size_())
      return;
    this->receiving_request_ = request;
    this->loaded_ = 0;
    request->onDisconnect([this, request]() {
      if (this->receiving_request_ == request) {
        this->receiving_request_ = nullptr;
        this->loaded_ = 0;
      }
    });
  }
  if (this->receiving_request_ != request || index != this->loaded_ || len > this->expected_block_size_() - this->loaded_)
    return;
  memcpy(this->block_.data() + this->loaded_, data, len);
  this->loaded_ += len;
  this->timer_ = millis();
}

void HASPoneTFT::accept_block_(AsyncWebServerRequest *request) {
  if (this->receiving_request_ != request) {
    request->send(409, "text/plain", "Wrong transfer, block offset, length, or content type");
    return;
  }
  this->receiving_request_ = nullptr;
  if (this->loaded_ != this->expected_block_size_()) {
    this->loaded_ = 0;
    request->send(400, "text/plain", "Incomplete TFT block");
    return;
  }
  this->enter_(Phase::BLOCK_READY);
  request->send(202);
}

void HASPoneTFT::enter_(Phase phase) {
  this->phase_ = phase;
  this->timer_ = millis();
}

void HASPoneTFT::fetch_() {
  const std::vector<http_request::Header> headers{{"Accept-Encoding", "identity"}};
  this->response_ = this->http_->get(this->url_, headers, {"content-encoding"});
  this->url_.clear();
  if (this->response_ == nullptr || this->response_->status_code != 200) {
    this->fail_("The file server did not return HTTP 200");
    return;
  }
  const auto encoding = this->response_->get_response_header("content-encoding");
  this->total_ = this->response_->content_length;
  if (this->total_ < BLOCK_SIZE || this->total_ > MAX_TFT_SIZE || (!encoding.empty() && encoding != "identity")) {
    this->fail_("The file server must supply an uncompressed TFT with a valid Content-Length");
    return;
  }
  this->enter_(Phase::RECEIVE);
}

void HASPoneTFT::read_download_() {
  const size_t remaining = this->expected_block_size_() - this->loaded_;
  const int count = this->response_->read_available(this->block_.data() + this->loaded_, remaining);
  if (count < 0 || (count == 0 && this->response_->is_read_complete())) {
    this->fail_("The file server closed the transfer early");
    return;
  }
  if (count > 0) {
    this->loaded_ += count;
    this->timer_ = millis();
    if (this->loaded_ == this->expected_block_size_())
      this->enter_(Phase::BLOCK_READY);
  }
}

void HASPoneTFT::close_download_() {
  if (this->response_ != nullptr) {
    this->response_->end();
    this->response_.reset();
  }
}

void HASPoneTFT::send_command_(const char *command) {
  this->uart_->transfer_write(reinterpret_cast<const uint8_t *>(command), strlen(command));
  this->uart_->transfer_write(END_COMMAND, sizeof(END_COMMAND));
}

void HASPoneTFT::prepare_panel_() {
  // Nextion TFT headers contain a device ID at 0x2E and the complete file size at 0x3C.
  // Check these before sending anything that can enter the panel bootloader.
  const uint32_t tft_model = read_le32(this->block_.data() + 0x2e);
  this->model_ = nullptr;
  for (const auto &panel : PANEL_MODELS) {
    if (panel.id == tft_model) {
      this->model_ = panel.name;
      break;
    }
  }
  if (this->model_ == nullptr || read_le32(this->block_.data() + 0x3c) != this->total_ ||
      (this->configured_model_ != nullptr && strcmp(this->configured_model_, this->model_) != 0)) {
    this->fail_("The TFT model or file length does not match this installation");
    return;
  }
  if (!this->power_->state || !this->uart_->begin_transfer()) {
    this->fail_("Turn on the Nextion panel before updating it");
    return;
  }
  this->uart_reserved_ = true;
  this->send_command_("");
  this->send_command_("sleep=0");
  this->enter_(Phase::WAKE);
}

void HASPoneTFT::read_identity_() {
  for (int count = 0; count < 128; ++count) {
    int incoming = this->uart_->transfer_read();
    if (incoming < 0)
      break;
    this->reply_[this->reply_size_++] = static_cast<char>(incoming);
    if (this->reply_size_ >= 3 && memcmp(this->reply_.data() + this->reply_size_ - 3, END_COMMAND, 3) == 0) {
      this->reply_[this->reply_size_ - 3] = '\0';
      this->reply_size_ = 0;
      if (strncmp(this->reply_.data(), "comok ", 6) != 0)
        continue;
      const char *comma = strchr(this->reply_.data(), ',');
      const char *model = comma == nullptr ? nullptr : strchr(comma + 1, ',');
      if (model != nullptr)
        ++model;
      const size_t length = strlen(this->model_);
      if (model == nullptr || strncmp(model, this->model_, length) != 0 || (model[length] != '_' && model[length] != ',')) {
        this->fail_("The connected Nextion reports a different panel model");
        return;
      }
      char command[48];
      snprintf(command, sizeof(command), "whmi-wri %u,%lu,0", static_cast<unsigned>(this->total_),
               static_cast<unsigned long>(this->uart_->get_baud_rate()));
      this->panel_upload_started_ = true;
      this->send_command_(command);
      ESP_LOGI(TAG, "Updating %s at %lu baud, %u bytes", this->model_, static_cast<unsigned long>(this->uart_->get_baud_rate()),
               static_cast<unsigned>(this->total_));
      this->enter_(Phase::START_ACK);
      return;
    }
    if (this->reply_size_ == this->reply_.size())
      this->reply_size_ = 0;
  }
  if (millis() - this->timer_ >= ACK_TIMEOUT)
    this->fail_("The Nextion did not answer connect at the configured baud rate");
}

void HASPoneTFT::wait_ack_(bool starting) {
  for (int count = 0; count < 128; ++count) {
    const int received = this->uart_->transfer_read();
    if (received < 0)
      break;
    if (received == 0x05) {
      if (starting)
        this->enter_(Phase::SEND);
      else
        this->acknowledge_block_();
      return;
    }
  }
  if (millis() - this->timer_ >= ACK_TIMEOUT)
    this->fail_(starting ? "The display refused the upload command" : "The display did not acknowledge a TFT block");
}

void HASPoneTFT::acknowledge_block_() {
  this->committed_ += this->loaded_;
  this->loaded_ = 0;
  this->written_ = 0;
  if (this->committed_ < this->total_) {
    this->enter_(Phase::RECEIVE);
    return;
  }
  this->close_download_();
  this->enter_(Phase::COMPLETE);
  ESP_LOGI(TAG, "Nextion acknowledged all %u bytes; waiting for the panel to restart", static_cast<unsigned>(this->total_));
  this->reboot_(false);
}

void HASPoneTFT::fail_(const char *message) {
  this->close_download_();
  this->receiving_request_ = nullptr;
  this->url_.clear();
  this->error_ = message;
  this->enter_(Phase::FAILED);
  ESP_LOGW(TAG, "%s (%u/%u bytes acknowledged)", message, static_cast<unsigned>(this->committed_),
           static_cast<unsigned>(this->total_));
  if (this->panel_upload_started_) {
    this->reboot_(true);
    return;
  }
  if (this->uart_reserved_) {
    this->uart_->end_transfer();
    this->uart_reserved_ = false;
  }
  this->update_lock_.release();
}

void HASPoneTFT::reboot_(bool cycle_panel) {
  this->reboot_pending_ = true;
  // Leave the acknowledged TFT powered while the panel applies it. On abort, give the browser time
  // to retrieve the error before cycling the panel and clearing the native component's command queue.
  this->set_timeout("nextion-recovery", cycle_panel ? 1500 : 8000, [this, cycle_panel]() {
    if (!cycle_panel) {
      App.safe_reboot();
      return;
    }
    this->power_->turn_off();
    this->set_timeout("nextion-power", 500, [this]() {
      this->power_->turn_on();
      App.safe_reboot();
    });
  });
}

void HASPoneTFT::loop() {
  if (this->cancel_requested_ && this->is_busy() && !this->reboot_pending_) {
    this->cancel_requested_ = false;
    this->fail_("Update cancelled");
    return;
  }
  switch (this->phase_) {
    case Phase::FETCH:
      this->fetch_();
      break;
    case Phase::RECEIVE:
      if (millis() - this->timer_ >= INPUT_TIMEOUT)
        this->fail_("Timed out waiting for TFT data");
      else if (this->from_url_)
        this->read_download_();
      break;
    case Phase::BLOCK_READY:
      if (this->committed_ == 0)
        this->prepare_panel_();
      else
        this->enter_(Phase::SEND);
      break;
    case Phase::WAKE:
      if (millis() - this->timer_ >= 200) {
        for (int n = 0; n < 512 && this->uart_->transfer_read() >= 0; ++n) {}
        this->reply_size_ = 0;
        this->send_command_("connect");
        this->enter_(Phase::IDENTIFY);
      }
      break;
    case Phase::IDENTIFY:
      this->read_identity_();
      break;
    case Phase::START_ACK:
      this->wait_ack_(true);
      break;
    case Phase::SEND: {
      // Feed up to about 40 ms of wire data per loop iteration.
      const size_t len = std::min(size_t(this->uart_->get_baud_rate() / 250), this->loaded_ - this->written_);
      if (this->uart_->transfer_write(this->block_.data() + this->written_, len) != len) {
        this->fail_("Could not write to the Nextion hardware UART");
        break;
      }
      this->written_ += len;
      if (this->written_ == this->loaded_)
        this->enter_(Phase::BLOCK_ACK);
      break;
    }
    case Phase::BLOCK_ACK:
      this->wait_ack_(false);
      break;
    default:
      break;
  }
}

}  // namespace esphome::haspone_tft
