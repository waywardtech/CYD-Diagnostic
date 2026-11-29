// CYD System Inspector - firmware
//
// A USB-powered front panel for computers that have no screen of their own.
// The host runs a small read-only agent; this firmware renders its telemetry,
// its device inventory and its diagnostic sweep, logs every record to microSD,
// and identifies its own hardware and anything wired to its I2C header.
//
// Boards: ESP32-2432S028R (micro-USB, ILI9341). See config.h for the pinout.

#include <Arduino.h>

#include "config.h"
#include "display.h"
#include "lan.h"
#include "model.h"
#include "probe.h"
#include "protocol.h"
#include "selftest.h"
#include "state.h"
#include "storage.h"
#include "ui.h"
#include "wifi_portal.h"

CYDDisplay lcd;

// A burst of records coalesces into one repaint rather than one per record.
bool repaintPending = false;
uint32_t lastRepaintAt = 0;
uint32_t lastWireframeAt = 0;

namespace {

char lineBuffer[SERIAL_LINE_MAX];
size_t lineLength = 0;
bool lineOverflow = false;

uint32_t lastTouchAt = 0;
uint32_t lastValueRefresh = 0;
uint32_t lastHelloRequest = 0;
uint32_t lastFlushAt = 0;
// How many rows the current list view draws, used for hit testing and paging.
int currentListCount() {
  const Context& context = displayed();
  switch (view) {
    case View::DEVICE_GROUPS_VIEW: return populatedGroupCount(context);
    case View::DEVICE_LIST:
      if (selectedGroup < 0 || selectedGroup >= DEVICE_GROUPS) return 0;
      return context.groups[selectedGroup].count;
    case View::DIAGNOSTICS: {
      const Diagnostics& diagnostics = context.diagnostics;
      if (!uiProblemFilter()) return diagnostics.count;
      int count = 0;
      for (int i = 0; i < diagnostics.count; ++i) {
        CheckStatus status = diagnostics.items[i].status;
        if (status == CheckStatus::WARN || status == CheckStatus::FAIL) ++count;
      }
      return count;
    }
    case View::HISTORY: return sessionCount;
    case View::NETWORK: return lanCount();
    default: return 0;
  }
}

int currentRowHeight() {
  switch (view) {
    case View::DEVICE_LIST: return DEVICE_ROW_H;
    case View::DIAGNOSTICS: return CHECK_ROW_H;
    case View::NETWORK: return DEVICE_ROW_H;
    default: return ROW_H;
  }
}

// Maps a visible row in the groups list back to a Context::groups index.
int nthPopulatedGroup(const Context& context, int ordinal) {
  int seen = 0;
  for (int i = 0; i < DEVICE_GROUPS; ++i) {
    if (context.groups[i].count == 0) continue;
    if (seen == ordinal) return i;
    ++seen;
  }
  return -1;
}

void goTo(View next) {
  // An autobaud pass can leave the port at something other than 115200, and
  // the agent link only speaks at 115200. Leaving the probe puts it back.
  if (view == View::PROBE && next != View::PROBE) probeRestoreBaud();
  // The setup network is up only while someone is looking at the screen that
  // explains it, so it is never left running by accident.
  if (portalRunning() && next != View::INSTALL && next != View::SETTINGS) stopPortal();
  if (next == View::INSTALL && !portalRunning() && hostLink.state != LinkState::LIVE) {
    if (lanBusy()) lanCancel();  // the survey needs the Wi-Fi radio the network takes over
    startPortal();
  }
  view = next;
  uiResetScroll();
  uiRender();
}

void returnToLive() {
  reviewingHistory = false;
  releaseViewed();  // hand the replay buffer back to the heap
  goTo(View::DASHBOARD);
}

void handleDashboardTouch(int x, int y) {
  // The page indicator is a button, and it sits at the right of the same
  // row the probe prompt uses, so it is tested first.
  if (uiPagerHit(x, y)) {
    uiNextDashboardPage();
    uiRender();
    return;
  }
  // While the panel is offering the probe, the prompt line is a button.
  if (uiSetupOffered() && y >= SUBTITLE_Y - 4 && y < CONTENT_Y) {
    goTo(View::INSTALL);
    return;
  }
  int tile = uiTileHit(x, y);
  if (tile >= 0) {
    if (tile == uiSchematicSlotIndex()) {
      // A tap on a chart opens that chart, so a tap on the schematic opens
      // the schematic -- large, on its own screen.
      goTo(View::SCHEMATIC);
      return;
    }
    selectedMetric = uiTileMetric(tile);
    goTo(View::DETAIL);
    return;
  }
  int nav = uiNavHit(x, y);
  switch (nav) {
    case 0: goTo(View::DEVICE_GROUPS_VIEW); break;
    case 1: goTo(View::DIAGNOSTICS); break;
    case 2: goTo(View::SELF); break;
    case 3: goTo(View::MENU); break;
    default: break;
  }
}

void handleSchematicTouch(int x, int y) {
  if (uiNavHit(x, y) == 0) goTo(View::DASHBOARD);
}

void handleDetailTouch(int x, int y) {
  int nav = uiNavHit(x, y);
  if (nav < 0) return;
  constexpr int count = static_cast<int>(Metric::COUNT);
  int index = static_cast<int>(selectedMetric);
  switch (nav) {
    case 0: goTo(View::DASHBOARD); break;
    case 1:
      selectedMetric = static_cast<Metric>((index + count - 1) % count);
      uiRender();
      break;
    case 2:
      selectedMetric = static_cast<Metric>((index + 1) % count);
      uiRender();
      break;
    case 3:
      if (reviewingHistory) returnToLive();
      break;
    default: break;
  }
}

void handleListNav(int nav) {
  switch (nav) {
    case 1: uiScroll(-1, currentListCount(), currentRowHeight()); uiRender(); break;
    case 2: uiScroll(1, currentListCount(), currentRowHeight()); uiRender(); break;
    default: break;
  }
}

void handleDeviceGroupsTouch(int x, int y) {
  int nav = uiNavHit(x, y);
  if (nav == 0) { goTo(View::DASHBOARD); return; }
  if (nav == 3) { requestInventory(); return; }
  if (nav > 0) { handleListNav(nav); return; }
  int rows = uiRowsPerPage(ROW_H);
  int row = uiRowHit(y, uiListTop(), ROW_H, rows);
  if (row < 0) return;
  // uiRowHit is page-relative, so add the scroll position back in.
  int group = nthPopulatedGroup(displayed(), row + uiFirstVisibleRow());
  if (group < 0) return;
  selectedGroup = group;
  goTo(View::DEVICE_LIST);
}

void handleDeviceListTouch(int x, int y) {
  int nav = uiNavHit(x, y);
  if (nav == 0) { goTo(View::DEVICE_GROUPS_VIEW); return; }
  if (nav == 3) { requestInventory(); return; }
  handleListNav(nav);
}

void handleDiagnosticsTouch(int x, int y) {
  int nav = uiNavHit(x, y);
  if (nav == 0) { goTo(View::DASHBOARD); return; }
  if (nav == 3) { uiToggleProblemFilter(); uiRender(); return; }
  handleListNav(nav);
}

void handleSelfTouch(int x, int y) {
  int nav = uiNavHit(x, y);
  switch (nav) {
    case 0: goTo(View::DASHBOARD); break;
    case 1: scanI2C(); uiRender(); break;
    case 2: refreshSelfReport(); uiRender(); break;
    case 3: requestDiagnostics(); break;
    default: break;
  }
}

void handleHistoryTouch(int x, int y) {
  int nav = uiNavHit(x, y);
  if (nav == 0) { goTo(View::DASHBOARD); return; }
  if (nav == 3) { if (reviewingHistory) returnToLive(); return; }
  if (nav > 0) { handleListNav(nav); return; }
  int rows = uiRowsPerPage(ROW_H);
  int row = uiRowHit(y, uiListTop(), ROW_H, rows);
  if (row < 0) return;
  int index = row + uiFirstVisibleRow();
  if (index < 0 || index >= sessionCount) return;
  if (storageLoadSession(sessionFiles[index])) {
    reviewingHistory = true;
    goTo(View::DASHBOARD);
  }
}

void handleMenuTouch(int x, int y) {
  if (uiNavHit(x, y) == 0) { goTo(View::DASHBOARD); return; }
  int row = uiRowHit(y, uiListTop(), MENU_ROW_H, MENU_ROWS_SHOWN);
  // A row drawn as unavailable must not act when it is touched. The renderer
  // and this switch used to decide that separately, so a greyed row could
  // still navigate.
  if (row < 0 || !uiMenuRowEnabled(row)) return;
  switch (row) {
    case 0: requestInventory(); goTo(View::DEVICE_GROUPS_VIEW); break;
    case 1: requestDiagnostics(); goTo(View::DIAGNOSTICS); break;
    case 2: goTo(View::PROBE); break;
    case 3: goTo(View::NETWORK); break;  // looking is free; scanning waits for SCAN
    case 4: storageListSessions(); goTo(View::HISTORY); break;
    case 5: goTo(View::SETTINGS); break;
    case 6: goTo(View::EVENTS); break;
    case 7: if (reviewingHistory) returnToLive(); break;
    default: break;
  }
}

void handleProbeTouch(int x, int y) {
  int nav = uiNavHit(x, y);
  switch (nav) {
    case 0: goTo(View::DASHBOARD); break;
    case 1:
      // Blocking for about a second while the UART counts pulse widths, so
      // say what is happening rather than appearing to freeze.
      uiProbeBusy("SAMPLING LINE...");
      probeAutobaud();
      probeTick();
      uiRender();
      break;
    case 2:
      uiProbeBusy("POKING...");
      probePoke();
      probeTick();
      uiRender();
      break;
    case 3: {
      const char* saved = probeSave();
      uiProbeBusy(saved != nullptr ? saved : "NO MICROSD CARD");
      delay(900);
      uiRender();
      break;
    }
    default: break;
  }
}

void handleNetworkTouch(int x, int y) {
  int nav = uiNavHit(x, y);
  if (nav == 0) { goTo(View::MENU); return; }
  if (nav == 3) {
    // The survey only ever runs because this was pressed.
    if (lanBusy()) lanCancel(); else lanStart();
    uiRender();
    return;
  }
  if (nav > 0) { handleListNav(nav); return; }
  int rows = uiRowsPerPage(DEVICE_ROW_H);
  int row = uiRowHit(y, uiListTop(), DEVICE_ROW_H, rows);
  if (row < 0) return;
  int index = row + uiFirstVisibleRow();
  if (index < 0 || index >= lanCount()) return;
  lanSelected = index;
  view = View::NET_DEVICE;
  uiRender();
}

void handleNetDeviceTouch(int x, int y) {
  int nav = uiNavHit(x, y);
  int count = lanCount();
  switch (nav) {
    case 0: view = View::NETWORK; uiRender(); break;  // keeps the scroll position
    case 1: if (count > 0) { lanSelected = (lanSelected + count - 1) % count; uiRender(); } break;
    case 2: if (count > 0) { lanSelected = (lanSelected + 1) % count; uiRender(); } break;
    default: break;
  }
}

void handleSettingsTouch(int x, int y) {
  int nav = uiNavHit(x, y);
  switch (nav) {
    case 0: goTo(View::MENU); break;
    case 1: startHotspot(); uiRender(); break;  // the Wi-Fi form lives on the hotspot
    case 2: runResearch(displayed().host); uiRender(); break;
    case 3: goTo(View::INSTALL); break;
    default: break;
  }
}

void handleInstallTouch(int x, int y) {
  switch (uiNavHit(x, y)) {
    case 0: goTo(View::DASHBOARD); break;
    case 1:
      if (portalRunning()) {
        stopPortal();
      } else {
        if (lanBusy()) lanCancel();
        startPortal();
      }
      uiRender();
      break;
    case 2:
      if (portalMode() == PortalMode::HOTSPOT) {
        stopPortal();  // try the saved Wi-Fi again
        startPortal();
      } else {
        if (lanBusy()) lanCancel();
        startHotspot();  // so a different network can be chosen
      }
      uiRender();
      break;
    case 3: goTo(View::PROBE); break;
    default: break;
  }
}

void handleTouch() {
  if (millis() - lastTouchAt < TOUCH_DEBOUNCE_MS) return;
  uint16_t rawX = 0;
  uint16_t rawY = 0;
  if (!lcd.getTouch(&rawX, &rawY)) return;
  lastTouchAt = millis();
  int x = static_cast<int>(rawX);
  int y = static_cast<int>(rawY);

  switch (view) {
    case View::DASHBOARD: handleDashboardTouch(x, y); break;
    case View::DETAIL: handleDetailTouch(x, y); break;
    case View::SCHEMATIC: handleSchematicTouch(x, y); break;
    case View::DEVICE_GROUPS_VIEW: handleDeviceGroupsTouch(x, y); break;
    case View::DEVICE_LIST: handleDeviceListTouch(x, y); break;
    case View::DIAGNOSTICS: handleDiagnosticsTouch(x, y); break;
    case View::SELF: handleSelfTouch(x, y); break;
    case View::HISTORY: handleHistoryTouch(x, y); break;
    case View::MENU: handleMenuTouch(x, y); break;
    case View::EVENTS: if (uiNavHit(x, y) == 0) goTo(View::MENU); break;
    case View::SETTINGS: handleSettingsTouch(x, y); break;
    case View::NETWORK: handleNetworkTouch(x, y); break;
    case View::INSTALL: handleInstallTouch(x, y); break;
    case View::NET_DEVICE: handleNetDeviceTouch(x, y); break;
    case View::PROBE: handleProbeTouch(x, y); break;
    default: break;
  }
}

// A record arriving from the host is logged verbatim and then applied.
void consumeLine(const char* line) {
  ++hostLink.lines;
  probeLine(line, strlen(line));
  RecordKind kind = handleLine(line, live, true);
  if (kind == RecordKind::NONE) return;
  // Something spoke our protocol, so the probe has nothing left to identify.
  probeAgentSeen();

  if (kind == RecordKind::HELLO) {
    // handleLine() has already cleared the stale context for us.
    storageOpenSession(live.host.id);
    queueResearch(live.host);
    if (view == View::BOOT) {
      reviewingHistory = false;
      goTo(View::DASHBOARD);
    }
  }
  storageAppend(line);

  // A burst of records used to repaint once each, wiping the panel black
  // every time. Flag it instead and let loop() coalesce the burst into one
  // repaint at a fixed ceiling.
  if (kind == RecordKind::EVENT && view == View::EVENTS) repaintPending = true;
  if ((kind == RecordKind::INVENTORY && (view == View::DEVICE_GROUPS_VIEW || view == View::DEVICE_LIST)) ||
      (kind == RecordKind::DIAGNOSTIC && view == View::DIAGNOSTICS)) {
    repaintPending = true;
  }
}

void pumpSerial() {
  while (Serial.available() > 0) {
    int value = Serial.read();
    if (value < 0) break;
    ++hostLink.bytes;
    probeByte(static_cast<uint8_t>(value));
    char c = static_cast<char>(value);
    if (c == '\n') {
      lineBuffer[lineLength] = '\0';
      if (!lineOverflow && lineLength > 0) consumeLine(lineBuffer);
      if (lineOverflow) ++hostLink.parseErrors;
      lineLength = 0;
      lineOverflow = false;
      continue;
    }
    if (c == '\r') continue;
    if (lineLength + 1 >= SERIAL_LINE_MAX) {
      // Drop the whole line rather than feeding the parser a truncated object.
      lineOverflow = true;
      continue;
    }
    lineBuffer[lineLength++] = c;
  }
}

void requestHelloIfSilent() {
  if (live.host.valid || hostLink.snapshots > 0) return;
  if (millis() - lastHelloRequest < HELLO_RETRY_MS) return;
  lastHelloRequest = millis();
  requestHello();
}

}  // namespace

