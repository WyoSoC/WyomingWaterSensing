/* VCNL4010 driver: see VCNL4010.h. BSD (derived from Adafruit_VCNL4010 / OpenOBS-328). */
#include "VCNL4010.h"

#define REG_COMMAND    0x80
#define REG_PRODUCTID  0x81
#define REG_PROXRATE   0x82
#define REG_IRLED      0x83
#define REG_AMBIENTPAR 0x84
#define REG_AMBIENT    0x85
#define REG_PROXIMITY  0x87
#define REG_INTSTAT    0x8E

#define CMD_MEASURE_PROX    0x08
#define CMD_MEASURE_AMBIENT 0x10
#define PROX_READY          0x20
#define AMBIENT_READY       0x40

// An ambient reading in single mode takes ~100 ms; keep the limit well above.
#define READ_TIMEOUT_MS 250

bool VCNL4010::begin() {
    WITH_LOCK(Wire) {
        Wire.beginTransmission(address);
        if (Wire.endTransmission() != 0) return false;
    }
    rev = read8(REG_PRODUCTID);
    return (rev & 0xF0) == 0x20;
}

void VCNL4010::setLEDcurrent(uint8_t c) { write8(REG_IRLED, c > 20 ? 20 : c); }
void VCNL4010::setFrequency(vcnl4010_freq f) { write8(REG_PROXRATE, f); }

void VCNL4010::setAmbientAveraging(uint8_t n) {
    if (n > 7) n = 7;
    write8(REG_AMBIENTPAR, (read8(REG_AMBIENTPAR) & 0xF8) | n);
}

void VCNL4010::setAmbientContinuous(bool on) {
    write8(REG_AMBIENTPAR, (read8(REG_AMBIENTPAR) & 0x7F) | (on ? 0x80 : 0));
}

uint16_t VCNL4010::readProximity() { return measure(CMD_MEASURE_PROX, PROX_READY, REG_PROXIMITY); }
uint16_t VCNL4010::readAmbient()   { return measure(CMD_MEASURE_AMBIENT, AMBIENT_READY, REG_AMBIENT); }

uint16_t VCNL4010::measure(uint8_t startCmd, uint8_t readyBit, uint8_t dataReg) {
    // Clear the matching interrupt flag (as the Adafruit library does).
    write8(REG_INTSTAT, read8(REG_INTSTAT) & ~(readyBit == PROX_READY ? 0x80 : 0x40));
    write8(REG_COMMAND, startCmd);
    for (int waited = 0; waited < READ_TIMEOUT_MS; waited++) {
        if (read8(REG_COMMAND) & readyBit) return read16(dataReg);
        delay(1);
    }
    return VCNL4010_READ_FAILED;
}

bool VCNL4010::write8(uint8_t reg, uint8_t value) {
    WITH_LOCK(Wire) {
        Wire.beginTransmission(address);
        Wire.write(reg);
        Wire.write(value);
        return Wire.endTransmission() == 0;
    }
    return false;
}

uint8_t VCNL4010::read8(uint8_t reg) {
    WITH_LOCK(Wire) {
        Wire.beginTransmission(address);
        Wire.write(reg);
        Wire.endTransmission(false);            // repeated start
        if (Wire.requestFrom(address, (uint8_t)1) == 1) return Wire.read();
    }
    return 0;
}

uint16_t VCNL4010::read16(uint8_t reg) {
    WITH_LOCK(Wire) {
        Wire.beginTransmission(address);
        Wire.write(reg);
        Wire.endTransmission(false);
        if (Wire.requestFrom(address, (uint8_t)2) == 2) {
            uint16_t hi = Wire.read();
            return (hi << 8) | Wire.read();
        }
    }
    return VCNL4010_READ_FAILED;
}
