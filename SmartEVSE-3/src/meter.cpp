#include "main.h"

#include <meter.h>
#include <modbus.h>
#include "esp32.h"

extern unsigned long pow_10[10];
extern void CalcIsum(void);
extern void RecomputeSoC(void);
extern bool LocalTimeSet;
extern CapacityMode_t CapacityMode;

// Global pointer to the first interval in the sorted list
CapacityNode* first_interval = NULL;

#define ENDIANESS_LBF_LWF 0
#define ENDIANESS_LBF_HWF 1
#define ENDIANESS_HBF_LWF 2
#define ENDIANESS_HBF_HWF 3

// WARNING: ONLY ADD new meters to the END of this ARRAY. The row number is stored in the config of the user, if you change the order YOU WILL RUIN THE CONFIGS OF USERS !!!!!!!
struct EMstruct EMConfig[] = {
    /* DESC,      ENDIANNESS,      FCT, DATATYPE,            U_REG,DIV, I_REG,DIV, P_REG,DIV, E_REG_IMP,DIV, E_REG_EXP, DIV, TIMEOUT */
    {"Disabled",  ENDIANESS_LBF_LWF, 0, MB_DATATYPE_INT32,        0, 0,      0, 0,      0, 0,      0, 0,0     , 0, 150}, // First entry!
    {"Sensorbox", ENDIANESS_HBF_HWF, 4, MB_DATATYPE_FLOAT32, 0xFFFF, 0,      0, 0, 0xFFFF, 0, 0xFFFF, 0,0     , 0, 150}, // Sensorbox (Own routine for request/receive)
    {"Phoenix C", ENDIANESS_HBF_LWF, 4, MB_DATATYPE_INT32,      0x0, 1,    0xC, 3,   0x28, 1,   0x3E, 1,0     , 0, 150}, // PHOENIX CONTACT EEM-350-D-MCB (0,1V / mA / 0,1W / 0,1kWh) max read count 11
    {"Finder 7E", ENDIANESS_HBF_HWF, 4, MB_DATATYPE_FLOAT32, 0x1000, 0, 0x100E, 0, 0x1026, 0, 0x1106, 3,0x110E, 3, 150}, // Finder 7E.78.8.400.0212 (V / A / W / Wh) max read count 127
    {"Eastron3P", ENDIANESS_HBF_HWF, 4, MB_DATATYPE_FLOAT32,    0x0, 0,    0x6, 0,   0x34, 0,  0x48 , 0,0x4A  , 0, 150}, // Eastron SDM630 (V / A / W / kWh) max read count 80
    {"InvEastrn", ENDIANESS_HBF_HWF, 4, MB_DATATYPE_FLOAT32,    0x0, 0,    0x6, 0,   0x34, 0,  0x48 , 0,0x4A  , 0, 150}, // Since Eastron SDM series are bidirectional, sometimes they are connected upsidedown, so positive current becomes negative etc.; Eastron SDM630 (V / A / W / kWh) max read count 80
    {"ABB",       ENDIANESS_HBF_HWF, 3, MB_DATATYPE_INT32,   0x5B00, 1, 0x5B0C, 2, 0x5B14, 2, 0x5000, 2,0x5004, 2, 150}, // ABB B23 212-100 (0.1V / 0.01A / 0.01W / 0.01kWh) RS485 wiring reversed / max read count 125
    {"SolarEdge", ENDIANESS_HBF_HWF, 3, MB_DATATYPE_INT16,    40196, 0,  40191, 0,  40206, 0,  40234, 3, 40226, 3, 150}, // SolarEdge SunSpec (0.01V (16bit) / 0.1A (16bit) / 1W  (16bit) / 1 Wh (32bit))
    {"WAGO",      ENDIANESS_HBF_HWF, 3, MB_DATATYPE_FLOAT32, 0x5002, 0, 0x500C, 0, 0x5012,-3, 0x600C, 0,0x6018, 0, 150}, // WAGO 879-30x0 (V / A / kW / kWh)//TODO maar WAGO heeft ook totaal
    {"API",       ENDIANESS_HBF_HWF, 3, MB_DATATYPE_FLOAT32, 0x5002, 0, 0x500C, 0, 0x5012, 3, 0x6000, 0,0x6018, 0, 150}, // API
    {"Eastron1P", ENDIANESS_HBF_HWF, 4, MB_DATATYPE_FLOAT32,    0x0, 0,    0x6, 0,   0x0C, 0,  0x48 , 0,0x4A  , 0, 150}, // Eastron SDM630 (V / A / W / kWh) max read count 80
    {"Finder 7M", ENDIANESS_HBF_HWF, 4, MB_DATATYPE_FLOAT32,   2500, 0,   2516, 0,   2536, 0,   2638, 3,     0, 0, 150}, // Finder 7M.38.8.400.0212 (V / A / W / Wh) / Backlight 10173
    {"Sinotimer", ENDIANESS_HBF_HWF, 4, MB_DATATYPE_INT16,      0x0, 1,    0x3, 2,    0x8, 0, 0x0027, 2,0x0031, 2, 150}, // Sinotimer DTS6619 (0.1V (16bit) / 0.01A (16bit) / 1W  (16bit) / 1 Wh (32bit))
    {"Homewizrd", ENDIANESS_HBF_HWF, 0, MB_DATATYPE_INT16,        0, 0,      0, 0,      0, 0,      0, 0,     0, 0, 150}, // Homewizard network connected meters

