#include <unordered_map>
#if MODEM
#include <stdint.h>
#include <stdio.h>
int8_t InitialSoC = -1;                                                     // State of charge of car
int8_t FullSoC = -1;                                                        // SoC car considers itself fully charged
int8_t ComputedSoC = -1;                                                    // Estimated SoC, based on charged kWh
int8_t RemainingSoC = -1;                                                   // Remaining SoC, based on ComputedSoC
int32_t TimeUntilFull = -1;                                                 // Remaining time until car reaches FullSoC, in seconds
int32_t EnergyCapacity = -1;                                                // Car's total battery capacity
int32_t EnergyRequest = -1;                                                 // Requested amount of energy by car
char EVCCID[32];                                                            // Car's EVCCID (EV Communication Controller Identifer)
char RequiredEVCCID[32] = "";                                               // Required EVCCID before allowing charging
#endif


#include <ArduinoJson.h>
#include <SPI.h>
#include <Preferences.h>

#include <FS.h>
#include <LittleFS.h>

#include <WiFi.h>
#include "network_common.h"
#include "esp_ota_ops.h"
#include "mbedtls/md_internal.h"

#include <HTTPClient.h>
#include <ESPmDNS.h>
#include <Update.h>
#include <glcd.h>

#include <Logging.h>
#include <ModbusServerRTU.h>        // Slave/node
#include <ModbusClientRTU.h>        // Master
#include <time.h>

#include <soc/sens_reg.h>
#include <soc/sens_struct.h>
#include <driver/adc.h>
#include <esp_adc_cal.h>
#include <soc/rtc_io_struct.h>

#include "esp32.h"
#include "glcd.h"
#include "utils.h"
#include "OneWire.h"
#include "OneWireESP32.h"
#include "modbus.h"
#include "meter.h"
#include "webhook.h"

//OCPP includes
#include <MicroOcpp.h>
#include <MicroOcppMongooseClient.h>
#include <MicroOcpp/Core/Configuration.h>
#include <MicroOcpp/Core/Context.h>
#include <MicroOcpp/Model/FirmwareManagement/FirmwareService.h>


// Create a ModbusRTU server, client and bridge instance on Serial1
ModbusServerRTU MBserver(2000, PIN_RS485_DIR);     // TCP timeout set to 2000 ms
ModbusClientRTU MBclient(PIN_RS485_DIR);
static esp_adc_cal_characteristics_t * adc_chars_PP;
static esp_adc_cal_characteristics_t * adc_chars_Temperature;
extern ModbusMessage MBEVMeterResponse(ModbusMessage request);

hw_timer_t * timerA = NULL;
Preferences preferences;


// Macros to only write if value changed
// Note: arguments cannot have side effects (eg. i++) since they are evaluated multiple times
// Also when called after an else, wrap it in {}
ShadowPreferences shadowPrefs;

#define PREFS_PUT_UCHAR_IF_CHANGED(key, var)  shadowPrefs.markUChar (key, &(var))
#define PREFS_PUT_USHORT_IF_CHANGED(key, var) shadowPrefs.markUShort(key, &(var))
#define PREFS_PUT_ULONG_IF_CHANGED(key, var)  shadowPrefs.markULong (key, &(var))
#define PREFS_PUT_BOOL_IF_CHANGED(key, var)   shadowPrefs.markBool  (key, &(var))
#define PREFS_PUT_STRING_IF_CHANGED(key, var) shadowPrefs.markString(key, &(var))

uint16_t LCDPin = 0;                                                        // PINcode to operate LCD keys from web-interface
uint8_t PIN_SW_IN, PIN_ACTA, PIN_ACTB, PIN_RCM_FAULT, PIN_RS485_RX; //these pins have to be assigned dynamically because of hw version v3.1

extern esp_adc_cal_characteristics_t * adc_chars_CP;
extern void setStatePowerUnavailable(void);
extern char IsCurrentAvailable(void);
extern uint8_t Force_Single_Phase_Charging(void);
extern unsigned char RFID[8];
extern uint8_t pilot;

extern const char StrStateName[15][13];
const char StrStateNameWeb[15][17] = {"Ready to Charge", "Connected to EV", "Charging", "D", "Request State B", "State B OK", "Request State C", "State C OK", "Activate", "Charging Stopped", "Stop Charging", "Modem Setup", "Modem Request", "Modem Done", "Modem Denied"};
const char StrErrorNameWeb[9][20] = {"None", "No Power Available", "Communication Error", "Temperature High", "EV Meter Comm Error", "RCM Tripped", "RCM Test", "Test IO", "Flash Error"};
const char StrMode[3][8] = {"Normal", "Smart", "Solar"};
const char StrRFIDStatusWeb[8][20] = {"Ready to read card","Present", "Card Stored", "Card Deleted", "Card already stored", "Card not in storage", "Card Storage full", "Invalid" };
extern const char StrRFIDReader[7][10] = {"Disabled", "EnableAll", "EnableOne", "Learn", "Delete", "DeleteAll", "Rmt/OCPP"};
bool BuzzerPresent = false;

// The following data will be updated by eeprom/storage data at powerup:
extern uint16_t MaxMains;
extern uint16_t MaxSumMains;
                                                                            // see https://github.com/serkri/SmartEVSE-3/issues/215
                                                                            // 0 means disabled, allowed value 10 - 600 A
extern uint8_t MaxSumMainsTime;
extern uint16_t MaxSumMainsTimer;
extern uint16_t GridRelayMaxSumMains;
                                                                            // Meant to obey par 14a of Energy Industry Act, where the provider can switch a device
                                                                            // down to 4.2kW by a relay connected to the "switch" connectors.
                                                                            // you will have to set the "Switch" setting to "GridRelay",
                                                                            // and connect the relay to the switch terminals
                                                                            // When the relay opens its contacts, power will be reduced to 4.2kW
                                                                            // The relay is only allowed on the Master
extern bool CustomButton;
extern uint16_t MaxCurrent;
extern uint16_t MinCurrent;
extern uint8_t Mode;
extern uint32_t CurrentPWM;
extern void SetCurrent(uint16_t current);

extern bool CPDutyOverride;
extern uint8_t Lock;
extern uint16_t MaxCircuit;
extern uint8_t Config;
extern uint8_t Switch;
                                                                            // 3:Smart-Solar B / 4:Smart-Solar S / 5: Grid Relay
                                                                            // 6:Custom B / 7:Custom S)
                                                                            // B=momentary push <B>utton, S=toggle <S>witch
extern uint8_t RCmon;
extern uint8_t AutoUpdate;
extern uint16_t StartCurrent;
extern uint16_t StopTime;
extern uint16_t ImportCurrent;
extern struct DelayedTimeStruct DelayedStopTime;
extern uint8_t DelayedRepeat;
extern uint8_t LCDlock;
extern uint8_t Lock;
extern uint8_t CableLock;
extern EnableC2_t EnableC2;
extern uint8_t RFIDReader;

extern uint16_t maxTemp;

extern uint16_t MaxCapacity;                                                       // Cable limit (A) (limited by the wire in the charge cable, set automatically, or manually if Config=Fixed Cable)
extern uint16_t ChargeCurrent;                                                     // Calculated Charge Current (Amps *10)
extern uint16_t OverrideCurrent;

// Load Balance variables
extern int16_t IsetBalanced;
extern uint16_t Balanced[NR_EVSES];
extern uint16_t BalancedMax[NR_EVSES];
extern uint8_t BalancedState[NR_EVSES];
extern uint16_t BalancedError[NR_EVSES];

extern Node_t Node[NR_EVSES];
extern uint16_t BacklightTimer;
extern uint8_t BacklightSet;
extern int8_t TempEVSE;
String PairingPin = "";
SemaphoreHandle_t buttonMutex = xSemaphoreCreateMutex();
uint8_t ButtonStateOverride = 0x07;                                         // Possibility to override the buttons via API
uint32_t LastBtnOverrideTime = 0;                                           // Avoid UI buttons getting stuck
bool LCDPasswordOK = false;                                                 // LCD web control PIN verification state
extern uint8_t ChargeDelay;
extern uint8_t NoCurrent;
extern uint16_t CardOffset;

extern uint8_t ConfigChanged;

extern uint16_t SolarStopTimer;
extern uint8_t State;
extern uint8_t ErrorFlags;
extern uint8_t LoadBl;
extern AccessStatus_t AccessStatus;
extern uint8_t Nr_Of_Phases_Charging;

extern uint8_t ActivationMode, ActivationTimer;                             // ActivationMode 255=inactive, x = nr of seconds we wait from B->C to go into ActivationMode
                                                                            // ActivationTimer: nr of seconds we activate
extern volatile uint16_t adcsample;
extern volatile uint16_t ADCsamples[25];                                           // declared volatile, as they are used in a ISR
extern volatile uint8_t sampleidx;
extern char str[20];

extern int phasesLastUpdate;
extern bool phasesLastUpdateFlag;
extern int16_t IrmsOriginal[3];
extern int16_t homeBatteryCurrent;
extern time_t homeBatteryLastUpdate;
// set by EXTERNAL logic through MQTT/REST to indicate cheap tariffs ahead until unix time indicated
extern uint8_t ColorOff[3] ;
extern uint8_t ColorNormal[3] ;
extern uint8_t ColorSmart[3] ;
extern uint8_t ColorSolar[3] ;
extern uint8_t ColorCustom[3];

#define FW_UPDATE_DELAY 3600                                                    // time between detection of new version and actual update in seconds
extern uint16_t firmwareUpdateTimer;
                                                                                // 0 means timer inactive
                                                                                // 0 < timer < FW_UPDATE_DELAY means we are in countdown for an actual update
                                                                                // FW_UPDATE_DELAY <= timer <= 0xffff means we are in countdown for checking
                                                                                //                                              whether an update is necessary
extern OneWire32& ds();
extern CapacityNode* first_interval;

uint8_t OcppMode = OCPP_MODE; //OCPP Client mode. 0:Disable / 1:Enable

unsigned char OcppRfidUuid [7];
size_t OcppRfidUuidLen;
unsigned long OcppLastRfidUpdate;
unsigned long OcppTrackLastRfidUpdate;

bool OcppForcesLock = false;
std::shared_ptr<MicroOcpp::Configuration> OcppUnlockConnectorOnEVSideDisconnect; // OCPP Config for RFID-based transactions: if false, demand same RFID card again to unlock connector
std::shared_ptr<MicroOcpp::Transaction> OcppLockingTx; // Transaction which locks connector until same RFID card is presented again

bool OcppTrackPermitsCharge = false;
bool OcppTrackAccessBit = false;
uint8_t OcppTrackCPvoltage = PILOT_NOK; //track positive part of CP signal for OCPP transaction logic
MicroOcpp::MOcppMongooseClient *OcppWsClient;

float OcppCurrentLimit = -1.f; // Negative value: no OCPP limit defined

unsigned long OcppStopReadingSyncTime; // Stop value synchronization: delay StopTransaction by a few seconds so it reports an accurate energy reading

bool OcppDefinedTxNotification;
MicroOcpp::TxNotification OcppTrackTxNotification;
unsigned long OcppLastTxNotification;

unsigned long OcppLastOcppResponse = 0; // Timestamp of last OCPP-level response (not WS pings)


// Some low level stuff here to setup the ADC, and perform the conversion.
//
//
uint16_t IRAM_ATTR local_adc1_read(int channel) {
    uint16_t adc_value;

    SENS.sar_read_ctrl.sar1_dig_force = 0;                      // switch SARADC into RTC channel 
    SENS.sar_meas_wait2.force_xpd_sar = SENS_FORCE_XPD_SAR_PU;  // adc_power_on
    RTCIO.hall_sens.xpd_hall = false;                           // disable other peripherals
    
    //adc_ll_amp_disable()  // Close ADC AMP module if don't use it for power save.
    SENS.sar_meas_wait2.force_xpd_amp = SENS_FORCE_XPD_AMP_PD;  // channel is set in the convert function
    // disable FSM, it's only used by the LNA.
    SENS.sar_meas_ctrl.amp_rst_fb_fsm = 0; 
    SENS.sar_meas_ctrl.amp_short_ref_fsm = 0;
    SENS.sar_meas_ctrl.amp_short_ref_gnd_fsm = 0;
    SENS.sar_meas_wait1.sar_amp_wait1 = 1;
    SENS.sar_meas_wait1.sar_amp_wait2 = 1;
    SENS.sar_meas_wait2.sar_amp_wait3 = 1; 

    // adc_hal_set_controller(ADC_NUM_1, ADC_CTRL_RTC);         //Set controller
    // see esp-idf/components/hal/esp32/include/hal/adc_ll.h
    SENS.sar_read_ctrl.sar1_dig_force       = 0;                // 1: Select digital control;       0: Select RTC control.
    SENS.sar_meas_start1.meas1_start_force  = 1;                // 1: SW control RTC ADC start;     0: ULP control RTC ADC start.
    SENS.sar_meas_start1.sar1_en_pad_force  = 1;                // 1: SW control RTC ADC bit map;   0: ULP control RTC ADC bit map;
    SENS.sar_touch_ctrl1.xpd_hall_force     = 1;                // 1: SW control HALL power;        0: ULP FSM control HALL power.
    SENS.sar_touch_ctrl1.hall_phase_force   = 1;                // 1: SW control HALL phase;        0: ULP FSM control HALL phase.

    // adc_hal_convert(ADC_NUM_1, channel, &adc_value);
    // see esp-idf/components/hal/esp32/include/hal/adc_ll.h
    SENS.sar_meas_start1.sar1_en_pad = (1 << channel);          // select ADC channel to sample on
    while (SENS.sar_slave_addr1.meas_status != 0);              // wait for conversion to be idle (blocking)
    SENS.sar_meas_start1.meas1_start_sar = 0;         
    SENS.sar_meas_start1.meas1_start_sar = 1;                   // start ADC conversion
    while (SENS.sar_meas_start1.meas1_done_sar == 0);           // wait (blocking) for conversion to finish
    adc_value = SENS.sar_meas_start1.meas1_data_sar;            // read ADC value from register

    return adc_value;
}



// CP pin low to high transition ISR
//
//
void IRAM_ATTR onCPpulse() {

  // reset timer, these functions are in IRAM !
  timerWrite(timerA, 0);                                        
  timerAlarmEnable(timerA);
}



// Timer interrupt handler
// in STATE A this is called every 1ms (autoreload)
// in STATE B/C there is a PWM signal, and the Alarm is set to 5% after the low-> high transition of the PWM signal
void IRAM_ATTR onTimerA() {

  RTC_ENTER_CRITICAL();
  adcsample = local_adc1_read(ADC1_CHANNEL_3);

  RTC_EXIT_CRITICAL();

  ADCsamples[sampleidx++] = adcsample;
  if (sampleidx == 25) sampleidx = 0;
}


// --------------------------- END of ISR's -----------------------------------------------------

// Inverse function of SetCurrent (for monitoring and debugging purposes); used by OCPP
uint16_t GetCurrent() {
    uint32_t DutyCycle = CurrentPWM;

    if (DutyCycle < 102) {
        return 0; //PWM off or ISO15118 modem enabled
    } else if (DutyCycle < 870) {
        return (DutyCycle * 1000 / 1024) * 0.6 + 1; // invert duty cycle formula + fixed rounding error correction
    } else if (DutyCycle <= 983) {
        return ((DutyCycle * 1000 / 1024)- 640) * 2.5 + 3; // invert duty cycle formula + fixed rounding error correction
    } else {
        return 0; //constant +12V
    }
}


// Sample the Temperature sensor.
//
int8_t TemperatureSensor() {
    uint32_t sample, voltage;
    signed char Temperature;

    RTC_ENTER_CRITICAL();
    // Sample Temperature Sensor
    sample = local_adc1_read(ADC1_CHANNEL_0);
    RTC_EXIT_CRITICAL();

    // voltage range is from 0-2200mV 
    voltage = esp_adc_cal_raw_to_voltage(sample, adc_chars_Temperature);

    // The MCP9700A temperature sensor outputs 500mV at 0C, and has a 10mV/C change in output voltage.
    // so 750mV is 25C, 400mV = -10C
    Temperature = (signed int)(voltage - 500)/10;
    //_LOG_A("\nTemp: %i C (%u mV) ", Temperature , voltage);
    
    return Temperature;
}

// Sample the Proximity Pin, and determine the maximum current the cable can handle.
//
uint8_t ProximityPin() {
    uint32_t sample, voltage;
    uint8_t MaxCap = 13;                                               // No resistor, Max cable current = 13A

    RTC_ENTER_CRITICAL();
    // Sample Proximity Pilot (PP)
    sample = local_adc1_read(ADC1_CHANNEL_6);
    RTC_EXIT_CRITICAL();

    voltage = esp_adc_cal_raw_to_voltage(sample, adc_chars_PP);

    if (!Config) {                                                          // Configuration (0:Socket / 1:Fixed Cable)
        //socket
        _LOG_A("PP pin: %u (%u mV)\n", sample, voltage);
    } else {
        //fixed cable
        _LOG_A("PP pin: %u (%u mV) (warning: fixed cable configured so PP probably disconnected, making this reading void)\n", sample, voltage);
    }

    if ((voltage > 1200) && (voltage < 1400)) MaxCap = 16;             // Max cable current = 16A	680R -> should be around 1.3V
    if ((voltage > 500) && (voltage < 700)) MaxCap = 32;               // Max cable current = 32A	220R -> should be around 0.6V
    if ((voltage > 200) && (voltage < 400)) MaxCap = 63;               // Max cable current = 63A	100R -> should be around 0.3V

    if (Config) MaxCap = MaxCurrent;                                   // Override with MaxCurrent when Fixed Cable is used.
    return MaxCap;
}


/**
 * Get name of a state
 *
 * @param uint8_t State
 * @return uint8_t[] Name
 */
const char * getStateName(uint8_t StateCode) {
    if(StateCode < 15) return StrStateName[StateCode];
    else return "NOSTATE";
}


const char * getStateNameWeb(uint8_t StateCode) {
    if(StateCode < 15) return StrStateNameWeb[StateCode];
    else return "NOSTATE";    
}


uint8_t getErrorId(uint8_t ErrorCode) {
    uint8_t count = 0;
    //find the error bit that is set
    while (ErrorCode) {
        count++;
        ErrorCode = ErrorCode >> 1;
    }    
    return count;
}


const char * getErrorNameWeb(uint8_t ErrorCode) {
    uint8_t count = 0;
    count = getErrorId(ErrorCode);
    if(count < 9) return StrErrorNameWeb[count];
    else return "Multiple Errors";
}


void setLCDbacklight(uint8_t pwm) {
    if (EthPresent) {
        etherlcd_set_backlight(pwm);
    } else {
        ledcWrite(LCD_CHANNEL, pwm);
    }
}


void getButtonState() {
    // Sample the three < o > buttons.
    // As the buttons are shared with the SPI lines going to the LCD,
    // we have to make sure that this does not interfere by write actions to the LCD.
    // Therefore updating the LCD is also done in this task.
    xSemaphoreTake(buttonMutex, portMAX_DELAY);
    if (ButtonStateOverride != 7 && millis() - LastBtnOverrideTime < 4000)
        ButtonState = ButtonStateOverride;
    else {
        if (EthPresent) {
            // Buttons are read from CH32V003 via SPI register
            ButtonState = etherlcd_read_buttons() & 0x07;
        } else {
            pinMatrixOutDetach(PIN_LCD_SDO_B3, false, false);       // disconnect MOSI pin
            pinMode(PIN_LCD_SDO_B3, INPUT);
            pinMode(PIN_LCD_A0_B2, INPUT);

            // sample buttons                                                         < o >
            ButtonState = (digitalRead(PIN_LCD_SDO_B3) ? 4 : 0) |  // > (right)
                          (digitalRead(PIN_LCD_A0_B2)  ? 2 : 0) |  // o (middle)
                          (digitalRead(PIN_IO0_B1)     ? 1 : 0);   // < (left)

            pinMode(PIN_LCD_SDO_B3, OUTPUT);
            pinMatrixOutAttach(PIN_LCD_SDO_B3, VSPID_IN_IDX, false, false); // re-attach MOSI pin
            pinMode(PIN_LCD_A0_B2, OUTPUT);                        // switch pin back to output
        }
    }
    xSemaphoreGive(buttonMutex);
}


String readMqttCaCert() {
    if (!LittleFS.exists("/mqtt_ca.pem")) {
        _LOG_A("No /mqtt_ca.pem found.\n");
        return "";
    }
    File file = LittleFS.open("/mqtt_ca.pem", "r");
    if (!file) {
        _LOG_A("Failed to open /mqtt_ca.pem for reading.\n");
        return "";
    }
    String cert = file.readString();
    file.close();
    return cert;
}

void writeMqttCaCert(const String& cert) {
    if (cert.isEmpty()) {
        LittleFS.remove("/mqtt_ca.pem");
        _LOG_D("Removed /mqtt_ca.pem.\n");
        return;
    }
    File file = LittleFS.open("/mqtt_ca.pem", "w");
    if (!file) {
        _LOG_A("Failed to open /mqtt_ca.pem for writing.\n");
        return;
    }
    file.print(cert);
    file.close();
    _LOG_D("Wrote %d bytes to /mqtt_ca.pem.\n", cert.length());
}

