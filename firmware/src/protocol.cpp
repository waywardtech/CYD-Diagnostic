#include "protocol.h"

#include <ArduinoJson.h>
#include <math.h>
#include <string.h>

namespace {

// ArduinoJson returns a null variant for a missing key and for an explicit
// JSON null. Both mean "this host cannot measure it", which is NAN here.
float number(JsonVariantConst value) {
  if (value.isNull()) return NAN;
  if (!value.is<float>() && !value.is<int>() && !value.is<double>()) return NAN;
  return value.as<float>();
}

// NaN-aware maximum: max(NAN, x) must be x, not whichever the macro picks.
float maxOf(float a, float b) {
  if (isnan(a)) return b;
  if (isnan(b)) return a;
  return a > b ? a : b;
}

void applyHello(JsonObjectConst root, Context& target) {
  // A hello means a new host, or the same host after a reconnect. Either way
  // every sample, device row and check already held is now stale.
  resetContext(target);
  initialiseGroups(target);
  JsonObjectConst host = root["host"];
  HostInfo& info = target.host;
  setField(info.id, sizeof(info.id), host["id"] | "unknown");
  setField(info.name, sizeof(info.name), host["name"] | "UNKNOWN HOST");
  setField(info.os, sizeof(info.os), host["os"] | "");
  setField(info.model, sizeof(info.model), host["model"] | "");
  setField(info.vendor, sizeof(info.vendor), host["vendor"] | "");
  setField(info.cpu, sizeof(info.cpu), host["cpu_model"] | "");
  setField(info.chassis, sizeof(info.chassis), host["chassis"] | "");
  setField(info.firmware, sizeof(info.firmware), host["firmware"] | "");
  setField(info.arch, sizeof(info.arch), host["arch"] | "");
  setField(info.platform, sizeof(info.platform), host["platform"] | "");
  setField(info.virtualised, sizeof(info.virtualised), host["virtual"] | "");
  info.uptime = host["uptime_s"] | 0u;
  info.coresLogical = host["cpu_logical"] | -1;
  info.coresPhysical = host["cpu_physical"] | -1;
  info.memTotal = number(host["mem_total_b"]);
  info.privileged = host["privileged"] | false;
  info.valid = true;

  JsonArrayConst addresses = root["network"]["addresses"];
  if (!addresses.isNull() && addresses.size() > 0) {
    setField(info.address, sizeof(info.address), addresses[0] | "");
  } else {
    info.address[0] = '\0';
  }
  target.valid = true;
}

void applySnapshot(JsonObjectConst root, Context& target, bool recordHistory) {
  JsonObjectConst values = root["metrics"];
  Metrics& metrics = target.metrics;
  metrics.cpu = number(values["cpu_pct"]);
  metrics.memory = number(values["mem_pct"]);
  metrics.disk = number(values["disk_pct"]);
  metrics.temperature = number(values["cpu_temp_c"]);
  metrics.rx = number(values["net_rx_bps"]);
  metrics.tx = number(values["net_tx_bps"]);
  metrics.diskRead = number(values["disk_read_bps"]);
  metrics.diskWrite = number(values["disk_write_bps"]);
  metrics.battery = number(values["battery_pct"]);
  metrics.batteryPlugged = values["battery_plugged"] | false;
  metrics.swap = number(values["swap_pct"]);
  metrics.load = number(values["load_1m"]);
  metrics.freq = number(values["cpu_freq_mhz"]);
  metrics.memUsed = number(values["mem_used_b"]);
  metrics.memTotal = number(values["mem_total_b"]);
  metrics.diskUsed = number(values["disk_used_b"]);
  metrics.diskTotal = number(values["disk_total_b"]);
  metrics.processes = values["procs"] | -1;
  metrics.network = maxOf(metrics.rx, metrics.tx);
  metrics.diskIo = maxOf(metrics.diskRead, metrics.diskWrite);

  target.healthCount = 0;
  JsonArrayConst health = root["health"];
  for (JsonVariantConst entry : health) {
    if (target.healthCount >= 3) break;
    setField(target.health[target.healthCount], DETAIL_LEN, entry | "");
    if (target.health[target.healthCount][0] != '\0') ++target.healthCount;
  }

  if (!recordHistory) return;
  for (int i = 0; i < static_cast<int>(Metric::COUNT); ++i) {
    target.series[i].push(metricValue(metrics, static_cast<Metric>(i)));
  }
  target.valid = true;
}

void applyInventory(JsonObjectConst root, Context& target) {
  const char* key = root["group"] | "";
  DeviceGroup* group = findGroup(target, key);
  if (group == nullptr) return;  // a group this firmware does not know about

  uint32_t scan = root["scan"] | 0u;
  uint8_t page = root["page"] | 0;
  uint8_t pages = root["pages"] | 1;

  // A new scan id, or page zero arriving again, starts the group over. This is
  // what makes a reconnect mid-scan safe: stale rows never linger.
  if (group->scan != scan || page == 0) {
    group->count = 0;
    group->scan = scan;
    group->pagesSeen = 0;
    group->pagesExpected = pages;
  }
  group->overflow = root["overflow"] | 0;

  JsonArrayConst items = root["items"];
  for (JsonObjectConst item : items) {
    if (group->count >= MAX_DEVICES_PER_GROUP) {
      ++group->overflow;
      continue;
    }
    Device& device = group->items[group->count++];
    setField(device.name, sizeof(device.name), item["name"] | "?");
    setField(device.detail, sizeof(device.detail), item["detail"] | "");
    device.status = deviceStatusFrom(item["status"] | "");
  }
  ++group->pagesSeen;
  target.valid = true;
}

void applyDiagnostic(JsonObjectConst root, Context& target) {
  Diagnostics& diagnostics = target.diagnostics;
  uint32_t scan = root["scan"] | 0u;
  uint8_t page = root["page"] | 0;
  uint8_t pages = root["pages"] | 1;
  if (diagnostics.scan != scan || page == 0) {
    diagnostics.count = 0;
    diagnostics.scan = scan;
    diagnostics.pagesSeen = 0;
    diagnostics.pagesExpected = pages;
  }

  JsonObjectConst summary = root["summary"];
  if (!summary.isNull()) {
    setField(diagnostics.verdict, sizeof(diagnostics.verdict), summary["verdict"] | "");
    diagnostics.score = summary["score"] | -1;
    diagnostics.passed = summary["pass"] | 0;
    diagnostics.warned = summary["warn"] | 0;
    diagnostics.failed = summary["fail"] | 0;
    diagnostics.info = summary["info"] | 0;
    diagnostics.skipped = summary["skip"] | 0;
  }

  JsonArrayConst checks = root["checks"];
  for (JsonObjectConst entry : checks) {
    if (diagnostics.count >= MAX_CHECKS) break;
    Check& item = diagnostics.items[diagnostics.count++];
    setField(item.title, sizeof(item.title), entry["title"] | "?");
    setField(item.detail, sizeof(item.detail), entry["detail"] | "");
    setField(item.group, sizeof(item.group), entry["group"] | "");
    item.status = checkStatusFrom(entry["status"] | "info");
  }
  ++diagnostics.pagesSeen;
  diagnostics.valid = diagnostics.count > 0;
  target.valid = true;
}

void sendCommand(const char* name) {
  JsonDocument document;
  document["v"] = PROTOCOL_VERSION;
  document["cmd"] = name;
  serializeJson(document, Serial);
  Serial.println();
}

}  // namespace

