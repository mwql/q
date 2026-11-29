#include "bridge_client.h"
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <new>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

namespace Bridge {
namespace {

QueueHandle_t requests = nullptr;
QueueHandle_t responses = nullptr;
bool pending = false;

bool readDevice(JsonObjectConst item, Device& result) {
  const char* id = item["id"] | "";
  const char* state = item["state"] | "";
  if (!*id || !*state || strlen(id) > 110 || strlen(state) > 24) return false;
  for (const char* ch = id; *ch; ++ch) {
    if (!isAscii(*ch) || (!isalnum(*ch) && *ch != '_' && *ch != '-' && *ch != '.')) return false;
  }
  result.id = id;
  result.name = String(item["name"] | id).substring(0, 96);
  result.state = state;
  result.online = item["online"] | (strcmp(state, "unavailable") != 0 && strcmp(state, "unknown") != 0);
  return true;
}

void execute(Job& job) {
  if (WiFi.status() != WL_CONNECTED) {
    job.message = "Wi-Fi disconnected";
    return;
  }
  String path = "/api/v1/status";
  if (job.action == Action::List) path = "/api/v1/devices";
  if (job.action == Action::Toggle) path = "/api/v1/devices/" + job.id + "/toggle";

  WiFiClient connection;
  HTTPClient http;
  http.useHTTP10(true);
  http.setConnectTimeout(2500);
  http.setTimeout(10500);
  if (!http.begin(connection, job.base + path)) {
    job.message = "Invalid bridge address";
    return;
  }
  http.addHeader("Accept", "application/json");
  if (job.key.length()) http.addHeader("X-CYD-Key", job.key);
  int status;
  if (job.action == Action::Toggle) {
    http.addHeader("Content-Type", "application/json");
    status = http.POST("{}");
  } else {
    status = http.GET();
  }

  if (status != HTTP_CODE_OK) {
    if (status == 401) job.message = "Check the bridge access key";
    else if (status == 404) job.message = "Device or bridge route not found";
    else if (status == 409) job.message = "Device is busy or unavailable";
    else if (status == 502) job.message = "Device source is unavailable";
    else if (status < 0) job.message = "Bridge did not respond";
    else job.message = "Bridge error " + String(status);
    return;
  }
  if (http.getSize() > 12000) {
    job.message = "Bridge response is too large";
    return;
  }

  JsonDocument filter;
  filter["ok"] = true;
  filter["partial"] = true;
  filter["total"] = true;
  const char* fields[] = {"id", "name", "state", "online"};
  for (const char* field : fields) {
    filter[field] = true;
    filter["devices"][0][field] = true;
  }
  JsonDocument json;
  if (deserializeJson(json, http.getStream(), DeserializationOption::Filter(filter),
                      DeserializationOption::NestingLimit(8))) {
    job.message = "Invalid bridge response";
    return;
  }

  if (job.action == Action::List) {
    JsonArrayConst items = json["devices"].as<JsonArrayConst>();
    if (items.isNull()) {
      job.message = "Bridge did not return a device list";
      return;
    }
    for (JsonObjectConst item : items) {
      if (job.count >= kMaxDevices) break;
      if (readDevice(item, job.devices[job.count])) ++job.count;
    }
    job.ok = true;
    if (json["partial"] | false) job.message = "Some device sources are offline";
    else if (!job.count) job.message = "No supported devices found";
    else if ((json["total"] | 0) > job.count) job.message = "Showing first " + String(job.count) + " devices";
    else job.message = String(job.count) + " devices ready";
    return;
  }
  if (job.action == Action::Toggle) {
    // Older bridges return only the ID and state after a successful toggle.
    job.ok = readDevice(json.as<JsonObjectConst>(), job.devices[0]) && job.devices[0].id == job.id;
    job.message = job.ok ? "State received from bridge" : "Device state was not confirmed";
    return;
  }
  job.ok = json["ok"] | false;
  if (!job.ok) job.message = "Bridge did not confirm connectivity";
  else job.message = (json["partial"] | false) ? "Bridge online; some sources offline" : "Bridge and device sources online";
}

void run(void*) {
  Job* job;
  for (;;) {
    if (xQueueReceive(requests, &job, portMAX_DELAY) == pdTRUE) {
      execute(*job);
      xQueueSend(responses, &job, portMAX_DELAY);
    }
  }
}

bool init() {
  requests = xQueueCreate(1, sizeof(Job*));
  responses = xQueueCreate(1, sizeof(Job*));
  if (requests && responses && xTaskCreate(run, "bridge", 8192, nullptr, 1, nullptr) == pdPASS) return true;
  if (requests) vQueueDelete(requests);
  if (responses) vQueueDelete(responses);
  requests = nullptr;
  responses = nullptr;
  return false;
}

} // namespace

bool validBase(const String& base) {
  if (!base.startsWith("http://") || base.length() > 160) return false;
  const int slash = base.indexOf('/', 7);
  const String authority = slash < 0 ? base.substring(7) : base.substring(7, slash);
  const int colon = authority.indexOf(':');
  const String host = colon < 0 ? authority : authority.substring(0, colon);
  if (!host.length() || host.startsWith(".") || host.endsWith(".")) return false;
  for (size_t i = 0; i < host.length(); ++i) {
    const char c = host[i];
    if (!isAscii(c) || (!isalnum(c) && c != '.' && c != '-')) return false;
  }
  if (colon >= 0) {
    const String port = authority.substring(colon + 1);
    if (!port.length() || port.length() > 5) return false;
    for (size_t i = 0; i < port.length(); ++i) if (!isDigit(port[i])) return false;
    if (port.toInt() < 1 || port.toInt() > 65535) return false;
  }
  if (slash >= 0) {
    for (size_t i = slash; i < base.length(); ++i) {
      const char c = base[i];
      if (!isAscii(c) || (!isalnum(c) && c != '/' && c != '-' && c != '_' && c != '.')) return false;
    }
  }
  return true;
}

bool start(Action action, const String& base, const String& key, const String& id) {
  if (pending || (!requests && !init())) return false;
  Job* job = new (std::nothrow) Job(action, base, key, id);
  if (!job) return false;
  pending = xQueueSend(requests, &job, 0) == pdTRUE;
  if (!pending) delete job;
  return pending;
}

bool busy() { return pending; }

Job* takeResult() {
  Job* job = nullptr;
  if (pending && xQueueReceive(responses, &job, 0) == pdTRUE) pending = false;
  return job;
}

} // namespace Bridge