    {"Schneider", ENDIANESS_HBF_HWF, 3, MB_DATATYPE_FLOAT32, 0x0BD3, 0, 0x0BB7, 0, 0x0BF3,-3, 0xB02B, 0,0xB02D, 0, 150}, // Schneider iEM3x5x series (V / A / kW / kWh) iEM3x50 counts only Energy Import, no Export
    {"Chint 3P",  ENDIANESS_HBF_HWF, 3, MB_DATATYPE_FLOAT32, 0x2000, 1, 0x200C, 3, 0x2012, 1, 0x101E, 0,0x1028, 0, 150}, // Chint DTSU666 (0.1V / mA / 0.1W / kWh)
    {"C.Gavazzi", ENDIANESS_HBF_LWF, 4, MB_DATATYPE_INT32,      0x0, 1,    0xC, 3,   0x28, 1,   0x34, 1,  0x4E, 1, 150}, // Carlo Gavazzi EM340 (0.1V / mA / 0.1W / 0.1kWh) 
    {"Chint 1P",  ENDIANESS_HBF_HWF, 3, MB_DATATYPE_FLOAT32, 0x2000, 1, 0x2002, 0, 0x2004,-3, 0x4000, 0,0x400A, 0, 150}, // Chint DDSU666 (0.1V / A / kW / kWh)
    {"IneproV1",  ENDIANESS_HBF_HWF, 3, MB_DATATYPE_FLOAT32, 0x2008, 0, 0x2068, 0, 0x2080,-3, 0x3020, 0,0x3040, 0, 500}, // Inepro PRO380-Mod V1.x firmware (V / A / kW / kWh) 8E1 / block read returns consecutive values
    {"Custom",    ENDIANESS_LBF_LWF, 4, MB_DATATYPE_INT32,        0, 0,      0, 0,      0, 0,      0, 0,     0, 0, 150}  // Last entry!
};
// WARNING: ONLY ADD new meters to the END of this ARRAY. The row number is stored in the config of the user, if you change the order YOU WILL RUIN THE CONFIGS OF USERS !!!!!!!

uint16_t EMConfigSize = sizeof(EMConfig);

struct Sensorbox SB2;

