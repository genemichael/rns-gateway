/*
 * RNodeBleEsp32.h - the Bluetooth LE byte stream of a MeshCore RNode (ESP32).
 *
 * Same contract as RNodeBleNrf52.h: the Nordic UART service, a device name
 * starting "RNode ", and bonding with a six digit passkey shown on the device.
 * A plain byte stream, because RNode KISS frames are longer than one BLE write
 * and arrive in pieces.
 *
 * Built on the Arduino-ESP32 2.x Bluedroid BLE library, as MeshCore's own
 * src/helpers/esp32/SerialBLEInterface.cpp is. Bluedroid callbacks run on the
 * Bluetooth task, so everything they touch is either a flag or the RX ring,
 * which is guarded by a spinlock.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#if defined(ESP32)

#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLESecurity.h>
#include <BLE2902.h>

class RNodeBle : public BLESecurityCallbacks,
                 public BLEServerCallbacks,
                 public BLECharacteristicCallbacks {
public:
  RNodeBle() { }

  // dev_name must start with "RNode ". passkey is six digits, shown to the user.
  void begin(const char* dev_name, uint32_t passkey);
  void startAdvertising();
  void loop();                       // pumps queued bytes out, restarts advertising

  // True once the link is encrypted with a bonded, passkey-authenticated peer.
  bool connected() const { return _secured; }
  // True once after each disconnect.
  bool takeDisconnect();

  // Bytes from the app. Returns how many were copied into buf.
  size_t read(uint8_t* buf, size_t max);
  // Queue bytes for the app. All or nothing: false if they do not fit.
  bool write(const uint8_t* data, size_t len);

  uint32_t txDropped() const { return _tx_dropped; }
  uint32_t rxDropped() const { return _rx_dropped; }
  uint32_t rxBytes() const { return _rx_bytes; }
  uint32_t txBytes() const { return _tx_bytes; }
  // A phone holds the link, secured or not yet.
  bool linked() const { return _conn_id != NO_CONN; }
  // Negotiated ATT MTU of the current link, 0 when none.
  uint16_t mtu() const;

  // BLESecurityCallbacks
  uint32_t onPassKeyRequest() override;
  void onPassKeyNotify(uint32_t pass_key) override;
  bool onSecurityRequest() override;
  bool onConfirmPIN(uint32_t pass_key) override;
  void onAuthenticationComplete(esp_ble_auth_cmpl_t cmpl) override;

  // BLEServerCallbacks
  void onConnect(BLEServer* server, esp_ble_gatts_cb_param_t* param) override;
  void onDisconnect(BLEServer* server, esp_ble_gatts_cb_param_t* param) override;

  // BLECharacteristicCallbacks (RX characteristic)
  void onWrite(BLECharacteristic* c, esp_ble_gatts_cb_param_t* param) override;

private:
  static const size_t RX_RING_BYTES = 2048;   // several escaped 508 byte packets
  static const size_t TX_RING_BYTES = 4096;
  static const uint16_t NO_CONN = 0xFFFF;

  // Every raw GATTS event for our app carries its interface id; the wrapper
  // keeps its own copy private, so it is learned here.
  static void gattsEvent(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                         esp_ble_gatts_cb_param_t* param);
  volatile esp_gatt_if_t _gatts_if = ESP_GATT_IF_NONE;

  uint32_t _passkey = 0;
  BLEServer*         _server = nullptr;
  BLECharacteristic* _txChar = nullptr;
  BLE2902*           _cccd   = nullptr;

  volatile uint16_t _conn_id = NO_CONN;
  volatile bool _secured = false;
  volatile bool _disconnected = false;
  volatile uint32_t _adv_restart_at = 0;      // 0 = nothing pending

  // App -> device. Written on the Bluetooth task, read on the loop.
  portMUX_TYPE _rx_mux = portMUX_INITIALIZER_UNLOCKED;
  uint8_t  _rx[RX_RING_BYTES];
  size_t   _rx_head = 0, _rx_count = 0;
  volatile uint32_t _rx_dropped = 0;

  // Device -> app. Loop only.
  uint8_t  _tx[TX_RING_BYTES];
  size_t   _tx_head = 0, _tx_count = 0;
  uint32_t _tx_retry_at = 0;
  uint32_t _tx_dropped = 0;
  uint32_t _rx_bytes = 0, _tx_bytes = 0;
};

#endif // ESP32
