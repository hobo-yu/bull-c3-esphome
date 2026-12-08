#include "bull_charger.h"
#include "esphome/core/application.h"
#include "esphome/core/log.h"

#include <cstring>
#include <cmath>

#ifdef USE_ESP32
#include <mbedtls/aes.h>

namespace esphome::bull_charger {

ESPHOME_LOG_TAG(TAG, "bull_charger");

static std::string hex_str_(const uint8_t *data, size_t len) {
  static const char *digits = "0123456789ABCDEF";
  std::string s;
  s.reserve(len * 2);
  for (size_t i = 0; i < len; i++) {
    s.push_back(digits[data[i] >> 4]);
    s.push_back(digits[data[i] & 0x0F]);
  }
  return s;
}

// Cached session material (key_/iv_) lives in the class so it can be replaced at
// runtime via the `bull_set_key` ESPHome action. Built-in defaults are empty
// placeholders; supply a key through the HA integration (persisted to NVS) or
// fill in your own key/IV before the first flash.

static void aes_cbc_encrypt(const uint8_t *key, const uint8_t *iv_in,
                            const std::vector<uint8_t> &in, std::vector<uint8_t> &out) {
  mbedtls_aes_context ctx;
  mbedtls_aes_init(&ctx);
  mbedtls_aes_setkey_enc(&ctx, key, 128);
  uint8_t iv[16];
  memcpy(iv, iv_in, 16);
  out.assign(in.size(), 0);
  mbedtls_aes_crypt_cbc(&ctx, MBEDTLS_AES_ENCRYPT, in.size(), iv, in.data(), out.data());
  mbedtls_aes_free(&ctx);
}

static void aes_cbc_decrypt(const uint8_t *key, const uint8_t *iv_in,
                            const std::vector<uint8_t> &in, std::vector<uint8_t> &out) {
  mbedtls_aes_context ctx;
  mbedtls_aes_init(&ctx);
  mbedtls_aes_setkey_dec(&ctx, key, 128);
  uint8_t iv[16];
  memcpy(iv, iv_in, 16);
  out.assign(in.size(), 0);
  mbedtls_aes_crypt_cbc(&ctx, MBEDTLS_AES_DECRYPT, in.size(), iv, in.data(), out.data());
  mbedtls_aes_free(&ctx);
}

static void pkcs7_unpad(std::vector<uint8_t> &v) {
  if (v.empty()) return;
  uint8_t p = v.back();
  if (p >= 1 && p <= 16 && v.size() >= p) v.resize(v.size() - p);
}

void BullCharger::setup() {
  // Load a previously pushed key/IV from NVS (persists across reboot/reflash).
  this->session_pref_ = global_preferences->make_preference<SessionPref>(SESSION_PREF_HASH, true);
  SessionPref stored{};
  if (this->session_pref_.load(&stored)) {
    memcpy(this->key_, stored.key, 16);
    memcpy(this->iv_, stored.iv, 16);
    ESP_LOGI(TAG, "session key loaded from NVS: key=%s... iv=%s",
             hex_str_(this->key_, 4).c_str(), reinterpret_cast<const char *>(this->iv_));
  } else {
    ESP_LOGI(TAG, "no stored session key in NVS; waiting for bull_set_key (defaults are placeholders)");
  }
  ESP_LOGI(TAG, "BullCharger setup: poll every %u ms", this->update_interval_);
  this->publish_status_("connecting");
}

void BullCharger::dump_config() {
  ESP_LOGCONFIG(TAG, "BullCharger:");
  ESP_LOGCONFIG(TAG, "  write handle = 0x%04X, notify handle = 0x%04X, poll = %u ms",
                this->write_handle_, this->notify_handle_, this->update_interval_);
}

void BullCharger::loop() {
  // Periodically re-request real info on the established session.
  if (this->authenticated_ && this->parent() != nullptr && this->parent()->connected()) {
    if (millis() - this->last_request_ >= this->update_interval_) {
      this->phase_ = Phase::DONE;
      this->send_real_info_request_();
    }
    // Poll 0x0300 (CP voltage + duty cycle) on a separate cadence, offset by
    // half an interval so its request/response never collides with the 0x0209
    // poll. It uses probe_attr_ routing so the response is dispatched here.
    if (millis() - this->last_diag_request_ >= this->update_interval_) {
      this->last_diag_request_ = millis();
      this->read_attribute(0x0300);
    }
  }
}

void BullCharger::publish_status_(const char *s) {
  if (this->status_text_sensor_ != nullptr) this->status_text_sensor_->publish_state(s);
  ESP_LOGI(TAG, "status: %s", s);
}

void BullCharger::publish_all_nan_() {
  if (this->voltage_sensor_) this->voltage_sensor_->publish_state(NAN);
  if (this->current_sensor_) this->current_sensor_->publish_state(NAN);
  if (this->power_sensor_) this->power_sensor_->publish_state(NAN);
  if (this->energy_sensor_) this->energy_sensor_->publish_state(NAN);
  if (this->charging_time_sensor_) this->charging_time_sensor_->publish_state(NAN);
  if (this->mb_temp_sensor_) this->mb_temp_sensor_->publish_state(NAN);
  if (this->slot_temp_sensor_) this->slot_temp_sensor_->publish_state(NAN);
  if (this->gun_temp_sensor_) this->gun_temp_sensor_->publish_state(NAN);
  if (this->supply_current_sensor_) this->supply_current_sensor_->publish_state(NAN);
  if (this->cp_status_text_sensor_) this->cp_status_text_sensor_->publish_state("unknown");
}

void BullCharger::write_frame_(const std::vector<uint8_t> &frame) {
  if (this->parent() == nullptr || !this->parent()->connected()) {
    ESP_LOGW(TAG, "write_frame: not connected");
    return;
  }
  esp_err_t err = esp_ble_gattc_write_char(
      this->parent()->get_gattc_if(), this->parent()->get_conn_id(), this->write_handle_,
      frame.size(), const_cast<uint8_t *>(frame.data()), ESP_GATT_WRITE_TYPE_RSP,
      ESP_GATT_AUTH_REQ_NONE);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "esp_ble_gattc_write_char failed: %d", err);
  } else {
    ESP_LOGD(TAG, "TX %s", hex_str_(frame.data(), frame.size()).c_str());
  }
}

