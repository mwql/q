#pragma once
#include <Arduino.h>
#include <IPAddress.h>

namespace Hotspot {
bool active();
bool start(IPAddress dns, const String& password);
void stop();
String networkName();
}