Meter::Meter(uint8_t type, uint8_t address, uint8_t timeout) {
    for (int x = 1; x < 3; x++) {
        Irms[x] = 0;
        Power[x] = 0;
    }
    DeviceHostName[0] = '\0';
    HostMenuSelection = 1;
    Type = type;
    Address = address;
    Imeasured = 0;
    Import_active_energy = 0;
    Export_active_energy = 0;
    Energy = 0;
    Timeout = timeout;
    EnergyCharged = 0;                                                  // kWh meter value energy charged. (Wh) (will reset if state changes from A->B)
    EnergyMeterStart = 0;                                               // kWh meter value is stored once EV is connected to EVSE (Wh)
    PowerMeasured = 0;                                                  // Measured Charge power in Watt by kWh meter
    ResetKwh = 2;                                                       // if set, reset EV kwh meter at state transition B->C
                                                                        // cleared when charging, reset to 1 when disconnected (state A)
}

/**
 * Combine Bytes received over modbus
 *
 * @param pointer to var
 * @param pointer to buf
 * @param uint8_t pos
 * @param uint8_t endianness:\n
 *        0: low byte first, low word first (little endian)\n
 *        1: low byte first, high word first\n
 *        2: high byte first, low word first\n
 *        3: high byte first, high word first (big endian)
 * @param MBDataType dataType: used to determine how many bytes should be combined
 */
void Meter::combineBytes(void *var, uint8_t *buf, uint8_t pos, uint8_t endianness, MBDataType dataType) {
    char *pBytes;
    pBytes = (char *)var;

    // ESP32 is little endian
    switch(endianness) {
        case ENDIANESS_LBF_LWF: // low byte first, low word first (little endian)
            *pBytes++ = (uint8_t)buf[pos + 0];
            *pBytes++ = (uint8_t)buf[pos + 1];
            if (dataType != MB_DATATYPE_INT16) {
                *pBytes++ = (uint8_t)buf[pos + 2];
                *pBytes   = (uint8_t)buf[pos + 3];
            }
            break;
        case ENDIANESS_LBF_HWF: // low byte first, high word first
            if (dataType != MB_DATATYPE_INT16) {
                *pBytes++ = (uint8_t)buf[pos + 2];
                *pBytes++ = (uint8_t)buf[pos + 3];
            }
            *pBytes++ = (uint8_t)buf[pos + 0];
            *pBytes   = (uint8_t)buf[pos + 1];
            break;
        case ENDIANESS_HBF_LWF: // high byte first, low word first
            *pBytes++ = (uint8_t)buf[pos + 1];
            *pBytes++ = (uint8_t)buf[pos + 0];
            if (dataType != MB_DATATYPE_INT16) {
                *pBytes++ = (uint8_t)buf[pos + 3];
                *pBytes   = (uint8_t)buf[pos + 2];
            }
            break;
        case ENDIANESS_HBF_HWF: // high byte first, high word first (big endian)
            if (dataType != MB_DATATYPE_INT16) {
                *pBytes++ = (uint8_t)buf[pos + 3];
                *pBytes++ = (uint8_t)buf[pos + 2];
            }
            *pBytes++ = (uint8_t)buf[pos + 1];
            *pBytes   = (uint8_t)buf[pos + 0];
            break;
        default:
            break;
    }
}

/**
 * Decode measurement value
 *
 * @param pointer to buf
 * @param uint8_t Count
 * @param signed char Divisor
 * @return signed int Measurement
 */

signed int Meter::decodeMeasurement(uint8_t *buf, uint8_t Count, signed char Divisor) {
    return decodeMeasurement(buf, Count, EMConfig[Type].Endianness, EMConfig[Type].DataType, Divisor);
}

signed int Meter::decodeMeasurement(uint8_t *buf, uint8_t Count, uint8_t Endianness, MBDataType dataType, signed char Divisor) {
    float dCombined;
    signed int lCombined;

    if (dataType == MB_DATATYPE_FLOAT32) {
        combineBytes(&dCombined, buf, Count * (dataType == MB_DATATYPE_INT16 ? 2u : 4u), Endianness, dataType);
        if (Divisor >= 0) {
            lCombined = (signed int)(dCombined / (signed int)pow_10[(unsigned)Divisor]);
        } else {
            lCombined = (signed int)(dCombined * (signed int)pow_10[(unsigned)-Divisor]);
        }
    } else {
        combineBytes(&lCombined, buf, Count * (dataType == MB_DATATYPE_INT16 ? 2u : 4u), Endianness, dataType);
        if (dataType == MB_DATATYPE_INT16) {
            lCombined = (signed int)((int16_t)lCombined); /* sign extend 16bit into 32bit */
        }
        if (Divisor >= 0) {
            lCombined = lCombined / (signed int)pow_10[(unsigned)Divisor];
        } else {
            lCombined = lCombined * (signed int)pow_10[(unsigned)-Divisor];
        }
    }

    return lCombined;
}