#if MQTT
void mqtt_receive_callback(const String topic, const String payload) {
    if (topic == MQTTprefix + "/Set/Mode") {
        if (payload == "Off") {
            setAccess(OFF);
        } else if (payload == "Normal") {
            setMode(MODE_NORMAL);
        } else if (payload == "Solar") {
            setOverrideCurrent(0);
            setMode(MODE_SOLAR);
        } else if (payload == "Smart") {
            setMode(MODE_SMART);
        } else if (payload == "Pause") {
            setAccess(PAUSE);
        }
    } else if (topic == MQTTprefix + "/Set/CustomButton") {
        if (payload == "On") {
            CustomButton = true;
        } else {
            CustomButton = false;
        }
    } else if (topic == MQTTprefix + "/Set/CurrentOverride") {
        uint16_t RequestedCurrent = payload.toInt();
        if (RequestedCurrent == 0) {
            setOverrideCurrent(0);
        } else if (LoadBl < 2 && (Mode == MODE_NORMAL || Mode == MODE_SMART)) { // OverrideCurrent not possible on Slave
            if (RequestedCurrent >= (MinCurrent * 10) && RequestedCurrent <= (MaxCurrent * 10)) {
                setOverrideCurrent(RequestedCurrent);
            }
        }
    } else if (topic == MQTTprefix + "/Set/CurrentMaxSumMains" && LoadBl < 2) {
        uint16_t RequestedCurrent = payload.toInt();
        if (RequestedCurrent == 0) {
            MaxSumMains = 0;
        } else if (RequestedCurrent == 0 || (RequestedCurrent >= 10 && RequestedCurrent <= 600)) {
                MaxSumMains = RequestedCurrent;
        }
    } else if (topic == MQTTprefix + "/Set/CPPWMOverride") {
        int pwm = payload.toInt();
        if (pwm == -1) {
            SetCPDuty(1024);
            PILOT_CONNECTED;
            CPDutyOverride = false;
        } else if (pwm == 0) {
            SetCPDuty(0);
            PILOT_DISCONNECTED;
            CPDutyOverride = true;
        } else if (pwm <= 1024) {
            SetCPDuty(pwm);
            PILOT_CONNECTED;
            CPDutyOverride = true;
        }
    } else if (topic == MQTTprefix + "/Set/MainsMeter") {
        if (MainsMeter.Type != EM_API || LoadBl >= 2)
            return;

        int32_t L1, L2, L3, W, WH;
        int n = sscanf(payload.c_str(), "%d:%d:%d:%d:%d", &L1, &L2, &L3, &W, &WH);

        // MainsMeter can measure -200A to +200A per phase
        if ((n == 3 || n == 5) && (L1 > -2000 && L1 < 2000) && (L2 > -2000 && L2 < 2000) && (L3 > -2000 && L3 < 2000)) {
            // We expect 5 values (and accept -1 for unknown values)
            if (LoadBl < 2) {
                MainsMeter.setTimeout(COMM_TIMEOUT);
                MainsMeter.Irms[0] = L1;
                MainsMeter.Irms[1] = L2;
                MainsMeter.Irms[2] = L3;
                CalcIsum();
            }
            if (n == 5) {
                if (W > -1) {
                    // Power measurement
                    MainsMeter.PowerMeasured = W;
                }

                if (WH > -1) {
                    MainsMeter.Import_active_energy = WH;
                    MainsMeter.Export_active_energy = 0;
                    MainsMeter.UpdateEnergies();
                    MainsMeter.UpdateCapacity();
                    MainsMeter.UpdatePower();
                }
            }
        }
    } else if (topic == MQTTprefix + "/Set/EVMeter") {
        if (EVMeter.Type != EM_API)
            return;

        int32_t L1, L2, L3, W, WH;
        int n = sscanf(payload.c_str(), "%d:%d:%d:%d:%d", &L1, &L2, &L3, &W, &WH);

        // We expect 5 values (and accept -1 for unknown values)
        if (n == 5) {
            if ((L1 > -1 && L1 < 1000) && (L2 > -1 && L2 < 1000) && (L3 > -1 && L3 < 1000)) {
                // RMS currents
                EVMeter.Irms[0] = L1;
                EVMeter.Irms[1] = L2;
                EVMeter.Irms[2] = L3;
                EVMeter.CalcImeasured();
                EVMeter.Timeout = COMM_EVTIMEOUT;
            }

            if (W > -1) {
                // Power measurement
                EVMeter.PowerMeasured = W;
            }

            if (WH > -1) {
                EVMeter.Import_active_energy = WH;
                EVMeter.Export_active_energy = 0;
                EVMeter.UpdateEnergies();
            }
        }
    } else if (topic == MQTTprefix + "/Set/CircuitMeter") {
        if (CircuitMeter.Type != EM_API)
            return;

        int32_t L1, L2, L3;
        int n = sscanf(payload.c_str(), "%d:%d:%d", &L1, &L2, &L3);

        // We expect 3 values
        if ((n == 3) && (L1 > -2000 && L1 < 2000) && (L2 > -2000 && L2 < 2000) && (L3 > -2000 && L3 < 2000)) {
                // RMS currents
                CircuitMeter.Irms[0] = L1;
                CircuitMeter.Irms[1] = L2;
                CircuitMeter.Irms[2] = L3;
                CircuitMeter.CalcImeasured();
                CircuitMeter.Timeout = COMM_CIRCTIMEOUT;
        }
    } else if (topic == MQTTprefix + "/Set/HomeBatteryCurrent") {
        if (LoadBl >= 2)
            return;
        homeBatteryCurrent = payload.toInt();
        homeBatteryLastUpdate = time(NULL);
#if MODEM
    } else if (topic == MQTTprefix + "/Set/RequiredEVCCID") {
        strncpy(RequiredEVCCID, payload.c_str(), sizeof(RequiredEVCCID));
        shadowPrefs.markString("RequiredEVCCID", &RequiredEVCCID);
#endif
    } else if (topic == MQTTprefix + "/Set/ColorOff") {
        int32_t R, G, B;
        int n = sscanf(payload.c_str(), "%d,%d,%d", &R, &G, &B);

        // R,G,B is between 0..255
        if (n == 3 && (R >= 0 && R < 256) && (G >= 0 && G < 256) && (B >= 0 && B < 256)) {
            ColorOff[0] = R;
            ColorOff[1] = G;
            ColorOff[2] = B;
        }
    } else if (topic == MQTTprefix + "/Set/ColorNormal") {
        int32_t R, G, B;
        int n = sscanf(payload.c_str(), "%d,%d,%d", &R, &G, &B);

        // R,G,B is between 0..255
        if (n == 3 && (R >= 0 && R < 256) && (G >= 0 && G < 256) && (B >= 0 && B < 256)) {
            ColorNormal[0] = R;
            ColorNormal[1] = G;
            ColorNormal[2] = B;
        }
    } else if (topic == MQTTprefix + "/Set/ColorSmart") {
        int32_t R, G, B;
        int n = sscanf(payload.c_str(), "%d,%d,%d", &R, &G, &B);

        // R,G,B is between 0..255
        if (n == 3 && (R >= 0 && R < 256) && (G >= 0 && G < 256) && (B >= 0 && B < 256)) {
            ColorSmart[0] = R;
            ColorSmart[1] = G;
            ColorSmart[2] = B;
        }
    } else if (topic == MQTTprefix + "/Set/ColorSolar") {
        int32_t R, G, B;
        int n = sscanf(payload.c_str(), "%d,%d,%d", &R, &G, &B);

        // R,G,B is between 0..255
        if (n == 3 && (R >= 0 && R < 256) && (G >= 0 && G < 256) && (B >= 0 && B < 256)) {
            ColorSolar[0] = R;
            ColorSolar[1] = G;
            ColorSolar[2] = B;
        }
    } else if (topic == MQTTprefix + "/Set/ColorCustom") {
        int32_t R, G, B;
        int n = sscanf(payload.c_str(), "%d,%d,%d", &R, &G, &B);

        // R,G,B is between 0..255
        if (n == 3 && (R >= 0 && R < 256) && (G >= 0 && G < 256) && (B >= 0 && B < 256)) {
            ColorCustom[0] = R;
            ColorCustom[1] = G;
            ColorCustom[2] = B;
        }
    } else if (topic == MQTTprefix + "/Set/CableLock") {
        if (payload == "1") {
            CableLock = 1;
        } else {
            CableLock = 0;
        }
        shadowPrefs.markUChar("CableLock", &CableLock);
    } else if (topic == MQTTprefix + "/Set/EnableC2") {
        // for backwards compatibility we accept both 0-4 as string argument:
        //{ "Not present", "Always Off", "Solar Off", "Always On", "Auto" }
        uint8_t value;
        if (isdigit(payload[0])) {
            value = payload.toInt();
            if (value <=4) { //value is always >=0 because unsigned
                EnableC2 = (EnableC2_t) value;
            }
        } else {
            bool found=false;
            for (value=0; value<5; value++)
                if (payload == StrEnableC2[value]) {
                    found = true;
                    break;
                }
            if (found)
                EnableC2 = (EnableC2_t) value;
        }
        shadowPrefs.markUShort("EnableC2", &EnableC2);
    } else if (topic == MQTTprefix + "/Set/RFID") {
        // Accept RFID card via MQTT to start/stop session
        // Payload should be hex string: 12 or 14 characters for 6 or 7 byte UID
        // Examples: "010203040506" (6 bytes) or "01020304050607" (7 bytes)
        uint8_t RFIDReader = getItemValue(MENU_RFIDREADER);
        if (!RFIDReader) {
            _LOG_A("RFID reader not enabled, ignoring MQTT RFID\n");
        } else {
            String hexString = payload;
            hexString.trim();

            // Check if payload is valid hex and correct length
            bool validHex = true;
            for (size_t i = 0; i < hexString.length(); i++) {
                if (!isxdigit(hexString[i])) {
                    validHex = false;
                    break;
                }
            }

            if (!validHex) {
                _LOG_A("Invalid RFID hex string received via MQTT: %s\n", hexString.c_str());
            } else if (hexString.length() == 12 || hexString.length() == 14) {
                // Parse hex string into RFID array
                memset(RFID, 0, 8);

                if (hexString.length() == 12) {
                    // 6 byte UID (old reader format, starts at RFID[1])
                    RFID[0] = 0x01; // Family code for old reader
                    for (int i = 0; i < 6; i++) {
                        RFID[i + 1] = (uint8_t)strtol(hexString.substring(i * 2, i * 2 + 2).c_str(), NULL, 16);
                    }
                    RFID[7] = crc8((unsigned char *)RFID, 7);
                } else {
                    // 7 byte UID (new reader format)
                    for (int i = 0; i < 7; i++) {
                        RFID[i] = (uint8_t)strtol(hexString.substring(i * 2, i * 2 + 2).c_str(), NULL, 16);
                    }
                    RFID[7] = crc8((unsigned char *)RFID, 7);
                }

                _LOG_A("RFID received via MQTT: %s\n", hexString.c_str());

                // Reset RFIDstatus so CheckRFID processes the card as new
                RFIDstatus = 0;

                // Process RFID using existing logic (whitelist check, OCPP, etc.)
                CheckRFID();
            } else {
                _LOG_A("Invalid RFID length received via MQTT (expected 12 or 14 hex chars): %s\n", hexString.c_str());
            }
        }
    }

    // Make sure MQTT updates directly to prevent debounces
    lastMqttUpdate = 10;
}


//print RFID in hex format
void printRFID(char *buf) {
    if (RFID[0] == 0x01) {  // old reader 6 byte UID starts at RFID[1]
        sprintf(buf, "%02X%02X%02X%02X%02X%02X", RFID[1], RFID[2], RFID[3], RFID[4], RFID[5], RFID[6]);
    } else {
        sprintf(buf, "%02X%02X%02X%02X%02X%02X%02X", RFID[0], RFID[1], RFID[2], RFID[3], RFID[4], RFID[5], RFID[6]);
    }
}


void SetupMQTTClient() {
    // Set up subscriptions
    MQTTclient.subscribe(MQTTprefix + "/Set/#",1);
    MQTTclient.publish(MQTTprefix+"/connected", "online", true, 0);

    // Local helper: build a per-call payload buffer when state_topic /
    // command_topic / option lists need MQTTprefix or runtime values.
    char opt[256];
    const char *p = MQTTprefix.c_str();

    // sensors with device class 'current' share a static payload literal.
    const char *CURRENT = ", \"device_class\":\"current\", \"state_class\":\"measurement\", \"unit_of_measurement\":\"A\", \"value_template\":\"{{ value | int / 10 }}\"";
    MQTTclient.announce("Charge Current", "sensor", CURRENT);
    MQTTclient.announce("Max Current",    "sensor", CURRENT);
    if (MainsMeter.Type) {
        MQTTclient.announce("Mains Current L1", "sensor", CURRENT);
        MQTTclient.announce("Mains Current L2", "sensor", CURRENT);
        MQTTclient.announce("Mains Current L3", "sensor", CURRENT);
    }
    if (EVMeter.Type) {
        MQTTclient.announce("EV Current L1", "sensor", CURRENT);
        MQTTclient.announce("EV Current L2", "sensor", CURRENT);
        MQTTclient.announce("EV Current L3", "sensor", CURRENT);
    }
    if (CircuitMeter.Type) {
        MQTTclient.announce("Circuit Current L1", "sensor", CURRENT);
        MQTTclient.announce("Circuit Current L2", "sensor", CURRENT);
        MQTTclient.announce("Circuit Current L3", "sensor", CURRENT);
    }
    if (homeBatteryLastUpdate) {
        MQTTclient.announce("Home Battery Current", "sensor", CURRENT);
    }
    MQTTclient.announce("Max Sum Mains", "sensor", ", \"device_class\":\"current\", \"state_class\":\"measurement\", \"unit_of_measurement\":\"A\"");

#if MODEM
    {
        const char *SOC_PCT = ", \"unit_of_measurement\":\"%\", \"value_template\":\"{{ none if (value | int == -1) else (value | int) }}\"";
        MQTTclient.announce("EV Initial SoC",   "sensor", SOC_PCT);
        MQTTclient.announce("EV Full SoC",      "sensor", SOC_PCT);
        MQTTclient.announce("EV Computed SoC",  "sensor", SOC_PCT);
        MQTTclient.announce("EV Remaining SoC", "sensor", SOC_PCT);
    }
    MQTTclient.announce("EV Time Until Full", "sensor",
        ", \"device_class\":\"duration\", \"unit_of_measurement\":\"m\", \"value_template\":\"{{ none if (value | int == -1) else (value | int / 60) | round }}\"");
    {
        const char *EN_OR_NONE = ", \"device_class\":\"energy\", \"unit_of_measurement\":\"Wh\", \"value_template\":\"{{ none if (value | int == -1) else (value | int) }}\"";
        MQTTclient.announce("EV Energy Capacity", "sensor", EN_OR_NONE);
        MQTTclient.announce("EV Energy Request",  "sensor", EN_OR_NONE);
    }
    MQTTclient.announce("EVCCID", "sensor", ", \"value_template\":\"{{ none if (value == '') else value }}\"");
    snprintf(opt, sizeof(opt),
        ", \"state_topic\":\"%s/RequiredEVCCID\", \"command_topic\":\"%s/Set/RequiredEVCCID\"", p, p);
    MQTTclient.announce("Required EVCCID", "text", opt);
#endif

    {
        const char *EN_TOTAL = ", \"device_class\":\"energy\", \"unit_of_measurement\":\"Wh\", \"state_class\":\"total_increasing\"";
        if (MainsMeter.Type) {
            MQTTclient.announce("Mains Import Active Energy", "sensor", EN_TOTAL);
            MQTTclient.announce("Mains Export Active Energy", "sensor", EN_TOTAL);
        }
        if (EVMeter.Type) {
            MQTTclient.announce("EV Import Active Energy", "sensor", EN_TOTAL);
            MQTTclient.announce("EV Export Active Energy", "sensor", EN_TOTAL);
            MQTTclient.announce("EV Charge Power", "sensor",
                ", \"device_class\":\"power\", \"unit_of_measurement\":\"W\", \"state_class\":\"measurement\"");
            MQTTclient.announce("EV Energy Charged",       "sensor", EN_TOTAL);
            MQTTclient.announce("EV Total Energy Charged", "sensor", EN_TOTAL);
        }
        if (CircuitMeter.Type) {
            MQTTclient.announce("Circuit Import Active Energy", "sensor", EN_TOTAL);
            MQTTclient.announce("Circuit Export Active Energy", "sensor", EN_TOTAL);
            MQTTclient.announce("Circuit Power", "sensor",
                ", \"device_class\":\"power\", \"unit_of_measurement\":\"W\", \"state_class\":\"measurement\"");
            MQTTclient.announce("Circuit Total Energy", "sensor", EN_TOTAL);
        }
    }

    // sensor entities without device_class or unit_of_measurement
    MQTTclient.announce("EV Plug State", "sensor", "");
    MQTTclient.announce("Access",        "sensor", "");
    MQTTclient.announce("State",         "sensor", "");
    MQTTclient.announce("StateID",       "sensor", "");
    MQTTclient.announce("RFID",          "sensor", "");
    MQTTclient.announce("RFIDLastRead",  "sensor", "");
    MQTTclient.announce("NrOfPhases",    "sensor", "");
    MQTTclient.announce("OCPP",           "sensor", "");
    MQTTclient.announce("OCPPConnection", "sensor", "");

    // LED color text entities: build state_topic/command_topic with snprintf.
    #define ANN_LED(label, slug) do { \
        snprintf(opt, sizeof(opt), \
            ", \"state_topic\":\"%s/LEDColor" slug "\", \"command_topic\":\"%s/Set/Color" slug "\"", p, p); \
        MQTTclient.announce("LED Color " label, "text", opt); \
    } while (0)
    ANN_LED("Off",    "Off");
    ANN_LED("Normal", "Normal");
    ANN_LED("Smart",  "Smart");
    ANN_LED("Solar",  "Solar");
    ANN_LED("Custom", "Custom");
    #undef ANN_LED

    snprintf(opt, sizeof(opt),
        ", \"state_topic\":\"%s/CustomButton\", \"command_topic\":\"%s/Set/CustomButton\", \"options\":[\"On\", \"Off\"]", p, p);
    MQTTclient.announce("Custom Button", "select", opt);

    MQTTclient.announce("SolarStopTimer",    "sensor", ", \"device_class\":\"duration\", \"unit_of_measurement\":\"s\"");
    MQTTclient.announce("Max Sum Mains Time","sensor", ", \"device_class\":\"duration\", \"unit_of_measurement\":\"min\"");

    // diagnostic sensors
    MQTTclient.announce("Error",      "sensor", ", \"entity_category\":\"diagnostic\"");
    MQTTclient.announce("WiFi SSID",  "sensor", ", \"entity_category\":\"diagnostic\"");
    MQTTclient.announce("WiFi BSSID", "sensor", ", \"entity_category\":\"diagnostic\"");
    MQTTclient.announce("WiFi RSSI",  "sensor",
        ", \"entity_category\":\"diagnostic\", \"device_class\":\"signal_strength\", \"unit_of_measurement\":\"dBm\", \"state_class\":\"measurement\"");
    MQTTclient.announce("ESP Temp",   "sensor",
        ", \"entity_category\":\"diagnostic\", \"device_class\":\"temperature\", \"unit_of_measurement\":\"�C\", \"state_class\":\"measurement\"");
    MQTTclient.announce("ESP Uptime", "sensor",
        ", \"entity_category\":\"diagnostic\", \"device_class\":\"duration\", \"unit_of_measurement\":\"s\", \"state_class\":\"measurement\", \"entity_registry_enabled_default\":\"False\"");

#if MODEM
    MQTTclient.announce("CP PWM", "sensor",
        ", \"unit_of_measurement\":\"%\", \"value_template\":\"{{ (value | int / 1024 * 100) | round(0) }}\"");
    snprintf(opt, sizeof(opt),
        ", \"value_template\":\"{{ none if (value | int == -1) else (value | int / 1024 * 100) | round }}\""
        ", \"command_topic\":\"%s/Set/CPPWMOverride\", \"min\":\"-1\", \"max\":\"100\", \"mode\":\"slider\""
        ", \"command_template\":\"{{ (value | int * 1024 / 100) | round }}\"", p);
    MQTTclient.announce("CP PWM Override", "number", opt);
#endif

    // select entities, overriding automatic state_topic:
    snprintf(opt, sizeof(opt),
        ", \"state_topic\":\"%s/Mode\", \"command_topic\":\"%s/Set/Mode\""
        ", \"options\":[\"Off\", \"Normal\", \"Smart\", \"Solar\", \"Pause\"]", p, p);
    MQTTclient.announce("Mode", "select", opt);

    snprintf(opt, sizeof(opt),
        ", \"state_topic\":\"%s/EnableC2\", \"command_topic\":\"%s/Set/EnableC2\""
        ", \"options\":[\"Not present\", \"Always Off\", \"Solar Off\", \"Always On\", \"Auto\"]", p, p);
    MQTTclient.announce("EnableC2", "select", opt);

    // number entities:
    snprintf(opt, sizeof(opt),
        ", \"command_topic\":\"%s/Set/CurrentOverride\", \"min\":\"0\", \"max\":\"%u\", \"mode\":\"slider\""
        ", \"value_template\":\"{{ value | int / 10 if value | is_number else none }}\""
        ", \"command_template\":\"{{ value | int * 10 }}\"", p, (unsigned)MaxCurrent);
    MQTTclient.announce("Charge Current Override", "number", opt);

    // Cable Lock:
    snprintf(opt, sizeof(opt),
        ", \"cablelock_topic\":\"%s/CableLock\", \"command_topic\":\"%s/Set/CableLock\""
        ", \"options\":[\"0\", \"1\"]", p, p);
    MQTTclient.announce("Cable Lock", "select", opt);
}

