/*
 * RNodeKiss.cpp - see RNodeKiss.h.
 *
 * SPDX-License-Identifier: MIT
 */
#include "RNodeKiss.h"

namespace MeshCoreRNode {

using namespace Kiss;

namespace {

void put_escaped(uint8_t b, std::vector<uint8_t>& out) {
    if (b == FEND)      { out.push_back(FESC); out.push_back(TFEND); }
    else if (b == FESC) { out.push_back(FESC); out.push_back(TFESC); }
    else                { out.push_back(b); }
}

} // namespace

void RNodeKiss::frame(uint8_t command, const uint8_t* payload, size_t len,
                      std::vector<uint8_t>& out) {
    out.reserve(out.size() + len + 3);
    out.push_back(FEND);
    out.push_back(command);
    for (size_t i = 0; i < len; ++i) put_escaped(payload[i], out);
    out.push_back(FEND);
}

void RNodeKiss::frame_data(const uint8_t* pkt, size_t len, std::vector<uint8_t>& out) {
    frame(CMD_DATA, pkt, len, out);
}

void RNodeKiss::reply_u32(uint8_t cmd, uint32_t v, std::vector<uint8_t>& out) {
    const uint8_t b[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    frame(cmd, b, 4, out);
}

void RNodeKiss::reply_u16(uint8_t cmd, uint16_t v, std::vector<uint8_t>& out) {
    const uint8_t b[2] = {(uint8_t)(v >> 8), (uint8_t)v};
    frame(cmd, b, 2, out);
}

void RNodeKiss::reply_u8(uint8_t cmd, uint8_t v, std::vector<uint8_t>& out) {
    frame(cmd, &v, 1, out);
}

void RNodeKiss::reset() {
    _radio    = HostRadio();
    _detected = false;
    _in_frame = _have_cmd = _escape = _overflow = false;
    _buf.clear();
}

void RNodeKiss::feed(const uint8_t* data, size_t len,
                     std::vector<uint8_t>& replies,
                     std::vector<std::vector<uint8_t>>& packets) {
    for (size_t i = 0; i < len; ++i) {
        uint8_t b = data[i];

        if (b == FEND) {
            // A FEND both closes the frame in progress and opens the next one:
            // Python RNS sends "FEND cmd data FEND cmd data FEND" with shared
            // delimiters, other hosts send FEND pairs. Both parse the same.
            if (_in_frame && _have_cmd) dispatch(replies, packets);
            _in_frame = true;
            _have_cmd = _escape = _overflow = false;
            _buf.clear();
            continue;
        }
        if (!_in_frame) continue;          // noise between frames

        if (!_have_cmd) {                  // first byte of a frame is the command
            _cmd = b;
            _have_cmd = true;
            continue;
        }

        if (b == FESC) { _escape = true; continue; }
        if (_escape) {
            if (b == TFEND)      b = FEND;
            else if (b == TFESC) b = FESC;
            _escape = false;
        }
        if (_buf.size() >= RNODE_HW_MTU) { _overflow = true; continue; }
        _buf.push_back(b);
    }
}

void RNodeKiss::dispatch(std::vector<uint8_t>& replies,
                         std::vector<std::vector<uint8_t>>& packets) {
    const size_t n = _buf.size();

    switch (_cmd) {
    case CMD_DATA:
        if (_overflow)        { _drop_big++; return; }
        if (n == 0)           return;
        if (!_radio.radio_on) { _drop_off++; return; }   // as a real RNode with its radio off
        _pkts++;
        packets.push_back(_buf);
        return;

    case CMD_FREQUENCY:
        if (n != 4) { _malformed++; return; }
        {
            uint32_t v = ((uint32_t)_buf[0] << 24) | ((uint32_t)_buf[1] << 16) |
                         ((uint32_t)_buf[2] << 8) | _buf[3];
            if (v != 0) _radio.frequency_hz = v;          // 0 = query
            reply_u32(CMD_FREQUENCY, _radio.frequency_hz, replies);
        }
        return;

    case CMD_BANDWIDTH:
        if (n != 4) { _malformed++; return; }
        {
            uint32_t v = ((uint32_t)_buf[0] << 24) | ((uint32_t)_buf[1] << 16) |
                         ((uint32_t)_buf[2] << 8) | _buf[3];
            if (v != 0) _radio.bandwidth_hz = v;
            reply_u32(CMD_BANDWIDTH, _radio.bandwidth_hz, replies);
        }
        return;

    case CMD_TXPOWER:
        if (n != 1) { _malformed++; return; }
        // Echoed exactly. Real firmware clamps to the PA ceiling and Python RNS
        // then refuses the interface on the mismatch; we have nothing to clamp to.
        if (_buf[0] != 0xFF) _radio.tx_power = _buf[0];
        reply_u8(CMD_TXPOWER, _radio.tx_power, replies);
        return;

    case CMD_SF:
        if (n != 1) { _malformed++; return; }
        if (_buf[0] != 0xFF) {
            uint8_t sf = _buf[0];
            if (sf < 5)  sf = 5;                          // same clamp as firmware
            if (sf > 12) sf = 12;
            _radio.sf = sf;
        }
        reply_u8(CMD_SF, _radio.sf, replies);
        return;

    case CMD_CR:
        if (n != 1) { _malformed++; return; }
        if (_buf[0] != 0xFF) {
            uint8_t cr = _buf[0];
            if (cr < 5) cr = 5;
            if (cr > 8) cr = 8;
            _radio.cr = cr;
        }
        reply_u8(CMD_CR, _radio.cr, replies);
        return;

    case CMD_RADIO_STATE:
        if (n != 1) { _malformed++; return; }
        if (_buf[0] == RADIO_STATE_ON)       _radio.radio_on = true;
        else if (_buf[0] == RADIO_STATE_OFF) _radio.radio_on = false;
        else if (_buf[0] != RADIO_STATE_ASK) { _malformed++; return; }
        reply_u8(CMD_RADIO_STATE, _radio.radio_on ? RADIO_STATE_ON : RADIO_STATE_OFF, replies);
        return;

    case CMD_ST_ALOCK:
        if (n != 2) { _malformed++; return; }
        _radio.st_alock = (uint16_t)(((uint16_t)_buf[0] << 8) | _buf[1]);
        reply_u16(CMD_ST_ALOCK, _radio.st_alock, replies);
        return;

    case CMD_LT_ALOCK:
        if (n != 2) { _malformed++; return; }
        _radio.lt_alock = (uint16_t)(((uint16_t)_buf[0] << 8) | _buf[1]);
        reply_u16(CMD_LT_ALOCK, _radio.lt_alock, replies);
        return;

    case CMD_DETECT:
        if (n == 1 && _buf[0] == DETECT_REQ) {
            _detected = true;
            reply_u8(CMD_DETECT, DETECT_RESP, replies);
        } else {
            _malformed++;
        }
        return;

    case CMD_FW_VERSION:
        {
            const uint8_t v[2] = {_id.fw_major, _id.fw_minor};
            frame(CMD_FW_VERSION, v, 2, replies);
        }
        return;

    case CMD_PLATFORM: reply_u8(CMD_PLATFORM, _id.platform, replies); return;
    case CMD_MCU:      reply_u8(CMD_MCU, _id.mcu, replies);           return;

    case CMD_READY:
        // Firmware answers a READY query with 0x01 when its queue has room.
        // Packets are handed straight to the caller, so there is always room.
        reply_u8(CMD_READY, 0x01, replies);
        return;

    case CMD_ROM_READ:
        {
            // An erased, unlocked EEPROM: no product, no model, no signature.
            // Ratspeak classifies this as "unprovisioned" and applies generic
            // limits; the Python hosts never ask. This device is not a
            // provisioned RNode and does not claim to be one.
            std::vector<uint8_t> rom(RNODE_EEPROM_SIZE, 0xFF);
            frame(CMD_ROM_READ, rom.data(), rom.size(), replies);
        }
        return;

    case CMD_LEAVE:
        // Host is detaching. Real firmware only resets its display state.
        return;

    default:
        // Display, framebuffer, EEPROM writes, firmware update, WiFi, Bluetooth
        // control, reset: none of it applies here. Never answered, never acted on.
        _ignored++;
        return;
    }
}

} // namespace MeshCoreRNode