/**
 * Read current measurement from modbus
 *
 * @param pointer to buf
 * @param uint8_t Meter
 * @param pointer to Current (mA)
 * @return uint8_t error
 */
uint8_t Meter::receiveCurrentMeasurement(ModBus MB) {
    uint8_t *buf = MB.Data;
    uint8_t x, offset;
    int32_t var[3];

    switch(Type) {
        case EM_API:
            break;
        case EM_SENSORBOX:
        {
            // return immediately if the data contains no new P1 or CT measurement
            if (buf[3] == 0) return 0;  // error!!
            // determine if there is P1 data present, otherwise use CT data
            if (buf[3] & 0x80) offset = 4;                                      // P1 data present
            else offset = 7;                                                    // Use CTs
            // offset 16 is Smart meter P1 current
            for (x = 0; x < 3; x++) {
                // SmartEVSE works with Amps * 10
                var[x] = decodeMeasurement(buf, offset + x, EMConfig[Type].IDivisor - 3u);
                if (offset == 7) {
                    // When MaxMains is set to >100A, it's assumed 200A:50ma CT's are used.
                    if (getItemValue(MENU_MAINS) > 100) var[x] = var[x] * 2;                    // Multiply measured currents with 2
                    // very small negative currents are shown as zero.
                    if ((var[x] > -1) && (var[x] < 1)) var[x] = 0;
                }
            }
            // Store Sensorbox software version
            SB2.SoftwareVer = buf[0];
            // Make sure the version and datalength are correct before processing the data.
            // the version alone does not indicate that we have read the extended registers.
            if ((SB2.SoftwareVer == 1 || SB2.SoftwareVer == 3) && MB.DataLength == 64) {
                // Read Status, IP, AP Password from Sensorbox
                SB2.WiFiConnected = buf[40]>>1 & 1;
                SB2.WiFiAPSTA = buf[40]>>2 & 1;
                SB2.WIFImode = buf[41];
                _LOG_I("SB2 WiFiMode:%u\n",SB2.WIFImode);
                SB2.IP[0] = buf[48];
                SB2.IP[1] = buf[49];
                SB2.IP[2] = buf[50];
                SB2.IP[3] = buf[51];
                for (x = 0; x < 8; x++) {
                    SB2.APpassword[7-x] = buf[56 + x];
                }
                SB2.APpassword[8] = '\0';

                // On first read, sync local SB2_WIFImode to match Sensorbox
                // After that, allow sending changes from LCD menu
                if (!SB2.WIFImodeSynced) {
                    SB2.WIFImodeSynced = 1;
                    if (SB2.WIFImode != SB2_WIFImode) {
                        SB2_WIFImode = SB2.WIFImode;
                        shadowPrefs.markUChar("SB2WIFImode", &SB2_WIFImode);
                    }
                }

                if (SB2_WIFImode == 2 && SB2.WiFiConnected && !SubMenu) {
                    SB2_WIFImode = 1;                                       // Portal active and connected? Switch back to Enabled.
                    shadowPrefs.markUChar("SB2WIFImode", &SB2_WIFImode);
                    LCDNav = 0;
                }

                // Send new mode to Sensorbox 2 when mode differs from local SB2_WiFimode
                // for mode "SetupWifi" only send mode when -not- in Submenu.
                if ( (SB2.WIFImode != SB2_WIFImode) && (SB2_WIFImode != 2 || !SubMenu) ) {
                    _LOG_I("New SB2 mode:%u\n", SB2_WIFImode);
                    ModbusWriteSingleRequest(0x0A, 0x801, SB2_WIFImode);        // Send new WiFi mode to Sensorbox
                }
            }

            // Set Sensorbox 2 to 3/4 Wire configuration (and phase Rotation) (v2.16)
            bool localGridActive = (buf[1] >= 0x10 && offset == 7);
            GridActive = localGridActive;                                       // Enable the GRID menu option
            if (localGridActive && (buf[1] & 0x3) != (Grid << 1) && (LoadBl < 2)) ModbusWriteSingleRequest(0x0A, 0x800, Grid << 1);
            break;
        }
        case EM_SOLAREDGE:
        {
            // Need to handle the extra scaling factor
            int scalingFactor = -(int)decodeMeasurement(buf, 3, 0);
            // Now decode the three Current values using that scaling factor
            for (x = 0; x < 3; x++) {
                var[x] = decodeMeasurement(buf, x, scalingFactor - 3);
            }
            break;
        }
        case EM_CHINT_1P:
        {
            var[0] = decodeMeasurement(buf, 0, EMConfig[Type].IDivisor - 3);
            var[1] = 0;
            var[2] = 0;
        }
        break;
        default:
            for (x = 0; x < 3; x++) {
                var[x] = decodeMeasurement(buf, x, EMConfig[Type].IDivisor - 3);
            }
            break;
    }

    // Get sign from power measurement on some electric meters
    offset = 0;
    switch(Type) {
        case EM_EASTRON1P:                                                  // for some reason the EASTRON1P also needs to loop through the 3 var[x]
                                                                            // if you only loop through x=0, the minus sign of the current is incorrect
                                                                            // when exporting current
            //fallthrough
        case EM_EASTRON3P:
            //fallthrough
        case EM_EASTRON3P_INV:
            offset = 3u;
            break;
        case EM_ABB:
            offset = 5u;
            break;
        case EM_FINDER_7M:
            offset = 7u;
            break;
        case EM_SCHNEIDER:
            offset = 27u;
            break;
        case EM_CHINT_3P:
            offset = 4u;
            break;
            
    }
    if (Type == EM_CHINT_1P) {                                                  // single-phase meter, current and power are returned in one response
        Power[0] = decodeMeasurement(buf, 1, EMConfig[Type].PDivisor);
        Power[1] = 0;
        Power[2] = 0;
        PowerMeasured = Power[0];
        if (Power[0] < 0) var[0] = -var[0];
    } else if (offset) {                                                        // this is one of the meters that has to measure power to determine current direction
        PowerMeasured = 0;                                                      // so we calculate PowerMeasured so we dont have to poll for this again
        for (x = 0; x < 3; x++) {
            Power[x] = decodeMeasurement(buf, x + offset, EMConfig[Type].PDivisor);
            if(Type == EM_EASTRON3P_INV) Power[x] = -Power[x];
            PowerMeasured += Power[x];
            if (Power[x] < 0) var[x] = -var[x];
        }
    }

    // Convert Irms from mA to deciAmpère (A * 10)
    for (x = 0; x < 3; x++) {
        Irms[x] = (var[x] / 100);            // Convert to AMPERE * 10
    }
    // all OK
    return 1;
}

