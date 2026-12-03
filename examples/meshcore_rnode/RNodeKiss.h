/*
 * RNodeKiss.h - the host-facing side of a "MeshCore RNode".
 *
 * Speaks the RNode KISS command set to a Reticulum app (Columba, Sideband,
 * Ratspeak, Python RNS) so the app accepts the device as an RNode. It does
 * not drive a radio: the radio settings the app sends are stored and echoed
 * back, nothing more. The real radio runs MeshCore's own settings.
 *
 * Reference: markqvist/RNode_Firmware (RNode_Firmware.ino, Utilities.h,
 * Framing.h) and RNS/Interfaces/RNodeInterface.py. See SCOPING.md section 2.
 *
 * Pure logic. No Arduino, MeshCore or Reticulum dependencies. Host-testable:
 * ./scripts/run_rnode_host_tests.sh
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef MESHCORE_RNODE_KISS_H
#define MESHCORE_RNODE_KISS_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace MeshCoreRNode {

namespace Kiss {
static constexpr uint8_t FEND  = 0xC0;
static constexpr uint8_t FESC  = 0xDB;
static constexpr uint8_t TFEND = 0xDC;
static constexpr uint8_t TFESC = 0xDD;

static constexpr uint8_t CMD_DATA        = 0x00;
static constexpr uint8_t CMD_FREQUENCY   = 0x01;
static constexpr uint8_t CMD_BANDWIDTH   = 0x02;
static constexpr uint8_t CMD_TXPOWER     = 0x03;
static constexpr uint8_t CMD_SF          = 0x04;
static constexpr uint8_t CMD_CR          = 0x05;
static constexpr uint8_t CMD_RADIO_STATE = 0x06;
static constexpr uint8_t CMD_RADIO_LOCK  = 0x07;
static constexpr uint8_t CMD_DETECT      = 0x08;
static constexpr uint8_t CMD_LEAVE       = 0x0A;
static constexpr uint8_t CMD_ST_ALOCK    = 0x0B;
static constexpr uint8_t CMD_LT_ALOCK    = 0x0C;
static constexpr uint8_t CMD_READY       = 0x0F;
static constexpr uint8_t CMD_STAT_RSSI   = 0x23;
static constexpr uint8_t CMD_STAT_SNR    = 0x24;
static constexpr uint8_t CMD_STAT_BAT    = 0x27;
static constexpr uint8_t CMD_BOARD       = 0x47;
static constexpr uint8_t CMD_PLATFORM    = 0x48;
static constexpr uint8_t CMD_MCU         = 0x49;
static constexpr uint8_t CMD_FW_VERSION  = 0x50;
static constexpr uint8_t CMD_ROM_READ    = 0x51;

static constexpr uint8_t DETECT_REQ  = 0x73;
static constexpr uint8_t DETECT_RESP = 0x46;

static constexpr uint8_t RADIO_STATE_OFF = 0x00;
static constexpr uint8_t RADIO_STATE_ON  = 0x01;
static constexpr uint8_t RADIO_STATE_ASK = 0xFF;

static constexpr uint8_t PLATFORM_ESP32 = 0x80;
static constexpr uint8_t PLATFORM_NRF52 = 0x70;
static constexpr uint8_t MCU_ESP32      = 0x81;
static constexpr uint8_t MCU_NRF52      = 0x71;
} // namespace Kiss

// Largest packet the host side of the protocol accepts (RNodeInterface.HW_MTU,
// firmware MTU).
static constexpr size_t RNODE_HW_MTU = 508;

// Size of the EEPROM image real firmware dumps (ROM.h EEPROM_RESERVED). The
// info-lock byte sits at 0x9B; Ratspeak needs at least 0x9C bytes.
static constexpr size_t RNODE_EEPROM_SIZE   = 200;
static constexpr size_t RNODE_EEPROM_LOCK_AT = 0x9B;

class RNodeKiss {
public:
    struct Identity {
        // The hosts require firmware >= 1.52 and nothing newer. Report the
        // floor: this is not RNode firmware and should claim as little as works.
        uint8_t fw_major = 1;
        uint8_t fw_minor = 52;
        uint8_t platform = Kiss::PLATFORM_ESP32;
        uint8_t mcu      = Kiss::MCU_ESP32;
    };

    // What the app has told the "radio". Stored and echoed only.
    struct HostRadio {
        uint32_t frequency_hz = 0;
        uint32_t bandwidth_hz = 0;
        uint8_t  tx_power     = 0xFF;   // 0xFF = never set
        uint8_t  sf           = 0;
        uint8_t  cr           = 0;
        uint16_t st_alock     = 0;
        uint16_t lt_alock     = 0;
        bool     radio_on     = false;
    };

    RNodeKiss() {}
    explicit RNodeKiss(const Identity& id) : _id(id) {}

    // Feed bytes received from the app, in any chunking.
    //   replies : bytes to send back to the app are APPENDED here.
    //   packets : each complete Reticulum packet the app wants transmitted is
    //             APPENDED here (unescaped, without KISS framing).
    void feed(const uint8_t* data, size_t len,
              std::vector<uint8_t>& replies,
              std::vector<std::vector<uint8_t>>& packets);

    // Frame a received Reticulum packet for delivery to the app. Appends to out.
    static void frame_data(const uint8_t* pkt, size_t len, std::vector<uint8_t>& out);

    // Frame any command with an escaped payload. Appends to out.
    static void frame(uint8_t command, const uint8_t* payload, size_t len,
                      std::vector<uint8_t>& out);

    // Drop parser state and the stored host settings (call on BLE disconnect).
    void reset();

    const HostRadio& host_radio() const { return _radio; }
    bool detected()    const { return _detected; }     // app sent a valid DETECT
    bool radio_on()    const { return _radio.radio_on; }

    // Counters for the status screen / logs.
    uint32_t packets_from_app()   const { return _pkts; }
    uint32_t dropped_radio_off()  const { return _drop_off; }
    uint32_t dropped_oversize()   const { return _drop_big; }
    uint32_t ignored_commands()   const { return _ignored; }
    uint32_t malformed_commands() const { return _malformed; }

private:
    void dispatch(std::vector<uint8_t>& replies,
                  std::vector<std::vector<uint8_t>>& packets);
    void reply_u32(uint8_t cmd, uint32_t v, std::vector<uint8_t>& out);
    void reply_u16(uint8_t cmd, uint16_t v, std::vector<uint8_t>& out);
    void reply_u8(uint8_t cmd, uint8_t v, std::vector<uint8_t>& out);

    Identity  _id;
    HostRadio _radio;
    bool      _detected = false;

    // Deframer state.
    bool                 _in_frame    = false;
    bool                 _have_cmd    = false;
    bool                 _escape      = false;
    bool                 _overflow    = false;
    uint8_t              _cmd         = 0;
    std::vector<uint8_t> _buf;

    uint32_t _pkts = 0, _drop_off = 0, _drop_big = 0, _ignored = 0, _malformed = 0;
};

} // namespace MeshCoreRNode

#endif // MESHCORE_RNODE_KISS_H
