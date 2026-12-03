/*
 * RNodeScreen.h - the MeshCore RNode's status display, for boards that have one.
 *
 * Modelled on the gateway's StatusScreen (examples/rns_gateway/StatusScreen.h).
 * Every MeshCore display driver presents a 128x64 canvas: the Heltec V4's
 * monochrome OLED natively, the T096's 160x80 colour TFT scaled. So one layout
 * serves both; the colours below show on the TFT and are plain "on" on the OLED.
 *
 * Pages, cycled by a click:
 *   1  STATUS  Bluetooth name, pairing PIN or app state, the real radio
 *              settings, peers and queue, packets each way, last drop
 *   2  PEERS   tunnel peers: R (routes) or E (endpoint), name, last heard
 *   3  TUNNEL  unicast and fallbacks, routes, binds, queue, airtime
 *   4  POLICY  what the size policy dropped, by reason
 *   5  BLE     the Bluetooth link: state, MTU, bytes each way, drops
 *
 * Button: a click wakes a dark display (on the page left) or, when lit, goes
 * to the next page. A hold of a second turns the display off at once.
 * The display sleeps after RNODE_DISPLAY_TIMEOUT_S without a press; 0 keeps
 * it on. A phone connecting without a bond (pairing) wakes it on STATUS, so
 * the PIN is on screen when the phone asks for it.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <Arduino.h>
#include <helpers/ui/DisplayDriver.h>
#include <helpers/ui/MomentaryButton.h>

#include "RNodeKiss.h"
#include "SizePolicy.h"
#include "TunnelEngine.h"

#ifndef RNODE_DISPLAY_TIMEOUT_S
  #define RNODE_DISPLAY_TIMEOUT_S 60
#endif

template <class BLE_T>
class RNodeScreen {
public:
  struct Sources {
    MeshCoreRNode::TunnelEngine* engine = nullptr;
    MeshCoreRNode::SizePolicy*   policy = nullptr;
    MeshCoreRNode::RNodeKiss*    kiss   = nullptr;
    BLE_T*                       ble    = nullptr;
    mesh::MainBoard*             board  = nullptr;
    const char* ble_name = "";
    uint32_t    passkey  = 0;
    bool        channel_joined = false;
    bool        flood = true;
    float freq = 0, bw = 0;
    int   sf = 0;
  };

  RNodeScreen(DisplayDriver& disp, MomentaryButton& btn) : _disp(disp), _btn(btn) {}

  void begin(const Sources& src) {
    _src = src;
    _disp.turnOn();
    _wake_at = millis();
    _dirty = true;
  }

  void loop(uint32_t now) {
    int ev = _btn.check();
    if (ev == BUTTON_EVENT_CLICK) {
      if (_disp.isOn()) _page = (_page + 1) % PAGES;
      else              _disp.turnOn();
      _wake_at = now;
      _dirty = true;
    } else if (ev == BUTTON_EVENT_LONG_PRESS) {
      if (_disp.isOn()) _disp.turnOff();
      else { _disp.turnOn(); _wake_at = now; _dirty = true; }
    }

    // A phone on the link that is not secured yet is pairing: show the PIN.
    bool pairing = _src.ble && _src.ble->linked() && !_src.ble->connected();
    if (pairing && !_was_pairing) {
      _page = 0;
      if (!_disp.isOn()) _disp.turnOn();
      _wake_at = now;
      _dirty = true;
    }
    _was_pairing = pairing;

    if (RNODE_DISPLAY_TIMEOUT_S != 0 && _disp.isOn() && !pairing &&
        (uint32_t)(now - _wake_at) > (uint32_t)RNODE_DISPLAY_TIMEOUT_S * 1000UL) {
      _disp.turnOff();
      return;
    }
    if (!_disp.isOn()) return;

    if (_dirty || (uint32_t)(now - _last_draw) >= 1000) {
      _last_draw = now;
      _dirty = false;
      draw(now);
    }
  }

private:
  static const int PAGES = 5;

  void draw(uint32_t now) {
    _disp.startFrame();
    _disp.setTextSize(1);
    switch (_page) {
      case 0:  drawStatus(); break;
      case 1:  drawPeers(now); break;
      case 2:  drawTunnel(); break;
      case 3:  drawPolicy(); break;
      default: drawBle(); break;
    }
    _disp.endFrame();
  }

  void line(int row, const char* text, ColorVal c) {
    _disp.setColor(c);
    _disp.setCursor(0, 14 + row * 10);
    _disp.print(text);
  }
  void line(int row, const char* text) { line(row, text, UIColor::primary_txt); }

  // Title left, page number and battery right, rule underneath.
  void header(const char* title) {
    _disp.setColor(UIColor::title_txt);
    _disp.setCursor(0, 0);
    _disp.print(title);

    char right[16];
    uint16_t mv = _src.board ? _src.board->getBattMilliVolts() : 0;
    if (mv > 500) {
      int pct = (int)(((int32_t)mv - 3300) * 100 / (4200 - 3300));
      if (pct < 0) pct = 0;
      if (pct > 100) pct = 100;
      snprintf(right, sizeof(right), "%d/%d %d%%", _page + 1, PAGES, pct);
    } else {
      snprintf(right, sizeof(right), "%d/%d USB", _page + 1, PAGES);
    }
    _disp.drawTextRightAlign(128, 0, right);
    _disp.fillRect(0, 10, 128, 1);
  }

  void drawStatus() {
    header(_src.ble_name);
    char t[32];
    MeshCoreRNode::TunnelEngine* e = _src.engine;

    // Who is attached. The passkey is shown only while nobody is.
    if (_src.ble && _src.ble->connected()) {
      if (_src.kiss && _src.kiss->radio_on()) line(0, "App online", UIColor::title_txt);
      else                                    line(0, "App connected");
    } else {
      snprintf(t, sizeof(t), "Pair PIN %06lu", (unsigned long)_src.passkey);
      line(0, t);
    }

    // The REAL radio settings. The app is told whatever it asked for.
    snprintf(t, sizeof(t), "%.3f SF%d BW%.1f", (double)_src.freq, _src.sf, (double)_src.bw);
    line(1, t);

    if (!_src.channel_joined || e == nullptr) {
      line(2, "NO CHANNEL KEY", UIColor::warning_txt);
    } else {
      snprintf(t, sizeof(t), "peers %u  q %u", (unsigned)e->peer_count(), (unsigned)e->outq_depth());
      line(2, t);
      snprintf(t, sizeof(t), "tx %lu rx %lu", (unsigned long)e->tx_packets(), (unsigned long)e->rx_packets());
      line(3, t);
    }

    // The only feedback a dropped packet ever gets.
    MeshCoreRNode::SizePolicy* p = _src.policy;
    if (p == nullptr || p->dropped_total() == 0) {
      line(4, "no drops");
    } else {
      snprintf(t, sizeof(t), "drop %lu: %s", (unsigned long)p->dropped_total(),
               MeshCoreRNode::SizePolicy::reason_text(p->last_drop()));
      line(4, t, UIColor::warning_txt);
    }
  }

  void drawPeers(uint32_t now) {
    header("PEERS");
    MeshCoreRNode::TunnelEngine* e = _src.engine;
    if (e == nullptr || e->peer_count() == 0) {
      line(1, "(none bound yet)");
      return;
    }
    for (size_t i = 0; i < 5; i++) {
      char name[13]; bool rt; uint32_t seen;
      if (!e->peer_info(i, name, sizeof(name), rt, seen)) break;
      uint32_t age_s = (uint32_t)(now - seen) / 1000;
      char t[32];
      if (age_s < 90)        snprintf(t, sizeof(t), "%c %-12s %lus", rt ? 'R' : 'E', name, (unsigned long)age_s);
      else if (age_s < 5400) snprintf(t, sizeof(t), "%c %-12s %lum", rt ? 'R' : 'E', name, (unsigned long)(age_s / 60));
      else                   snprintf(t, sizeof(t), "%c %-12s %luh", rt ? 'R' : 'E', name, (unsigned long)(age_s / 3600));
      line((int)i, t);
    }
  }

  void drawTunnel() {
    header("TUNNEL");
    MeshCoreRNode::TunnelEngine* e = _src.engine;
    if (e == nullptr) return;
    char t[32];
    snprintf(t, sizeof(t), "DIRECT %lu FALLB %lu",
             (unsigned long)e->direct_tx(), (unsigned long)e->direct_fallbacks());
    line(0, t);
    snprintf(t, sizeof(t), "ROUTES %u BIND %lu/%lu", (unsigned)e->route_count(),
             (unsigned long)e->bind_tx(), (unsigned long)e->bind_rx());
    line(1, t);
    snprintf(t, sizeof(t), "OUTQ %u ASM %u RXDR %lu", (unsigned)e->outq_depth(),
             (unsigned)e->assembly_count(), (unsigned long)e->rx_dropped());
    line(2, t);
    snprintf(t, sizeof(t), "AIR %luk/h SHED %lu",
             (unsigned long)(e->air_bytes_hour() / 1024), (unsigned long)e->air_shed());
    line(3, t, e->air_shed() ? UIColor::warning_txt : UIColor::primary_txt);
    snprintf(t, sizeof(t), "%s  total %luk", _src.flood ? "FLOOD" : "0HOP",
             (unsigned long)(e->air_bytes_total() / 1024));
    line(4, t);
  }

  void drawPolicy() {
    header("POLICY");
    MeshCoreRNode::SizePolicy* p = _src.policy;
    if (p == nullptr) return;
    using SP = MeshCoreRNode::SizePolicy;
    char t[32];
    snprintf(t, sizeof(t), "PATHREQ %lu  PRESP %lu",
             (unsigned long)p->dropped(SP::WHY_PATH_REQ), (unsigned long)p->path_responses_allowed());
    line(0, t, p->dropped(SP::WHY_PATH_REQ) ? UIColor::warning_txt : UIColor::primary_txt);
    snprintf(t, sizeof(t), "ANN dest %lu hour %lu",
             (unsigned long)p->dropped(SP::WHY_ANNOUNCE_DEST), (unsigned long)p->dropped(SP::WHY_ANNOUNCE_HOUR));
    line(1, t);
    snprintf(t, sizeof(t), "RESOURCE %lu LINK %lu",
             (unsigned long)p->dropped(SP::WHY_RESOURCE), (unsigned long)p->dropped(SP::WHY_LINK_BUDGET));
    line(2, t);
    unsigned long other = p->dropped(SP::WHY_RUNT) + p->dropped(SP::WHY_OVERSIZE) +
                          p->dropped(SP::WHY_IFAC) + p->dropped(SP::WHY_GROUP);
    snprintf(t, sizeof(t), "OTHER %lu  LINKS %u", other, (unsigned)p->link_count());
    line(3, t);
    if (p->dropped_total() == 0) line(4, "last: none");
    else {
      snprintf(t, sizeof(t), "last: %s", SP::reason_text(p->last_drop()));
      line(4, t, UIColor::warning_txt);
    }
  }

  void drawBle() {
    header("BLE");
    BLE_T* b = _src.ble;
    if (b == nullptr) return;
    char t[32];
    if (b->connected())   line(0, "secured", UIColor::title_txt);
    else if (b->linked()) line(0, "linked, pairing");
    else                  line(0, "advertising");
    snprintf(t, sizeof(t), "MTU %u  KISS %s", (unsigned)b->mtu(),
             (_src.kiss && _src.kiss->radio_on()) ? "on" : "off");
    line(1, t);
    snprintf(t, sizeof(t), "RX %luB", (unsigned long)b->rxBytes());
    line(2, t);
    snprintf(t, sizeof(t), "TX %luB", (unsigned long)b->txBytes());
    line(3, t);
#if defined(ESP32)
    snprintf(t, sizeof(t), "DROP tx %lu rx %lu", (unsigned long)b->txDropped(), (unsigned long)b->rxDropped());
    line(4, t, (b->txDropped() || b->rxDropped()) ? UIColor::warning_txt : UIColor::primary_txt);
#else
    snprintf(t, sizeof(t), "DROP tx %lu", (unsigned long)b->txDropped());
    line(4, t, b->txDropped() ? UIColor::warning_txt : UIColor::primary_txt);
#endif
  }

  DisplayDriver&   _disp;
  MomentaryButton& _btn;
  Sources  _src;
  int      _page = 0;
  bool     _dirty = true;
  bool     _was_pairing = false;
  uint32_t _wake_at = 0;
  uint32_t _last_draw = 0;
};