void mqttPublishData() {
    lastMqttUpdate = 0;

    // Local helpers: build the prefixed topic on the stack so we don't burn
    // ~50 String reallocations every MQTT publish cycle. Topic length is
    // bounded by MQTTprefix (small) + a literal suffix; 96 bytes is plenty.
    auto mqPub  = [](const char *suffix, const char *value, size_t vlen, bool retain, int qos) {
        char t[96];
        int n = snprintf(t, sizeof(t), "%s%s", MQTTprefix.c_str(), suffix);
        if (n > 0 && n < (int)sizeof(t)) MQTTclient.publish(t, value, vlen, retain, qos);
    };
    auto mqPubI = [&](const char *suffix, int32_t v, bool retain, int qos) {
        char b[12]; int n = snprintf(b, sizeof(b), "%ld", (long)v);
        if (n > 0) mqPub(suffix, b, (size_t)n, retain, qos);
    };
    auto mqPubS = [&](const char *suffix, const char *v, bool retain, int qos) {
        mqPub(suffix, v, strlen(v), retain, qos);
    };

        if (MainsMeter.Type) {
            mqPubI("/MainsCurrentL1", MainsMeter.Irms[0], false, 0);
            mqPubI("/MainsCurrentL2", MainsMeter.Irms[1], false, 0);
            mqPubI("/MainsCurrentL3", MainsMeter.Irms[2], false, 0);
            if (MainsMeter.Import_active_energy) //only export when not zero, because after boot it is zero = empty value
                mqPubI("/MainsImportActiveEnergy", MainsMeter.Import_active_energy, false, 0);
            if (MainsMeter.Export_active_energy) //only export when not zero, because after boot it is zero = empty value
                mqPubI("/MainsExportActiveEnergy", MainsMeter.Export_active_energy, false, 0);
        }
        if (EVMeter.Type) {
            mqPubI("/EVCurrentL1", EVMeter.Irms[0], false, 0);
            mqPubI("/EVCurrentL2", EVMeter.Irms[1], false, 0);
            mqPubI("/EVCurrentL3", EVMeter.Irms[2], false, 0);
            if (EVMeter.Import_active_energy) //only export when not zero, because after boot it is zero = empty value
                mqPubI("/EVImportActiveEnergy", EVMeter.Import_active_energy, false, 0);
            if (EVMeter.Export_active_energy) //only export when not zero, because after boot it is zero = empty value
                mqPubI("/EVExportActiveEnergy", EVMeter.Export_active_energy, false, 0);
        }
        if (CircuitMeter.Type) {
            mqPubI("/CircuitCurrentL1", CircuitMeter.Irms[0], false, 0);
            mqPubI("/CircuitCurrentL2", CircuitMeter.Irms[1], false, 0);
            mqPubI("/CircuitCurrentL3", CircuitMeter.Irms[2], false, 0);
            if (CircuitMeter.Import_active_energy) //only export when not zero, because after boot it is zero = empty value
                mqPubI("/CircuitImportActiveEnergy", CircuitMeter.Import_active_energy, false, 0);
            if (CircuitMeter.Export_active_energy) //only export when not zero, because after boot it is zero = empty value
                mqPubI("/CircuitExportActiveEnergy", CircuitMeter.Export_active_energy, false, 0);
            mqPubI("/CircuitPower", CircuitMeter.PowerMeasured, false, 0);
            mqPubI("/CircuitTotalEnergy", CircuitMeter.Energy, false, 0);
        }
        mqPubI("/ESPTemp", TempEVSE, false, 0);
        mqPubS("/Mode", AccessStatus == OFF ? "Off" : AccessStatus == PAUSE ? "Pause" : Mode > 3 ? "N/A" : StrMode[Mode], true, 0);
        mqPubI("/MaxCurrent", MaxCurrent * 10, true, 0);
        mqPubI("/MaxSumMains", MaxSumMains, true, 0);
        mqPubI("/MaxSumMainsTime", MaxSumMainsTime, true, 0);
        mqPubS("/CustomButton", CustomButton ? "On" : "Off", false, 0);
        mqPubI("/ChargeCurrent", Balanced[0], true, 0);
        mqPubI("/ChargeCurrentOverride", OverrideCurrent, true, 0);
        mqPubI("/NrOfPhases", Nr_Of_Phases_Charging, true, 0);
        mqPubS("/Access", AccessStatus == OFF ? "Deny" : AccessStatus == ON ? "Allow" : AccessStatus == PAUSE ? "Pause" : "N/A", true, 0);
        mqPubS("/RFID", !RFIDReader ? "Not Installed" : RFIDstatus >= 8 ? "NOSTATUS" : StrRFIDStatusWeb[RFIDstatus], true, 0);
        mqPubS("/EnableC2", StrEnableC2[EnableC2], true, 0);
        if (RFIDReader) {
            char buf[15];
            printRFID(buf);
            mqPubS("/RFIDLastRead", buf, true, 0);
        }
        mqPubS("/State", getStateNameWeb(State), true, 0);
        //try evcc.io
        mqPubS("/StateID", getStateName(State), true, 0);
        mqPubS("/Error", getErrorNameWeb(ErrorFlags), true, 0);
        mqPubS("/EVPlugState", (pilot != PILOT_12V) ? "Connected" : "Disconnected", true, 0);
        mqPubS("/WiFiSSID", WiFi.SSID().c_str(), true, 0);
        mqPubS("/WiFiBSSID", WiFi.BSSIDstr().c_str(), true, 0);
#if MODEM
        mqPubI("/CPPWM", CurrentPWM, false, 0);
        if (CPDutyOverride) mqPubI("/CPPWMOverride", CurrentPWM, true, 0);
        else                mqPubS("/CPPWMOverride", "-1", true, 0);
        mqPubI("/EVInitialSoC", InitialSoC, true, 0);
        mqPubI("/EVFullSoC", FullSoC, true, 0);
        mqPubI("/EVComputedSoC", ComputedSoC, true, 0);
        mqPubI("/EVRemainingSoC", RemainingSoC, true, 0);
        mqPubI("/EVTimeUntilFull", TimeUntilFull, false, 0);
        mqPubI("/EVEnergyCapacity", EnergyCapacity, true, 0);
        mqPubI("/EVEnergyRequest", EnergyRequest, true, 0);
        mqPubS("/EVCCID", EVCCID, true, 0);
        mqPubS("/RequiredEVCCID", RequiredEVCCID, true, 0);
#endif
        if (EVMeter.Type) {
            mqPubI("/EVChargePower", EVMeter.PowerMeasured, false, 0);
            mqPubI("/EVEnergyCharged", EVMeter.EnergyCharged, true, 0);
            if (EVMeter.Energy) //only export when not zero, because after boot it is zero = empty value
                mqPubI("/EVTotalEnergyCharged", EVMeter.Energy, false, 0);
        }
        if (homeBatteryLastUpdate)
            mqPubI("/HomeBatteryCurrent", homeBatteryCurrent, false, 0);
        mqPubS("/OCPP", OcppMode ? "Enabled" : "Disabled", true, 0);
        mqPubS("/OCPPConnection", (OcppWsClient && OcppWsClient->isConnected()) ? "Connected" : "Disconnected", false, 0);
        {
            // RGB values: build "R,G,B" on the stack.
            char vbuf[16];
            #define PUB_RGB(name, arr) do { \
                int vl = snprintf(vbuf, sizeof(vbuf), "%u,%u,%u", arr[0], arr[1], arr[2]); \
                mqPub(name, vbuf, (size_t)vl, true, 0); \
            } while (0)
            PUB_RGB("/LEDColorOff",    ColorOff);
            PUB_RGB("/LEDColorNormal", ColorNormal);
            PUB_RGB("/LEDColorSmart",  ColorSmart);
            PUB_RGB("/LEDColorSolar",  ColorSolar);
            PUB_RGB("/LEDColorCustom", ColorCustom);
            #undef PUB_RGB
        }
        if (Lock != 0) {
            mqPubI("/CableLock", CableLock, true, 0);
        }
        mqPubI("/ESPUptime", (int32_t)(esp_timer_get_time() / 1000000), false, 0);
        mqPubI("/WiFiRSSI", WiFi.RSSI(), false, 0);
        mqPubI("/LoadBl", LoadBl, true, 0);
        mqPubS("/PairingPin", PairingPin.c_str(), true, 0);
        mqPubI("/SolarStopTimer", SolarStopTimer, false, 0);
}

// SmartEVSE server MQTT client setup - subscribe to Set topics
void SetupMQTTClientSmartEVSE() {
    // MQTTSmartEVSEprefix is initialized in MQTTclientSmartEVSE.connect()
    MQTTclientSmartEVSE.subscribe(MQTTSmartEVSEprefix + "/Set/CurrentOverride", 1);
    MQTTclientSmartEVSE.subscribe(MQTTSmartEVSEprefix + "/Set/Mode", 1);
    MQTTclientSmartEVSE.subscribe(MQTTSmartEVSEprefix + "/App/Status", 1);
    MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/connected", "online", true, 0);
    mqttSmartEVSEPublishData();
}

// SmartEVSE server MQTT publish data; this is for the APP
void mqttSmartEVSEPublishData() {
    if (!MQTTclientSmartEVSE.connected) return;
    
    // MQTTSmartEVSEprefix is initialized in MQTTclientSmartEVSE.connect()
    MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/Version", String(VERSION), true, 0);
    MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/Access", AccessStatus == OFF ? "Deny" : AccessStatus == ON ? "Allow" : AccessStatus == PAUSE ? "Pause" : "N/A", true, 0);
    MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/ChargeCurrent", String(Balanced[0]), true, 0);
    MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/ChargeCurrentOverride", String(OverrideCurrent), true, 0);
    MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/Mode", AccessStatus == OFF ? "Off" : AccessStatus == PAUSE ? "Pause" : Mode > 3 ? "N/A" : StrMode[Mode], true, 0);
    MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/NrOfPhases", String(Nr_Of_Phases_Charging), true, 0);
    MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/State", getStateNameWeb(State), true, 0);
    MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/Error", getErrorNameWeb(ErrorFlags), true, 0);
    MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/LoadBl", String(LoadBl), true, 0);
    MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/SolarStopTimer", String(SolarStopTimer), false, 0);
    if (MainsMeter.Type) {
        MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/MainsCurrentL1", String(MainsMeter.Irms[0]), false, 0);
        MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/MainsCurrentL2", String(MainsMeter.Irms[1]), false, 0);
        MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/MainsCurrentL3", String(MainsMeter.Irms[2]), false, 0);
    }
    if (EVMeter.Type) {
        MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/EVChargePower", String(EVMeter.PowerMeasured), false, 0);
        MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/EVEnergyCharged", String(EVMeter.EnergyCharged), true, 0);
        if (EVMeter.Import_active_energy) //only export when not zero, because after boot it is zero = empty value
            MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/EVImportActiveEnergy", String(EVMeter.Import_active_energy), false, 0);
    }
    MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/PairingPin", PairingPin, true, 0);
    MQTTclientSmartEVSE.publish(MQTTSmartEVSEprefix + "/MaxCurrent", String(MaxCurrent * 10), true, 0);
}
#endif


/**
 * Validate setting ranges and dependencies
 */
void validate_settings(void) {
    uint8_t i;
    uint16_t value;

    // If value is out of range, reset it to default value
    for (i = MENU_ENTER + 1;i < MENU_EXIT; i++){
        value = getItemValue(i);
    //    _LOG_A("value %s set to %i\n",MenuStr[i].LCD, value );
        if (value > MenuStr[i].Max || value < MenuStr[i].Min) {
            value = MenuStr[i].Default;
    //        _LOG_A("set default value for %s to %i\n",MenuStr[i].LCD, value );
            setItemValue(i, value);
        }
    }

    // Sensorbox v2 has always address 0x0A
    if (MainsMeter.Type == EM_SENSORBOX) MainsMeter.Address = 0x0A;
    
    // Erase all RFID cards from ram + eeprom if set to EraseAll
    if (RFIDReader == 5) {
        DeleteAllRFID();
        setItemValue(MENU_RFIDREADER, 0);                                       // RFID Reader Disabled
    }
    if (LoadBl >= 2 && EnableC2 == AUTO) {                                      // AUTO not supported on slaves
        EnableC2 = NOT_PRESENT;
    }

    // Update master node config; for v4 this is taken care of when receiving the EVMeterType/Address
    if (LoadBl < 2) {
        Node[0].EVMeter = EVMeter.Type;
        Node[0].EVAddress = EVMeter.Address;
    }
    // Default to modbus input registers
    if (EMConfig[EM_CUSTOM].Function != 3) EMConfig[EM_CUSTOM].Function = 4;

    // Backward compatibility < 2.20
    if (EMConfig[EM_CUSTOM].IRegister == 8 || EMConfig[EM_CUSTOM].URegister == 8 || EMConfig[EM_CUSTOM].PRegister == 8 || EMConfig[EM_CUSTOM].ERegister == 8) {
        EMConfig[EM_CUSTOM].DataType = MB_DATATYPE_FLOAT32;
        EMConfig[EM_CUSTOM].IRegister = 0;
        EMConfig[EM_CUSTOM].URegister = 0;
        EMConfig[EM_CUSTOM].PRegister = 0;
        EMConfig[EM_CUSTOM].ERegister = 0;
    }

    // If the address of the MainsMeter or EVmeter on a Node has changed, we must re-register the Modbus workers.
    if (LoadBl > 1) {
        if (EVMeter.Type && EVMeter.Type != EM_API && EVMeter.Type != EM_HOMEWIZARD) MBserver.registerWorker(EVMeter.Address, ANY_FUNCTION_CODE, &MBEVMeterResponse);
    }
    MainsMeter.setTimeout(COMM_TIMEOUT);
    EVMeter.setTimeout(COMM_TIMEOUT);                                             // Short Delay, to clear the error message for ~10 seconds.
    CircuitMeter.setTimeout(COMM_CIRCTIMEOUT);
}


// Returns the "intervals" part as a JSON string (array only)
// Example output: [{"start":300,"power":11000},{"start":960,"power":3680}]
String GetIntervalString(void) {
    // intervals_json cache is 128 bytes; 512 of ArduinoJson pool fits ~8 entries (plenty).
    StaticJsonDocument<512> tempDoc;            // Stack-allocated
    JsonArray arr = tempDoc.to<JsonArray>();    // Root is directly an array

    CapacityNode* n = first_interval;
    while (n) {
        JsonObject obj = arr.createNestedObject();
        obj["start"] = n->start_minutes;
        obj["power"] = n->max_power_watts;
        n = n->next;
    }

    String jsonResult;
    serializeJson(arr, jsonResult);             // Compact serialization

    return jsonResult;
}


// Puts a JSON string into the capacitynode structure
void SetIntervalString(String jsonStr) {
    StaticJsonDocument<512> doc;
    DeserializationError error = deserializeJson(doc, jsonStr);
    if (error) {
        _LOG_A("DeserializeJson() failed: %s.\n", error.c_str());
    } else if (doc.is<JsonArray>()) {
        // free_intervals();
        int count = 0;
        CapacityNode* current = first_interval;
        while (current) {
            CapacityNode* temp = current;
            current = current->next;
            free(temp);
            count++;
        }
        first_interval = nullptr;
        _LOG_V("Freed %d interval nodes\n", count);
        CapacityNode* tail = nullptr;
        JsonArray arr = doc.as<JsonArray>();
        // parse commandline
        for (JsonVariant v : arr) {
            JsonObject obj = v.as<JsonObject>();
            if (!obj["start"].is<uint16_t>() || !obj["power"].is<int32_t>()) continue;
            uint16_t start = obj["start"].as<uint16_t>();
            int32_t  power = obj["power"].as<int32_t>();

            if (start > 1439) continue;

            CapacityNode* node = (CapacityNode*)malloc(sizeof(CapacityNode));
            if (!node) break;

            node->start_minutes   = start;
            node->max_power_watts = power;
            node->next            = nullptr;

            if (!first_interval) {
                first_interval = node;
            } else {
                tail->next = node;
            }
            tail = node;
        }

    }
}


void read_settings() {
    
    // Open preferences. true = read only,  false = read/write
    // If "settings" does not exist, it will be created, and initialized with the default values
    if (preferences.begin("settings", false) ) {                                
        bool Initialized = preferences.isKey("Config");
        Config = preferences.getUChar("Config", CONFIG); 
        Lock = preferences.getUChar("Lock", LOCK); 
        Mode = preferences.getUChar("Mode", MODE); 
        AccessStatus = (AccessStatus_t) preferences.getUChar("Access", ON);
        if (preferences.isKey("CardOffset")) {
            CardOffset = preferences.getUChar("CardOffset", CARD_OFFSET);
            //write the old 8 bits value to the new 16 bits value
            preferences.putUShort("CardOffs16", CardOffset);
            preferences.remove("CardOffset");
        }
        else
            CardOffset = preferences.getUShort("CardOffs16", CARD_OFFSET);
        LoadBl = preferences.getUChar("LoadBl", LOADBL); 
        MaxMains = preferences.getUShort("MaxMains", MAX_MAINS); 
        MaxSumMains = preferences.getUShort("MaxSumMains", MAX_SUMMAINS);
        if (!preferences.isKey("CapacityMode")) {
            //old firmware has not yet introduced CapacityMode, so do it here:
            if (MaxSumMains) //enabled, so CapacityMode FIXED
                preferences.putUShort("CapacityMode", FIXED);
            else //disabled so CapacityMode CAP_DISABLED
                preferences.putUShort("CapacityMode", CAP_DISABLED);
        }
        CapacityMode = (CapacityMode_t) preferences.getUShort("CapacityMode", CAP_DISABLED);
        MaxSumMainsTime = preferences.getUShort("MaxSumMainsTime", MAX_SUMMAINSTIME);
        MaxCurrent = preferences.getUShort("MaxCurrent", MAX_CURRENT); 
        MinCurrent = preferences.getUShort("MinCurrent", MIN_CURRENT); 
        MaxCircuit = preferences.getUShort("MaxCircuit", MAX_CIRCUIT); 
        Switch = preferences.getUChar("Switch", SWITCH); 
        RCmon = preferences.getUChar("RCmon", RC_MON); 
        StartCurrent = preferences.getUShort("StartCurrent", START_CURRENT); 
        StopTime = preferences.getUShort("StopTime", STOP_TIME); 
        ImportCurrent = preferences.getUShort("ImportCurrent",IMPORT_CURRENT);
        Grid = preferences.getUChar("Grid",GRID);
        SB2_WIFImode = preferences.getUChar("SB2WIFImode",SB2_WIFI_MODE);
        RFIDReader = preferences.getUChar("RFIDReader",RFID_READER);

        MainsMeter.Type = preferences.getUChar("MainsMeter", MAINS_METER);
        MainsMeter.Address = preferences.getUChar("MainsMAddress",MAINS_METER_ADDRESS);
        strncpy(MainsMeter.DeviceHostName, preferences.getString("MainsHostName", "").c_str(), sizeof(MainsMeter.DeviceHostName));
        MainsMeter.DeviceHostName[sizeof(MainsMeter.DeviceHostName) - 1] = '\0';
        MainsMeter.HostMenuSelection = 1; // Ensure HostMenuSelection is initialized to show the current saved hostname
        EVMeter.Type = preferences.getUChar("EVMeter",EV_METER);
        EVMeter.Address = preferences.getUChar("EVMeterAddress",EV_METER_ADDRESS);
        strncpy(EVMeter.DeviceHostName, preferences.getString("EVMeterHostName", "").c_str(), sizeof(EVMeter.DeviceHostName));
        EVMeter.DeviceHostName[sizeof(EVMeter.DeviceHostName) - 1] = '\0';
        EVMeter.HostMenuSelection = 1; // Ensure HostMenuSelection is initialized to show the current saved hostname
        CircuitMeter.Type = preferences.getUChar("CircuitMeter",CIRCUIT_METER);
        CircuitMeter.Address = preferences.getUChar("CircuitMAddress",CIRCUIT_METER_ADDRESS);
        strncpy(CircuitMeter.DeviceHostName, preferences.getString("CircuitHostName", "").c_str(), sizeof(CircuitMeter.DeviceHostName));
        CircuitMeter.DeviceHostName[sizeof(CircuitMeter.DeviceHostName) - 1] = '\0';
        CircuitMeter.HostMenuSelection = 1; // Ensure HostMenuSelection is initialized to show the current saved hostname
        EMConfig[EM_CUSTOM].Endianness = preferences.getUChar("EMEndianness",EMCUSTOM_ENDIANESS);
        EMConfig[EM_CUSTOM].IRegister = preferences.getUShort("EMIRegister",EMCUSTOM_IREGISTER);
        EMConfig[EM_CUSTOM].IDivisor = preferences.getUChar("EMIDivisor",EMCUSTOM_IDIVISOR);
        EMConfig[EM_CUSTOM].URegister = preferences.getUShort("EMURegister",EMCUSTOM_UREGISTER);
        EMConfig[EM_CUSTOM].UDivisor = preferences.getUChar("EMUDivisor",EMCUSTOM_UDIVISOR);
        EMConfig[EM_CUSTOM].PRegister = preferences.getUShort("EMPRegister",EMCUSTOM_PREGISTER);
        EMConfig[EM_CUSTOM].PDivisor = preferences.getUChar("EMPDivisor",EMCUSTOM_PDIVISOR);
        EMConfig[EM_CUSTOM].ERegister = preferences.getUShort("EMERegister",EMCUSTOM_EREGISTER);
        EMConfig[EM_CUSTOM].EDivisor = preferences.getUChar("EMEDivisor",EMCUSTOM_EDIVISOR);
        EMConfig[EM_CUSTOM].DataType = (mb_datatype)preferences.getUChar("EMDataType",EMCUSTOM_DATATYPE);
        EMConfig[EM_CUSTOM].Function = preferences.getUChar("EMFunction",EMCUSTOM_FUNCTION);
        WIFImode = preferences.getUChar("WIFImode",WIFI_MODE);
        DelayedStartTime.epoch2 = preferences.getULong("DelayedStartTim", DELAYEDSTARTTIME); //epoch2 is 4 bytes long on arduino; NVS key has reached max size
        DelayedStopTime.epoch2 = preferences.getULong("DelayedStopTime", DELAYEDSTOPTIME);    //epoch2 is 4 bytes long on arduino
        DelayedRepeat = preferences.getUShort("DelayedRepeat", 0);
        LCDlock = preferences.getUChar("LCDlock", LCD_LOCK);
        CableLock = preferences.getUChar("CableLock", CABLE_LOCK);
        LCDPin = preferences.getUShort("LCDPin", 0);
        AutoUpdate = preferences.getUChar("AutoUpdate", AUTOUPDATE);
        MQTTSmartServer = preferences.getBool("MQTTSmartServer", APPSERVER);

        EnableC2 = (EnableC2_t) preferences.getUShort("EnableC2", ENABLE_C2);
        String Interval = preferences.getString("intervals_json", "");
        SetIntervalString(Interval);
#if MODEM
        strncpy(RequiredEVCCID, preferences.getString("RequiredEVCCID", "").c_str(), sizeof(RequiredEVCCID));
#endif
        maxTemp = preferences.getUShort("maxTemp", MAX_TEMPERATURE);
        LedMode = preferences.getUChar("LedMode", 0);
        OcppMode = preferences.getUChar("OcppMode", OCPP_MODE);
        WebhookEnabled = preferences.getUChar("WebhookEnabled", WEBHOOK_ENABLED_DEFAULT);
        strncpy(WebhookUrl, preferences.getString("WebhookUrl", "").c_str(), sizeof(WebhookUrl) - 1);
        WebhookUrl[sizeof(WebhookUrl) - 1] = '\0';
        strncpy(WebhookToken, preferences.getString("WebhookToken", "").c_str(), sizeof(WebhookToken) - 1);
        WebhookToken[sizeof(WebhookToken) - 1] = '\0';
        strncpy(WebhookCustomerRef, preferences.getString("WebhookCustomerRef", "").c_str(), sizeof(WebhookCustomerRef) - 1);
        WebhookCustomerRef[sizeof(WebhookCustomerRef) - 1] = '\0';
        strncpy(WebhookChargerId, preferences.getString("WebhookChargerId", "").c_str(), sizeof(WebhookChargerId) - 1);
        WebhookChargerId[sizeof(WebhookChargerId) - 1] = '\0';
        strncpy(WebhookTemplate, preferences.getString("WebhookTemplate", WEBHOOK_DEFAULT_TEMPLATE).c_str(), sizeof(WebhookTemplate) - 1);
        WebhookTemplate[sizeof(WebhookTemplate) - 1] = '\0';
        strncpy(WebhookCA, preferences.getString("WebhookCA", "").c_str(), sizeof(WebhookCA) - 1);
        WebhookCA[sizeof(WebhookCA) - 1] = '\0';

        preferences.end();                                  

        // Store settings when not initialized
        if (!Initialized) write_settings();

    } else {
        _LOG_A("Can not open preferences!\n");
    }
}

