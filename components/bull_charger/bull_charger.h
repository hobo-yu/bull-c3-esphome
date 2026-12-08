#pragma once

#include "esphome/core/component.h"
#include "esphome/core/preferences.h"
#include "esphome/components/ble_client/ble_client.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"

#include <cstdint>
#include <string>
#include <vector>

#ifdef USE_ESP32
#include <esp_gattc_api.h>

namespace esphome::bull_charger {

namespace espbt = esphome::esp32_ble_tracker;

// ESPHome external component: reads BULL AC charging pile real-time data over BLE.
// Protocol (reverse engineered + verified on 2026-12-06):
//   - GATT service FEB3, write handle 0x0016, notify handle 0x001D
//   - Auth handshake: plain 03 10 <random16> -> 03 11 <cipher16>; plain 04 12 -> 04 13
//   - AES key + IV are account/cloud derived (confirmRandom/confirmDevice) but cacheable.
//     Defaults below are a verified cached pair; they can be replaced at runtime via
//     the `bull_set_key` ESPHome action (used by the HA cloud integration after a
//     re-login / account change), without reflashing.
//   - Real info request: encrypted frame [0x10|id][0x02][0][len] + AES-CBC(41 D0 12 07 tid 09 02)
//   - Response 0x0209: struct.unpack('<I7f') = time, V, I, P, energy, MB/Slot/Gun temps
class BullCharger : public Component, public ble_client::BLEClientNode {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::LATE; }

  void gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                           esp_ble_gattc_cb_param_t *param) override;

  // sensor setters
  void set_voltage_sensor(sensor::Sensor *s) { this->voltage_sensor_ = s; }
  void set_current_sensor(sensor::Sensor *s) { this->current_sensor_ = s; }
  void set_power_sensor(sensor::Sensor *s) { this->power_sensor_ = s; }
  void set_energy_sensor(sensor::Sensor *s) { this->energy_sensor_ = s; }
  void set_charging_time_sensor(sensor::Sensor *s) { this->charging_time_sensor_ = s; }
  void set_mb_temp_sensor(sensor::Sensor *s) { this->mb_temp_sensor_ = s; }
  void set_slot_temp_sensor(sensor::Sensor *s) { this->slot_temp_sensor_ = s; }
  void set_gun_temp_sensor(sensor::Sensor *s) { this->gun_temp_sensor_ = s; }
  void set_supply_current_sensor(sensor::Sensor *s) { this->supply_current_sensor_ = s; }
  void set_status_text_sensor(text_sensor::TextSensor *s) { this->status_text_sensor_ = s; }
  void set_cipher_text_sensor(text_sensor::TextSensor *s) { this->cipher_text_sensor_ = s; }
  void set_probe_text_sensor(text_sensor::TextSensor *s) { this->probe_text_sensor_ = s; }
  void set_cp_status_text_sensor(text_sensor::TextSensor *s) { this->cp_status_text_sensor_ = s; }

  void set_update_interval(uint32_t ms) { this->update_interval_ = ms; }

  // Runtime key management (called from ESPHome actions via the HA cloud integration).
  // key_hex: 32 hex chars (16 bytes). iv: 16 ASCII chars (also used as the BLE auth random).
  void set_session_key(const std::string &key_hex, const std::string &iv);
  // Ask the pile to encrypt a caller-supplied 16-byte random (cipher published to
  // the cipher_text_sensor). Used by HA to turn (random,cipher) into a fresh key.
  void request_cipher(const std::string &random);
  // Read an arbitrary attribute (read-only probe). Sends 41 D0 12 07 tid attr_lo
  // attr_hi; the decrypted response is logged so HA can discover supported attrs.
  void read_attribute(uint16_t attr);

 protected:
  enum class Phase { WAIT_CONNECT, AUTH_RANDOM, AUTH_RESULT, REQUEST, DONE };

  void start_authentication_();
  void write_frame_(const std::vector<uint8_t> &frame);
  void send_auth_random_(const uint8_t *random = nullptr);
  void send_auth_result_();
  void send_real_info_request_();
  void on_notify_(const uint8_t *data, size_t len);
  void parse_real_info_(const std::vector<uint8_t> &plain);
  void parse_diag_info_(const std::vector<uint8_t> &plain);   // 0x0300: CP voltage + duty cycle
  void publish_status_(const char *s);
  void publish_all_nan_();
  static bool parse_hex_bytes_(const std::string &hex, uint8_t *out, size_t out_len);

  sensor::Sensor *voltage_sensor_{nullptr};
  sensor::Sensor *current_sensor_{nullptr};
  sensor::Sensor *power_sensor_{nullptr};
  sensor::Sensor *energy_sensor_{nullptr};
  sensor::Sensor *charging_time_sensor_{nullptr};
  sensor::Sensor *mb_temp_sensor_{nullptr};
  sensor::Sensor *slot_temp_sensor_{nullptr};
  sensor::Sensor *gun_temp_sensor_{nullptr};
  sensor::Sensor *supply_current_sensor_{nullptr};
  text_sensor::TextSensor *status_text_sensor_{nullptr};
  text_sensor::TextSensor *cipher_text_sensor_{nullptr};
  text_sensor::TextSensor *probe_text_sensor_{nullptr};
  text_sensor::TextSensor *cp_status_text_sensor_{nullptr};

  // Cached session material — verified pair, replaceable at runtime and persisted
  // to NVS so a pushed key survives reboot (HA only needs to push once).
  struct SessionPref {
    uint8_t key[16];
    uint8_t iv[16];
  };
  // Built-in defaults are intentionally EMPTY placeholders (no real keys in this
  // repository). Either let the HA integration push a key via `bull_set_key`
  // (persisted to NVS), or fill in your own key/IV below before first flash.
  uint8_t key_[16] = {0};
  uint8_t iv_[16] = {0};
  ESPPreferenceObject session_pref_;
  static constexpr uint32_t SESSION_PREF_HASH = 0x42754C4Cu;  // "BuLL"

  uint16_t write_handle_{0x0016};
  uint16_t notify_handle_{0x001D};
  uint8_t msg_id_{1};
  Phase phase_{Phase::WAIT_CONNECT};
  uint32_t update_interval_{30000};
  uint32_t last_request_{0};
  uint32_t last_diag_request_{0};     // 0x0300 CP-status poll cadence
  bool authenticated_{false};
  bool cipher_capture_{false};        // next handshake publishes the cipher
  uint8_t pending_iv_[16]{0};         // random to use for the cipher-capture handshake
  uint16_t probe_attr_{0};            // nonzero while an attribute probe is pending
  std::vector<uint8_t> rx_buffer_;
};

}  // namespace esphome::bull_charger
#endif