bool BullCharger::parse_hex_bytes_(const std::string &hex, uint8_t *out, size_t out_len) {
  if (hex.size() != out_len * 2) return false;
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < out_len; i++) {
    int h = nibble(hex[2 * i]), l = nibble(hex[2 * i + 1]);
    if (h < 0 || l < 0) return false;
    out[i] = static_cast<uint8_t>((h << 4) | l);
  }
  return true;
}

void BullCharger::set_session_key(const std::string &key_hex, const std::string &iv) {
  if (!parse_hex_bytes_(key_hex, this->key_, 16)) {
    ESP_LOGW(TAG, "set_session_key: invalid key hex (need 32 hex chars)");
    return;
  }
  if (iv.size() != 16) {
    ESP_LOGW(TAG, "set_session_key: invalid IV (need 16 ASCII bytes)");
    return;
  }
  memcpy(this->iv_, iv.data(), 16);
  // Persist to NVS so the new key survives reboot (HA pushes only when key changes).
  SessionPref stored{};
  memcpy(stored.key, this->key_, 16);
  memcpy(stored.iv, this->iv_, 16);
  if (!this->session_pref_.save(&stored)) {
    ESP_LOGW(TAG, "set_session_key: NVS save failed (key still active in RAM)");
  }
  ESP_LOGI(TAG, "session key updated & saved: key=%s... iv=%s", key_hex.substr(0, 8).c_str(), iv.c_str());
  // Re-authenticate with the new material straight away. The BLE link is usually
  // already up when HA pushes a key, and the connect callback will NOT fire again
  // for an existing link — resetting to WAIT_CONNECT here would leave the node
  // unauthenticated (and silently publishing stale values) until the pile drops
  // the connection. So run the handshake in place when connected.
  this->authenticated_ = false;
  if (this->parent() != nullptr && this->parent()->connected()) {
    this->cipher_capture_ = false;
    this->send_auth_random_(this->iv_);
    ESP_LOGI(TAG, "set_session_key: re-authenticating on live connection");
  } else {
    this->phase_ = Phase::WAIT_CONNECT;
    ESP_LOGI(TAG, "set_session_key: will authenticate on next connect");
  }
}

