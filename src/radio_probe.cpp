#include "radio_probe.h"
#include <SPI.h>

namespace {
// The display already claims VSPI on its own pins. Route HSPI to the SD slot.
SPIClass radioBus(HSPI);
constexpr int cs = 5;
uint8_t readRegister(uint8_t command) {
  digitalWrite(cs, LOW);
  delayMicroseconds(5);
  radioBus.transfer(command);
  const uint8_t value = radioBus.transfer(0xff);
  digitalWrite(cs, HIGH);
  return value;
}
}

String checkLedRadio(bool cc1101) {
  static bool started = false;
  if (!started) {
    pinMode(cs, OUTPUT);
    digitalWrite(cs, HIGH);
    radioBus.begin(18, 19, 23, cs);
    started = true;
  }
  radioBus.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE0));
  bool recognized;
  if (cc1101) {
    const auto part = readRegister(0xf0);
    const auto version = readRegister(0xf1);
    recognized = part == 0 && (version == 0x04 || version == 0x14);
  } else {
    const auto width = readRegister(0x03);
    const auto channel = readRegister(0x05);
    const auto status = readRegister(0x07);
    recognized = width >= 1 && width <= 3 && channel <= 125 && !(status & 0x80);
  }
  radioBus.endTransaction();
  String result = String(cc1101 ? "CC1101" : "NRF24") + (recognized ? " registers detected" : " not confirmed; check adapter");
  Serial.println(result);
  return result;
}
