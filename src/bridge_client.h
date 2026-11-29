#pragma once

#include <Arduino.h>

namespace Bridge {

constexpr uint8_t kMaxDevices = 20;
enum class Action : uint8_t { List, Toggle, Test };

struct Device {
  String id;
  String name;
  String state;
  bool online = false;
};

struct Job {
  Job(Action action, const String& base, const String& key, const String& id)
      : action(action), base(base), key(key), id(id) {}

  Action action;
  String base;
  String key;
  String id;
  String message;
  bool ok = false;
  uint8_t count = 0;
  Device devices[kMaxDevices];
};

bool validBase(const String& base);
bool start(Action action, const String& base, const String& key, const String& id = "");
bool busy();
Job* takeResult();

} // namespace Bridge