void BullCharger::request_cipher(const std::string &random) {
  if (random.size() != 16) {
    ESP_LOGW(TAG, "request_cipher: need 16 ASCII bytes");
    return;
  }
  memcpy(this->pending_iv_, random.data(), 16);
  this->cipher_capture_ = true;
  if (this->parent() != nullptr && this->parent()->connected()) {
    // Re-run the auth handshake with the caller's random on the live connection.
    this->authenticated_ = false;
    this->send_auth_random_(this->pending_iv_);
    ESP_LOGI(TAG, "request_cipher: handshake restarted with supplied random");
  } else {
    ESP_LOGI(TAG, "request_cipher: will use supplied random on next connect");
  }
}

void BullCharger::send_auth_random_(const uint8_t *random) {
  // Frame: [0x03][0x10][0x00][0x10] + 16-byte random
  std::vector<uint8_t> f = {0x03, 0x10, 0x00, 0x10};
  const uint8_t *r = random != nullptr ? random : this->iv_;
  f.insert(f.end(), r, r + 16);
  this->phase_ = Phase::AUTH_RESULT;
  this->write_frame_(f);
  ESP_LOGI(TAG, "sent auth_random");
}

void BullCharger::send_auth_result_() {
  // Plain auth result: 04 12 00 01 00
  std::vector<uint8_t> f = {0x04, 0x12, 0x00, 0x01, 0x00};
  this->phase_ = Phase::REQUEST;
  this->write_frame_(f);
  ESP_LOGI(TAG, "sent auth_result");
}

void BullCharger::send_real_info_request_() {
  // inner = 41 D0 12 07 tid 09 02  (attr 0x0209 little endian)
  std::vector<uint8_t> inner = {0x41, 0xD0, 0x12, 0x07, 0x01, 0x09, 0x02};
  std::vector<uint8_t> padded = inner;
  size_t pad = 16 - (padded.size() % 16);
  padded.insert(padded.end(), pad, static_cast<uint8_t>(pad));
  std::vector<uint8_t> ct;
  aes_cbc_encrypt(this->key_, this->iv_, padded, ct);

  // frame: [0x10|msg_id][CMD_REQUEST=0x02][0][clear_len] + cipher
  std::vector<uint8_t> f = {static_cast<uint8_t>(0x10 | (this->msg_id_ & 0x0F)), 0x02, 0x00,
                            static_cast<uint8_t>(inner.size())};
  f.insert(f.end(), ct.begin(), ct.end());
  this->msg_id_ = this->msg_id_ % 15 + 1;
  this->last_request_ = millis();
  this->phase_ = Phase::DONE;
  this->write_frame_(f);
  ESP_LOGD(TAG, "sent 0x0209 request");
}

void BullCharger::read_attribute(uint16_t attr) {
  // Read-only attribute probe: 41 D0 12 07 tid attr_lo attr_hi (same frame as the
  // 0x0209 poll but with a caller-supplied attribute id). The decrypted response
  // is published to probe_text_sensor as "<attr>:<hex>" for discovery.
  if (this->parent() == nullptr || !this->parent()->connected()) {
    ESP_LOGW(TAG, "read_attribute: not connected");
    return;
  }
  if (!this->authenticated_) {
    ESP_LOGW(TAG, "read_attribute: not authenticated yet");
    return;
  }
  std::vector<uint8_t> inner = {0x41, 0xD0, 0x12, 0x07, 0x01,
                                static_cast<uint8_t>(attr & 0xFF),
                                static_cast<uint8_t>((attr >> 8) & 0xFF)};
  std::vector<uint8_t> padded = inner;
  size_t pad = 16 - (padded.size() % 16);
  padded.insert(padded.end(), pad, static_cast<uint8_t>(pad));
  std::vector<uint8_t> ct;
  aes_cbc_encrypt(this->key_, this->iv_, padded, ct);
  std::vector<uint8_t> f = {static_cast<uint8_t>(0x10 | (this->msg_id_ & 0x0F)), 0x02, 0x00,
                            static_cast<uint8_t>(inner.size())};
  f.insert(f.end(), ct.begin(), ct.end());
  this->msg_id_ = this->msg_id_ % 15 + 1;
  this->last_request_ = millis();
  this->probe_attr_ = attr;
  this->write_frame_(f);
  ESP_LOGI(TAG, "probe read attr=0x%04x requested", attr);
}