void write_settings(void) {

    validate_settings();

    // Only write values that have actually changed from cached values
    PREFS_PUT_UCHAR_IF_CHANGED("Config", Config);
    PREFS_PUT_UCHAR_IF_CHANGED("Lock", Lock);
    PREFS_PUT_UCHAR_IF_CHANGED("Mode", Mode);
    PREFS_PUT_UCHAR_IF_CHANGED("Access", AccessStatus);
    PREFS_PUT_USHORT_IF_CHANGED("CardOffs16", CardOffset);
    PREFS_PUT_ULONG_IF_CHANGED("DelayedStartTim", DelayedStartTime.epoch2);
    PREFS_PUT_ULONG_IF_CHANGED("DelayedStopTime", DelayedStopTime.epoch2);
    PREFS_PUT_USHORT_IF_CHANGED("DelayedRepeat", DelayedRepeat);
    PREFS_PUT_UCHAR_IF_CHANGED("LoadBl", LoadBl);
    PREFS_PUT_USHORT_IF_CHANGED("MaxMains", MaxMains);
    PREFS_PUT_USHORT_IF_CHANGED("MaxSumMains", MaxSumMains);
    PREFS_PUT_USHORT_IF_CHANGED("MaxSumMainsTime", MaxSumMainsTime);
    PREFS_PUT_USHORT_IF_CHANGED("MaxCurrent", MaxCurrent);
    PREFS_PUT_USHORT_IF_CHANGED("MinCurrent", MinCurrent);
    PREFS_PUT_USHORT_IF_CHANGED("MaxCircuit", MaxCircuit);
    PREFS_PUT_UCHAR_IF_CHANGED("Switch", Switch);
    PREFS_PUT_UCHAR_IF_CHANGED("RCmon", RCmon);
    PREFS_PUT_USHORT_IF_CHANGED("StartCurrent", StartCurrent);
    PREFS_PUT_USHORT_IF_CHANGED("StopTime", StopTime);
    PREFS_PUT_USHORT_IF_CHANGED("ImportCurrent", ImportCurrent);
    PREFS_PUT_UCHAR_IF_CHANGED("Grid", Grid);
    PREFS_PUT_UCHAR_IF_CHANGED("SB2WIFImode", SB2_WIFImode);
    PREFS_PUT_UCHAR_IF_CHANGED("RFIDReader", RFIDReader);

    PREFS_PUT_UCHAR_IF_CHANGED("MainsMeter", MainsMeter.Type);
    PREFS_PUT_UCHAR_IF_CHANGED("MainsMAddress", MainsMeter.Address);
    PREFS_PUT_STRING_IF_CHANGED("MainsHostName", MainsMeter.DeviceHostName);
    PREFS_PUT_UCHAR_IF_CHANGED("EVMeter", EVMeter.Type);
    PREFS_PUT_UCHAR_IF_CHANGED("EVMeterAddress", EVMeter.Address);
    PREFS_PUT_STRING_IF_CHANGED("EVMeterHostName", EVMeter.DeviceHostName);
    PREFS_PUT_STRING_IF_CHANGED("CircuitHostName", CircuitMeter.DeviceHostName);
    PREFS_PUT_UCHAR_IF_CHANGED("CircuitMeter", CircuitMeter.Type);
    PREFS_PUT_UCHAR_IF_CHANGED("CircuitMAddress", CircuitMeter.Address);
    PREFS_PUT_UCHAR_IF_CHANGED("EMEndianness", EMConfig[EM_CUSTOM].Endianness);
    PREFS_PUT_USHORT_IF_CHANGED("EMIRegister", EMConfig[EM_CUSTOM].IRegister);
    PREFS_PUT_UCHAR_IF_CHANGED("EMIDivisor", EMConfig[EM_CUSTOM].IDivisor);
    PREFS_PUT_USHORT_IF_CHANGED("EMURegister", EMConfig[EM_CUSTOM].URegister);
    PREFS_PUT_UCHAR_IF_CHANGED("EMUDivisor", EMConfig[EM_CUSTOM].UDivisor);
    PREFS_PUT_USHORT_IF_CHANGED("EMPRegister", EMConfig[EM_CUSTOM].PRegister);
    PREFS_PUT_UCHAR_IF_CHANGED("EMPDivisor", EMConfig[EM_CUSTOM].PDivisor);
    PREFS_PUT_USHORT_IF_CHANGED("EMERegister", EMConfig[EM_CUSTOM].ERegister);
    PREFS_PUT_UCHAR_IF_CHANGED("EMEDivisor", EMConfig[EM_CUSTOM].EDivisor);
    PREFS_PUT_UCHAR_IF_CHANGED("EMDataType", EMConfig[EM_CUSTOM].DataType);
    PREFS_PUT_UCHAR_IF_CHANGED("EMFunction", EMConfig[EM_CUSTOM].Function);
    PREFS_PUT_UCHAR_IF_CHANGED("WIFImode", WIFImode);
    PREFS_PUT_USHORT_IF_CHANGED("EnableC2", EnableC2);
    PREFS_PUT_USHORT_IF_CHANGED("CapacityMode", CapacityMode);
    static String intervals;
    intervals = GetIntervalString();  // Build once, reuse.
    PREFS_PUT_STRING_IF_CHANGED("intervals_json", intervals);
#if MODEM
    PREFS_PUT_STRING_IF_CHANGED("RequiredEVCCID", RequiredEVCCID);
#endif
    PREFS_PUT_USHORT_IF_CHANGED("maxTemp", maxTemp);
    PREFS_PUT_UCHAR_IF_CHANGED("AutoUpdate", AutoUpdate);
    PREFS_PUT_UCHAR_IF_CHANGED("LCDlock", LCDlock);
    PREFS_PUT_UCHAR_IF_CHANGED("CableLock", CableLock);
    PREFS_PUT_USHORT_IF_CHANGED("LCDPin", LCDPin);
    PREFS_PUT_BOOL_IF_CHANGED("MQTTSmartServer", MQTTSmartServer);
    PREFS_PUT_UCHAR_IF_CHANGED("LedMode", LedMode);
    PREFS_PUT_UCHAR_IF_CHANGED("OcppMode", OcppMode);
    PREFS_PUT_UCHAR_IF_CHANGED("WebhookEnabled", WebhookEnabled);
    PREFS_PUT_STRING_IF_CHANGED("WebhookUrl", WebhookUrl);
    PREFS_PUT_STRING_IF_CHANGED("WebhookToken", WebhookToken);
    PREFS_PUT_STRING_IF_CHANGED("WebhookCustomerRef", WebhookCustomerRef);
    PREFS_PUT_STRING_IF_CHANGED("WebhookChargerId", WebhookChargerId);
    PREFS_PUT_STRING_IF_CHANGED("WebhookTemplate", WebhookTemplate);
    PREFS_PUT_STRING_IF_CHANGED("WebhookCA", WebhookCA);

    _LOG_I("settings saved\n");

    if (LoadBl == 1) {                                                          // Master mode
        // Broadcast settings to other controllers
        BroadcastSettings();
    }

    ConfigChanged = 1;                                                          // FIXME this variable never reset to 0?
}


/* Takes TimeString in format
 * String = "2023-04-14T11:31"
 * and store it in the DelayedTimeStruct
 * returns 0 on success, 1 on failure
*/
int StoreTimeString(String DelayedTimeStr, DelayedTimeStruct *DelayedTime) {
    // Parse the time string
    tm delayedtime_tm = {};
    if (strptime(DelayedTimeStr.c_str(), "%Y-%m-%dT%H:%M", &delayedtime_tm)) {
        delayedtime_tm.tm_isdst = -1;                 //so mktime is going to figure out whether DST is there or not
        DelayedTime->epoch2 = mktime(&delayedtime_tm) - EPOCH2_OFFSET;
        // Compare the times
        time_t now = time(nullptr);             //get current local time
        struct tm tm_now;
        DelayedTime->diff = DelayedTime->epoch2 - (mktime(localtime_r(&now, &tm_now)) - EPOCH2_OFFSET);
        return 0;
    }
    //error TODO not sure whether we keep the old time or reset it to zero?
    //DelayedTime.epoch2 = 0;
    //DelayedTime.diff = 0;
    return 1;
}


#if MODEM
// Recompute State of Charge, in case we have a known initial state of charge
// This function is called by kWh logic and after an EV state update through API, Serial or MQTT
void RecomputeSoC(void) {
    if (InitialSoC > 0 && FullSoC > 0 && EnergyCapacity > 0) {
        if (InitialSoC == FullSoC) {
            // We're already at full SoC
            ComputedSoC = FullSoC;
            RemainingSoC = 0;
            TimeUntilFull = -1;
        } else {
            int EnergyRemaining = -1;
            int TargetEnergyCapacity = (FullSoC / 100.f) * EnergyCapacity;

            if (EnergyRequest > 0) {
                // Attempt to use EnergyRequest to determine SoC with greater accuracy
                EnergyRemaining = EVMeter.EnergyCharged > 0 ? (EnergyRequest - EVMeter.EnergyCharged) : EnergyRequest;
            } else {
                // We use a rough estimation based on FullSoC and EnergyCapacity
                EnergyRemaining = TargetEnergyCapacity - (EVMeter.EnergyCharged + (InitialSoC / 100.f) * EnergyCapacity);
            }

            RemainingSoC = ((FullSoC * EnergyRemaining) / TargetEnergyCapacity);
            ComputedSoC = RemainingSoC > 1 ? (FullSoC - RemainingSoC) : FullSoC;

            // Only attempt to compute the SoC and TimeUntilFull if we have a EnergyRemaining and PowerMeasured
            if (EnergyRemaining > -1) {
                int TimeToGo = -1;
                // Do a very simple estimation in seconds until car would reach FullSoC according to current charging power
                if (EVMeter.PowerMeasured > 0) {
                    // Use real-time PowerMeasured data if available
                    TimeToGo = (3600 * EnergyRemaining) / EVMeter.PowerMeasured;
                } else if (Mode != MODE_SOLAR && MaxCapacity != 0) { //prevent divide by zero
                    // Else, fall back on the theoretical maximum of the cable + nr of phases
                    TimeToGo = (3600 * EnergyRemaining) / (MaxCapacity * (Nr_Of_Phases_Charging * 230));
                }

                // Wait until we have a somewhat sensible estimation while still respecting granny chargers
                if (TimeToGo < 100000) {
                    TimeUntilFull = TimeToGo;
                }
            }

            // We can't possibly charge to over 100% SoC
            if (ComputedSoC > FullSoC) {
                ComputedSoC = FullSoC;
                RemainingSoC = 0;
                TimeUntilFull = -1;
            }

            _LOG_I("SoC: EnergyRemaining %i RemaningSoC %i EnergyRequest %i EnergyCharged %i EnergyCapacity %i ComputedSoC %i FullSoC %i TimeUntilFull %i TargetEnergyCapacity %i\n", EnergyRemaining, RemainingSoC, EnergyRequest, EVMeter.EnergyCharged, EnergyCapacity, ComputedSoC, FullSoC, TimeUntilFull, TargetEnergyCapacity);
        }
    } else {
        if (TimeUntilFull != -1) TimeUntilFull = -1;
    }
    // There's also the possibility an external API/app is used for SoC info. In such case, we allow setting ComputedSoC directly.
}


// EV disconnected from charger. Triggered after 60 seconds of disconnect
// This is done so we can "re-plug" the car in the Modem process without triggering disconnect events
void DisconnectEvent(void){
    _LOG_A("EV disconnected for a while. Resetting SoC states");
    uint8_t ModemStage = 0; // Enable Modem states again
    InitialSoC = -1;
    FullSoC = -1;
    RemainingSoC = -1;
    ComputedSoC = -1;
    EnergyCapacity = -1;
    EnergyRequest = -1;
    TimeUntilFull = -1;
    strncpy(EVCCID, "", sizeof(EVCCID));
}
#endif //MODEM


//make mongoose 7.14 compatible with 7.13
#define mg_http_match_uri(X,Y) mg_match(X->uri, mg_str(Y), NULL)

// Print adapter that streams ArduinoJson output as HTTP chunks, avoiding the
// intermediate `String json; serializeJson(doc, json);` allocation which
// otherwise peaks at ~2x the serialized size on the heap.
struct MgChunkPrint : public Print {
    struct mg_connection *c;
    uint8_t buf[256];
    size_t n = 0;
    MgChunkPrint(struct mg_connection *cc) : c(cc) {}
    void flushBuf() { if (n) { mg_http_write_chunk(c, (const char*)buf, n); n = 0; } }
    size_t write(uint8_t b) override {
        buf[n++] = b;
        if (n == sizeof(buf)) flushBuf();
        return 1;
    }
    size_t write(const uint8_t *p, size_t l) override {
        size_t orig = l;
        while (l) {
            size_t s = sizeof(buf) - n;
            if (s > l) s = l;
            memcpy(buf + n, p, s); n += s; p += s; l -= s;
            if (n == sizeof(buf)) flushBuf();
        }
        return orig;
    }
    ~MgChunkPrint() { flushBuf(); mg_http_write_chunk(c, "", 0); }
};