/**
 * Read energy measurement from modbus
 *
 * @param pointer to buf
 * @param uint8_t Meter
 * @return signed int Energy (Wh)
 */
signed int Meter::receiveEnergyMeasurement(uint8_t *buf) {
    switch (Type) {
        case EM_ABB:
            // Note:
            // - ABB uses 32-bit values, except for this measurement it uses 64bit unsigned int format
            // We skip the first 4 bytes (effectivaly creating uint 32). Will work as long as the value does not exeed  roughly 20 million
            return decodeMeasurement(buf, 1, EMConfig[Type].Endianness, MB_DATATYPE_INT32, EMConfig[Type].EDivisor-3);
        case EM_SOLAREDGE:
            // Note:
            // - SolarEdge uses 16-bit values, except for this measurement it uses 32bit int format
            // - EM_SOLAREDGE should not be used for EV Energy Measurements
            return decodeMeasurement(buf, 0, EMConfig[Type].Endianness, MB_DATATYPE_INT32, EMConfig[Type].EDivisor - 3);
        case EM_SINOTIMER:
            // Note:
            // - Sinotimer uses 16-bit values, except for this measurement it uses 32bit int format
            return decodeMeasurement(buf, 0, EMConfig[Type].Endianness, MB_DATATYPE_INT32, EMConfig[Type].EDivisor - 3);
        default:
            return decodeMeasurement(buf, 0, EMConfig[Type].Endianness, EMConfig[Type].DataType, EMConfig[Type].EDivisor - 3);
    }
}