void BullCharger::on_notify_(const uint8_t *data, size_t len) {
  if (len < 4) return;
  uint8_t first = data[0];
  uint8_t msgid = first & 0x0F;
  bool encrypted = (first & 0x10) != 0;
  uint8_t cmd = data[1];
  uint8_t frag = data[2];
  uint8_t clear_len = data[3];
  const uint8_t *payload = data + 4;
  size_t payload_len = len - 4;
  ESP_LOGD(TAG, "RX id=%u cmd=0x%02x frag=%u len=%u enc=%d", msgid, cmd, frag, clear_len,
           encrypted ? 1 : 0);

  // Auth cipher reply 03 11: pile returns 16-byte cipher. Normally we don't need
  // it (cached key), but when HA requested a cipher capture we publish it so the
  // cloud integration can turn (random, cipher) into a fresh key via confirmDevice.
  if (cmd == 0x11 && this->phase_ == Phase::AUTH_RESULT) {
    if (this->cipher_capture_ && payload_len >= 16 && this->cipher_text_sensor_ != nullptr) {
      this->cipher_text_sensor_->publish_state(hex_str_(payload, 16));
      ESP_LOGI(TAG, "published auth cipher for key capture");
    }
    this->cipher_capture_ = false;
    this->send_auth_result_();
    return;
  }
  // Auth done 04 13 (or encrypted 11 13): ready to read real info.
  if (cmd == 0x13 && this->phase_ == Phase::REQUEST) {
    this->authenticated_ = true;
    this->publish_status_("connected");
    this->send_real_info_request_();
    return;
  }
  // Encrypted frames carrying real info:
  //   0x03 = response to our 0x0209 poll request
  //   0x01 = pile-initiated push (~every 3s, msgid increments)
  // Both use the same AES-CBC session key/IV and the same clear layout, so we
  // can parse them identically. The push gives us quasi-real-time readings.
  if ((cmd == 0x03 || cmd == 0x01) && encrypted && payload_len > 0) {
    std::vector<uint8_t> cipher(payload, payload + payload_len);
    std::vector<uint8_t> plain;
    // Some responses span multiple fragments; accumulate via rx_buffer_ keyed simply.
    if (frag != 0 && !this->rx_buffer_.empty()) {
      this->rx_buffer_.insert(this->rx_buffer_.end(), cipher.begin(), cipher.end());
      cipher = this->rx_buffer_;
    }
    // AES-CBC needs a whole number of blocks; ignore malformed/short frames.
    if (cipher.size() == 0 || cipher.size() % 16 != 0) {
      ESP_LOGW(TAG, "skip frame cmd=0x%02x: cipher len=%u not block aligned", cmd, cipher.size());
      this->rx_buffer_.clear();
      return;
    }
    aes_cbc_decrypt(this->key_, this->iv_, cipher, plain);
    pkcs7_unpad(plain);
    if (clear_len > 0 && plain.size() > clear_len) plain.resize(clear_len);
    ESP_LOGD(TAG, "decrypted cmd=0x%02x plain=%s", cmd,
             hex_str_(plain.data(), plain.size()).c_str());
    // Probe mode: publish the raw decrypted response of the requested attribute.
    // Only consume the frame if its attribute matches the pending probe. With the
    // periodic 0x0300 poll, a 0x0209 response or a 0x01 push may arrive while a
    // probe is in flight — those must still be routed to parse_real_info_().
    uint16_t rsp_attr = (plain.size() >= 7)
        ? (static_cast<uint16_t>(plain[5]) | (static_cast<uint16_t>(plain[6]) << 8))
        : 0;
    if (this->probe_attr_ != 0 && rsp_attr == this->probe_attr_) {
      std::string out = hex_str_(reinterpret_cast<const uint8_t *>(&this->probe_attr_), 2);
      out += ":" + hex_str_(plain.data(), plain.size());
      if (this->probe_text_sensor_ != nullptr) this->probe_text_sensor_->publish_state(out);
      ESP_LOGI(TAG, "PROBE attr=0x%04x plain=%s", this->probe_attr_,
               hex_str_(plain.data(), plain.size()).c_str());
      if (this->probe_attr_ == 0x0300) this->parse_diag_info_(plain);
      this->probe_attr_ = 0;
      this->rx_buffer_.clear();
      return;
    }
    if (plain.size() >= 7 && plain[0] == 0x41) {
      this->parse_real_info_(plain);
    } else {
      ESP_LOGW(TAG, "unexpected plain: %s", hex_str_(plain.data(), plain.size()).c_str());
    }
    this->rx_buffer_.clear();
    return;
  }
}