// handles URI, returns true if handled, false if not
bool handle_URI(struct mg_connection *c, struct mg_http_message *hm,  webServerRequest* request) {
//    if (mg_match(hm->uri, mg_str("/settings"), NULL)) {               // REST API call?
    if (mg_http_match_uri(hm, "/settings")) {                            // REST API call?
      if (!memcmp("GET", hm->method.buf, hm->method.len)) {                     // if GET
        String mode = "N/A";
        int modeId = -1;
        if(AccessStatus == OFF)  {
            mode = "OFF";
            modeId=0;
        } else if(AccessStatus == PAUSE)  {
            mode = "PAUSE";
            modeId=4;
        } else {
            switch(Mode) {
                case MODE_NORMAL: mode = "NORMAL"; modeId=1; break;
                case MODE_SOLAR: mode = "SOLAR"; modeId=2; break;
                case MODE_SMART: mode = "SMART"; modeId=3; break;
            }
        }
        if (mode == "N/A") { //this should never happen, but it does
            _LOG_A("ERROR: mode=%s, Mode=%u, modeId=%d, AccessStatus=%u.\n", mode.c_str(), Mode, modeId, AccessStatus);
        }
        String backlight = "N/A";
        switch(BacklightSet) {
            case 0: backlight = "OFF"; break;
            case 1: backlight = "ON"; break;
            case 2: backlight = "DIMMED"; break;
        }
        String evstate = StrStateNameWeb[State];
        String error = getErrorNameWeb(ErrorFlags);
        int errorId = getErrorId(ErrorFlags);

        if (ErrorFlags & LESS_6A) {
            evstate += " - " + error;
            error = "None";
            errorId = 0;
        }

        boolean evConnected = pilot != PILOT_12V;                    //when access bit = 1, p.ex. in OFF mode, the STATEs are no longer updated

        // Static doc: allocated once on first /settings GET, reused forever.
        // Avoids ~3 KB heap churn every few seconds when the web statuspage polls.
        static DynamicJsonDocument doc(3072); // https://arduinojson.org/v6/assistant/
        doc.clear();
        doc["version"] = String(VERSION);
        doc["serialnr"] = serialnr;
        doc["mode"] = mode;
        doc["mode_id"] = modeId;
        doc["car_connected"] = evConnected;

        if(WiFi.isConnected()) {
            switch(WiFi.status()) {
                case WL_NO_SHIELD:          doc["wifi"]["status"] = "WL_NO_SHIELD"; break;
                case WL_IDLE_STATUS:        doc["wifi"]["status"] = "WL_IDLE_STATUS"; break;
                case WL_NO_SSID_AVAIL:      doc["wifi"]["status"] = "WL_NO_SSID_AVAIL"; break;
                case WL_SCAN_COMPLETED:     doc["wifi"]["status"] = "WL_SCAN_COMPLETED"; break;
                case WL_CONNECTED:          doc["wifi"]["status"] = "WL_CONNECTED"; break;
                case WL_CONNECT_FAILED:     doc["wifi"]["status"] = "WL_CONNECT_FAILED"; break;
                case WL_CONNECTION_LOST:    doc["wifi"]["status"] = "WL_CONNECTION_LOST"; break;
                case WL_DISCONNECTED:       doc["wifi"]["status"] = "WL_DISCONNECTED"; break;
                default:                    doc["wifi"]["status"] = "UNKNOWN"; break;
            }

            doc["wifi"]["ssid"] = WiFi.SSID();    
            doc["wifi"]["rssi"] = WiFi.RSSI();    
            doc["wifi"]["bssid"] = WiFi.BSSIDstr();  
        }

        doc["eth"]["present"] = EthPresent;
        doc["eth"]["connected"] = EthConnected;
        doc["eth"]["has_ip"] = EthHasIP;
        if (EthHasIP) {
            doc["eth"]["ip"] = ch390_get_ip();
        }
        if (EthPresent) {
            uint8_t eth_mac[6];
            esp_read_mac(eth_mac, ESP_MAC_ETH);
            char mac_str[18];
            snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
                     eth_mac[0], eth_mac[1], eth_mac[2], eth_mac[3], eth_mac[4], eth_mac[5]);
            doc["eth"]["mac"] = mac_str;
        }
        
        doc["evse"]["temp"] = TempEVSE;
        doc["evse"]["temp_max"] = maxTemp;
        doc["evse"]["connected"] = evConnected;
        doc["evse"]["access"] = AccessStatus;
        doc["evse"]["mode"] = Mode;
        doc["evse"]["loadbl"] = LoadBl;
        doc["evse"]["pwm"] = CurrentPWM;
        doc["evse"]["custombutton"] = CustomButton;
        doc["evse"]["solar_stop_timer"] = SolarStopTimer;
        doc["evse"]["state"] = evstate;
        doc["evse"]["state_id"] = State;
        doc["evse"]["error"] = error;
        doc["evse"]["error_id"] = errorId;
        doc["evse"]["rfidreader"] = StrRFIDReader[RFIDReader];
        doc["evse"]["nrofphases"] = Nr_Of_Phases_Charging;
        doc["evse"]["rfid"] = !RFIDReader ? "Not Installed" : RFIDstatus >= 8 ? "NOSTATUS" : StrRFIDStatusWeb[RFIDstatus];
        if (RFIDReader) {
            char buf[15];
            printRFID(buf);
            doc["evse"]["rfid_lastread"] = buf;
        }

        doc["settings"]["charge_current"] = Balanced[0];
        doc["settings"]["override_current"] = OverrideCurrent;
        doc["settings"]["current_min"] = MinCurrent;
        doc["settings"]["current_max"] = MaxCurrent;
        doc["settings"]["current_main"] = MaxMains;
        doc["settings"]["current_max_circuit"] = MaxCircuit;
        doc["settings"]["current_max_sum_mains"] = MaxSumMains;
        doc["settings"]["max_sum_mains_time"] = MaxSumMainsTime;
        doc["settings"]["solar_max_import"] = ImportCurrent;
        doc["settings"]["solar_start_current"] = StartCurrent;
        doc["settings"]["solar_stop_time"] = StopTime;
        doc["settings"]["enable_C2"] = StrEnableC2[EnableC2];
        doc["settings"]["mains_meter"] = EMConfig[MainsMeter.Type].Desc;
        doc["settings"]["starttime"] = (DelayedStartTime.epoch2 ? DelayedStartTime.epoch2 + EPOCH2_OFFSET : 0);
        doc["settings"]["stoptime"] = (DelayedStopTime.epoch2 ? DelayedStopTime.epoch2 + EPOCH2_OFFSET : 0);
        doc["settings"]["repeat"] = DelayedRepeat;
        doc["settings"]["lcdlock"] = LCDlock;
        doc["settings"]["lock"] = Lock;
        doc["settings"]["cablelock"] = CableLock;
        doc["settings"]["ledmode"] = LedMode;
        doc["settings"]["capacity_mode"] = CapacityMode;
        String intervalsStr = GetIntervalString();
        doc["settings"]["intervals"] = serialized(intervalsStr);   // ArduinoJson magic: parse string as JSON
#if MODEM
            doc["settings"]["required_evccid"] = RequiredEVCCID;
            doc["settings"]["modem"] = "Experiment";
            doc["ev_state"]["initial_soc"] = InitialSoC;
            doc["ev_state"]["remaining_soc"] = RemainingSoC;
            doc["ev_state"]["full_soc"] = FullSoC;
            doc["ev_state"]["energy_capacity"] = EnergyCapacity > 0 ? EnergyCapacity : -1; // Wh
            doc["ev_state"]["energy_request"] = EnergyRequest > 0 ? EnergyRequest : -1; // Wh
            doc["ev_state"]["computed_soc"] = ComputedSoC;
            doc["ev_state"]["evccid"] = EVCCID;
            doc["ev_state"]["time_until_full"] = TimeUntilFull;
#endif

#if MQTT
        doc["mqtt"]["host"] = MQTTHost;
        doc["mqtt"]["port"] = MQTTPort;
        doc["mqtt"]["topic_prefix"] = MQTTprefix;
        doc["mqtt"]["username"] = MQTTuser;
        doc["mqtt"]["password_set"] = MQTTpassword != "";
        doc["mqtt"]["tls"] = MQTTtls;
        if (MQTTclient.connected) {
            doc["mqtt"]["status"] = "Connected";
        } else {
            doc["mqtt"]["status"] = "Disconnected";
        }
        doc["mqtt"]["smartevse_server"] = MQTTSmartServer;
#endif
        doc["ocpp"]["mode"] = OcppMode ? "Enabled" : "Disabled";
        doc["ocpp"]["backend_url"] = OcppWsClient ? OcppWsClient->getBackendUrl() : "";
        doc["ocpp"]["cb_id"] = OcppWsClient ? OcppWsClient->getChargeBoxId() : "";
        doc["ocpp"]["auth_key"] = OcppWsClient ? OcppWsClient->getAuthKey() : "";

        {
            auto freevendMode = MicroOcpp::getConfigurationPublic(MO_CONFIG_EXT_PREFIX "FreeVendActive");
            doc["ocpp"]["auto_auth"] = freevendMode && freevendMode->getBool() ? "Enabled" : "Disabled";
            auto freevendIdTag = MicroOcpp::getConfigurationPublic(MO_CONFIG_EXT_PREFIX "FreeVendIdTag");
            doc["ocpp"]["auto_auth_idtag"] = freevendIdTag ? freevendIdTag->getString() : "";
        }

        if (OcppWsClient && OcppWsClient->isConnected()) {
            doc["ocpp"]["status"] = "Connected";
        } else {
            doc["ocpp"]["status"] = "Disconnected";
        }
        doc["webhook"]["enabled"] = (bool)WebhookEnabled;
        doc["webhook"]["url"] = WebhookUrl;
        doc["webhook"]["token_set"] = WebhookToken[0] != '\0';
        doc["webhook"]["customer_ref"] = WebhookCustomerRef;
        doc["webhook"]["charger_id"] = WebhookChargerId;
        doc["webhook"]["template"] = WebhookTemplate;
        doc["webhook"]["queue"] = (unsigned)webhookQueued();
        doc["webhook"]["ca_set"] = WebhookCA[0] != '\0';
        doc["webhook"]["meter_ok"] = (EVMeter.Type != 0);
        doc["webhook"]["test_result"] = webhookTestPushResult();


        doc["home_battery"]["current"] = homeBatteryCurrent;
        doc["home_battery"]["last_update"] = homeBatteryLastUpdate;

        doc["ev_meter"]["description"] = EMConfig[EVMeter.Type].Desc;
        doc["ev_meter"]["address"] = EVMeter.Address;
        if (EVMeter.Type == EM_HOMEWIZARD) {
            doc["ev_meter"]["host"] = strlen(EVMeter.DeviceHostName) > 0 ? EVMeter.DeviceHostName : "Not Set";
        }
        doc["ev_meter"]["import_active_power"] = EVMeter.PowerMeasured; // Watt
        if (EVMeter.Energy) //only export when not zero, because after boot it is zero = empty value
            doc["ev_meter"]["total_wh"] = EVMeter.Energy; // Wh
        doc["ev_meter"]["charged_wh"] = EVMeter.EnergyCharged; // Wh
        doc["ev_meter"]["currents"]["TOTAL"] = EVMeter.Irms[0] + EVMeter.Irms[1] + EVMeter.Irms[2];
        doc["ev_meter"]["currents"]["L1"] = EVMeter.Irms[0];
        doc["ev_meter"]["currents"]["L2"] = EVMeter.Irms[1];
        doc["ev_meter"]["currents"]["L3"] = EVMeter.Irms[2];

        if (EVMeter.Import_active_energy) //only export when not zero, because after boot it is zero = empty value
            doc["ev_meter"]["import_active_energy"] = EVMeter.Import_active_energy; // Wh
        if (EVMeter.Export_active_energy) //only export when not zero, because after boot it is zero = empty value
            doc["ev_meter"]["export_active_energy"] = EVMeter.Export_active_energy; // Wh

        if (MainsMeter.Import_active_energy) //only export when not zero, because after boot it is zero = empty value
            doc["mains_meter"]["import_active_energy"] = MainsMeter.Import_active_energy; // Wh
        if (MainsMeter.Export_active_energy) //only export when not zero, because after boot it is zero = empty value
            doc["mains_meter"]["export_active_energy"] = MainsMeter.Export_active_energy; // Wh
        if (MainsMeter.Type == EM_HOMEWIZARD) {
            doc["mains_meter"]["host"] = strlen(MainsMeter.DeviceHostName) > 0 ? MainsMeter.DeviceHostName : "Not Set";
        }
        if (CircuitMeter.Type) {
            doc["circuit_meter"]["description"] = EMConfig[CircuitMeter.Type].Desc;
            doc["circuit_meter"]["address"] = CircuitMeter.Address;
            if (CircuitMeter.Type == EM_HOMEWIZARD) {
                doc["circuit_meter"]["host"] = strlen(CircuitMeter.DeviceHostName) > 0 ? CircuitMeter.DeviceHostName : "Not Set";
            }
            doc["circuit_meter"]["currents"]["TOTAL"] = CircuitMeter.Irms[0] + CircuitMeter.Irms[1] + CircuitMeter.Irms[2];
            doc["circuit_meter"]["currents"]["L1"] = CircuitMeter.Irms[0];
            doc["circuit_meter"]["currents"]["L2"] = CircuitMeter.Irms[1];
            doc["circuit_meter"]["currents"]["L3"] = CircuitMeter.Irms[2];
        }

          
        doc["phase_currents"]["TOTAL"] = MainsMeter.Irms[0] + MainsMeter.Irms[1] + MainsMeter.Irms[2];
        doc["phase_currents"]["L1"] = MainsMeter.Irms[0];
        doc["phase_currents"]["L2"] = MainsMeter.Irms[1];
        doc["phase_currents"]["L3"] = MainsMeter.Irms[2];
        doc["phase_currents"]["last_data_update"] = phasesLastUpdate;
        doc["phase_currents"]["original_data"]["TOTAL"] = IrmsOriginal[0] + IrmsOriginal[1] + IrmsOriginal[2];
        doc["phase_currents"]["original_data"]["L1"] = IrmsOriginal[0];
        doc["phase_currents"]["original_data"]["L2"] = IrmsOriginal[1];
        doc["phase_currents"]["original_data"]["L3"] = IrmsOriginal[2];
        
        doc["backlight"]["timer"] = BacklightTimer;
        doc["backlight"]["status"] = backlight;

        doc["color"]["off"]["R"] = ColorOff[0];
        doc["color"]["off"]["G"] = ColorOff[1];
        doc["color"]["off"]["B"] = ColorOff[2];
        doc["color"]["normal"]["R"] = ColorNormal[0];
        doc["color"]["normal"]["G"] = ColorNormal[1];
        doc["color"]["normal"]["B"] = ColorNormal[2];
        doc["color"]["smart"]["R"] = ColorSmart[0];
        doc["color"]["smart"]["G"] = ColorSmart[1];
        doc["color"]["smart"]["B"] = ColorSmart[2];
        doc["color"]["solar"]["R"] = ColorSolar[0];
        doc["color"]["solar"]["G"] = ColorSolar[1];
        doc["color"]["solar"]["B"] = ColorSolar[2];
        doc["color"]["custom"]["R"] = ColorCustom[0];
        doc["color"]["custom"]["G"] = ColorCustom[1];
        doc["color"]["custom"]["B"] = ColorCustom[2];

        mg_printf(c, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                     "Transfer-Encoding: chunked\r\n\r\n");
        { MgChunkPrint out(c); serializeJson(doc, out); }
        return true;
      } else if (!memcmp("POST", hm->method.buf, hm->method.len)) {                     // if POST
        if(request->hasParam("mqtt_update")) {
            return false;                                                       // handled in network.cpp
        }
        DynamicJsonDocument doc(512); // https://arduinojson.org/v6/assistant/

        if(request->hasParam("backlight")) {
            int backlight = request->getParam("backlight")->value().toInt();
            BacklightTimer = backlight * BACKLIGHT;
            //not saved in NVS
            doc["Backlight"] = backlight;
        }

        if(request->hasParam("current_min")) {
            int current = request->getParam("current_min")->value().toInt();
            if(current >= MIN_CURRENT && current <= 16 && LoadBl < 2) {
                MinCurrent = current;
                shadowPrefs.markUShort("MinCurrent", &MinCurrent);
                doc["current_min"] = MinCurrent;
            } else {
                doc["current_min"] = "Value not allowed!";
            }
        }

        if(request->hasParam("capacity_mode")) {
            int val = request->getParam("capacity_mode")->value().toInt();
            if (val >= 0 && val <= 3) {
                CapacityMode = (CapacityMode_t)val;
                shadowPrefs.markUShort("CapacityMode", &CapacityMode);
                if (CapacityMode == CAP_DISABLED) {
                    MaxSumMains = 0;
                    shadowPrefs.markUShort("MaxSumMains", &MaxSumMains);
                }
                doc["capacity_mode"] = val;
            }
        }

        if (request->hasParam("intervals")) {
            static String jsonStr;
            jsonStr = request->getParam("intervals")->value();
            shadowPrefs.markString("intervals_json", &jsonStr);
            SetIntervalString(jsonStr);
        }

        if(request->hasParam("current_max_sum_mains")) {
            int current = request->getParam("current_max_sum_mains")->value().toInt();
            if((current == 0 || (current >= 10 && current <= 600)) && LoadBl < 2) {
                MaxSumMains = current;
                shadowPrefs.markUShort("MaxSumMains", &MaxSumMains);
                doc["current_max_sum_mains"] = MaxSumMains;
            } else {
                doc["current_max_sum_mains"] = "Value not allowed!";
            }
        }

        if(request->hasParam("max_sum_mains_timer")) {
            int time = request->getParam("max_sum_mains_timer")->value().toInt();
            if(time >= 0 && time <= 60 && LoadBl < 2) {
                MaxSumMainsTime = time;
                shadowPrefs.markUShort("MaxSumMainsTime", &MaxSumMainsTime);
                doc["max_sum_mains_time"] = MaxSumMainsTime;
            } else {
                doc["max_sum_mains_time"] = "Value not allowed!";
            }
        }

        if(request->hasParam("disable_override_current")) {
            setOverrideCurrent(0);
            //not saved in NVS
            doc["disable_override_current"] = "OK";
        }

        if(request->hasParam("custombutton")) {
            CustomButton = request->getParam("custombutton")->value().toInt() > 0;
            //not saved in NVS
            doc["custombutton"] = CustomButton;
        }

        if(request->hasParam("mode")) {
            String mode = request->getParam("mode")->value();

            //first check if we have a delayed mode switch
            if(request->hasParam("starttime")) {
                String DelayedStartTimeStr = request->getParam("starttime")->value();
                //string time_str = "2023-04-14T11:31";
                if (!StoreTimeString(DelayedStartTimeStr, &DelayedStartTime)) {
                    //parse OK
                    if (DelayedStartTime.diff > 0)
                        setAccess(OFF);                         //switch to OFF, we are Delayed Charging
                    else {//we are in the past so no delayed charging
                        DelayedStartTime.epoch2 = DELAYEDSTARTTIME;
                        DelayedStopTime.epoch2 = DELAYEDSTOPTIME;
                        DelayedRepeat = 0;
                    }
                }
                else {
                    //we couldn't parse the string, so we are NOT Delayed Charging
                    DelayedStartTime.epoch2 = DELAYEDSTARTTIME;
                    DelayedStopTime.epoch2 = DELAYEDSTOPTIME;
                    DelayedRepeat = 0;
                }

                // so now we might have a starttime and we might be Delayed Charging
                if (DelayedStartTime.epoch2) {
                    //we only accept a DelayedStopTime if we have a valid DelayedStartTime
                    if(request->hasParam("stoptime")) {
                        String DelayedStopTimeStr = request->getParam("stoptime")->value();
                        //string time_str = "2023-04-14T11:31";
                        if (!StoreTimeString(DelayedStopTimeStr, &DelayedStopTime)) {
                            //parse OK
                            if (DelayedStopTime.diff <= 0 || DelayedStopTime.epoch2 <= DelayedStartTime.epoch2)
                                //we are in the past or DelayedStopTime before DelayedStartTime so no DelayedStopTime
                                DelayedStopTime.epoch2 = DELAYEDSTOPTIME;
                        }
                        else
                            //we couldn't parse the string, so no DelayedStopTime
                            DelayedStopTime.epoch2 = DELAYEDSTOPTIME;
                        doc["stoptime"] = (DelayedStopTime.epoch2 ? DelayedStopTime.epoch2 + EPOCH2_OFFSET : 0);
                        if(request->hasParam("repeat")) {
                            int Repeat = request->getParam("repeat")->value().toInt();
                            if (Repeat >= 0 && Repeat <= 1) {                                   //boundary check
                                DelayedRepeat = Repeat;
                                doc["repeat"] = Repeat;
                            }
                        }
                    }

                }
                doc["starttime"] = (DelayedStartTime.epoch2 ? DelayedStartTime.epoch2 + EPOCH2_OFFSET : 0);
            } else
                DelayedStartTime.epoch2 = DELAYEDSTARTTIME;

            //setMode will save all settings, so no need to save mode or delayed times here
            switch(mode.toInt()) {
                case 0: // OFF
                    setAccess(OFF);
                    break;
                case 1:
                    setMode(MODE_NORMAL);
                    break;
                case 2:
                    setMode(MODE_SOLAR);
                    break;
                case 3:
                    setMode(MODE_SMART);
                    break;
                case 4: // PAUSE
                    setAccess(PAUSE);
                    break;
                default:
                    mode = "Value not allowed!";
            }
            doc["mode"] = mode;
        }

        if(request->hasParam("enable_C2")) {
            EnableC2 = (EnableC2_t) request->getParam("enable_C2")->value().toInt();
            shadowPrefs.markUShort("EnableC2", &EnableC2);
            doc["settings"]["enable_C2"] = StrEnableC2[EnableC2];
        }

        if(request->hasParam("stop_timer")) {
            int stop_timer = request->getParam("stop_timer")->value().toInt();

            if(stop_timer >= 0 && stop_timer <= 60) {
                StopTime = stop_timer;
                shadowPrefs.markUShort("StopTime", &StopTime);
                doc["stop_timer"] = true;
            } else {
                doc["stop_timer"] = false;
            }

        }

        if(Mode == MODE_NORMAL || Mode == MODE_SMART) {
            if(request->hasParam("override_current")) {
                int current = request->getParam("override_current")->value().toInt();
                if (LoadBl < 2 && (current == 0 || (current >= ( MinCurrent * 10 ) && current <= ( MaxCurrent * 10 )))) { //OverrideCurrent not possible on Slave
                    setOverrideCurrent(current);
                    doc["override_current"] = OverrideCurrent;
                } else {
                    doc["override_current"] = "Value not allowed!";
                }
            }
        }

        if(request->hasParam("solar_start_current")) {
            int current = request->getParam("solar_start_current")->value().toInt();
            if(current >= 0 && current <= 48) {
                StartCurrent = current;
                shadowPrefs.markUShort("StartCurrent", &StartCurrent);
                doc["solar_start_current"] = StartCurrent;
            } else {
                doc["solar_start_current"] = "Value not allowed!";
            }
        }

        if(request->hasParam("solar_max_import")) {
            int current = request->getParam("solar_max_import")->value().toInt();
            if(current >= 0 && current <= 48) {
                ImportCurrent = current;
                shadowPrefs.markUShort("ImportCurrent", &ImportCurrent);
                doc["solar_max_import"] = ImportCurrent;
            } else {
                doc["solar_max_import"] = "Value not allowed!";
            }
        }

        //special section to post stuff for experimenting with an ISO15118 modem
        if(request->hasParam("override_pwm")) {
            int pwm = request->getParam("override_pwm")->value().toInt();
            if (pwm == 0){
                PILOT_DISCONNECTED;
                CPDutyOverride = true;
            } else if (pwm < 0){
                PILOT_CONNECTED;
                CPDutyOverride = false;
                pwm = 100; // 10% until next loop, to be safe, corresponds to 6A
            } else{
                PILOT_CONNECTED;
                CPDutyOverride = true;
            }

            SetCPDuty(pwm);
            doc["override_pwm"] = pwm;
        }
#if MODEM
        //allow basic plug 'n charge based on evccid
        //if required_evccid is set to a value, SmartEVSE will only allow charging requests from said EVCCID
        if(request->hasParam("required_evccid")) {
            if (request->getParam("required_evccid")->value().length() <= 32) {
                strncpy(RequiredEVCCID, request->getParam("required_evccid")->value().c_str(), sizeof(RequiredEVCCID));
                doc["required_evccid"] = RequiredEVCCID;
                shadowPrefs.markString("RequiredEVCCID", &RequiredEVCCID);
            } else {
                doc["required_evccid"] = "EVCCID too long (max 32 char)";
            }
        }
#endif
        if(request->hasParam("lcdlock")) {
            int lock = request->getParam("lcdlock")->value().toInt();
            if (lock >= 0 && lock <= 1) {                                   //boundary check
                LCDlock = lock;
                shadowPrefs.markUChar("LCDlock", &LCDlock);
                doc["lcdlock"] = lock;
            }
        }

        if(request->hasParam("cablelock")) {
            int c_lock = request->getParam("cablelock")->value().toInt();
            if (c_lock >= 0 && c_lock <= 1) {                               //boundary check
                CableLock = c_lock;
                shadowPrefs.markUChar("CableLock", &CableLock);
                doc["cablelock"] = c_lock;
            }
        }

        if(request->hasParam("ocpp_update")) {
            if (request->getParam("ocpp_update")->value().toInt() == 1) {

                if(request->hasParam("ocpp_mode")) {
                    OcppMode = request->getParam("ocpp_mode")->value().toInt();
                    shadowPrefs.markUChar("OcppMode", &OcppMode);
                    doc["ocpp_mode"] = OcppMode;
                }

                if(request->hasParam("ocpp_backend_url")) {
                    if (OcppWsClient) {
                        OcppWsClient->setBackendUrl(request->getParam("ocpp_backend_url")->value().c_str());
                        doc["ocpp_backend_url"] = OcppWsClient->getBackendUrl();
                    } else {
                        doc["ocpp_backend_url"] = "Can only update when OCPP enabled";
                    }
                }

                if(request->hasParam("ocpp_cb_id")) {
                    if (OcppWsClient) {
                        OcppWsClient->setChargeBoxId(request->getParam("ocpp_cb_id")->value().c_str());
                        doc["ocpp_cb_id"] = OcppWsClient->getChargeBoxId();
                    } else {
                        doc["ocpp_cb_id"] = "Can only update when OCPP enabled";
                    }
                }

                if(request->hasParam("ocpp_auth_key")) {
                    if (OcppWsClient) {
                        OcppWsClient->setAuthKey(request->getParam("ocpp_auth_key")->value().c_str());
                        doc["ocpp_auth_key"] = OcppWsClient->getAuthKey();
                    } else {
                        doc["ocpp_auth_key"] = "Can only update when OCPP enabled";
                    }
                }

                if(request->hasParam("ocpp_auto_auth")) {
                    auto freevendMode = MicroOcpp::getConfigurationPublic(MO_CONFIG_EXT_PREFIX "FreeVendActive");
                    if (freevendMode) {
                        freevendMode->setBool(request->getParam("ocpp_auto_auth")->value().toInt());
                        doc["ocpp_auto_auth"] = freevendMode->getBool() ? 1 : 0;
                    } else {
                        doc["ocpp_auto_auth"] = "Can only update when OCPP enabled";
                    }
                }

                if(request->hasParam("ocpp_auto_auth_idtag")) {
                    auto freevendIdTag = MicroOcpp::getConfigurationPublic(MO_CONFIG_EXT_PREFIX "FreeVendIdTag");
                    if (freevendIdTag) {
                        freevendIdTag->setString(request->getParam("ocpp_auto_auth_idtag")->value().c_str());
                        doc["ocpp_auto_auth_idtag"] = freevendIdTag->getString();
                    } else {
                        doc["ocpp_auto_auth_idtag"] = "Can only update when OCPP enabled";
                    }
                }

                // Apply changes in OcppWsClient
                if (OcppWsClient) {
                    OcppWsClient->reloadConfigs();
                }
                MicroOcpp::configuration_save();
            }
        }
        if(request->hasParam("webhook_update")) {
            if (request->getParam("webhook_update")->value().toInt() == 1) {

                if(request->hasParam("webhook_enabled")) {
                    int enable = request->getParam("webhook_enabled")->value().toInt();
                    if (enable >= 0 && enable <= 1) {                               //boundary check
                        if (enable == 1 && EVMeter.Type == 0) {
                            doc["webhook_enabled"] = "EV meter (MID/Modbus) not configured; the webhook needs meter_start_wh/meter_end_wh";
                        } else {
                            WebhookEnabled = enable;
                            shadowPrefs.markUChar("WebhookEnabled", &WebhookEnabled);
                            doc["webhook_enabled"] = WebhookEnabled;
                        }
                    } else {
                        doc["webhook_enabled"] = "Value not allowed!";
                    }
                }

                if(request->hasParam("webhook_url")) {
                    String url = request->getParam("webhook_url")->value();
                    url.trim();
                    if (url.length() < sizeof(WebhookUrl) && (url.length() == 0 ||
                        webhook_url_valid(url.c_str()))) {
                        strncpy(WebhookUrl, url.c_str(), sizeof(WebhookUrl));
                        WebhookUrl[sizeof(WebhookUrl) - 1] = '\0';
                        shadowPrefs.markString("WebhookUrl", &WebhookUrl);
                        doc["webhook_url"] = WebhookUrl;
                    } else {
                        doc["webhook_url"] = "URL too long or invalid (https:// only, TLS verified against Amazon Root CA 1)";
                    }
                }

                if(request->hasParam("webhook_token")) {
                    String token = request->getParam("webhook_token")->value();
                    if (token.length() < sizeof(WebhookToken)) {
                        strncpy(WebhookToken, token.c_str(), sizeof(WebhookToken));
                        WebhookToken[sizeof(WebhookToken) - 1] = '\0';
                        shadowPrefs.markString("WebhookToken", &WebhookToken);
                        doc["webhook_token_set"] = (bool)(WebhookToken[0] != '\0');
                    } else {
                        doc["webhook_token"] = "Token too long (max 128 chars)";
                    }
                }

                if(request->hasParam("webhook_customer_ref")) {
                    String ref = request->getParam("webhook_customer_ref")->value();
                    ref.trim();
                    if (ref.length() < sizeof(WebhookCustomerRef)) {
                        strncpy(WebhookCustomerRef, ref.c_str(), sizeof(WebhookCustomerRef));
                        WebhookCustomerRef[sizeof(WebhookCustomerRef) - 1] = '\0';
                        shadowPrefs.markString("WebhookCustomerRef", &WebhookCustomerRef);
                        doc["webhook_customer_ref"] = WebhookCustomerRef;
                    } else {
                        doc["webhook_customer_ref"] = "Partner customer ref too long (max 64 chars)";
                    }
                }

                if(request->hasParam("webhook_charger_id")) {
                    String charger = request->getParam("webhook_charger_id")->value();
                    charger.trim();
                    if (charger.length() < sizeof(WebhookChargerId)) {
                        strncpy(WebhookChargerId, charger.c_str(), sizeof(WebhookChargerId));
                        WebhookChargerId[sizeof(WebhookChargerId) - 1] = '\0';
                        shadowPrefs.markString("WebhookChargerId", &WebhookChargerId);
                        doc["webhook_charger_id"] = WebhookChargerId;
                    } else {
                        doc["webhook_charger_id"] = "External charger ID too long (max 64 chars)";
                    }
                }

                if(request->hasParam("webhook_template")) {
                    String tmpl = request->getParam("webhook_template")->value();
                    if (tmpl.length() < sizeof(WebhookTemplate)) {
                        strncpy(WebhookTemplate, tmpl.c_str(), sizeof(WebhookTemplate));
                        WebhookTemplate[sizeof(WebhookTemplate) - 1] = '\0';
                        shadowPrefs.markString("WebhookTemplate", &WebhookTemplate);
                        doc["webhook_template"] = "ok";
                    } else {
                        doc["webhook_template"] = "Template too long (max 1024 chars)";
                    }
                }

                if(request->hasParam("webhook_ca")) {
                    String ca = request->getParam("webhook_ca")->value();
                    if (ca.length() == 0) {
                        // empty = unchanged (same pattern as the token field)
                    } else if (ca == "default") {
                        WebhookCA[0] = '\0';      // fall back to the embedded Amazon Root CA 1
                        shadowPrefs.markString("WebhookCA", &WebhookCA);
                        doc["webhook_ca_set"] = false;
                    } else if (ca.length() < sizeof(WebhookCA) && webhook_ca_valid(ca.c_str())) {
                        strncpy(WebhookCA, ca.c_str(), sizeof(WebhookCA) - 1);
                        WebhookCA[sizeof(WebhookCA) - 1] = '\0';
                        shadowPrefs.markString("WebhookCA", &WebhookCA);
                        doc["webhook_ca_set"] = true;
                    } else {
                        doc["webhook_ca"] = "Invalid CA certificate (PEM expected, max 3800 chars)";
                    }
                }
            }
        }
        if(request->hasParam("webhook_test")) {
            if (request->getParam("webhook_test")->value().toInt() == 1) {
                // One-shot test push; runs in the webhook sender task (async),
                // the result shows up in the GET status as webhook.test_result
                int rc = webhookTestPushRequest();
                if (rc == 0) doc["webhook_test"] = "started (result appears in the webhook status)";
                else doc["webhook_test"] = "webhook disabled or URL/token not configured";
            }
        }


        mg_printf(c, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                     "Transfer-Encoding: chunked\r\n\r\n");
        { MgChunkPrint out(c); serializeJson(doc, out); }
        return true;
      }
    } else if (mg_http_match_uri(hm, "/power_day") && !memcmp("GET", hm->method.buf, hm->method.len)) {
        // Stream JSON via HTTP chunked encoding to avoid the ~8 KB DynamicJsonDocument + serialized String
        time_t now = time(NULL);
        struct tm tm_info_buf;
        struct tm *tm_info = localtime_r(&now, &tm_info_buf);
        uint8_t i, idx = tm_info->tm_hour * (3600/CapacityPeriodSeconds) + tm_info->tm_min / (CapacityPeriodSeconds/60);
        idx++; //go to the next time period; since PowerMeasured_Period is circular, this would be the oldest entry

        mg_printf(c, "HTTP/1.1 200 OK\r\n"
                     "Content-Type: application/json\r\n"
                     "Transfer-Encoding: chunked\r\n\r\n");
        mg_http_printf_chunk(c, "{\"power_day\":[");
        for (int x = idx; x < DAY_POINTS + idx; x++) {
            if (x < DAY_POINTS)
                i = x;
            else
                i = x - DAY_POINTS;

            mg_http_printf_chunk(c, "%s{\"time\":\"%02d:%02d\",\"power\":%d}",
                (x == idx) ? "" : ",",
                (i * CapacityPeriodSeconds) / 3600,
                (i * CapacityPeriodSeconds/60) % 60,
                (int)MainsMeter.PowerMeasured_Period[i]);
        }
        mg_http_printf_chunk(c, "]}\r\n");
        mg_http_printf_chunk(c, "");  // terminating empty chunk
        return true;
    } else if (!memcmp("POST", hm->method.buf, hm->method.len) && (
                  mg_http_match_uri(hm, "/color_off")    ||
                  mg_http_match_uri(hm, "/color_normal") ||
                  mg_http_match_uri(hm, "/color_smart")  ||
                  mg_http_match_uri(hm, "/color_solar")  ||
                  mg_http_match_uri(hm, "/color_custom"))) {
        // Unified handler for 5 /color_* POST endpoints. Replaces 5 copies of
        // the same DynamicJsonDocument(200) + String + serializeJson + reply
        // boilerplate; saves both flash and a heap alloc per click.
        static const struct { const char *uri, *key; uint8_t *arr; } cmap[] = {
            { "/color_off",    "off",    ColorOff },
            { "/color_normal", "normal", ColorNormal },
            { "/color_smart",  "smart",  ColorSmart },
            { "/color_solar",  "solar",  ColorSolar },
            { "/color_custom", "custom", ColorCustom },
        };
        const char *key = nullptr; uint8_t *arr = nullptr;
        for (auto &m : cmap) if (mg_http_match_uri(hm, m.uri)) { key = m.key; arr = m.arr; break; }

        bool ok = false;
        if (request->hasParam("R") && request->hasParam("G") && request->hasParam("B")) {
            int32_t R = request->getParam("R")->value().toInt();
            int32_t G = request->getParam("G")->value().toInt();
            int32_t B = request->getParam("B")->value().toInt();
            if ((R >= 0 && R < 256) && (G >= 0 && G < 256) && (B >= 0 && B < 256)) {
                arr[0] = R; arr[1] = G; arr[2] = B; ok = true;
            }
        }
        if (ok) {
            mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                "{\"color\":{\"%s\":{\"R\":%u,\"G\":%u,\"B\":%u}}}\r\n",
                key, arr[0], arr[1], arr[2]);
        } else {
            mg_http_reply(c, 200, "Content-Type: application/json\r\n", "{}\r\n");
        }
        return true;
    } else if (mg_http_match_uri(hm, "/currents") && !memcmp("POST", hm->method.buf, hm->method.len)) {
        DynamicJsonDocument doc(200);

        if(request->hasParam("battery_current")) {
            if (LoadBl < 2) {
                homeBatteryCurrent = request->getParam("battery_current")->value().toInt();
                homeBatteryLastUpdate = time(NULL);
                doc["battery_current"] = homeBatteryCurrent;
            } else
                doc["battery_current"] = "not allowed on slave";
        }

        if(MainsMeter.Type == EM_API) {
            if(request->hasParam("L1") && request->hasParam("L2") && request->hasParam("L3")) {
                if (LoadBl < 2) {
                    MainsMeter.Irms[0] = request->getParam("L1")->value().toInt();
                    MainsMeter.Irms[1] = request->getParam("L2")->value().toInt();
                    MainsMeter.Irms[2] = request->getParam("L3")->value().toInt();

                    CalcIsum();
                    MainsMeter.setTimeout(COMM_TIMEOUT);
                    for (int x = 0; x < 3; x++) {
                        char key[4]; snprintf(key, sizeof(key), "L%d", x + 1);
                        doc["original"][key] = IrmsOriginal[x];
                        doc[key] = MainsMeter.Irms[x];
                    }
                    doc["TOTAL"] = Isum;

                } else
                    doc["TOTAL"] = "not allowed on slave";
            }
        }

        mg_printf(c, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                     "Transfer-Encoding: chunked\r\n\r\n");
        { MgChunkPrint out(c); serializeJson(doc, out); }
        return true;
    } else if (mg_http_match_uri(hm, "/ev_meter") && !memcmp("POST", hm->method.buf, hm->method.len)) {
        DynamicJsonDocument doc(200);

        if(EVMeter.Type == EM_API) {
            if(request->hasParam("L1") && request->hasParam("L2") && request->hasParam("L3")) {
                EVMeter.Irms[0] = request->getParam("L1")->value().toInt();
                EVMeter.Irms[1] = request->getParam("L2")->value().toInt();
                EVMeter.Irms[2] = request->getParam("L3")->value().toInt();
                EVMeter.CalcImeasured();
                EVMeter.Timeout = COMM_EVTIMEOUT;
                for (int x = 0; x < 3; x++) {
                    char key[4]; snprintf(key, sizeof(key), "L%d", x + 1);
                    doc["ev_meter"]["currents"][key] = EVMeter.Irms[x];
                }
                doc["ev_meter"]["currents"]["TOTAL"] = EVMeter.Irms[0] + EVMeter.Irms[1] + EVMeter.Irms[2];
            }

            if(request->hasParam("import_active_energy") && request->hasParam("export_active_energy") && request->hasParam("import_active_power")) {

                EVMeter.Import_active_energy = request->getParam("import_active_energy")->value().toInt();
                EVMeter.Export_active_energy = request->getParam("export_active_energy")->value().toInt();
                EVMeter.PowerMeasured = request->getParam("import_active_power")->value().toInt();
                EVMeter.UpdateEnergies();
                doc["ev_meter"]["import_active_power"] = EVMeter.PowerMeasured;
                doc["ev_meter"]["import_active_energy"] = EVMeter.Import_active_energy;
                doc["ev_meter"]["export_active_energy"] = EVMeter.Export_active_energy;
                doc["ev_meter"]["total_kwh"] = EVMeter.Energy;
                doc["ev_meter"]["charged_kwh"] = EVMeter.EnergyCharged;
            }
        }

        mg_printf(c, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                     "Transfer-Encoding: chunked\r\n\r\n");
        { MgChunkPrint out(c); serializeJson(doc, out); }
        return true;

    } else if (mg_http_match_uri(hm, "/lcd")) {
        if (strncmp("POST", hm->method.buf, hm->method.len) == 0) {
            if (LCDPasswordOK) {
                const String btnName = request->getParam("button")->value();
                const bool btnDown = request->getParam("state")->value() == "1";

                // Button state bitmasks.
                static constexpr uint8_t RIGHT_MASK = 0b100;
                static constexpr uint8_t MIDDLE_MASK = 0b010;
                static constexpr uint8_t LEFT_MASK = 0b001;
                static constexpr uint8_t ALL_BUTTONS_UP = 0b111;
                static const std::unordered_map<std::string, uint8_t> btnMasks = {
                    {"right", RIGHT_MASK},
                    {"middle", MIDDLE_MASK},
                    {"left", LEFT_MASK}
                };

                xSemaphoreTake(buttonMutex, portMAX_DELAY);
                auto it = btnMasks.find(btnName.c_str());
                if (it != btnMasks.end()) {
                    // Clear bits if button is pressed, set bits if up.
                    const uint8_t mask = it->second;
                    if (btnDown) {
                        ButtonStateOverride = ALL_BUTTONS_UP & ~mask;
                    } else {
                        ButtonStateOverride = ALL_BUTTONS_UP | mask;
                    }
                    // Prevent stuck button in case we forget to reset to a 'down' button state.
                    LastBtnOverrideTime = millis();
                }
                xSemaphoreGive(buttonMutex);

                mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                    "{\"button\":{\"right\":\"%s\",\"middle\":\"%s\",\"left\":\"%s\"}}\r\n",
                    (ButtonStateOverride & 4) ? "up" : "down",
                    (ButtonStateOverride & 2) ? "up" : "down",
                    (ButtonStateOverride & 1) ? "up" : "down");
            } else {
                // Without password all buttons appear "down" (not pressed).
                mg_http_reply(c, 200, "Content-Type: application/json\r\n",
                    "{\"button\":{\"right\":\"down\",\"middle\":\"down\",\"left\":\"down\"}}\r\n");
            }
        } else {
            // Generate BMP image from LCD buffer (into a static buffer; no heap activity).
            size_t bmpImageSize = 0;
            const uint8_t *bmpImage = createImageFromGLCDBuffer(bmpImageSize);

            // Start the HTTP response with chunked encoding
            mg_printf(c,
                      "HTTP/1.1 200 OK\r\n"
                      "Content-Type: image/bmp\r\n"
                      "Connection: keep-alive\r\n"
                      "Cache-Control: no-cache\r\n"
                      "Transfer-Encoding: chunked\r\n"
                      "\r\n");

            // Using chunked transfer encoding to get rid of content-len + keep-alive problems.
            mg_http_write_chunk(c, reinterpret_cast<const char *>(bmpImage), bmpImageSize);

            // Send an empty chunk to signal the end of the response.
            mg_http_write_chunk(c, "", 0);
        }
        return true;

    } else if (mg_http_match_uri(hm, "/lcd-verify-password") && !memcmp("POST", hm->method.buf, hm->method.len)) {
        char password[32];
        mg_http_get_var(&hm->body, "password", password, sizeof(password));
        LCDPasswordOK = (atoi(password) == LCDPin);
        mg_http_reply(c, 200, "Content-Type: application/json\r\n",
            "{\"success\":%s}\r\n", LCDPasswordOK ? "true" : "false");
        return true;


    } else if (mg_http_match_uri(hm, "/cablelock") && !memcmp("POST", hm->method.buf, hm->method.len)) {
        CableLock = request->hasParam("1") ? 1 : 0;
        mg_http_reply(c, 200, "Content-Type: application/json\r\n",
            "{\"cablelock\":%u}\r\n", CableLock);
        return true;

    } else if (mg_http_match_uri(hm, "/rfid") && !memcmp("POST", hm->method.buf, hm->method.len)) {
        DynamicJsonDocument doc(200);

        uint8_t RFIDReader = getItemValue(MENU_RFIDREADER);
        if (!RFIDReader) {
            doc["rfid_status"] = "RFID reader not enabled";
        } else if (request->hasParam("rfid")) {
            String hexString = request->getParam("rfid")->value();
            hexString.trim();

            // Check if payload is valid hex and correct length
            bool validHex = true;
            for (size_t i = 0; i < hexString.length(); i++) {
                if (!isxdigit(hexString[i])) {
                    validHex = false;
                    break;
                }
            }

            if (!validHex) {
                doc["rfid_status"] = "Invalid RFID hex string";
            } else if (hexString.length() == 12 || hexString.length() == 14) {
                // Parse hex string into RFID array
                memset(RFID, 0, 8);

                if (hexString.length() == 12) {
                    // 6 byte UID (old reader format, starts at RFID[1])
                    RFID[0] = 0x01; // Family code for old reader
                    for (int i = 0; i < 6; i++) {
                        RFID[i + 1] = (uint8_t)strtol(hexString.substring(i * 2, i * 2 + 2).c_str(), NULL, 16);
                    }
                    RFID[7] = crc8((unsigned char *)RFID, 7);
                } else {
                    // 7 byte UID (new reader format)
                    for (int i = 0; i < 7; i++) {
                        RFID[i] = (uint8_t)strtol(hexString.substring(i * 2, i * 2 + 2).c_str(), NULL, 16);
                    }
                    RFID[7] = crc8((unsigned char *)RFID, 7);
                }

                _LOG_A("RFID received via REST API: %s\n", hexString.c_str());

                // Reset RFIDstatus so CheckRFID processes the card as new
                RFIDstatus = 0;

                // Process RFID using existing logic (whitelist check, OCPP, etc.)
                CheckRFID();

                doc["rfid"] = hexString;
                doc["rfid_status"] = !RFIDReader ? "Not Installed" : RFIDstatus >= 8 ? "NOSTATUS" : StrRFIDStatusWeb[RFIDstatus];
            } else {
                doc["rfid_status"] = "Invalid RFID length";
            }
        } else {
            doc["rfid_status"] = "Missing rfid parameter";
        }

        mg_printf(c, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                     "Transfer-Encoding: chunked\r\n\r\n");
        { MgChunkPrint out(c); serializeJson(doc, out); }
        return true;

#if MODEM && SMARTEVSE_VERSION < 40
    } else if (mg_http_match_uri(hm, "/ev_state") && !memcmp("POST", hm->method.buf, hm->method.len)) {
        DynamicJsonDocument doc(200);

        //State of charge posting
        int current_soc = request->getParam("current_soc")->value().toInt();
        int full_soc = request->getParam("full_soc")->value().toInt();

        // Energy requested by car
        int energy_request = request->getParam("energy_request")->value().toInt();

        // Total energy capacity of car's battery
        int energy_capacity = request->getParam("energy_capacity")->value().toInt();

        // Update EVCCID of car
        if (request->hasParam("evccid")) {
            if (request->getParam("evccid")->value().length() <= 32) {
                strncpy(EVCCID, request->getParam("evccid")->value().c_str(), sizeof(EVCCID));
                doc["evccid"] = EVCCID;
            }
        }

        if (full_soc >= FullSoC) // Only update if we received it, since sometimes it's there, sometimes it's not
            FullSoC = full_soc;

        if (energy_capacity >= EnergyCapacity) // Only update if we received it, since sometimes it's there, sometimes it's not
            EnergyCapacity = energy_capacity;

        if (energy_request >= EnergyRequest) // Only update if we received it, since sometimes it's there, sometimes it's not
            EnergyRequest = energy_request;

        if (current_soc >= 0 && current_soc <= 100) {
            // We set the InitialSoC for our own calculations
            InitialSoC = current_soc;

            // We also set the ComputedSoC to allow for app integrations
            ComputedSoC = current_soc;

            // Skip waiting, charge since we have what we've got
            if (State == STATE_MODEM_REQUEST || State == STATE_MODEM_WAIT || State == STATE_MODEM_DONE){
                _LOG_A("Received SoC via REST. Shortcut to State Modem Done\n");
                setState(STATE_MODEM_DONE); // Go to State B, which means in this case setting PWM
            }
        }

        RecomputeSoC();

        doc["current_soc"] = current_soc;
        doc["full_soc"] = full_soc;
        doc["energy_capacity"] = energy_capacity;
        doc["energy_request"] = energy_request;

        mg_printf(c, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                     "Transfer-Encoding: chunked\r\n\r\n");
        { MgChunkPrint out(c); serializeJson(doc, out); }
        return true;
#endif
#if MODEM && SMARTEVSE_VERSION >= 40
    } else if (mg_http_match_uri(hm, "/ev_state") && !memcmp("GET", hm->method.buf, hm->method.len)) {
        //this can be activated by: curl -X GET "http://smartevse-xxxx.lan/ev_state?update_ev_state=1" -d ''
        uint8_t GetState = 0;
        if(request->hasParam("update_ev_state")) {
            GetState = strtol(request->getParam("update_ev_state")->value().c_str(),NULL,0);
            if (GetState)
                setState(STATE_MODEM_REQUEST);
        }
        _LOG_A("DEBUG: GetState=%u.\n", GetState);
        mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s\r\n", ""); //json request needs json response
        return true;
#endif

#if FAKE_RFID
    //this can be activated by: http://smartevse-xxx.lan/debug?showrfid=1
    } else if (mg_http_match_uri(hm, "/debug") && !memcmp("GET", hm->method.buf, hm->method.len)) {
        if(request->hasParam("showrfid")) {
            Show_RFID = strtol(request->getParam("showrfid")->value().c_str(),NULL,0);
        }
        _LOG_A("DEBUG: Show_RFID=%u.\n",Show_RFID);
        mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s\r\n", ""); //json request needs json response
        return true;
#endif

#if AUTOMATED_TESTING
    //this can be activated by: http://smartevse-xxx.lan/automated_testing?current_max=100
    //WARNING: because of automated testing, no limitations here!
    //THAT IS DANGEROUS WHEN USED IN PRODUCTION ENVIRONMENT
    //FOR SMARTEVSE's IN A TESTING BENCH ONLY!!!!
    } else if (mg_http_match_uri(hm, "/automated_testing") && !memcmp("POST", hm->method.buf, hm->method.len)) {
        if(request->hasParam("current_max")) {
            MaxCurrent = strtol(request->getParam("current_max")->value().c_str(),NULL,0);
        }
        if(request->hasParam("current_main")) {
            MaxMains = strtol(request->getParam("current_main")->value().c_str(),NULL,0);
        }
        if(request->hasParam("current_max_circuit")) {
            MaxCircuit = strtol(request->getParam("current_max_circuit")->value().c_str(),NULL,0);
        }
        if(request->hasParam("mainsmeter")) {
            MainsMeter.Type = strtol(request->getParam("mainsmeter")->value().c_str(),NULL,0);
        }
        if(request->hasParam("evmeter")) {
            EVMeter.Type = strtol(request->getParam("evmeter")->value().c_str(),NULL,0);
        }
        if(request->hasParam("config")) {
            Config = strtol(request->getParam("config")->value().c_str(),NULL,0);
            setState(STATE_A);                                                  // so the new value will actually be read
        }
        if(request->hasParam("loadbl")) {
            int LBL = strtol(request->getParam("loadbl")->value().c_str(),NULL,0);
            ConfigureModbusMode(LBL);
            LoadBl = LBL;
        }
        mg_http_reply(c, 200, "Content-Type: application/json\r\n", "%s\r\n", ""); //json request needs json response
        return true;
#endif
  }
  return false;
}


