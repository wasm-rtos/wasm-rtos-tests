// SPI bytes held back and sent together (wasm-rtos-libraries decision 8), as a display library sends them:
// a command with DC low, its data with DC high, one byte at a time; a reply read at once, one read later.
#include <SPI.h>
#include <stdlib.h>

void setup() {
  Serial.begin(9600);
  pinMode(4, OUTPUT);  // DC
  pinMode(5, OUTPUT);  // CS
  digitalWrite(5, HIGH);
  SPI.begin();
  SPI.beginTransaction(SPISettings(8000000, MSBFIRST, SPI_MODE0));
  digitalWrite(5, LOW);
  digitalWrite(4, LOW);
  SPI.transfer(0x2C);
  digitalWrite(4, HIGH);
  for (int i = 0; i < 1500; ++i)
    SPI.transfer((uint8_t)i);
  auto kept = SPI.transfer(0x11);
  SPI.transfer(0x22);
  uint8_t now = SPI.transfer(0x33);
  uint8_t later = kept;
  digitalWrite(5, HIGH);
  SPI.endTransaction();
  Serial.print("replies 0x");
  Serial.print(now, HEX);
  Serial.print(" 0x");
  Serial.println(later, HEX);
  exit(0);
}

void loop() {}
