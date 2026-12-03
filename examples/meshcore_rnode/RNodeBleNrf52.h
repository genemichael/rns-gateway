/*
 * RNodeBleNrf52.h - the Bluetooth LE byte stream of a MeshCore RNode (nRF52).
 *
 * Presents what a Reticulum app expects of an RNode: the Nordic UART service,
 * a device name starting "RNode ", and bonding with a six digit passkey.
 * Unlike MeshCore's SerialBLEInterface this is a plain byte stream, because
 * RNode KISS frames are longer than one MeshCore frame and arrive in pieces.
 *
 * Modelled on src/helpers/nrf52/SerialBLEInterface.cpp and on
 * markqvist/RNode_Firmware Bluetooth.h.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#if defined(NRF52_PLATFORM)

#include <Arduino.h>
#include <bluefruit.h>

#ifndef BLE_TX_POWER
  #define BLE_TX_POWER 4
#endif

class RNodeBle {
public:
  RNodeBle() : _uart(RX_FIFO_BYTES) { }

  // dev_name must start with "RNode ". passkey is six digits, shown to the user.
  void begin(const char* dev_name, uint32_t passkey);
  void startAdvertising();
  void loop();                       // pumps queued bytes out

  // Whether a phone that is not bonded yet may pair now. Always true on
  // devices that show a fresh passkey. Devices with a fixed passkey open
  // this only for a short time after a button press. Phones that are
  // already bonded reconnect regardless.
  void setPairingAllowed(bool allowed) { _pairing_allowed = allowed; }
  bool pairingAllowed() const { return _pairing_allowed; }

  // True once the link is encrypted with a bonded, passkey-authenticated peer.
  bool connected() const { return _secured; }
  // True once after each disconnect.
  bool takeDisconnect();

  // Bytes from the app. Returns how many were copied into buf.
  size_t read(uint8_t* buf, size_t max);
  // Queue bytes for the app. All or nothing: false if they do not fit.
  bool write(const uint8_t* data, size_t len);

  uint32_t txDropped() const { return _tx_dropped; }
  uint32_t rxBytes() const { return _rx_bytes; }
  uint32_t txBytes() const { return _tx_bytes; }
  // A phone holds the link, secured or not yet.
  bool linked() const { return _conn_handle != BLE_CONN_HANDLE_INVALID; }
  // Negotiated ATT MTU of the current link, 0 when none.
  uint16_t mtu() const;

private:
  static const uint16_t RX_FIFO_BYTES = 1200;   // one escaped 508 byte packet plus slack
  static const size_t   TX_RING_BYTES = 4096;

  static void onConnect(uint16_t conn_handle);
  static void onDisconnect(uint16_t conn_handle, uint8_t reason);
  static void onSecured(uint16_t conn_handle);
  static bool onPairingPasskey(uint16_t conn_handle, uint8_t const passkey[6], bool match_request);
  static void onPairingComplete(uint16_t conn_handle, uint8_t auth_status);

  BLEUart _uart;
  volatile uint16_t _conn_handle = BLE_CONN_HANDLE_INVALID;
  volatile bool _secured = false;
  volatile bool _disconnected = false;
  volatile bool _pairing_allowed = true;

  uint8_t  _tx[TX_RING_BYTES];
  size_t   _tx_head = 0, _tx_count = 0;
  uint32_t _tx_retry_at = 0;
  uint32_t _tx_dropped = 0;
  uint32_t _rx_bytes = 0, _tx_bytes = 0;
};

#endif // NRF52_PLATFORM
