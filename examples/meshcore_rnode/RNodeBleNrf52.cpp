/*
 * RNodeBleNrf52.cpp - see RNodeBleNrf52.h.
 *
 * SPDX-License-Identifier: MIT
 */
#if defined(NRF52_PLATFORM)

#include "RNodeBleNrf52.h"

#include "ble_gap.h"
#include "ble_hci.h"

// Connection parameters, as MeshCore's own BLE interface uses them
// (units: interval 1.25 ms, timeout 10 ms).
#define RNODE_BLE_MIN_CONN_INTERVAL 12
#define RNODE_BLE_MAX_CONN_INTERVAL 24
#define RNODE_BLE_SLAVE_LATENCY     4
#define RNODE_BLE_CONN_SUP_TIMEOUT  200

static RNodeBle* s_instance = nullptr;

void RNodeBle::onConnect(uint16_t conn_handle) {
  if (!s_instance) return;
  s_instance->_conn_handle = conn_handle;
  s_instance->_secured = false;
}

void RNodeBle::onDisconnect(uint16_t conn_handle, uint8_t reason) {
  (void)reason;
  if (!s_instance || s_instance->_conn_handle != conn_handle) return;
  s_instance->_conn_handle = BLE_CONN_HANDLE_INVALID;
  s_instance->_secured = false;
  s_instance->_disconnected = true;
}

void RNodeBle::onSecured(uint16_t conn_handle) {
  if (!s_instance || s_instance->_conn_handle != conn_handle) return;
  // While pairing is closed only a phone with a stored bond may use the link.
  BLEConnection* conn = Bluefruit.Connection(conn_handle);
  if (!s_instance->_pairing_allowed && (conn == nullptr || !conn->bonded())) return;
  s_instance->_secured = true;
}

bool RNodeBle::onPairingPasskey(uint16_t conn_handle, uint8_t const passkey[6], bool match_request) {
  (void)conn_handle; (void)passkey; (void)match_request;
  return s_instance != nullptr && s_instance->_pairing_allowed;
}

void RNodeBle::onPairingComplete(uint16_t conn_handle, uint8_t auth_status) {
  if (auth_status == BLE_GAP_SEC_STATUS_SUCCESS) {
    if (s_instance == nullptr || s_instance->_pairing_allowed) return;
    // A new bond was made while pairing is closed. The stack offers no way
    // to refuse it up front, so undo it: forget the key and drop the link.
    // (RNode_Firmware handles its own pairing rule the same way.)
    BLEConnection* conn = Bluefruit.Connection(conn_handle);
    if (conn != nullptr) conn->removeBondKey();
    s_instance->_secured = false;
  }
  // Wrong passkey, aborted pairing, or pairing while closed: do not leave the link up.
  sd_ble_gap_disconnect(conn_handle, BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
}

void RNodeBle::begin(const char* dev_name, uint32_t passkey) {
  s_instance = this;

  char pin[8];
  snprintf(pin, sizeof(pin), "%06lu", (unsigned long)(passkey % 1000000UL));

  Bluefruit.autoConnLed(false);
  Bluefruit.configPrphBandwidth(BANDWIDTH_MAX);   // large ATT MTU: fewer notifications per packet
  Bluefruit.begin();

  ble_gap_conn_params_t ppcp;
  ppcp.min_conn_interval = RNODE_BLE_MIN_CONN_INTERVAL;
  ppcp.max_conn_interval = RNODE_BLE_MAX_CONN_INTERVAL;
  ppcp.slave_latency     = RNODE_BLE_SLAVE_LATENCY;
  ppcp.conn_sup_timeout  = RNODE_BLE_CONN_SUP_TIMEOUT;
  sd_ble_gap_ppcp_set(&ppcp);

  Bluefruit.setTxPower(BLE_TX_POWER);
  Bluefruit.setName(dev_name);

  // Passkey entry with MITM protection and bonding. "Just works" pairing
  // cannot open the UART: both characteristics require an authenticated link.
  Bluefruit.Security.setMITM(true);
  Bluefruit.Security.setPIN(pin);
  Bluefruit.Security.setIOCaps(true, false, false);          // display only
  Bluefruit.Security.setPairPasskeyCallback(onPairingPasskey);
  Bluefruit.Security.setPairCompleteCallback(onPairingComplete);
  Bluefruit.Security.setSecuredCallback(onSecured);

  Bluefruit.Periph.setConnectCallback(onConnect);
  Bluefruit.Periph.setDisconnectCallback(onDisconnect);

  _uart.setPermission(SECMODE_ENC_WITH_MITM, SECMODE_ENC_WITH_MITM);
  _uart.begin();

  // The apps look for the UART service in the advertisement and for a name
  // starting "RNode " in the scan response.
  Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);
  Bluefruit.Advertising.addTxPower();
  Bluefruit.Advertising.addService(_uart);
  Bluefruit.ScanResponse.addName();
  Bluefruit.Advertising.setInterval(32, 244);                // 20 ms fast, 152.5 ms slow
  Bluefruit.Advertising.setFastTimeout(30);
  Bluefruit.Advertising.restartOnDisconnect(true);
}