void BullCharger::parse_real_info_(const std::vector<uint8_t> &plain) {
  // Business payload: 41 D3 12 07 tid attr_lo attr_hi value[32]
  uint16_t attr = static_cast<uint16_t>(plain[5]) | (static_cast<uint16_t>(plain[6]) << 8);
  if (plain.size() < 7 + 32 || attr != 0x0209) {
    ESP_LOGW(TAG, "not 0x0209 attr=0x%04x len=%u", attr, plain.size());
    return;
  }
  const uint8_t *v = plain.data() + 7;
  uint32_t charging_time;
  float vals[7];
  memcpy(&charging_time, v, 4);
  memcpy(vals, v + 4, 7 * sizeof(float));
  ESP_LOGI(TAG, "REAL-TIME time=%us V=%.2f I=%.3f P=%.2f E=%.3f temps=%.1f/%.1f/%.1f",
           charging_time, vals[0], vals[1], vals[2], vals[3], vals[4], vals[5], vals[6]);
  // Sanity gate: a pushed 0x01 frame may have a different layout than the 0x03
  // poll response. Only publish if values look physically plausible; otherwise
  // keep the last good readings instead of corrupting them with misaligned data.
  bool plausible = vals[0] > 50.0f && vals[0] < 400.0f &&
                   vals[1] >= 0.0f && vals[1] < 200.0f &&
                   vals[2] >= 0.0f && vals[2] < 50000.0f;
  if (!plausible) {
    ESP_LOGW(TAG, "implausible values from attr 0x0209, skip publish");
    return;
  }
  if (this->voltage_sensor_) this->voltage_sensor_->publish_state(vals[0]);
  if (this->current_sensor_) this->current_sensor_->publish_state(vals[1]);
  if (this->power_sensor_) this->power_sensor_->publish_state(vals[2]);
  if (this->energy_sensor_) this->energy_sensor_->publish_state(vals[3]);
  if (this->mb_temp_sensor_) this->mb_temp_sensor_->publish_state(vals[4]);
  if (this->slot_temp_sensor_) this->slot_temp_sensor_->publish_state(vals[5]);
  if (this->gun_temp_sensor_) this->gun_temp_sensor_->publish_state(vals[6]);
  if (this->charging_time_sensor_) this->charging_time_sensor_->publish_state(charging_time);
  this->publish_status_("ok");
}