/*
 * OCPP-related function definitions
 */

void ocppUpdateRfidReading(const unsigned char *uuid, size_t uuidLen) {
    if (!uuid || uuidLen > sizeof(OcppRfidUuid)) {
        _LOG_W("OCPP: invalid UUID\n");
        return;
    }
    memcpy(OcppRfidUuid, uuid, uuidLen);
    OcppRfidUuidLen = uuidLen;
    OcppLastRfidUpdate = millis();
}

bool ocppIsConnectorPlugged() {
    return OcppTrackCPvoltage >= PILOT_3V && OcppTrackCPvoltage <= PILOT_9V;
}

bool ocppHasTxNotification() {
    return OcppDefinedTxNotification && millis() - OcppLastTxNotification <= 3000;
}

MicroOcpp::TxNotification ocppGetTxNotification() {
    return OcppTrackTxNotification;
}

bool ocppLockingTxDefined() {
    return OcppLockingTx != nullptr;
}

void ocppInit() {

    //load OCPP library modules: Mongoose WS adapter and Core OCPP library

    auto filesystem = MicroOcpp::makeDefaultFilesystemAdapter(
            MicroOcpp::FilesystemOpt::Use_Mount_FormatOnFail // Enable FS access, mount LittleFS here, format data partition if necessary
            );

    OcppWsClient = new MicroOcpp::MOcppMongooseClient(
            &mgr,
            nullptr,    // OCPP backend URL (factory default)
            nullptr,    // ChargeBoxId (factory default)
            nullptr,    // WebSocket Basic Auth token (factory default)
            nullptr,    // CA cert (cert string must outlive WS client)
            filesystem);

    mocpp_initialize(
            *OcppWsClient, //WebSocket adapter for MicroOcpp
            ChargerCredentials("SmartEVSE", "Stegen Electronics", VERSION, String(serialnr).c_str(), NULL, (char *) EMConfig[EVMeter.Type].Desc),
            filesystem);

    //setup OCPP hardware bindings

    setEnergyMeterInput([] () { //Input of the electricity meter register in Wh
        return EVMeter.Energy;
    });

    setPowerMeterInput([] () { //Input of the power meter reading in W
        return EVMeter.PowerMeasured;
    });

    setConnectorPluggedInput([] () { //Input about if an EV is plugged to this EVSE
        return ocppIsConnectorPlugged();
    });

    setEvReadyInput([] () { //Input if EV is ready to charge (= J1772 State C)
        return OcppTrackCPvoltage >= PILOT_3V && OcppTrackCPvoltage <= PILOT_6V;
    });

    setEvseReadyInput([] () { //Input if EVSE allows charge (= PWM signal on)
        return GetCurrent() > 0; //PWM is enabled
    });

    addMeterValueInput([] () {
            return (float) (EVMeter.Irms[0] + EVMeter.Irms[1] + EVMeter.Irms[2])/10;
        },
        "Current.Import",
        "A");

    addMeterValueInput([] () {
            return (float) EVMeter.Irms[0]/10;
        },
        "Current.Import",
        "A",
        nullptr, // Location defaults to "Outlet"
        "L1");

    addMeterValueInput([] () {
            return (float) EVMeter.Irms[1]/10;
        },
        "Current.Import",
        "A",
        nullptr, // Location defaults to "Outlet"
        "L2");

    addMeterValueInput([] () {
            return (float) EVMeter.Irms[2]/10;
        },
        "Current.Import",
        "A",
        nullptr, // Location defaults to "Outlet"
        "L3");

    addMeterValueInput([] () {
            return (float)GetCurrent() * 0.1f;
        },
        "Current.Offered",
        "A");

    addMeterValueInput([] () {
            return (float)TempEVSE;
        },
        "Temperature",
        "Celsius");

#if MODEM
        addMeterValueInput([] () {
                return (float)ComputedSoC;
            },
            "SoC",
            "Percent");
#endif

    addErrorCodeInput([] () {
        return (ErrorFlags & TEMP_HIGH) ? "HighTemperature" : (const char*)nullptr;
    });

    addErrorCodeInput([] () {
        return ((ErrorFlags & RCM_TRIPPED) && !(ErrorFlags & RCM_TEST)) ? "GroundFailure" : (const char*)nullptr;
    });

    addErrorDataInput([] () -> MicroOcpp::ErrorData {
        if (ErrorFlags & CT_NOCOMM) {
            MicroOcpp::ErrorData error = "PowerMeterFailure";
            error.info = "Communication with mains meter lost";
            return error;
        }
        return nullptr;
    });

    addErrorDataInput([] () -> MicroOcpp::ErrorData {
        if (ErrorFlags & CIRCUIT_NOCOMM) {
            MicroOcpp::ErrorData error = "CircuitMeterFailure";
            error.info = "Communication with circuit meter lost";
            return error;
        }
        return nullptr;
    });

    addErrorDataInput([] () -> MicroOcpp::ErrorData {
        if (ErrorFlags & EV_NOCOMM) {
            MicroOcpp::ErrorData error = "PowerMeterFailure";
            error.info = "Communication with EV meter lost";
            return error;
        }
        return nullptr;
    });

    // If SmartEVSE load balancer is turned off, then enable OCPP Smart Charging
    // This means after toggling LB, OCPP must be disabled and enabled for changes to become effective
    if (!LoadBl) {
        setSmartChargingCurrentOutput([] (float currentLimit) {
            OcppCurrentLimit = currentLimit; // Can be negative which means that no limit is defined

            // Re-evaluate charge rate and apply
            if (!LoadBl) { // Execute only if LB is still disabled

                CalcBalancedCurrent(0);
                if (IsCurrentAvailable()) {
                    // OCPP is the exclusive LB, clear LESS_6A error if set
                    clearErrorFlags(LESS_6A);
                    setChargeDelay(0);
                }
                if ((State == STATE_B || State == STATE_C) && !CPDutyOverride) {
                    if (IsCurrentAvailable()) {
                        SetCurrent(ChargeCurrent);
                    } else {
                        setStatePowerUnavailable();
                    }
                }
            }
        });
    }

    setOnUnlockConnectorInOut([] () -> UnlockConnectorResult {
        // MO also stops transaction which should toggle OcppForcesLock false
        OcppLockingTx.reset();
        if (Lock == 0 || digitalRead(PIN_LOCK_IN) == (Lock == 2 ? 0:1 )) {
            // Success
            return UnlockConnectorResult_Unlocked;
        }

        // No result yet, wait (MO eventually times out)
        return UnlockConnectorResult_Pending;
    });

    setOccupiedInput([] () -> bool {
        // Keep Finishing state while LockingTx effectively blocks new transactions
        if (OcppLockingTx != nullptr) return true;

        // Keep connector in Finishing state briefly after transaction ends so
        // StatusNotification "Finishing" is sent before "Available"
        if (OcppDefinedTxNotification &&
                OcppTrackTxNotification == MicroOcpp::TxNotification::StopTx &&
                millis() - OcppLastTxNotification < 2000) {
            return true;
        }

        return false;
    });

    setStopTxReadyInput([] () {
        // Stop value synchronization: block StopTransaction for 5 seconds to give the Modbus readings some time to come through
        return millis() - OcppStopReadingSyncTime >= 5000;
    });

    setTxNotificationOutput([] (MicroOcpp::Transaction*, MicroOcpp::TxNotification event) {
        OcppDefinedTxNotification = true;
        OcppTrackTxNotification = event;
        OcppLastTxNotification = millis();
    });

    // Declare custom "ConfigureMaxCurrent" key
    // Parameters: key name, default value, filename for persistence (optional, use CONFIGURATION_FN for default), readonly, rebootRequired, restricted
    MicroOcpp::declareConfiguration<int>("ConfigureMaxCurrent", 16);

    // Set MeterValuesSampledData to include Current.Import and Temperature in periodic meter values
    // Note: declareConfiguration only sets the default; setString() actively updates the value
    auto meterValuesSampledData = MicroOcpp::declareConfiguration<const char*>("MeterValuesSampledData", "");
    meterValuesSampledData->setString("Energy.Active.Import.Register,Power.Active.Import,Current.Import,Temperature");

    OcppUnlockConnectorOnEVSideDisconnect = MicroOcpp::declareConfiguration<bool>("UnlockConnectorOnEVSideDisconnect", true);

    // OCPP Firmware Update: register download and install callbacks
    auto fwService = getFirmwareService();
    if (fwService) {
        static volatile int OcppFwStatus; // 0=idle, 1=downloading, 2=downloaded ok, -1=download failed
        OcppFwStatus = 0;

        fwService->setOnDownload([] (const char *location) -> bool {
            if (downloadProgress > 0) {
                _LOG_A("OCPP FW: rejected, another update is in progress\n");
                return false;
            }
            OcppFwStatus = 1;
            _LOG_A("OCPP FW: download requested from %s\n", location);

            char *url = strdup(location);
            if (!url) {
                OcppFwStatus = -1;
                return false;
            }

            xTaskCreate([] (void *param) {
                char *fwUrl = (char *)param;
                if (forceUpdate(fwUrl, true)) {
                    _LOG_A("OCPP FW: download and flash successful\n");
                    OcppFwStatus = 2;
                } else {
                    _LOG_A("OCPP FW: download or flash failed\n");
                    OcppFwStatus = -1;
                }
                free(fwUrl);
                vTaskDelete(NULL);
            }, "OcppFwUpdate", 4096, url, 3, NULL);

            return true;
        });

        fwService->setDownloadStatusInput([] () -> MicroOcpp::DownloadStatus {
            switch (OcppFwStatus) {
                case 2:  return MicroOcpp::DownloadStatus::Downloaded;
                case -1: return MicroOcpp::DownloadStatus::DownloadFailed;
                default: return MicroOcpp::DownloadStatus::NotDownloaded;
            }
        });

        fwService->setOnInstall([] (const char *location) -> bool {
            _LOG_A("OCPP FW: install phase, scheduling reboot\n");
            shouldReboot = true;
            return true;
        });

        fwService->setInstallationStatusInput([] () -> MicroOcpp::InstallationStatus {
            if (shouldReboot) {
                return MicroOcpp::InstallationStatus::Installed;
            }
            return MicroOcpp::InstallationStatus::NotInstalled;
        });
    }

    OcppLastOcppResponse = millis(); // Initialize OCPP-level response tracker

    endTransaction(nullptr, "PowerLoss"); // If a transaction from previous power cycle is still running, abort it here
}