void RNodeBle::startAdvertising() {
  Bluefruit.Advertising.start(0);                            // 0 = advertise until connected
}

bool RNodeBle::takeDisconnect() {
  if (!_disconnected) return false;
  _disconnected = false;
  _tx_head = _tx_count = 0;                                  // nothing queued survives a disconnect
  _uart.flush();
  return true;
}

uint16_t RNodeBle::mtu() const {
  if (_conn_handle == BLE_CONN_HANDLE_INVALID) return 0;
  BLEConnection* conn = Bluefruit.Connection(_conn_handle);
  return conn ? conn->getMtu() : 0;
}

size_t RNodeBle::read(uint8_t* buf, size_t max) {
  if (!_secured) return 0;
  int avail = _uart.available();
  if (avail <= 0) return 0;
  if ((size_t)avail > max) avail = (int)max;
  int n = _uart.read(buf, (size_t)avail);
  if (n > 0) _rx_bytes += (uint32_t)n;
  return n > 0 ? (size_t)n : 0;
}

bool RNodeBle::write(const uint8_t* data, size_t len) {
  if (!_secured) return false;
  if (len > TX_RING_BYTES - _tx_count) { _tx_dropped++; return false; }
  size_t tail = (_tx_head + _tx_count) % TX_RING_BYTES;
  for (size_t i = 0; i < len; i++) {
    _tx[tail] = data[i];
    tail = (tail + 1) % TX_RING_BYTES;
  }
  _tx_count += len;
  return true;
}

void RNodeBle::loop() {
  if (_tx_count == 0 || !_secured) return;
  if (_tx_retry_at != 0 && (int32_t)(millis() - _tx_retry_at) < 0) return;

  uint16_t handle = _conn_handle;
  BLEConnection* conn = Bluefruit.Connection(handle);
  if (conn == nullptr || !conn->connected() || !_uart.notifyEnabled(handle)) return;

  // One notification per pass, never more than fits one: a notification is
  // sent whole or not at all, so the byte stream cannot be torn.
  uint8_t chunk[247];
  size_t max_chunk = conn->getMtu() - 3;
  if (max_chunk > sizeof(chunk)) max_chunk = sizeof(chunk);
  size_t n = (_tx_count < max_chunk) ? _tx_count : max_chunk;
  for (size_t i = 0; i < n; i++) chunk[i] = _tx[(_tx_head + i) % TX_RING_BYTES];

  if (_uart.write(handle, chunk, n) == n) {
    _tx_head = (_tx_head + n) % TX_RING_BYTES;
    _tx_count -= n;
    _tx_bytes += (uint32_t)n;
    _tx_retry_at = 0;
  } else {
    _tx_retry_at = millis() + 20;                            // SoftDevice buffers full: try again shortly
    if (_tx_retry_at == 0) _tx_retry_at = 1;
  }
}

#endif // NRF52_PLATFORM