void BullCharger::parse_diag_info_(const std::vector<uint8_t> &plain) {
  // 0x0300 = 41 D1 12 07 tid 00 03 + 76B payload (19 little-endian float32).
  if (plain.size() < 7 + 76 || plain[0] != 0x41) {
    ESP_LOGW(TAG, "0x0300 malformed len=%u", (unsigned) plain.size());
    return;
  }
  const uint8_t *v = plain.data() + 7;
  float f[19];
  memcpy(f, v, 19 * sizeof(float));
  float cp_voltage = f[6];   // idx6 = CP 控制导引电压
  float duty = f[17];        // idx17 = CP PWM 占空比 (%)
  ESP_LOGI(TAG, "DIAG CP=%.2fV duty=%.2f%%", cp_voltage, duty);

  // CP 占空比 -> 供电能力(最大电流 A). IEC 61851-1:
  //   duty <= 85%: I = duty * 0.6        (53.3% -> 32A)
  //   85% < duty <= 96%: I = (duty-64)*2.5
  //   duty > 96% or < 5%: 无效
  float amps = NAN;
  if (duty >= 5.0f && duty <= 85.0f) {
    amps = duty * 0.6f;
  } else if (duty > 85.0f && duty <= 96.0f) {
    amps = (duty - 64.0f) * 2.5f;
  }
  if (this->supply_current_sensor_ != nullptr && !std::isnan(amps)) {
    this->supply_current_sensor_->publish_state(amps);
  }

  // CP 电压 -> 插枪/连接状态 (IEC 61851 State A/B/C/D)
  //   ~12V (State A)  : 未插枪
  //   ~9V  (State B)  : 已插枪、未就绪充电
  //   ~6V  (State C)  : 充电中 (S2 闭合)
  //   ~3V  (State D)  : 已就绪、需通风
  //   其它            : 未知
  const char *plug = "unknown";
  if (cp_voltage >= 10.5f) plug = "unplugged";       // State A ~12V
  else if (cp_voltage >= 7.5f) plug = "plugged";     // State B ~9V
  else if (cp_voltage >= 4.5f) plug = "charging";    // State C ~6V
  else if (cp_voltage >= 1.5f) plug = "vent_needed"; // State D ~3V
  if (this->cp_status_text_sensor_ != nullptr) {
    this->cp_status_text_sensor_->publish_state(plug);
  }
  ESP_LOGI(TAG, "DIAG publish supply=%.1fA plug=%s", amps, plug);
}

void BullCharger::gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                                      esp_ble_gattc_cb_param_t *param) {
  switch (event) {
    case ESP_GATTC_OPEN_EVT:
      if (param->open.status != ESP_GATT_OK) {
        ESP_LOGW(TAG, "connect failed status=%d", param->open.status);
        this->publish_status_("connect_failed");
        this->publish_all_nan_();
      }
      break;
    case ESP_GATTC_CLOSE_EVT:
      ESP_LOGW(TAG, "disconnected reason=%d", param->close.reason);
      this->authenticated_ = false;
      this->phase_ = Phase::WAIT_CONNECT;
      this->publish_status_("disconnected");
      this->publish_all_nan_();
      break;
    case ESP_GATTC_SEARCH_CMPL_EVT: {
      // Resolve write/notify characteristics by known handles (device GATT table is fixed).
      auto *wchr = this->parent()->get_characteristic(this->write_handle_);
      auto *nchr = this->parent()->get_characteristic(this->notify_handle_);
      if (wchr != nullptr) {
        this->write_handle_ = wchr->handle;
        ESP_LOGI(TAG, "write chr handle=0x%04x", this->write_handle_);
      } else {
        ESP_LOGW(TAG, "write chr 0x%04x not found, using default", this->write_handle_);
      }
      if (nchr != nullptr) {
        this->notify_handle_ = nchr->handle;
        esp_err_t err = this->parent()->register_for_notify(this->notify_handle_);
        if (err != ESP_OK) ESP_LOGW(TAG, "register_for_notify failed: %d", err);
      } else {
        ESP_LOGW(TAG, "notify chr 0x%04x not found", this->notify_handle_);
      }
      break;
    }
    case ESP_GATTC_REG_FOR_NOTIFY_EVT:
      if (param->reg_for_notify.handle == this->notify_handle_) {
        this->node_state = espbt::ClientState::ESTABLISHED;
        ESP_LOGI(TAG, "notify registered; starting auth");
        this->start_authentication_();
      }
      break;
    case ESP_GATTC_NOTIFY_EVT:
      if (param->notify.value_len > 0) {
        this->on_notify_(param->notify.value, param->notify.value_len);
      }
      break;
    case ESP_GATTC_WRITE_CHAR_EVT:
      if (param->write.status != ESP_GATT_OK) {
        ESP_LOGW(TAG, "write failed status=%d", param->write.status);
      }
      break;
    default:
      break;
  }
}

void BullCharger::start_authentication_() {
  ESP_LOGI(TAG, "start auth handshake");
  this->msg_id_ = 1;
  this->authenticated_ = false;
  this->send_auth_random_();
}

}  // namespace esphome::bull_charger
#endif