/**
 * Read Power measurement from modbus
 *
 * @param pointer to buf
 * @param uint8_t Meter
 * @return signed int Power (W)
  */
signed int Meter::receivePowerMeasurement(uint8_t *buf) {
    switch (Type) {
        case EM_SOLAREDGE:
        {
            // Note:
            // - SolarEdge uses 16-bit values, with a extra 16-bit scaling factor
            // - EM_SOLAREDGE should not be used for EV power measurements, only PV power measurements are supported
            int scalingFactor = -(int)decodeMeasurement( buf, 1, 0);
            return decodeMeasurement(buf, 0, scalingFactor);
        }
        case EM_EASTRON3P_INV:
            return -decodeMeasurement(buf, 0, EMConfig[Type].PDivisor);
        case EM_SINOTIMER:
        {
            //Note:
            // - Sinotimer does not output total power but only individual power of the 3 phases which we need to add to eachother.
            Power[0] = (int)decodeMeasurement(buf, 0, EMConfig[Type].PDivisor);
            Power[1] = (int)decodeMeasurement(buf, 1, EMConfig[Type].PDivisor);
            Power[2] = (int)decodeMeasurement(buf, 2, EMConfig[Type].PDivisor);
            _LOG_V("Received power EVmeter L1=(%dW), L2=(%dW), L3=(%dW)\n", Power[0], Power[1], Power[2]);
            return (Power[0] + Power[1] + Power[2]);
        }
        default:
            return decodeMeasurement(buf, 0, EMConfig[Type].PDivisor);
    }
}


void Meter::UpdateEnergies() {
    Energy = Import_active_energy - Export_active_energy;
    if (ResetKwh == 2) EnergyMeterStart = Energy;                               // At powerup, set Energy to kwh meter value
    EnergyCharged = Energy - EnergyMeterStart;                                  // Calculate Energy
#if MODEM
    RecomputeSoC();
#endif //MODEM
}