void ocppDeinit() {

    // Record stop value for transaction manually (normally MO would wait until `mocpp_loop()`, but that's too late here)
    if (auto& tx = getTransaction()) {
        if (tx->getMeterStop() < 0) {
            // Stop value not defined yet
            tx->setMeterStop(EVMeter.Import_active_energy); // Use same reading as in `setEnergyMeterInput()`
            tx->setStopTimestamp(getOcppContext()->getModel().getClock().now());
        }
    }

    endTransaction(nullptr, "Other"); // If a transaction is running, shut it down forcefully. The StopTx request will be sent when OCPP runs again.

    OcppUnlockConnectorOnEVSideDisconnect.reset();
    OcppLockingTx.reset();
    OcppForcesLock = false;

    if (OcppTrackPermitsCharge) {
        _LOG_A("OCPP unset Access_bit\n");
        setAccess(OFF);
    }

    OcppTrackPermitsCharge = false;
    OcppTrackAccessBit = false;
    OcppTrackCPvoltage = PILOT_NOK;
    OcppCurrentLimit = -1.f;

    mocpp_deinitialize();

    delete OcppWsClient;
    OcppWsClient = nullptr;
}

#define OCPP_PROBE_INTERVAL   90000UL  // Send OCPP Heartbeat probe every 90 seconds
#define OCPP_SILENCE_TIMEOUT 300000UL  // Force WS reconnect after 5 minutes without OCPP response

void ocppLoop() {

    if (pilot >= PILOT_3V && pilot <= PILOT_12V) {
        OcppTrackCPvoltage = pilot;
    }

    mocpp_loop();

    // OCPP-level silence detection: send periodic Heartbeat probes and track responses.
    // WS pings/pongs keep the transport alive but don't prove OCPP message flow.
    // If the backend stops responding to OCPP messages, force a WebSocket reconnect.
    static unsigned long lastProbe = 0;
    if (OcppWsClient && OcppWsClient->isConnected() && millis() - lastProbe >= OCPP_PROBE_INTERVAL) {
        lastProbe = millis();
        sendRequest("Heartbeat",
            [] () -> std::unique_ptr<MicroOcpp::JsonDoc> {
                auto doc = std::unique_ptr<MicroOcpp::JsonDoc>(new MicroOcpp::JsonDoc(JSON_OBJECT_SIZE(0)));
                doc->to<JsonObject>();
                return doc;
            },
            [] (JsonObject response) {
                OcppLastOcppResponse = millis();
            }
        );
    }

    if (OcppWsClient && OcppWsClient->isConnected() && OcppLastOcppResponse &&
            millis() - OcppLastOcppResponse >= OCPP_SILENCE_TIMEOUT) {
        _LOG_A("OCPP backend unresponsive for %lus, forcing WebSocket reconnect\n",
                (millis() - OcppLastOcppResponse) / 1000UL);
        OcppLastOcppResponse = millis(); // Reset to avoid repeated rapid reconnects
        OcppWsClient->reloadConfigs();
    }

    // handle Configuration updates

    auto config = MicroOcpp::getConfigurationPublic("ConfigureMaxCurrent");
    if (config) {
        uint16_t current = config->getInt();
        // Check against max and min currents, only write settings when value changes
        if ((current >= 6) && (current <= 80) && (MaxCurrent != current)) {
            MaxCurrent = current;
            shadowPrefs.markUShort("MaxCurrent", &MaxCurrent);
            // set to invalid value, so it only sets MaxCurrent once.
            config->setInt(0);
            MicroOcpp::configuration_save();
        } 
    }

    //handle RFID input

    if (OcppTrackLastRfidUpdate != OcppLastRfidUpdate) {
        // New RFID card swiped

        char uuidHex [2 * sizeof(OcppRfidUuid) + 1];
        uuidHex[0] = '\0';
        for (size_t i = 0; i < OcppRfidUuidLen; i++) {
            snprintf(uuidHex + 2*i, 3, "%02X", OcppRfidUuid[i]);
        }

        if (OcppLockingTx) {
            // Connector is still locked by earlier transaction

            if (!strcmp(uuidHex, OcppLockingTx->getIdTag())) {
                // Connector can be unlocked again
                OcppLockingTx.reset();
                endTransaction(uuidHex, "Local");
            } // else: Connector remains blocked for now
        } else if (getTransaction()) {
            //OCPP lib still has transaction (i.e. transaction running or authorization pending) --> swiping card again invalidates idTag
            endTransaction(uuidHex, "Local");
        } else {
            //OCPP lib has no idTag --> swiped card is used for new transaction
            OcppLockingTx = beginTransaction(uuidHex);
        }
    }
    OcppTrackLastRfidUpdate = OcppLastRfidUpdate;

    // Set / unset Access_bit
    // Allow to set Access_bit only once per OCPP transaction because other modules may override the Access_bit
    // Doesn't apply if SmartEVSE built-in RFID store is enabled
    if (RFIDReader == 6 || RFIDReader == 0) {
        // RFID reader in OCPP mode or RFID fully disabled - OCPP controls Access_bit
        if (!OcppTrackPermitsCharge && ocppPermitsCharge()) {
            if (DelayedStartTime.epoch2 && DelayedStartTime.diff > 0) {
                _LOG_A("OCPP: transaction authorized, delayed charging active - suspending\n");
            } else {
                _LOG_A("OCPP set Access_bit\n");
                setAccess(ON);
            }
        } else if (AccessStatus == ON && !ocppPermitsCharge()) {
            _LOG_A("OCPP unset Access_bit\n");
            setAccess(OFF);
        }
        OcppTrackPermitsCharge = ocppPermitsCharge();

        // Check if OCPP charge permission has been revoked by other module
        // Don't end the transaction if Access is OFF due to delayed charging
        if (OcppTrackPermitsCharge && // OCPP has set Acess_bit and still allows charge
                AccessStatus == OFF && // Access_bit is not active anymore
                !(DelayedStartTime.epoch2 && DelayedStartTime.diff > 0)) { // Not suspended for delayed charging
            endTransaction(nullptr, "Other");
        }
    } else {
        // Built-in RFID store enabled - OCPP does not control Access_bit, but starts transactions when Access_bit is set
        if ((AccessStatus == ON || AccessStatus == PAUSE ) && !OcppTrackAccessBit && !getTransaction() && isOperative()) {
            // Access_bit has been set
            OcppTrackAccessBit = true;
            _LOG_A("OCPP detected Access_bit set\n");
            char buf[15];
            if (RFID[0] == 0x01) {  // old reader 6 byte UID starts at RFID[1]
                sprintf(buf, "%02X%02X%02X%02X%02X%02X", RFID[1], RFID[2], RFID[3], RFID[4], RFID[5], RFID[6]);
            } else {
                sprintf(buf, "%02X%02X%02X%02X%02X%02X%02X", RFID[0], RFID[1], RFID[2], RFID[3], RFID[4], RFID[5], RFID[6]);
            }
            beginTransaction_authorized(buf);
        } else if (AccessStatus == OFF && (OcppTrackAccessBit || (getTransaction() && getTransaction()->isActive()))) {
            // Don't end the transaction if Access is OFF due to delayed charging
            if (!(DelayedStartTime.epoch2 && DelayedStartTime.diff > 0)) {
                OcppTrackAccessBit = false;
                _LOG_A("OCPP detected Access_bit unset\n");
                char buf[15];
                if (RFID[0] == 0x01) {  // old reader 6 byte UID starts at RFID[1]
                    sprintf(buf, "%02X%02X%02X%02X%02X%02X", RFID[1], RFID[2], RFID[3], RFID[4], RFID[5], RFID[6]);
                } else {
                    sprintf(buf, "%02X%02X%02X%02X%02X%02X%02X", RFID[0], RFID[1], RFID[2], RFID[3], RFID[4], RFID[5], RFID[6]);
                }
                endTransaction_authorized(buf);
            }
        }
    }

    // Stop value synchronization: block StopTransaction for a short period as long as charging is permitted
    if (ocppPermitsCharge()) {
        OcppStopReadingSyncTime = millis();
    }

    auto& transaction = getTransaction(); // Common tx which OCPP is currently processing (or nullptr if no tx is ongoing)

    // Check if Locking Tx has been invalidated by something other than RFID swipe
    if (OcppLockingTx) {
        if (OcppUnlockConnectorOnEVSideDisconnect->getBool() && !OcppLockingTx->isActive()) {
            // No LockingTx mode configured (still, keep LockingTx until end of transaction because the config could be changed in the middle of tx)
            OcppLockingTx.reset();
        } else if (OcppLockingTx->isAborted()) {
            // LockingTx hasn't successfully started
            OcppLockingTx.reset();
        } else if (transaction && transaction != OcppLockingTx) {
            // Another Tx has already started
            OcppLockingTx.reset();
        } else if (digitalRead(PIN_LOCK_IN) == (Lock == 2 ? 0:1 ) && !OcppLockingTx->isActive()) {
            // Connector is has been unlocked and LockingTx has already run
            OcppLockingTx.reset();
        } // There may be further edge cases
    }

    bool ocppLock = false;

    if (transaction && transaction->isAuthorized() && (transaction->isActive() || transaction->isRunning()) && // Common tx ongoing
            (OcppTrackCPvoltage >= PILOT_3V && OcppTrackCPvoltage <= PILOT_9V)) { // Connector plugged
        ocppLock = true;
    }

    if (OcppLockingTx && OcppLockingTx->getStartSync().isRequested()) { // LockingTx goes beyond tx completion
        ocppLock = true;
    }

    OcppForcesLock = ocppLock;

}


void BuzzConfirmation (void) {
    if (!BuzzerPresent) return;
    ledcWriteTone(6, 2637); // E7
    ledcWrite(6, 128);      // Buzzer: 50% duty cycle
    delay(100);
    ledcWriteTone(6, 2794); // F7
    delay(100);
    ledcWriteTone(6, 3136); // G7
    delay(100);
    ledcWrite(6, 0);       // Buzzer off
}


void BuzzError (void) {
    if (!BuzzerPresent) return;
    ledcWriteTone(6, 3136); // G7
    ledcWrite(6, 128);      // Buzzer: 50% duty cycle
    delay(100);
    ledcWriteTone(6, 2794); // F7
    delay(100);
    ledcWriteTone(6, 2637); // E7
    delay(100);
    ledcWrite(6, 0);       // Buzzer off
}


