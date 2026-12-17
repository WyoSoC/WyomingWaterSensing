/* VCNL4010 proximity (IR backscatter) + ambient light sensor over I2C.
 *
 * Particle port of the Adafruit_VCNL4010 library (K. Townsend, BSD license)
 * with the OpenOBS-328 changes: read timeouts, ambient averaging and
 * continuous-mode control. Each I2C transaction holds the Wire lock.
 */
#pragma once
#include "Particle.h"

#define VCNL4010_ADDRESS     0x13
#define VCNL4010_READ_FAILED 0xFFFF   // returned when a reading times out

// Proximity measurement rate (measurements/s), register 0x82.
enum vcnl4010_freq : uint8_t {
    VCNL4010_1_95 = 0, VCNL4010_3_90625, VCNL4010_7_8125, VCNL4010_16_625,
    VCNL4010_31_25, VCNL4010_62_5, VCNL4010_125, VCNL4010_250
};

class VCNL4010 {
public:
    explicit VCNL4010(uint8_t address = VCNL4010_ADDRESS) : address(address) {}

    bool begin();                          // false if absent or wrong product ID
    uint8_t productId() const { return rev; }

    void setLEDcurrent(uint8_t units10mA); // 0..20 (x 10 mA)
    void setFrequency(vcnl4010_freq f);
    void setAmbientAveraging(uint8_t log2avg);   // 2^n conversions, n = 0..7
    void setAmbientContinuous(bool enable);

    uint16_t readProximity();              // raw counts, or VCNL4010_READ_FAILED
    uint16_t readAmbient();                // raw counts, or VCNL4010_READ_FAILED

private:
    uint16_t measure(uint8_t startCmd, uint8_t readyBit, uint8_t dataReg);
    bool write8(uint8_t reg, uint8_t value);
    uint8_t read8(uint8_t reg);
    uint16_t read16(uint8_t reg);

    uint8_t address;
    uint8_t rev = 0;
};