#define CapacitySafety 100         // stay 100W under the Capacity ceiling
#define AssumedVoltage 230         // TODO take this from the meter measurements
void Meter::UpdateCapacity() {
    extern uint16_t MaxSumMains;
    time_t now;
    time(&now);
    // only process if time is valid
    if (LocalTimeSet && now != 0 && Address == MainsMeter.Address) {
        if (CapacityMode == FLANDERS) {
    //Flanders: https://www.vlaamsenutsregulator.be/elektriciteit-en-aardgas/nettarieven/capaciteitstarief
    #define CapacityMinimumPower 2500  // 2.5kW is the minimum billed
    //#define CapacityAutoAdjust 1       // if the power limits are exceeded, you are already paying for the next bracket,
                                       // so you better use it by changing the power limit to the new ceiling
            static time_t LastPeriod = 0;
            static int8_t LastMonth = 0;
            static int32_t CurrentPeriodStartEnergy = Import_active_energy;
            time_t CurrentPeriod = now / CapacityPeriodSeconds;
            if (CurrentPeriod != LastPeriod) {
                // fires once per period utc interval, now configured 15 minutes

                // check if previous period was this months record, and if so, register it
                LastPeriod = CurrentPeriod;
                int32_t PreviousPeriodEnergy = Import_active_energy - CurrentPeriodStartEnergy; //Wh
                uint16_t AveragePower = PreviousPeriodEnergy * 3600 / CapacityPeriodSeconds; // average Power use in previous period in W
                CurrentPeriodStartEnergy = Import_active_energy;

                struct tm t_buf;
                tm* t = localtime_r(&now, &t_buf);
                int8_t CurrentMonth = t->tm_mon + 1;  // 1–12
                if (LastMonth != CurrentMonth) {      // we started a new month
                    Peak_Period_Power_Month = CapacityMinimumPower;
                    MaxSumMains = (CapacityMinimumPower - CapacitySafety) / AssumedVoltage;
                } else if (AveragePower > Peak_Period_Power_Month) { //this period is this months record, lets register it
                    Peak_Period_Power_Month = AveragePower;
                    //if we upped the peak we should probably adapt MaxSumMains, since we are already paying for it
                    //TODO for now we wait until the next measurement comes in
                }
                _LOG_V("Capacity new period has started, average Power was %i, Peak_Period_Power_Month is %i.\n", AveragePower, Peak_Period_Power_Month);
                LastMonth = CurrentMonth;
            } else {
                //we are in the middle of a period
                //calculate time remaining
                time_t TimeRemaining = CapacityPeriodSeconds - (now % CapacityPeriodSeconds); //in seconds
                int32_t Energy_Used_This_Period = Import_active_energy - CurrentPeriodStartEnergy; //Wh
                int32_t Energy_Capacity_This_Period = Peak_Period_Power_Month * CapacityPeriodSeconds / 3600; //we use this months ceiling
                int32_t Energy_Available_This_Period = Energy_Capacity_This_Period - Energy_Used_This_Period;
                int32_t Average_Power_Available_This_Period = (Energy_Available_This_Period * 3600 / TimeRemaining) - CapacitySafety;
                MaxSumMains = Average_Power_Available_This_Period / AssumedVoltage;
                if (Average_Power_Available_This_Period <= 0 || MaxSumMains == 0)
                    MaxSumMains = 1; //set it to 1A available will stop charging; 0 means MaxSumMains disabled so can't use that
                _LOG_D("Import_active_energy: %iWh CurrentPeriodStartEnergy: %iWh.\n", Import_active_energy, CurrentPeriodStartEnergy);
                _LOG_D("TimeRemaining: %lu Energy_Used_This_Period: %iWh, Energy_Capacity_This_Period: %iWh, Energy_Available_This_Period: %iWh.\n", TimeRemaining, Energy_Used_This_Period, Energy_Capacity_This_Period, Energy_Available_This_Period);
                _LOG_V("Capacity: setting MaxSumMains to %uA; average power available rest of this period: %iW.\n", MaxSumMains, Average_Power_Available_This_Period);

    /*            //calculate current power
                int16_t Total_Power = 0; //TODO get this from measurement from the meter
                for (int i=0; i < 3; i++) {
                    Total_Power = Total_Power + (Irms[i] * AssumedVoltage / 10); // Irms in dA
                }
                int16_t Surplus_Power_Per_Phase = (Average_Power_Available_This_Period - Total_Power) / Nr_Of_Phases_Charging;
                int32_t Surplus_Current_Per_Phase = 10 * Surplus_Power_Per_Phase / AssumedVoltage; // in dA
                //shamelessly copied from main.cpp, this should be optimized TODO
                int Baseload, TotalCurrent = 0;
                for (n = 0; n < NR_EVSES; n++) if (BalancedState[n] == STATE_C)             // must be in STATE_C
                {
                    ActiveEVSE++;                                                           // Count nr of active (charging) EVSE's
                    TotalCurrent += Balanced[n];                                            // Calculate total of all set charge currents
                }

                Baseload = MainsMeter.Imeasured - TotalCurrent;                         // Calculate Baseload (load without any active EVSE)
    */
            }
        } else if (CapacityMode == INTERVAL) {
            struct tm t_int_buf;
            tm* t = localtime_r(&now, &t_int_buf);

            // ────────────────────────────────────────────────────────────────
            // Inline lookup + safety margin + direct current calculation
            // ────────────────────────────────────────────────────────────────
            if (first_interval) {
                uint16_t now_minutes = t->tm_hour * 60u + t->tm_min;

                const CapacityNode* prev = NULL;
                const CapacityNode* curr = first_interval;

                while (curr != NULL) {
                    if (curr->start_minutes <= now_minutes) {
                        prev = curr;
                        curr = curr->next;
                    } else {
                        break;
                    }
                }

                if (prev != NULL) {
                    MaxSumMains = (prev->max_power_watts - CapacitySafety) / AssumedVoltage;
                } else {
                    // Before first interval → use last rule minus safety
                    const CapacityNode* last = first_interval;
                    while (last->next) {
                        last = last->next;
                    }
                    MaxSumMains = (last->max_power_watts - CapacitySafety) / AssumedVoltage;
                }
            } else {
                // No schedule → silently skip (MaxSumMains unchanged)
                return;
            }
            // ────────────────────────────────────────────────────────────────

            _LOG_V("INTERVAL mode: time %02u:%02u → MaxSumMains = %u A\n", t->tm_hour, t->tm_min, MaxSumMains);
        }
    }    // If time is invalid → silently skip update (MaxSumMains keeps previous value)
}


