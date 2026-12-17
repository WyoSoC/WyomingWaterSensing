/* MS5803 pressure/temperature sensor (2, 5 and 14 bar versions) over I2C.
 *
 * Particle port of the OpenOBS-328 MS5803 library (Ted Langhorst, 2023),
 * itself based on Luke Miller's library. Licensed under GPL v3.
 * Same integer math as the original; changes for Particle:
 *   - each I2C transaction holds the Wire lock (Device OS shares this bus
 *     with the Muon's PMIC and fuel gauge);
 *   - I2C errors are detected and reported instead of returning stale bytes.
 *
 * Units: pressureRaw() is in 0.01 mbar (= 1 Pa) for every version. This is
 * the same number the OpenOBS logger writes in its "pressure" column (the
 * original header calls it mbar, but it is 0.01 mbar).
 */
#pragma once
#include "Particle.h"

class MS5803 {
public:
    // version: 2, 5 or 14 (bar). address: 0x76 or 0x77.
    // resolution (oversampling): 256, 512, 1024, 2048 or 4096.
    MS5803(uint8_t version = 5, uint8_t address = 0x76, uint16_t resolution = 4096);

    // Reset, read the calibration PROM and check its CRC. False if absent or bad.
    bool begin();
    // Take one pressure + temperature reading. False on an I2C error.
    bool read();

    int32_t pressureRaw() const { return P; }          // 0.01 mbar (Pa)
    int32_t temperatureRaw() const { return T; }       // 0.01 degC
    double pressureMbar() const { return P / 100.0; }
    double temperatureC() const { return T / 100.0; }
    uint32_t d1() const { return rawD1; }
    uint32_t d2() const { return rawD2; }
    uint16_t coeff(int i) const { return C[i]; }

private:
    bool command(uint8_t cmd);
    bool readAdc(uint8_t osrCmd, uint32_t &out);
    static uint8_t crc4(const uint16_t prom[8]);

    uint8_t version, address;
    uint16_t resolution;
    uint16_t C[8] = {0};
    uint32_t rawD1 = 0, rawD2 = 0;
    int32_t P = 0, T = 0;
};