void setup() {
    //detect if we are on 3.1 hardware version:
    uint8_t chip_ver = (( *(volatile uint32_t *) 0x3ff5A00c) >> 9 ) & 7 ;       // Read chip version directly from Efuses. 0=ESP32D0WDQ6 4=ESP32U4WDH
    // change default pins in case ESP32-MINI-1 is detected
    if (chip_ver == 4) { //SmartEVSE hw version 3.1
        PIN_SW_IN = PIN_SW_IN_V31;
        PIN_ACTA = PIN_ACTA_V31;
        PIN_ACTB = PIN_ACTB_V31;
        PIN_RCM_FAULT = PIN_RCM_FAULT_V31;
        PIN_RS485_RX = PIN_RS485_RX_V31;
        pinMode(PIN_EXT_V31, INPUT);
        pinMode(PIN_BUZZER_V31, OUTPUT);
        digitalWrite(PIN_BUZZER_V31, LOW);
        ledcSetup(6, 4186, 8);                      // channel 6, 4kHz, 8bit
        ledcAttachPin(PIN_BUZZER_V31, 6);
        BuzzerPresent = true;
        BuzzConfirmation();
    } else { //SmartEVSE hw version 3.0 or 4.0
        PIN_SW_IN = PIN_SW_IN_V30;
        PIN_ACTA = PIN_ACTA_V30;
        PIN_ACTB = PIN_ACTB_V30;
        PIN_RCM_FAULT = PIN_RCM_FAULT_V30;
        PIN_RS485_RX = PIN_RS485_RX_V30;
    }
    ds(); // initialize OneWire32 object on use, to avoid static initialization order fiasco

    pinMode(PIN_CP_OUT, OUTPUT);            // CP output
    //pinMode(PIN_SW_IN, INPUT);            // SW Switch input, handled by OneWire32 class
    pinMode(PIN_SSR, OUTPUT);               // SSR1 output
    pinMode(PIN_SSR2, OUTPUT);              // SSR2 output
    pinMode(PIN_RCM_FAULT, INPUT_PULLUP);   

    // LCD pins (14, 25, 26, 33) are NOT configured yet  they are shared with
    // the CH390D Ethernet add-on board. Probe for CH390D first, then set up
    // the appropriate SPI device (Ethernet or LCD).
    pinMode(PIN_LCD_RST, INPUT);           // LCD reset now INT pin
    pinMode(PIN_IO0_B1, INPUT);             // < button

    pinMode(PIN_LOCK_IN, INPUT);            // Locking Solenoid input
    pinMode(PIN_LEDR, OUTPUT);              // Red LED output
    pinMode(PIN_LEDG, OUTPUT);              // Green LED output
    pinMode(PIN_LEDB, OUTPUT);              // Blue LED output
    pinMode(PIN_ACTA, OUTPUT);              // Actuator Driver output R
    pinMode(PIN_ACTB, OUTPUT);              // Actuator Driver output W
    pinMode(PIN_CPOFF, OUTPUT);             // Disable CP output (active high)
    pinMode(PIN_RS485_RX, INPUT);
    pinMode(PIN_RS485_TX, OUTPUT);
    pinMode(PIN_RS485_DIR, OUTPUT);

    digitalWrite(PIN_LEDR, LOW);
    digitalWrite(PIN_LEDG, LOW);
    digitalWrite(PIN_LEDB, LOW);
    digitalWrite(PIN_ACTA, LOW);
    digitalWrite(PIN_ACTB, LOW);        
    digitalWrite(PIN_SSR, LOW);             // SSR1 OFF
    digitalWrite(PIN_SSR2, LOW);            // SSR2 OFF
    PILOT_DISCONNECTED;                     // CP signal OFF

 
    // Uart 0 debug/program port
    Serial.begin(115200);
    while (!Serial);
    _LOG_A("SmartEVSE v3 powerup\n");

    // Probe for CH390D Ethernet add-on board.
    // Must run before any LCD pin setup  the shared SPI pins (14, 25, 26, 33)
    // must be free for the IDF SPI driver to claim via the GPIO matrix.
    if (ch390_detect()) {
        _LOG_A("CH390D Ethernet detected\n");
        ch390_eth_init();
        // Ethernet+LCD board has a CH32V003 that controlls A0/RST/backlight/buttons
        etherlcd_init();
    } else {
        // No Ethernet add-on  configure shared pins for LCD use
        pinMode(PIN_LCD_RST, OUTPUT);           // LCD reset (GPIO 5)
        pinMode(PIN_LCD_LED, OUTPUT);           // LCD backlight (GPIO 14)
        digitalWrite(PIN_LCD_LED, HIGH);        // LCD Backlight ON
        pinMode(PIN_LCD_A0_B2, OUTPUT);         // o Select button + A0 LCD (GPIO 25)
        pinMode(PIN_LCD_SDO_B3, OUTPUT);        // > button + SDA/MOSI pin (GPIO 33)

        // configure SPI connection to LCD
        // only the SPI_SCK and SPI_MOSI pins are used
        SPI.begin(SPI_SCK, SPI_MISO, SPI_MOSI, SPI_SS);
        // the ST7567's max SPI Clock frequency is 20Mhz at 3.3V/25C
        // We choose 10Mhz here, to reserve some room for error.
        // SPI mode is MODE3 (Idle = HIGH, clock in on rising edge)
        SPI.beginTransaction(SPISettings(10000000, MSBFIRST, SPI_MODE3));
    }
    

    // The CP (control pilot) output is a fixed 1khz square-wave (+6..9v / -12v).
    // It's pulse width varies between 10% and 96% indicating 6A-80A charging current.
    // to detect state changes we should measure the CP signal while it's at ~5% (so 50uS after the positive pulse started)
    // we use an i/o interrupt at the CP pin output, and a one shot timer interrupt to start the ADC conversion.
    // would be nice if there was an easier way...

    // setup timer, and one shot timer interrupt to 50us
    timerA = timerBegin(0, 80, true);
    timerAttachInterrupt(timerA, &onTimerA, false);
    // we start in STATE A, with a static +12V CP signal
    // set alarm to trigger every 1mS, and let it reload every 1ms
    timerAlarmWrite(timerA, PWM_100, true);
    // when PWM is active, we sample the CP pin after 5% 
    timerAlarmEnable(timerA);


    // Setup ADC on CP, PP and Temperature pin
    adc1_config_width(ADC_WIDTH_BIT_10);                                    // 10 bits ADC resolution is enough
    adc1_config_channel_atten(ADC1_CHANNEL_3, ADC_ATTEN_DB_12);             // setup the CP pin input attenuation to 11db
    adc1_config_channel_atten(ADC1_CHANNEL_6, ADC_ATTEN_DB_6);              // setup the PP pin input attenuation to 6db
    adc1_config_channel_atten(ADC1_CHANNEL_0, ADC_ATTEN_DB_6);              // setup the Temperature input attenuation to 6db

    //Characterize the ADC at particular attentuation for each channel
    adc_chars_CP = (esp_adc_cal_characteristics_t *) calloc(1, sizeof(esp_adc_cal_characteristics_t));
    adc_chars_PP = (esp_adc_cal_characteristics_t *) calloc(1, sizeof(esp_adc_cal_characteristics_t));
    adc_chars_Temperature = (esp_adc_cal_characteristics_t *) calloc(1, sizeof(esp_adc_cal_characteristics_t));
    esp_adc_cal_value_t val_type = esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_12, ADC_WIDTH_BIT_10, 1100, adc_chars_CP);
    esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_6, ADC_WIDTH_BIT_10, 1100, adc_chars_PP);
    esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_6, ADC_WIDTH_BIT_10, 1100, adc_chars_Temperature);
          
    
    // Setup PWM on channel 0, 1000Hz, 10 bits resolution
    ledcSetup(CP_CHANNEL, 1000, 10);            // channel 0  => Group: 0, Channel: 0, Timer: 0
    // setup the RGB led PWM channels
    // as PWM channel 1 is used by the same timer as the CP timer (channel 0), we start with channel 2
    ledcSetup(RED_CHANNEL, 5000, 8);            // R channel 2, 5kHz, 8 bit
    ledcSetup(GREEN_CHANNEL, 5000, 8);          // G channel 3, 5kHz, 8 bit
    ledcSetup(BLUE_CHANNEL, 5000, 8);           // B channel 4, 5kHz, 8 bit
    if (!EthPresent) {
        ledcSetup(LCD_CHANNEL, 5000, 8);        // LCD channel 5, 5kHz, 8 bit
    }  // When EthPresent, backlight PWM is handled by CH32V003

    // attach the channels to the GPIO to be controlled
    ledcAttachPin(PIN_CP_OUT, CP_CHANNEL);      
    //pinMode(PIN_CP_OUT, OUTPUT);                // Re-init the pin to output, required in order for attachInterrupt to work (2.0.2)
                                                // not required/working on master branch..
                                                // see https://github.com/espressif/arduino-esp32/issues/6140
    ledcAttachPin(PIN_LEDR, RED_CHANNEL);
    ledcAttachPin(PIN_LEDG, GREEN_CHANNEL);
    ledcAttachPin(PIN_LEDB, BLUE_CHANNEL);
    if (!EthPresent) {
        ledcAttachPin(PIN_LCD_LED, LCD_CHANNEL);
    }  // When EthPresent, PIN_LCD_LED is used as ETH_CS

    SetCPDuty(1024);                            // channel 0, duty cycle 100%
    ledcWrite(RED_CHANNEL, 255);
    ledcWrite(GREEN_CHANNEL, 0);
    ledcWrite(BLUE_CHANNEL, 255);
    setLCDbacklight(0);

    // Setup PIN interrupt on rising edge
    // the timer interrupt will be reset in the ISR.
    attachInterrupt(PIN_CP_OUT, onCPpulse, RISING);   
   
    // Uart 1 is used for Modbus @ 9600 8N1
    RTUutils::prepareHardwareSerial(Serial1);
    Serial1.begin(MODBUS_BAUDRATE, SERIAL_8N1, PIN_RS485_RX, PIN_RS485_TX);

   
    //Check type of calibration value used to characterize ADC
    _LOG_A("Checking eFuse Vref settings: ");
    if (val_type == ESP_ADC_CAL_VAL_EFUSE_VREF) {
        _LOG_A_NO_FUNC("OK\n");
    } else if (val_type == ESP_ADC_CAL_VAL_EFUSE_TP) {
        _LOG_A_NO_FUNC("Two Point\n");
    } else {
        _LOG_A_NO_FUNC("not programmed!!!\n");
    }


    // Read all settings from non volatile memory; MQTTprefix will be overwritten if stored in NVS
    read_settings();                                                            // initialize with default data when starting for the first time
    validate_settings();
    ReadRFIDlist();                                                             // Read all stored RFID's from storage

    // Note that LittleFS is also used by OCPP
    if(!LittleFS.begin(true)) {
        _LOG_A("LittleFS Mount Failed\n");
    }
    // Load the persisted webhook queue and start the (non-blocking) webhook sender task
    webhookInit();

        
    getButtonState();
/*     * @param Buttons: < o >
 *          Value: 1 2 4
 *            Bit: 0:Pressed / 1:Released         */
    // Sample middle+right button, and lock/unlock LCD buttons.
    if (ButtonState == 1) {
        LCDlock = !LCDlock;
        write_settings();
    }

    BacklightTimer = BACKLIGHT;
    GLCD_init();
 

    // Create Task EVSEStates, that handles changes in the CP signal
    xTaskCreate(
        Timer10ms,      // Function that should be called
        "Timer10ms",    // Name of the task (for debugging)
        4096,           // Stack size (bytes)                              // printf needs atleast 1kb
        NULL,           // Parameter to pass
        5,              // Task priority - high
        NULL            // Task handle
    );


    // Create Task 100ms Timer
    xTaskCreate(
        Timer100ms,     // Function that should be called
        "Timer100ms",   // Name of the task (for debugging)
        4608,           // Stack size (bytes)
        NULL,           // Parameter to pass
        3,              // Task priority - medium
        NULL            // Task handle
    );

    // Create Task Second Timer (1000ms)
    xTaskCreate(
        Timer1S,        // Function that should be called
        "Timer1S",      // Name of the task (for debugging)
        4096,           // Stack size (bytes)                              
        NULL,           // Parameter to pass
        3,              // Task priority - medium
        NULL            // Task handle
    );

    WiFiSetup();

    Nr_Of_Phases_Charging = Force_Single_Phase_Charging() ? 1 : 3;              // to prevent unnecessary switching after boot
    // Set eModbus LogLevel to 1, to suppress possible E5 errors
    MBUlogLvl = LOG_LEVEL_CRITICAL;
    ConfigureModbusMode(255);
    PILOT_CONNECTED;           // CP signal ACTIVE

#if DBG == 1
    // redirect MicroOCPP messages to telnet server
    mocpp_set_console_out([](const char* msg) {
        Serial.print(msg);
        if (Debug.isConnected()) Debug.print(msg);
    });
#endif

    firmwareUpdateTimer = random(FW_UPDATE_DELAY, 0xffff);
}


// returns true if current and latest version can be detected correctly and if the latest version is newer then current
// this means that ANY home compiled version, which has version format "11:20:03@Jun 17 2024", will NEVER be automatically updated!!
// same goes for current version with an -RC extension: this will NEVER be automatically updated!
// same goes for latest version with an -RC extension: this will NEVER be automatically updated! This situation should never occur since
// we only update from the "stable" repo !!
bool fwNeedsUpdate(char * version) {
    // version NEEDS to be in the format: vx.y.z[-RCa] where x, y, z, a are digits, multiple digits are allowed.
    // valid versions are v3.6.10   v3.17.0-RC13
    int latest_major = 0, latest_minor = 0, latest_patch = 0, latest_rc = 0, cur_major = 0, cur_minor = 0, cur_patch = 0, cur_rc = 0;
    int hit = sscanf(version, "v%i.%i.%i-RC%i", &latest_major, &latest_minor, &latest_patch, &latest_rc);
    _LOG_A("Firmware version detection hit=%i, LATEST version detected=v%i.%i.%i-RC%i.\n", hit, latest_major, latest_minor, latest_patch, latest_rc);
    int hit2 = sscanf(VERSION, "v%i.%i.%i-RC%i", &cur_major, &cur_minor, &cur_patch, &cur_rc);
    _LOG_A("Firmware version detection hit=%i, CURRENT version detected=v%i.%i.%i-RC%i.\n", hit2, cur_major, cur_minor, cur_patch, cur_rc);
    if (hit != 3 || hit2 != 3)                                                  // we couldnt detect simple vx.y.z version nrs, either current or latest
        return false;
    if (cur_major > latest_major)
        return false;
    if (cur_major < latest_major)
        return true;
    if (cur_major == latest_major) {
        if (cur_minor > latest_minor)
            return false;
        if (cur_minor < latest_minor)
            return true;
        if (cur_minor == latest_minor)
            return (cur_patch < latest_patch);
    }
    return false;
}

/**
  * Periodically retrieves current measurements from networked energy meters
  * and updates the meters' currents and energies.
  *
  * This function ensures a delay of at least 1.95 seconds between consecutive data retrieval attempts.
  *
  * Implementation note: the worker runs as a persistent task that blocks on a
  * binary semaphore. homewizard_loop() just gives the semaphore every 1.95 s.
  * This avoids ~3 KB of heap churn every 2 s from xTaskCreate/vTaskDelete.
  */
static SemaphoreHandle_t homewizardWakeSem = nullptr;

static void homewizard_task(void *parameter) {
    for (;;) {
        // Block until homewizard_loop() signals it's time for another poll cycle.
        xSemaphoreTake(homewizardWakeSem, portMAX_DELAY);

    if (strlen(MainsMeter.DeviceHostName) == 0 && MainsMeter.Type == EM_HOMEWIZARD && LoadBl < 2) { //Mains Initialize
        // Prevent existing HomeWizard P1 users from having to reconfigure their meter after updating to a version with the new HomeWizard Kwh implementation.
        // We can remove this code after a few releases, when we are sure most users have updated at least once.
        _LOG_A("Migrating HomeWizard P1 implementation");
        //Old implementation just picked the first p1meter entry discovered, so we do the same here
        const mDNSServiceEntry *service = getmDNSServiceByIndex(EM_HOMEWIZARD, String("p1meter-"), 0, true);
        if (service != nullptr) {
            strncpy(MainsMeter.DeviceHostName, service->HostName.c_str(), sizeof(MainsMeter.DeviceHostName));
            MainsMeter.DeviceHostName[sizeof(MainsMeter.DeviceHostName) - 1] = '\0';
            write_settings();
        }
    }

    if (MainsMeter.Type == EM_HOMEWIZARD && LoadBl < 2) {
        _LOG_A("Start HomeWizard MainsMeter reading.");
        const auto evdata = getDataFromHomeWizard(MainsMeter.DeviceHostName, &MainsMeter.NetCurrent);
        for (int i = 0; i < evdata.first; i++)
            MainsMeter.Irms[i] = evdata.second[i];
        if (evdata.first) {
            CalcIsum();
            MainsMeter.setTimeout(COMM_TIMEOUT);
            MainsMeter.Import_active_energy = evdata.second[3];
            MainsMeter.Export_active_energy = evdata.second[4];
            MainsMeter.PowerMeasured = evdata.second[5];
            MainsMeter.UpdateEnergies();
            MainsMeter.UpdateCapacity();
            _LOG_A("Updated MainsMeter with Irms: %d, %d, %d, ActiveEnergyImport: %u, ActiveEnergyExport: %u, PowerMeasured: %u.\n", evdata.second[0], evdata.second[1], evdata.second[2], evdata.second[3], evdata.second[4], evdata.second[5]);
        }
    }

    if (CircuitMeter.Type == EM_HOMEWIZARD) {
        _LOG_A("Start HomeWizard CircuitMeter reading.");
        const auto evdata = getDataFromHomeWizard(CircuitMeter.DeviceHostName);
        for (int i = 0; i < evdata.first; i++)
            CircuitMeter.Irms[i] = evdata.second[i];
        if (evdata.first) {
            CircuitMeter.CalcImeasured();
            CircuitMeter.setTimeout(COMM_TIMEOUT);
            CircuitMeter.Import_active_energy = evdata.second[3];
            CircuitMeter.Export_active_energy = evdata.second[4];
            CircuitMeter.PowerMeasured = evdata.second[5];
            CircuitMeter.UpdateEnergies();
            _LOG_A("Updated CircuitMeter with Irms: %d, %d, %d, ActiveEnergyImport: %u, ActiveEnergyExport: %u, PowerMeasured: %u.\n", evdata.second[0], evdata.second[1], evdata.second[2], evdata.second[3], evdata.second[4], evdata.second[5]);
        }
    }

    if (EVMeter.Type == EM_HOMEWIZARD) {
        _LOG_A("Start HomeWizard EVMeter reading.");
        const auto evdata = getDataFromHomeWizard(EVMeter.DeviceHostName);
        for (int i = 0; i < evdata.first; i++)
            EVMeter.Irms[i] = evdata.second[i];
        if (evdata.first) {
            EVMeter.CalcImeasured();
            EVMeter.setTimeout(COMM_TIMEOUT);
            EVMeter.Import_active_energy = evdata.second[3];
            EVMeter.Export_active_energy = evdata.second[4];
            EVMeter.PowerMeasured = evdata.second[5];
            EVMeter.UpdateEnergies();
            _LOG_A("Updated EVMeter with Irms: %d, %d, %d, ActiveEnergyImport: %u, ActiveEnergyExport: %u, PowerMeasured: %u.\n", evdata.second[0], evdata.second[1], evdata.second[2], evdata.second[3], evdata.second[4], evdata.second[5]);
        }
    }
    } // end for(;;)
}

 void homewizard_loop() {
    static unsigned long lastCheck_homewizard = 0;

    constexpr unsigned long interval = 1950; // 1.95 seconds - With this setting there can be 5 attempts for updating the data before the 10 second Mains Meter timeout.
    const unsigned long currentTime = millis();

    if (MainsMeter.Type != EM_HOMEWIZARD &&
            EVMeter.Type != EM_HOMEWIZARD &&
            CircuitMeter.Type != EM_HOMEWIZARD) {
        return;
     }

    if (currentTime - lastCheck_homewizard < interval) {
        return;
    }
    lastCheck_homewizard = currentTime;

    // Lazy first-time setup: create the wake semaphore and the persistent worker task.
    // Done lazily so users without a HomeWizard meter never pay for the task at all.
    if (homewizardWakeSem == nullptr) {
        homewizardWakeSem = xSemaphoreCreateBinary();
        if (homewizardWakeSem == nullptr) {
            _LOG_A("Failed to create HomeWizard semaphore\n");
            return;
        }
        if (xTaskCreate(homewizard_task, "HomeWizard", 3072, NULL, 1, NULL) != pdPASS) {
            _LOG_A("Failed to create HomeWizard task\n");
            vSemaphoreDelete(homewizardWakeSem);
            homewizardWakeSem = nullptr;
            return;
        }
    }

    // Wake the worker; if it's still busy from the previous cycle the give is a no-op.
    xSemaphoreGive(homewizardWakeSem);
}

void loop() {

    network_loop();
    homewizard_loop();
    
    static unsigned long lastCheck = 0;
    if (millis() - lastCheck >= 1000) {
        lastCheck = millis();
        //this block is for non-time critical stuff that needs to run approx 1 / second
        //printStatus:
        _LOG_I ("STATE: %s Error: %u StartCurrent: -%i ChargeDelay: %u SolarStopTimer: %u NoCurrent: %u Imeasured: %.1f A IsetBalanced: %.1f A, MainsMeter.Timeout=%u, CircuitMeter.Timeout=%u, EVMeter.Timeout=%u.\n", getStateName(State), ErrorFlags, StartCurrent, ChargeDelay, SolarStopTimer,  NoCurrent, (float)MainsMeter.Imeasured/10, (float)IsetBalanced/10, MainsMeter.Timeout, CircuitMeter.Timeout, EVMeter.Timeout);
        _LOG_I("L1: %.1f A L2: %.1f A L3: %.1f A Isum: %.1f A\n", (float)MainsMeter.Irms[0]/10, (float)MainsMeter.Irms[1]/10, (float)MainsMeter.Irms[2]/10, (float)Isum/10);

        // check if settings need to be written
        // and only write when enough time has passed
        shadowPrefs.loop();
        // Track charging sessions (plug-to-plug) and wake the webhook sender task.
        // Runs here in the non time-critical section, never in the load balancing loops.
        webhookService();


         // a reboot is requested, but we kindly wait until EV is not charging
        static uint8_t RebootDelay = 5;      
        if (shouldReboot && State != STATE_C) {                                 //slaves in STATE_C continue charging when Master reboots
            if (RebootDelay-- == 0) {                                           //give user some time to read any message on the webserver
                shadowPrefs.loop(true);                                         //force write of pending NVS keys
                ESP.restart();                                                  //use non-blocking code so network_loop() keeps working.
            }
        }

        // TODO move this to a once a minute loop?
        if (DelayedStartTime.epoch2 && LocalTimeSet) {
            // Compare the times
            time_t now = time(nullptr);             //get current local time
            struct tm tm_start;
            DelayedStartTime.diff = DelayedStartTime.epoch2 - (mktime(localtime_r(&now, &tm_start)) - EPOCH2_OFFSET);
            if (DelayedStartTime.diff > 0) {
                if (AccessStatus != OFF && (DelayedStopTime.epoch2 == 0 || DelayedStopTime.epoch2 > DelayedStartTime.epoch2))
                    setAccess(OFF);                         //switch to OFF, we are Delayed Charging
            }
            else {
                //starttime is in the past so we are NOT Delayed Charging, or we are Delayed Charging but the starttime has passed!
                if (DelayedRepeat == 1)
                    DelayedStartTime.epoch2 += 24 * 3600;                           //add 24 hours so we now have a new starttime
                else
                    DelayedStartTime.epoch2 = DELAYEDSTARTTIME;
                setAccess(ON);
            }
        }
        //only update StopTime.diff if starttime has already passed
        if (DelayedStopTime.epoch2 && LocalTimeSet) {
            // Compare the times
            time_t now = time(nullptr);             //get current local time
            struct tm tm_stop;
            DelayedStopTime.diff = DelayedStopTime.epoch2 - (mktime(localtime_r(&now, &tm_stop)) - EPOCH2_OFFSET);
            if (DelayedStopTime.diff <= 0) {
                //DelayedStopTime has passed
                if (DelayedRepeat == 1)                                         //we are on a daily repetition schedule
                    DelayedStopTime.epoch2 += 24 * 3600;                        //add 24 hours so we now have a new starttime
                else
                    DelayedStopTime.epoch2 = DELAYEDSTOPTIME;
                setAccess(OFF);                         //switch to OFF
            }
        }
        //_LOG_A("DINGO: firmwareUpdateTimer just before decrement=%i.\n", firmwareUpdateTimer);
        if (AutoUpdate && !shouldReboot) {                                      // we don't want to autoupdate if we are on the verge of rebooting
            firmwareUpdateTimer--;
            char version[32];
            if (firmwareUpdateTimer == FW_UPDATE_DELAY) {                       // we now have to check for a new version
                //timer is not reset, proceeds to 65535 which is approx 18h from now
                if (getLatestVersion(String(String(OWNER_FACT) + "/" + String(REPO_FACT)), "", version)) {
                    if (fwNeedsUpdate(version)) {
                        _LOG_A("Firmware reports it needs updating, will update in %i seconds\n", FW_UPDATE_DELAY);
                        asprintf(&downloadUrl, "%s/%s_firmware.signed.bin", FW_DOWNLOAD_PATH, OWNER_FACT); //will be freed in FirmwareUpdate() ; format: http://smartevse-3.s3.eu-west-2.amazonaws.com/SmartEVSE_firmware.signed.bin
                    } else {
                        _LOG_A("Firmware reports it needs NO update!\n");
                        firmwareUpdateTimer = random(FW_UPDATE_DELAY + 36000, 0xffff);  // at least 10 hours in between checks
                    }
                }
            } else if (firmwareUpdateTimer == 0) {                              // time to download & flash!
                if (getLatestVersion(String(String(OWNER_FACT) + "/" + String(REPO_FACT)), "", version)) { // recheck version info
                    if (fwNeedsUpdate(version)) {
                        _LOG_A("Firmware reports it needs updating, starting update NOW!\n");
                        asprintf(&downloadUrl, "%s/%s_firmware.signed.bin", FW_DOWNLOAD_PATH, OWNER_FACT); //will be freed in FirmwareUpdate() ; format: http://smartevse-3.s3.eu-west-2.amazonaws.com/SmartEVSE_firmware.signed.bin
                        RunFirmwareUpdate();
                    } else {
                        _LOG_A("Firmware changed its mind, NOW it reports it needs NO update!\n");
                    }
                    //note: the firmwareUpdateTimer will decrement to 65535s so next check will be in 18hours or so....
                }
            }
        } // AutoUpdate
        /////end of non-time critical stuff
    }

    //OCPP lifecycle management
    if (OcppMode && !getOcppContext() && NetworkConnected()) {
        ocppInit();
    } else if (!OcppMode && getOcppContext()) {
        ocppDeinit();
    }

    if (OcppMode && getOcppContext()) {
        ocppLoop();
    }
}
