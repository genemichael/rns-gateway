/*
 * RNodeBleEsp32.cpp - see RNodeBleEsp32.h.
 *
 * SPDX-License-Identifier: MIT
 */
#if defined(ESP32)

#include "RNodeBleEsp32.h"

#include <esp_gatts_api.h>

#define NUS_SERVICE_UUID "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define NUS_RX_UUID      "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"   // app writes
#define NUS_TX_UUID      "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"   // device notifies

#define ADV_RESTART_DELAY_MS 500

static RNodeBle* s_instance = nullptr;

void RNodeBle::gattsEvent(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                          esp_ble_gatts_cb_param_t* param) {
  (void)event; (void)param;
  if (s_instance != nullptr && gatts_if != ESP_GATT_IF_NONE) s_instance->_gatts_if = gatts_if;
}

void RNodeBle::begin(const char* dev_name, uint32_t passkey) {
  _passkey = passkey % 1000000UL;
  s_instance = this;

  BLEDevice::init(dev_name);
  BLEDevice::setCustomGattsHandler(gattsEvent);
  BLEDevice::setMTU(517);                              // large ATT MTU: fewer notifications per packet
  BLEDevice::setSecurityCallbacks(this);

  // Passkey entry with MITM protection and bonding; the device displays the
  // key. "Just works" cannot open the UART: both characteristics require an
  // authenticated, encrypted link.
  BLESecurity sec;
  sec.setStaticPIN(_passkey);                          // also sets IO capability "display only"
  sec.setAuthenticationMode(ESP_LE_AUTH_REQ_SC_MITM_BOND);

  _server = BLEDevice::createServer();
  _server->setCallbacks(this);

  BLEService* svc = _server->createService(NUS_SERVICE_UUID);

  _txChar = svc->createCharacteristic(NUS_TX_UUID, BLECharacteristic::PROPERTY_NOTIFY);
  _txChar->setAccessPermissions(ESP_GATT_PERM_READ_ENC_MITM);
  _cccd = new BLE2902();
  _cccd->setAccessPermissions(ESP_GATT_PERM_READ_ENC_MITM | ESP_GATT_PERM_WRITE_ENC_MITM);
  _txChar->addDescriptor(_cccd);

  BLECharacteristic* rx = svc->createCharacteristic(
      NUS_RX_UUID, BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  rx->setAccessPermissions(ESP_GATT_PERM_WRITE_ENC_MITM);
  rx->setCallbacks(this);

  svc->start();

  // Same layout as RNode_Firmware and the nRF52 build: the UART service in
  // the advertisement, the name in the scan response. Both apps look for the
  // service; Columba also wants a name starting "RNode ".
  BLEAdvertising* adv = BLEDevice::getAdvertising();
  BLEAdvertisementData advData;
  advData.setFlags(ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT);
  advData.setCompleteServices(BLEUUID(NUS_SERVICE_UUID));
  adv->setAdvertisementData(advData);

  BLEAdvertisementData scanData;
  scanData.setName(dev_name);
  adv->setScanResponseData(scanData);
  adv->setScanResponse(true);

  adv->setMinInterval(32);                             // 20 ms
  adv->setMaxInterval(244);                            // 152.5 ms
}

void RNodeBle::startAdvertising() {
  BLEDevice::startAdvertising();
}

// ── security ────────────────────────────────────────────────────────────────

uint32_t RNodeBle::onPassKeyRequest() { return _passkey; }
void RNodeBle::onPassKeyNotify(uint32_t pass_key) { (void)pass_key; }
bool RNodeBle::onSecurityRequest() { return true; }
bool RNodeBle::onConfirmPIN(uint32_t pass_key) { (void)pass_key; return true; }

void RNodeBle::onAuthenticationComplete(esp_ble_auth_cmpl_t cmpl) {
  if (cmpl.success) {
    _secured = true;
    return;
  }
  // Wrong passkey or aborted pairing: do not leave the link up.
  _secured = false;
  if (_server != nullptr && _conn_id != NO_CONN) _server->disconnect(_conn_id);
}

// ── connection ──────────────────────────────────────────────────────────────

void RNodeBle::onConnect(BLEServer* server, esp_ble_gatts_cb_param_t* param) {
  (void)server;
  _conn_id = param->connect.conn_id;
  _secured = false;
}

void RNodeBle::onDisconnect(BLEServer* server, esp_ble_gatts_cb_param_t* param) {
  (void)server;
  if (_conn_id != param->disconnect.conn_id) return;
  _conn_id = NO_CONN;
  _secured = false;
  _disconnected = true;
  // Bluedroid does not resume advertising on its own; loop() does it.
  uint32_t t = millis() + ADV_RESTART_DELAY_MS;
  _adv_restart_at = (t == 0) ? 1 : t;
}

bool RNodeBle::takeDisconnect() {
  if (!_disconnected) return false;
  _disconnected = false;
  _tx_head = _tx_count = 0;                            // nothing queued survives a disconnect
  _tx_retry_at = 0;
  portENTER_CRITICAL(&_rx_mux);
  _rx_head = _rx_count = 0;
  portEXIT_CRITICAL(&_rx_mux);
  return true;
}

// ── app -> device ───────────────────────────────────────────────────────────

void RNodeBle::onWrite(BLECharacteristic* c, esp_ble_gatts_cb_param_t* param) {
  (void)param;
  const uint8_t* data = c->getData();
  size_t len = c->getLength();
  if (data == nullptr || len == 0) return;

  portENTER_CRITICAL(&_rx_mux);
  if (len > RX_RING_BYTES - _rx_count) {
    _rx_dropped++;                                     // whole write or nothing: never tear a frame
  } else {
    size_t tail = (_rx_head + _rx_count) % RX_RING_BYTES;
    for (size_t i = 0; i < len; i++) {
      _rx[tail] = data[i];
      tail = (tail + 1) % RX_RING_BYTES;
    }
    _rx_count += len;
  }
  portEXIT_CRITICAL(&_rx_mux);
}

uint16_t RNodeBle::mtu() const {
  uint16_t conn = _conn_id;
  if (conn == NO_CONN || _server == nullptr) return 0;
  return _server->getPeerMTU(conn);
}

size_t RNodeBle::read(uint8_t* buf, size_t max) {
  if (!_secured) return 0;
  portENTER_CRITICAL(&_rx_mux);
  size_t n = (_rx_count < max) ? _rx_count : max;
  for (size_t i = 0; i < n; i++) buf[i] = _rx[(_rx_head + i) % RX_RING_BYTES];
  _rx_head = (_rx_head + n) % RX_RING_BYTES;
  _rx_count -= n;
  portEXIT_CRITICAL(&_rx_mux);
  _rx_bytes += (uint32_t)n;
  return n;
}

// ── device -> app ───────────────────────────────────────────────────────────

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
  uint32_t restart = _adv_restart_at;
  if (restart != 0 && (int32_t)(millis() - restart) >= 0) {
    _adv_restart_at = 0;
    BLEDevice::startAdvertising();
  }

  if (_tx_count == 0 || !_secured) return;
  if (_tx_retry_at != 0 && (int32_t)(millis() - _tx_retry_at) < 0) return;

  uint16_t conn = _conn_id;
  esp_gatt_if_t gif = _gatts_if;
  if (conn == NO_CONN || gif == ESP_GATT_IF_NONE || _cccd == nullptr || !_cccd->getNotifications()) return;

  // One notification per pass, never more than fits one. Sent straight to
  // Bluedroid rather than through BLECharacteristic::notify(), which hides
  // the result: a notification refused for congestion must be retried, or
  // the byte stream would be torn.
  uint8_t chunk[244];
  uint16_t mtu = _server->getPeerMTU(conn);
  size_t max_chunk = (mtu > 3) ? (size_t)(mtu - 3) : 20;
  if (max_chunk > sizeof(chunk)) max_chunk = sizeof(chunk);
  size_t n = (_tx_count < max_chunk) ? _tx_count : max_chunk;
  for (size_t i = 0; i < n; i++) chunk[i] = _tx[(_tx_head + i) % TX_RING_BYTES];

  esp_err_t rc = esp_ble_gatts_send_indicate(gif, conn, _txChar->getHandle(),
                                             (uint16_t)n, chunk, false);
  if (rc == ESP_OK) {
    _tx_head = (_tx_head + n) % TX_RING_BYTES;
    _tx_count -= n;
    _tx_bytes += (uint32_t)n;
    _tx_retry_at = 0;
  } else {
    _tx_retry_at = millis() + 20;                      // stack buffers full: try again shortly
    if (_tx_retry_at == 0) _tx_retry_at = 1;
  }
}

#endif // ESP32