RecordKind handleLine(const char* line, Context& target, bool recordHistory) {
  if (line == nullptr || line[0] != '{') return RecordKind::NONE;
  JsonDocument document;
  DeserializationError error = deserializeJson(document, line);
  if (error) {
    ++hostLink.parseErrors;
    return RecordKind::NONE;
  }
  JsonObjectConst root = document.as<JsonObjectConst>();
  const char* type = root["type"] | "";
  uint8_t version = root["v"] | 0;

  // Only a record from the attached host moves the link statistics; a capture
  // replayed from microSD must leave them alone.
  const bool fromHost = (&target == &live);
  if (version != 0 && fromHost) hostLink.protocolVersion = version;

  if (!strcmp(type, "hello")) {
    applyHello(root, target);
    if (fromHost) hostLink.lastHello = millis();
    return RecordKind::HELLO;
  }
  if (!strcmp(type, "snapshot")) {
    applySnapshot(root, target, recordHistory);
    if (fromHost) {
      hostLink.lastSnapshot = millis();
      ++hostLink.snapshots;
      hostLink.state = LinkState::LIVE;
    }
    return RecordKind::SNAPSHOT;
  }
  if (!strcmp(type, "inventory")) {
    applyInventory(root, target);
    return RecordKind::INVENTORY;
  }
  if (!strcmp(type, "inventory_summary")) {
    return RecordKind::INVENTORY_SUMMARY;
  }
  if (!strcmp(type, "diagnostic")) {
    applyDiagnostic(root, target);
    return RecordKind::DIAGNOSTIC;
  }
  if (!strcmp(type, "event")) {
    const char* kind = root["kind"] | "";
    noteEvent(root["group"] | "", root["name"] | "", !strcmp(kind, "attach"));
    return RecordKind::EVENT;
  }
  if (!strcmp(type, "ack")) return RecordKind::ACK;
  return RecordKind::NONE;
}

void requestHello() { sendCommand("hello"); }
void requestInventory() { sendCommand("inventory"); }
void requestDiagnostics() { sendCommand("diagnose"); }
void requestProcesses(bool on) {
  JsonDocument document;
  document["v"] = PROTOCOL_VERSION;
  document["cmd"] = "processes";
  document["on"] = on;
  serializeJson(document, Serial);
  Serial.println();
}

void requestSampleInterval(uint32_t seconds) {
  JsonDocument document;
  document["v"] = PROTOCOL_VERSION;
  document["cmd"] = "sample_interval";
  document["seconds"] = seconds;
  serializeJson(document, Serial);
  Serial.println();
}

void updateLinkState() {
  if (hostLink.snapshots == 0) {
    hostLink.state = LinkState::WAITING;
    return;
  }
  uint32_t since = millis() - hostLink.lastSnapshot;
  if (since > LINK_LOST_MS) hostLink.state = LinkState::LOST;
  else if (since > LINK_STALE_MS) hostLink.state = LinkState::STALE;
  else hostLink.state = LinkState::LIVE;
}
