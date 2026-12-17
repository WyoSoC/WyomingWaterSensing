/* MS5803 driver: see MS5803.h. GPL v3 (derived from OpenOBS-328 / Luke Miller). */
#include "MS5803.h"

#define CMD_RESET    0x1E
#define CMD_ADC_READ 0x00
#define CMD_ADC_CONV 0x40
#define CMD_ADC_D1   0x00
#define CMD_ADC_D2   0x10
#define CMD_PROM     0xA0

static const uint64_t POW_2_33 = 8589934592ULL;
static const uint64_t POW_2_37 = 137438953472ULL;

MS5803::MS5803(uint8_t version, uint8_t address, uint16_t resolution)
    : version(version), address(address), resolution(resolution) {}

bool MS5803::command(uint8_t cmd) {
    WITH_LOCK(Wire) {
        Wire.beginTransmission(address);
        Wire.write(cmd);
        return Wire.endTransmission() == 0;
    }
    return false;
}

bool MS5803::begin() {
    if (!command(CMD_RESET)) return false;
    delay(10);

    for (int i = 0; i < 8; i++) {
        WITH_LOCK(Wire) {
            Wire.beginTransmission(address);
            Wire.write(CMD_PROM + i * 2);
            if (Wire.endTransmission() != 0) return false;
            if (Wire.requestFrom(address, (uint8_t)2) != 2) return false;
            uint8_t hi = Wire.read();
            uint8_t lo = Wire.read();
            C[i] = ((uint16_t)hi << 8) | lo;
        }
    }

    bool allZero = true;
    for (int i = 0; i < 8; i++) if (C[i] != 0) { allZero = false; break; }
    // The PROM's own 4-bit CRC lives in the low nibble of word 7.
    return !allZero && (C[7] & 0x0F) == crc4(C);
}

bool MS5803::readAdc(uint8_t cmd, uint32_t &out) {
    if (!command(CMD_ADC_CONV + cmd)) return false;
    // Conversion times from the datasheet: 0.6, 1.2, 2.3, 4.6, 9.1 ms.
    switch (cmd & 0x0F) {
        case 0x00: delay(1); break;
        case 0x02: delay(3); break;
        case 0x04: delay(4); break;
        case 0x06: delay(6); break;
        default:   delay(10); break;
    }
    WITH_LOCK(Wire) {
        Wire.beginTransmission(address);
        Wire.write(CMD_ADC_READ);
        if (Wire.endTransmission() != 0) return false;
        if (Wire.requestFrom(address, (uint8_t)3) != 3) return false;
        uint32_t b0 = Wire.read(), b1 = Wire.read(), b2 = Wire.read();
        out = (b0 << 16) | (b1 << 8) | b2;
    }
    return true;
}

bool MS5803::read() {
    uint8_t osr;
    switch (resolution) {
        case 256:  osr = 0x00; break;
        case 512:  osr = 0x02; break;
        case 1024: osr = 0x04; break;
        case 2048: osr = 0x06; break;
        default:   osr = 0x08; break;   // 4096
    }
    if (!readAdc(CMD_ADC_D1 + osr, rawD1)) return false;   // raw pressure
    if (!readAdc(CMD_ADC_D2 + osr, rawD2)) return false;   // raw temperature

    // First-order temperature (0.01 degC).
    int32_t dT = (int32_t)rawD2 - (int32_t)C[5] * 256;
    int32_t temp = 2000 + ((int64_t)dT * C[6]) / 8388608LL;

    // Second-order compensation (datasheet, per version), as in OpenOBS.
    int64_t T2 = 0, OFF2 = 0, SENS2 = 0;
    int64_t dt20 = (int64_t)(temp - 2000) * (temp - 2000);
    if (temp < 2000) {
        switch (version) {
            case 14: T2 = 3 * ((int64_t)dT * dT) / POW_2_33; OFF2 = 3 * dt20 / 2;  SENS2 = 5 * dt20 / 8; break;
            case 5:  T2 = 3 * ((int64_t)dT * dT) / POW_2_33; OFF2 = 3 * dt20 / 8;  SENS2 = 7 * dt20 / 8; break;
            case 2:  T2 = ((int64_t)dT * dT) / 2147483648LL; OFF2 = 61 * dt20 / 16; SENS2 = 2 * dt20;    break;
        }
    } else if (version == 14) {
        T2 = 7 * ((uint64_t)((int64_t)dT * dT)) / POW_2_37;
        OFF2 = dt20 / 16;
    }
    if (temp < -1500) {
        int64_t dt15 = (int64_t)(temp + 1500) * (temp + 1500);
        if (version == 14)     { OFF2 += 7 * dt15;  SENS2 += 4 * dt15; }
        else if (version == 2) { OFF2 += 20 * dt15; SENS2 += 12 * dt15; }
    }

    int64_t OFF, SENS;
    switch (version) {
        case 14: OFF = (int64_t)C[2] * 65536  + ((int64_t)C[4] * dT) / 128; SENS = (int64_t)C[1] * 32768  + ((int64_t)C[3] * dT) / 256; break;
        case 2:  OFF = (int64_t)C[2] * 131072 + ((int64_t)C[4] * dT) / 64;  SENS = (int64_t)C[1] * 65536  + ((int64_t)C[3] * dT) / 128; break;
        default: OFF = (int64_t)C[2] * 262144 + ((int64_t)C[4] * dT) / 32;  SENS = (int64_t)C[1] * 131072 + ((int64_t)C[3] * dT) / 128; break; // 5 bar
    }
    T = temp - (int32_t)T2;
    OFF -= OFF2;
    SENS -= SENS2;

    int64_t p = (((int64_t)rawD1 * SENS) / 2097152 - OFF) / 32768;
    P = (int32_t)(version == 14 ? p * 10 : p);   // 14 bar computes 0.1 mbar
    return true;
}

// CRC-4 from Measurement Specialties application note AN520.
uint8_t MS5803::crc4(const uint16_t prom[8]) {
    uint16_t n[8];
    memcpy(n, prom, sizeof(n));
    n[7] &= 0xFF00;
    uint16_t rem = 0;
    for (int cnt = 0; cnt < 16; cnt++) {
        rem ^= (cnt & 1) ? (n[cnt >> 1] & 0x00FF) : (n[cnt >> 1] >> 8);
        for (int bit = 8; bit > 0; bit--)
            rem = (rem & 0x8000) ? (rem << 1) ^ 0x3000 : (rem << 1);
    }
    return (rem >> 12) & 0x0F;
}