void Meter::UpdatePower() {
    // store daily history
    if (!LocalTimeSet) return;  // Skip until NTP has synced

    time_t now = time(NULL);
    struct tm tm_update_buf;
    struct tm *tm_info = localtime_r(&now, &tm_update_buf);
    static uint8_t prev_idx = 255;
    uint8_t idx = tm_info->tm_hour * (3600/CapacityPeriodSeconds) + tm_info->tm_min / (CapacityPeriodSeconds/60);
    if (idx == prev_idx) { //still in same period
        if (PowerMeasured > PowerMeasured_Period[idx])
            PowerMeasured_Period[idx] = PowerMeasured; //Wh
    } else { //new period started
            PowerMeasured_Period[idx] = PowerMeasured; //Wh
            prev_idx = idx;
    }
}

    
void Meter::setTimeout(uint8_t NewTimeout) {
    Timeout = NewTimeout;
}

// Calls appropriate measurement from response
void Meter::ResponseToMeasurement(ModBus MB) {
    if (MB.Type == MODBUS_RESPONSE) {
        if (MB.Register == EMConfig[Type].IRegister) {
            if (Address == MainsMeter.Address) {
                if (receiveCurrentMeasurement(MB)) {
                    setTimeout(COMM_TIMEOUT);
                }
                CalcIsum();
            } else if (Address == CircuitMeter.Address) {
                if (receiveCurrentMeasurement(MB)) {
                    setTimeout(COMM_CIRCTIMEOUT);
                }
                CalcImeasured();
            } else if (Address == EVMeter.Address) {
                if (receiveCurrentMeasurement(MB)) {
                    setTimeout(COMM_EVTIMEOUT);
                }
                CalcImeasured();
            }
        } else if (MB.Register == EMConfig[Type].PRegister) {
            PowerMeasured = receivePowerMeasurement(MB.Data);
            UpdatePower();
        } else if (MB.Register == EMConfig[Type].ERegister) {
            //import active energy
            if (Type == EM_EASTRON3P_INV)
                Export_active_energy = receiveEnergyMeasurement(MB.Data);
            else {
                Import_active_energy = receiveEnergyMeasurement(MB.Data);
                if (Address == MainsMeter.Address) UpdateCapacity();
            }
            UpdateEnergies();
        } else if (MB.Register == EMConfig[Type].ERegister_Exp) {
            //export active energy
            if (Type == EM_EASTRON3P_INV) {
                Import_active_energy = receiveEnergyMeasurement(MB.Data);
                if (Address == MainsMeter.Address) UpdateCapacity();
            } else
                Export_active_energy = receiveEnergyMeasurement(MB.Data);
            UpdateEnergies();
        }

    }
}

void Meter::CalcImeasured(void) {
    // Initialize Imeasured (max power used) to first channel.
    Imeasured = Irms[0];
    for (int x = 1; x < 3; x++) {
        if (Irms[x] > Imeasured) Imeasured = Irms[x];
    }
}