void setup() {
  // Before anything else: read the RTC no-init block while it still reflects
  // the reset we just came out of. This is what tells the port probe whether
  // a host opened the serial port, and it must happen before Serial.begin().
  probeBegin();

  // The RX buffer must be sized before the driver starts, and it needs to hold
  // a full 900-byte record plus whatever arrives while a repaint is in flight.
  Serial.setRxBufferSize(2048);
  Serial.begin(115200);

  resetContext(live);
  initialiseGroups(live);

  collectSelfReport();

  lcd.init();
  lcd.setRotation(1);
  lcd.setBrightness(220);
  uiBeginGraphics();
  uiBegin();

  uiBoot("display and touch", 20);
  selfReport.displayOk = true;

  uiBoot("microSD", 45);
  storageBegin();
  refreshSelfReport();
  storageListSessions();

  uiBoot(sdReady ? "logging to microSD" : "no microSD - logging off", 65);
  wifiBegin();

  uiBoot("waiting for host agent", 100);
  view = View::DASHBOARD;
  uiRender();
  requestHello();
}

void loop() {
  pumpSerial();
  wifiLoop();
  lanTick();
  handleTouch();
  updateLinkState();
  requestHelloIfSilent();
  probeTick();

  // Repaint moving values at a fixed ceiling rather than once per record, so a
  // fast agent cannot drive the panel faster than it can draw.
  uint32_t now = millis();
  if ((view == View::DASHBOARD || view == View::DETAIL) && now - lastValueRefresh >= REDRAW_MIN_MS) {
    lastValueRefresh = now;
    uiRefreshValues();
  }
  // The schematic turns on its own clock, faster than the readings move and
  // only ever touching its own tile.
  if (view == View::DASHBOARD && uiSchematicVisible() &&
      now - lastWireframeAt >= 90) {
    lastWireframeAt = now;
    uiRefreshWireframe();
  }
  if (view == View::SCHEMATIC && now - lastWireframeAt >= 90) {
    lastWireframeAt = now;
    uiAdvanceWireframe();
    uiRefreshSchematic();
  }
  // The probe screen is live too: byte counters and the capture window move
  // without any record arriving.
  if (view == View::PROBE && now - lastRepaintAt >= LIST_REDRAW_MIN_MS) {
    lastRepaintAt = now;
    uiRepaint();
  }
  // The survey screen follows the survey: the words under the header while it
  // runs, the list when a device is added or reclassified.
  if (view == View::NETWORK && now - lastRepaintAt >= LIST_REDRAW_MIN_MS) {
    lastRepaintAt = now;
    uiRefreshNetworkView();
  }
  // The setup screen follows a computer through joining and fetching. When an
  // agent first starts talking while the setup network is up, the job is done:
  // the network comes down and the screen says so.
  if (view == View::INSTALL) {
    static bool wasLive = false;
    const bool live = hostLink.state == LinkState::LIVE;
    if (live && !wasLive && portalRunning()) stopPortal();
    wasLive = live;
    if (now - lastRepaintAt >= LIST_REDRAW_MIN_MS) {
      lastRepaintAt = now;
      if (uiInstallNeedsRender()) uiRender();
      else uiRefreshInstallView();
    }
  }
  if (repaintPending && now - lastRepaintAt >= LIST_REDRAW_MIN_MS) {
    repaintPending = false;
    lastRepaintAt = now;
    uiRepaint();
  }
  if (now - lastFlushAt >= 30000) {
    lastFlushAt = now;
    storageFlush();
  }
}
