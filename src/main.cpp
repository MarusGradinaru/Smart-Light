
//----------------- Smart Light v1.1.0 ------------------#
//                                                       #
//   Created by: Marus Alexander (Romania/Europe)        #
//   Contact and bug report: marus.gradinaru@gmail.com   #
//   Website link: https://marus-gradinaru.42web.io      #
//   Donation link: https://revolut.me/marusgradinaru    #
//                                                       #
//-------------------------------------------------------#

#include <Arduino.h>


// ----- User Settings --------------------------------------

// Use "include\credentials_template.h" to create your "credentials.h"
#include "credentials.h"

static constexpr char firm_ver[] = "v1.1.0"; 

// Module pin configuration (GPIO)

#define I2C0_SDA   23
#define I2C0_SCL   22

#define I2C1_SDA   27
#define I2C1_SCL   14

#define PIR1_DP    21
#define PIR1_DN    19

#define PIR2_DP    34
#define PIR2_DN    35

#define COB1_DIM   25
#define COB2_DIM   26

#define LED_R      16
#define LED_G      4
#define LED_B      13

#define BTN_R      18
#define BTN_G      5
#define BTN_B      17


// Default NVS Configuration

struct AutoConfig {
  bool enabled = false;
  uint32_t trgAmbientOn = 4, trgAmbientOff = 5;  // lux
  uint16_t LLedMax = 1000, LLedDim = 400;  // light range
  uint16_t RLedMax = 1000, RLedDim = 400;  // light range
  float trTimeRise = 0.5f, trTimeFall = 20.0f;  // seconds
  uint8_t trgMotion = 1;  // 0: None, 1: Single, 2: Dual
  uint16_t noMoveOff = 120;  // seconds  (2 min)
};
struct ApplicationData {
  bool cbxBoth = false, cbxFine = true;
  AutoConfig AutoCfg;
};


// ----- Include Section ------------------------------------

// These libraries keep their own licenses
#include <LittleFS.h>
#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <SparkFun_VEML7700_Arduino_Library.h>

// My own libraries are under "Marus Non-Commercial License v1.0"
#include <DefaultOTA.h>
#include <SmartLogger.h>
#include <I2CDevices.h>
#include <LazySettings.h>
#include <GpioKeyboard.h>
#include <DataUtils.h>


// ----- [CLASS]: Dual MP2481 CXM-6 COB Driver ------------------------

typedef void (*LightChgHandler)(uint16_t LLight, uint32_t LCID, uint16_t RLight, uint32_t RCID);

static constexpr uint16_t lgDef = 0xFFFF;
static constexpr uint16_t lgMax = 0xFFFE;
static constexpr uint16_t lgMin = 0xFFFD;
static constexpr uint16_t lgRes = 0xFFF0;
static constexpr uint16_t lgOff = 0x0000;

class CobLamp {
  public:
    explicit CobLamp() { lightQueue = xQueueCreate(16, sizeof(LightAdjRequest)); }
    ~CobLamp() { end(); if (lightQueue != nullptr) { vQueueDelete(lightQueue); lightQueue = nullptr; } }

    bool begin(uint8_t pwmLeftCh, uint8_t pwmRightCh, uint16_t maxLight, 
        uint16_t minPwm, uint16_t maxPwm, uint16_t lightLevels, LightChgHandler onLightChanged = nullptr) {
      if (isActive) return true; if (!onLightChanged) return false;
      onLightChg = onLightChanged;

      _LeftCh = pwmLeftCh; _RightCh = pwmRightCh; _minLight = 1;
      _maxLight = maxLight; if (_maxLight >= lgRes) _maxLight = lgRes-1;
      _minPwm = minPwm; _maxPwm = maxPwm; 
      _lightLevels = lightLevels; if (_lightLevels < 2) _lightLevels = 2;
      _lightStep = (float)(_maxLight - _minLight) / (float)(_lightLevels -1);

      if (!lightQueue) {
        lightQueue = xQueueCreate(16, sizeof(LightAdjRequest));
        if (!lightQueue) return false; }
      TaskHandle_t handle;  
      BaseType_t taskCreated = xTaskCreatePinnedToCore(LightAdjTask, "LightAdjTask",
        4096, this, 1, &handle, APP_CPU_NUM); hLightAdjTask = handle;
      isActive = (taskCreated == pdTRUE && hLightAdjTask);
      return isActive;
    }

    void end() {
      if (!isActive) return;
      if (hLightAdjTask) {
        if (lightQueue) {                                              // signal task to end gracefully
          LightAdjRequest req{}; req.fadeTime = -1.0f;  // shutdown cmd
          xQueueSend(lightQueue, &req, pdMS_TO_TICKS(2000));           // send shutdown request
          for (int i = 0; i < 200 && hLightAdjTask; i++) delay(10); }  // give it 2s to terminate
        if (hLightAdjTask) 
          { vTaskDelete(hLightAdjTask); hLightAdjTask = nullptr; } }   // kill it if it refuse
      isActive = false;      
    }

    inline uint16_t getLLight() const { return _lastLLight; }
    inline uint16_t getRLight() const { return _lastRLight; }
    inline bool isMinStep() { return _lastLLight == lgOff; }
    inline bool isMaxStep() { return _lastLLight == _maxLight; }

    void setLights(uint16_t LLight = lgDef, uint16_t RLight = lgDef, uint32_t clientId = 0, float fadeTime = 0.0f, 
        uint16_t ackId = 0, QueueHandle_t ackQueue = nullptr) { 
      if (!isActive) return;
      LLight = extractLight(LLight); RLight = extractLight(RLight); fadeTime *= 1000;
      if (LLight != lgDef && LLight > 0) LLight = constrain(LLight, _minLight, _maxLight);
      if (RLight != lgDef && RLight > 0) RLight = constrain(RLight, _minLight, _maxLight);
      if (LLight != lgDef || RLight != lgDef) {
        LightAdjRequest req{};
        req.clientID = clientId;
        req.LLight = LLight; req.RLight = RLight;
        req.fadeTime = fadeTime;
        req.ackId = ackId;
        req.ackQueue = ackQueue;
        xQueueSend(lightQueue, &req, pdMS_TO_TICKS(5));
      }
    }

    void stepUp(float fadeTime = 0.0f) {
      if (!isActive) return;
      uint16_t newLight = getLightUnit(getLightLevel(_lastLLight)+1);
      setLights(newLight, newLight, 0, fadeTime);
    }

    void stepDown(float fadeTime = 0.0f) {
      if (!isActive) return;
      uint16_t level = getLightLevel(_lastLLight);
      if (level == 0) return;
      uint16_t newLight = getLightUnit(level-1);
      setLights(newLight, newLight, 0, fadeTime);
    }

  private:  // ---------------------------------------------

    struct LightAdjRequest {
      uint32_t clientID;        // request user ID 
      uint16_t LLight, RLight;  // target light units
      uint16_t ackId;            // custom user command ID, returned to acknowledge the command
      QueueHandle_t ackQueue;   // custom user queue handle, where to send the ackId
      float fadeTime;           // seconds
    };

    bool isActive = false;
    uint16_t _lightLevels; float _lightStep;
    QueueHandle_t lightQueue = nullptr;
    volatile TaskHandle_t hLightAdjTask = nullptr;

    uint16_t extractLight(uint16_t light) {
      if (light < lgRes || light == lgDef) return light;
      switch (light) { 
        case lgMax: return _maxLight;
        case lgMin: return _minLight;
        default: return lgDef; }      
    }

    uint16_t getLightLevel(uint16_t light) {
      if (light < _minLight) return 0;
      if (light > _maxLight) light = _maxLight;
      return roundf(float(light) / _lightStep) +1;
    }

    uint16_t getLightUnit(uint16_t level) {
      if (level == 0) return 0;
      if (level == 1) return _minLight;
      if (level >= _lightLevels) return _maxLight;
      return roundf(_lightStep * (level -1));
    }

    // ----- Light Adjusts thread ---------------------------

    struct CobFadeData {
      bool active = false, init = false;
      uint16_t target;
      uint32_t steps, count;
      float light, amount;
    };

    struct LightChgData {
      uint16_t LLight = lgDef, RLight = lgDef;
      uint16_t LCID = 0, RCID = 0;
      uint32_t time = 0;
    };

    static constexpr uint32_t timeLoopStep  = 20;   // ms
    static constexpr uint32_t timeUpdateChg = 100;  // ms

    uint8_t _LeftCh, _RightCh;
    uint16_t _minLight, _maxLight;
    uint16_t _minPwm, _maxPwm, _lastLPwm = 0, _lastRPwm = 0;
    volatile uint16_t _lastLLight = 0, _lastRLight = 0;

    LightChgHandler onLightChg = nullptr;

    // ─── Light to PWM conversion function ──────────
    // Input  : light level ∈ [_minLight .. _maxLight]
    // Output : PWM value   ∈ [_minPwm .. _maxPwm]

    uint16_t LightToPWM(float light) {
      if (light < _minLight) return 0;
      // Light → L* ∈ [0..100]  (linear mapping)
      float Lstar = (light - (float)_minLight) / (float)(_maxLight - _minLight) * 100.0f;
      // L* → physical luminance Y ∈ [0..1]  (inverse CIE L*)
      float Y = CIE_LstarToLinear(Lstar);
      // Y → PWM value  (linear mapping on hardware range)
      float pwm_float = _minPwm + Y * (float)(_maxPwm - _minPwm);
      // Rounding and final clamping
      return constrain((uint16_t)roundf(pwm_float), _minPwm, _maxPwm);
    }

    // ─── CIE L* → linear luminance ──────────────────
    // Inverse of the CIE 1931 transfer function:
    // L* ∈ [0..100] represents perceptual brightness
    // Y  ∈ [0..1]   represents the linear physical luminance

    float CIE_LstarToLinear(float Lstar) {
      if (Lstar > 8.0f) { float tmp = (Lstar + 16.0f) / 116.0f; return tmp * tmp * tmp; } 
        else { return Lstar / 903.3f; }
    }    

    static void LightAdjTask(void* pvParameters) {
      CobLamp* self = static_cast<CobLamp*>(pvParameters); 
      self->LightAdjLoop();
      self->hLightAdjTask = nullptr;
      vTaskDelete(NULL); 
    }

    void LightAdjLoop() {
      LightAdjRequest req; uint16_t LL, RL;
      const TickType_t idleTimeout = portMAX_DELAY, activeTimeout = pdMS_TO_TICKS(timeLoopStep);
      TickType_t timeout = idleTimeout; CobFadeData LFade, RFade; LightChgData Chg;
      while (true) {
        if (xQueueReceive(lightQueue, &req, timeout) == pdTRUE) {
          if (req.fadeTime < 0.0f) { ledcWriteChannel(_LeftCh, 0); ledcWriteChannel(_RightCh, 0); break; }
          
          if (req.fadeTime == 0.0f) {  // do simple light set 
            //PrintFLn("Simple light set: L = %d, R = %d", req.LLight, req.RLight);
            if (req.LLight != lgDef && req.LLight != _lastLLight) {
              _lastLLight = req.LLight; Chg.LLight = req.LLight;
              _lastLPwm = LightToPWM(req.LLight); ledcWriteChannel(_LeftCh, _lastLPwm); 
              Chg.LCID = req.clientID; LFade.active = false; 
              if (!Chg.time) Chg.time = millis(); 
            }
            if (req.RLight != lgDef && req.RLight != _lastRLight) {
              _lastRLight = req.RLight; Chg.RLight = req.RLight;
              _lastRPwm = LightToPWM(req.RLight); ledcWriteChannel(_RightCh, _lastRPwm); 
              Chg.RCID = req.clientID; RFade.active = false; 
              if (!Chg.time) Chg.time = millis(); }
          } 
          else {  // setup light fade
            uint32_t allSteps = (uint32_t)ceilf(req.fadeTime / timeLoopStep);
            //PrintFLn("[LAMP] FADE: LL: from %d to %d, RL: from %d to %d, in %f ms, with %d steps", 
            //  _lastLLight, req.LLight, _lastRLight, req.RLight, req.fadeTime, allSteps);
            if (req.LLight != lgDef && req.LLight != _lastLLight) {
              LFade.active = true; LFade.init = true;
              LFade.target = req.LLight;
              LFade.steps = allSteps; LFade.count = 0;
              LFade.light = float(_lastLLight);
              uint16_t lightHI = (req.LLight) ? req.LLight : 1;
              uint16_t lightLO = (_lastLLight) ? _lastLLight : 1;
              float steps = (req.LLight && _lastLLight) ? (float)allSteps : float(allSteps-1);
              LFade.amount = (float)(int32_t(lightHI) - int32_t(lightLO)) / steps;
              //PrintFLn("[LAMP] L step amount: %f", LFade.amount);
            }
            if (req.RLight != lgDef && req.RLight != _lastRLight) {
              RFade.active = true; RFade.init = true;
              RFade.target = req.RLight;
              RFade.steps = allSteps; RFade.count = 0;
              RFade.light = float(_lastRLight);
              uint16_t lightHI = (req.RLight) ? req.RLight : 1;
              uint16_t lightLO = (_lastRLight) ? _lastRLight : 1;
              float steps = (req.RLight && _lastRLight) ? (float)allSteps : float(allSteps-1);
              RFade.amount = (float)(int32_t(lightHI) - int32_t(lightLO)) / steps;
              //PrintFLn("[LAMP] R step amount: %f", RFade.amount);
            }
          }
          if (req.ackId && req.ackQueue)
            xQueueSend(req.ackQueue, &req.ackId, pdMS_TO_TICKS(10));
          timeout = activeTimeout;
        }

        // do light fade
        if (LFade.active) if (LFade.init) LFade.init = false; else {
          LFade.count++; uint16_t newLight, newPwm;
          if (LFade.light < 1) LFade.light = 1; else LFade.light += LFade.amount;
          if (LFade.count < LFade.steps) 
            { newLight = (uint16_t)roundf(LFade.light); newPwm = LightToPWM(LFade.light); }
            else { newLight = LFade.target; newPwm = LightToPWM(newLight); LFade.active = false; }
          if (newPwm != _lastLPwm) { _lastLPwm = newPwm; ledcWriteChannel(_LeftCh, _lastLPwm); }             
          if (newLight != _lastLLight) {
            _lastLLight = newLight; Chg.LLight = newLight; Chg.LCID = 0;
            if (!Chg.time) Chg.time = millis(); }
        }
        if (RFade.active) if (RFade.init) RFade.init = false; else {
          RFade.count++; uint16_t newLight, newPwm;
          if (RFade.light < 1) RFade.light = 1; else RFade.light += RFade.amount;
          if (RFade.count < RFade.steps) 
            { newLight = (uint16_t)roundf(RFade.light); newPwm = LightToPWM(RFade.light); }
            else { newLight = RFade.target; newPwm = LightToPWM(newLight); RFade.active = false; }
          if (newPwm != _lastRPwm) { _lastRPwm = newPwm; ledcWriteChannel(_RightCh, _lastRPwm); }             
          if (newLight != _lastRLight) {
            _lastRLight = newLight; Chg.RLight = newLight; Chg.RCID = 0;
            if (!Chg.time) Chg.time = millis(); }
        }

        // handle change notifs
        if ( onLightChg && (Chg.time > 0) && (millis() - Chg.time >= timeUpdateChg) ) {
          onLightChg(Chg.LLight, Chg.LCID, Chg.RLight, Chg.RCID);
          Chg = {}; if (!LFade.active && !RFade.active) timeout = idleTimeout;
        }
    }}    
};

// ----- [CLASS]: Automatic Lamp Control ------------------------------

using PirEvent = void (*)(uint8_t event);
using MoveEvent = void (*)(bool event);

class LampCtrl {
  public:
    explicit LampCtrl(CobLamp& theLamp, SparkFunVEML7700& ambLight) : lamp(theLamp), ambient(ambLight) {}
    ~LampCtrl() { end(); }

    bool begin(uint8_t gpioDP, uint8_t gpioDN, AutoConfig* config, SemaphoreHandle_t recursiveCfgMutex, 
        PirEvent pirCallback = nullptr, MoveEvent moveDetCallback = nullptr) {
      if (isActive) return true;
      if (autoQueue || !config || !recursiveCfgMutex) return false;
      if (!warmup) warmup = (esp_reset_reason() == ESP_RST_POWERON) ? 2 : 1;
      _gpioDP = gpioDP; _gpioDN = gpioDN; 
      _cfgPtr = config; _mutex = recursiveCfgMutex; 
      _pirCallback = pirCallback; _moveDetCallback = moveDetCallback;
      autoQueue = xQueueCreate(16, sizeof(uint16_t)); 
      if (!autoQueue) return false;
      TaskHandle_t handle;  
      BaseType_t taskCreated = xTaskCreatePinnedToCore(AutoCtrlTask, "AutoCtrlTask",
        4096, this, 1, &handle, APP_CPU_NUM);
      isActive = (taskCreated == pdTRUE && handle);
      if (!isActive) { vQueueDelete(autoQueue); autoQueue = nullptr; return false; }
      hAutoCtrlTask = handle; 
      pinMode(_gpioDP, INPUT); pinMode(_gpioDN, INPUT);
      attachInterrupt(_gpioDP, onPirDP, CHANGE);
      attachInterrupt(_gpioDN, onPirDN, CHANGE);
      return true;
    }

    void end() {
      if (!isActive) return;
      detachInterrupt(_gpioDP); detachInterrupt(_gpioDN);
      if (hAutoCtrlTask) {
        uint16_t cmd16 = cmdShdown;
        xQueueSend(autoQueue, &cmd16, pdMS_TO_TICKS(2000));                           // signal task to end gracefully
        for (int i = 0; i < 200 && hAutoCtrlTask; i++) delay(10); }                   // give it 2s to terminate
        if (hAutoCtrlTask) { vTaskDelete(hAutoCtrlTask); hAutoCtrlTask = nullptr; }   // kill it if it refuse
      vQueueDelete(autoQueue); autoQueue = nullptr;
      isActive = false;      
    }
  
    bool update() {
      if (!isActive) return false;
      uint16_t cmd16 = cmdUpdate;
      return (xQueueSend(autoQueue, &cmd16, pdMS_TO_TICKS(2000)) == pdTRUE);
    }

  private:  // ---------------------------------------------

    enum AmbAction {setNone, setDaytime, setNight};
    enum AmbState  {ambUnknown, ambEnabled, ambDisabled, ambEnbPend, ambDisPend};
    enum PirState  {pirDimPend, pirActPend, pirDimmed, pirActive};

    static constexpr uint8_t cmdPowerOn = 0xFF;      // not realy a command; signal PoweOn state
    static constexpr uint8_t cmdShdown  = 0xFE;      // shutdown command
    static constexpr uint8_t cmdUpdate  = 0xFD;      // configuration has changed; read it again
    static constexpr uint8_t ackFadeU   = 0xF3;      // acknowledge: "Auto Light: Fade UP" command
    static constexpr uint8_t ackFadeD   = 0xF2;      // acknowledge: "Auto Light: Fade DOWN" command
    static constexpr uint8_t ackSwitchU = 0xF1;      // acknowledge: "Auto Light: Switch UP" command
    static constexpr uint8_t ackSwitchD = 0xF0;      // acknowledge: "Auto Light: Switch DOWN" command
    static constexpr uint8_t reqRes     = 0xF0;      // all request with value >= reqRes are reserved 

    static constexpr float maxLux = 140000.0f;
    static constexpr uint32_t timeAmbCheck = 10000;  // ms
    static constexpr uint32_t timeMovement = 3000;   // ms
    static constexpr uint32_t timeLUR      = 900;    // ms
    static constexpr uint32_t timeDMR      = 900;    // ms

    static inline uint16_t makeReq(uint8_t cmd, uint8_t gen = 0) { return ((uint16_t)gen << 8) | cmd; }
    static inline uint8_t getReqCmd(uint16_t req) { return req & 0xFF; }
    static inline uint8_t getAckGen(uint16_t req) { return req >> 8; }

    bool isActive = false; 
    inline static uint8_t warmup = 0;
    inline static QueueHandle_t DRAM_ATTR autoQueue = nullptr;
    volatile TaskHandle_t hAutoCtrlTask = nullptr;

    // ----- Light Adjusts thread -----

    CobLamp& lamp;
    SparkFunVEML7700& ambient;

    AutoConfig* _cfgPtr;
    SemaphoreHandle_t _mutex;
    PirEvent _pirCallback = nullptr;
    MoveEvent _moveDetCallback = nullptr;

    static void AutoCtrlTask(void* pvParameters) {
      LampCtrl* self = static_cast<LampCtrl*>(pvParameters); 
      self->AutoCtrlLoop();
      self->hAutoCtrlTask = nullptr;
      vTaskDelete(NULL); 
    }

    void AutoCtrlLoop() {
      const uint8_t 
        pirDP_ON = _gpioDP | 0x80, 
        pirDN_ON = _gpioDN | 0x80;
      const TickType_t 
        toPirActive = pdMS_TO_TICKS(100),   // ms - when we have active movement
        toDimWait   = pdMS_TO_TICKS(1000),  // ms - when movement is stopped and waiting to dimm
        toAmbient   = pdMS_TO_TICKS(timeAmbCheck+1),  // ms - when we have no movement and lights are dimmed
        toStopped   = portMAX_DELAY;        // no timeout - when no special timers are needed

      AutoConfig cfg; TickType_t timeout; uint32_t now;

      AmbState ambState = ambUnknown; // tells if the ambient light sensor enables the PIR to control the lights (night), or keep them off (daytime)
      uint32_t ambTimer;

      PirState pirState = pirDimmed;      // tells if the PIR sensor has dimmed the lights (Fade Down), or turned them ON (Fade Up) 
      uint32_t dimTimer = 0;              // 0 = stopped, !0 = started with "now" timestamp, after the movement stops
      uint32_t dim_ms, lastDP = 0, lastDN = 0; 
      bool movement = false;              // do we have movement now ? 
      bool switchUpActive;                // tells if the Switch Up command was sent for Ative or Dimmed state 
      uint32_t lastLUR = 0, lastDMR = 0;  // last timestamp of Light Up retry and last Dimming retry 

      bool isReq = true; uint8_t cfgGen = 0, ackGen = 0; uint16_t req;
      uint8_t reqCmd = cmdPowerOn;        // signal the intitial PowerOn stage
      while (true) {

        //--- Read config at: power ON / update request ---
        if (isReq && (reqCmd == cmdPowerOn || reqCmd == cmdUpdate)) {
          if (xSemaphoreTakeRecursive(_mutex, portMAX_DELAY) != pdTRUE) return;
          cfg = *_cfgPtr; xSemaphoreGiveRecursive(_mutex);
          if (reqCmd == cmdUpdate) PrintLn("[AUTOCTRL] Config updated.");     // In Update  : Manual Mode is handled by external code
            else if (!cfg.enabled) lamp.setLights(lgOff, lgOff, 0, 1);        // In PowerOn : Manual Mode always starts with lights OFF
          ambTimer = 0; ambState = ambUnknown;  // set unknown state, for Auto Mode; the following block will reinit the state  
          dimTimer = 0; dim_ms = cfg.noMoveOff * 1000; pirState = pirDimmed; 
          lastLUR = 0; lastDMR = 0; cfgGen++; if (cfgGen == 0) cfgGen = 1;
        }

        //--- Ambient Light check in Auto Mode ---
        if (cfg.enabled && (!ambTimer || millis() - ambTimer >= timeAmbCheck)) { 
          ambTimer = millis(); AmbAction ambAction = setNone;
          float newAmb = ambient.getLux(); if (newAmb == kVEML7700ValueError) newAmb = maxLux;  
          switch (ambState) {
            case ambUnknown: {
              float trgMidLevel = (float)cfg.trgAmbientOn + ((float)cfg.trgAmbientOff - (float)cfg.trgAmbientOn) / 2;
              ambAction = newAmb >= trgMidLevel ? setDaytime : setNight; break; }
            case ambEnabled : if (newAmb >= cfg.trgAmbientOff) ambAction = setDaytime; break;
            case ambDisabled: if (newAmb <= cfg.trgAmbientOn)  ambAction = setNight; break;
            case ambEnbPend : ambAction = newAmb >= cfg.trgAmbientOff ? setDaytime : setNight; break;
            case ambDisPend : ambAction = newAmb <= cfg.trgAmbientOn  ? setNight : setDaytime; break;
          }
          switch (ambAction) {
            case setDaytime:
              ambState = ambDisPend; dimTimer = 0;                        // Auto Light: Switch DOWN !
              lamp.setLights(lgOff, lgOff, 0, 1, makeReq(ackSwitchD, cfgGen), autoQueue); 
              PrintLn("[AUTOCTRL] Ambient light: daytime"); break;
            case setNight:
              ambState = ambEnbPend; uint16_t LL, RL;                     // Auto Light: Switch UP !
              switchUpActive = movement || cfg.trgMotion == 0;
              if (switchUpActive) { LL = cfg.LLedMax; RL = cfg.RLedMax; } else { LL =cfg.LLedDim; RL = cfg.RLedDim; } 
              lamp.setLights(LL, RL, 0, cfg.trTimeRise, makeReq(ackSwitchU, cfgGen), autoQueue);
              PrintLn("[AUTOCTRL] Ambient light: night time");            
          }
        }

        now = millis();
        //--- Handle dimming and retry ---
        if (ambState == ambEnabled && dimTimer && now - dimTimer >= dim_ms && now - lastDMR >= timeDMR) {
          PrintLn("[AUTOCTRL] Start dimming.");
          pirState = pirDimPend; lastDMR = now;                           // Auto Light: Fade DOWN !
          lamp.setLights(cfg.LLedDim, cfg.RLedDim, 0, cfg.trTimeFall, makeReq(ackFadeD, cfgGen), autoQueue);
        }
        //--- Handle light up retry ---
        if (ambState == ambEnabled && movement == true && pirState == pirActPend && now - lastLUR >= timeLUR) {  
          lastLUR = now;                                                  // Auto Light: Fade UP !  
          lamp.setLights(cfg.LLedMax, cfg.RLedMax, 0, cfg.trTimeRise, makeReq(ackFadeU, cfgGen), autoQueue); 
        }

        //--- Evaluate timeout and wait for requests ---
        if (movement) timeout = toPirActive; else if (dimTimer) timeout = toDimWait;
          else if (cfg.enabled) timeout = toAmbient; else timeout = toStopped;
        isReq = (xQueueReceive(autoQueue, &req, timeout) == pdTRUE);
        if (!isReq) { reqCmd = 0; ackGen = 0; } else {
          reqCmd = getReqCmd(req); ackGen = getAckGen(req);
          if (reqCmd == cmdShdown) break;
        }

        //--- Handle movement stopped ---
        if (movement) {
          now = millis();
          bool dpSeen = lastDP && (now - lastDP <= timeMovement);
          bool dnSeen = lastDN && (now - lastDN <= timeMovement);
          bool newMove = (cfg.trgMotion == 1) ? (dpSeen || dnSeen) : (dpSeen && dnSeen);
          if (!newMove) {
            movement = false;
            PrintLn("[AUTOCTRL] Movement stopped.");
            if (_moveDetCallback) _moveDetCallback(movement);
            if (ambState == ambEnabled || ambState == ambEnbPend) { dimTimer = now; lastDMR = 0; }
        }}

        if (!isReq) continue;

        //--- PIR Detection requests ---
        if (reqCmd < reqRes) {  
          if (_pirCallback) _pirCallback(reqCmd);
          if (!(reqCmd == pirDP_ON || reqCmd == pirDN_ON) ||
            cfg.trgMotion == 0 || cfg.trgMotion > 2) continue;
          if (warmup != 1)
            if (millis() > 60000) warmup = 1; else continue;

          now = millis();
          if (reqCmd == pirDP_ON) lastDP = now;
          if (reqCmd == pirDN_ON) lastDN = now;
          bool dpSeen = lastDP && (now - lastDP <= timeMovement);
          bool dnSeen = lastDN && (now - lastDN <= timeMovement);
          bool newMove = (cfg.trgMotion == 1) ? (dpSeen || dnSeen) : (dpSeen && dnSeen);

          if (!movement && newMove) {
            movement = true; dimTimer = 0;
            PrintLn("[AUTOCTRL] Movement detected !");
            if (_moveDetCallback) _moveDetCallback(movement);
            if (ambState == ambEnabled || ambState == ambEnbPend) {
              pirState = pirActPend; lastLUR = 0;
              if (ambState == ambEnabled) {
                lastLUR = millis();                                       // Auto Light: Fade UP !
                lamp.setLights(cfg.LLedMax, cfg.RLedMax, 0, cfg.trTimeRise, makeReq(ackFadeU, cfgGen), autoQueue); 
            }}   
        }} 
          
        //--- Config Update request ---
        else if (reqCmd == cmdUpdate) continue;

        //--- Command acknowledgements ---
        else if (cfg.enabled && ackGen == cfgGen) {
          if (reqCmd == ackSwitchD && ambState == ambDisPend) ambState = ambDisabled;
          else if (reqCmd == ackSwitchU && ambState == ambEnbPend) {
            ambState = ambEnabled;
            if (switchUpActive) { pirState = movement ? pirActive : pirDimPend; } 
              else { pirState = movement ? pirActPend : pirDimmed; } }
          else if (reqCmd == ackFadeD && pirState == pirDimPend) { pirState = pirDimmed; dimTimer = 0; }
          else if (reqCmd == ackFadeU && pirState == pirActPend) pirState = pirActive; 
        }
    }}   

    // ----- Static ISR section -----

    static uint8_t _gpioDP;
    static uint8_t _gpioDN;
    static void onPirDP(void);
    static void onPirDN(void);
};

uint8_t DRAM_ATTR LampCtrl::_gpioDP = 0;
uint8_t DRAM_ATTR LampCtrl::_gpioDN = 0;

void ARDUINO_ISR_ATTR LampCtrl::onPirDP(void) {
  uint16_t cmdCode = (digitalRead(_gpioDP) == LOW) ? _gpioDP : _gpioDP | 0x80;
  xQueueSendFromISR(autoQueue, &cmdCode, nullptr);
}

void ARDUINO_ISR_ATTR LampCtrl::onPirDN(void) { 
  uint16_t cmdCode = (digitalRead(_gpioDN) == LOW) ? _gpioDN | 0x80 : _gpioDN;
  xQueueSendFromISR(autoQueue, &cmdCode, nullptr);
}    


// ----- Global Variables and Constants ----------------------

// websocket commands: both ways
static constexpr uint16_t cmdAlive     = 0x1881;
static constexpr uint16_t cmdSetCobs   = 0x5C0B;  // + [2:Left-Cob] [2:Right-Cob]
static constexpr uint16_t cmdCbxBoth   = 0x824E;  // + [Adj both sliders: 1 = true, 0 = false]
static constexpr uint16_t cmdCbxFine   = 0x1A57;  // + [Use fine steps: 1 = true, 0 = false]
static constexpr uint16_t cmdCbxAuto   = 0x26EC;  // + [Auto enabled: 1 = true, 0 = false]
static constexpr uint16_t cmdCfgLAuto  = 0xD936;  // + [][...auto light cfg...][]

// websocket commands: from ESP32 to Others
static constexpr uint16_t cmdPirEvt    = 0xA58C;  // + [PIR state ID]
static constexpr uint16_t cmdLiveInfo  = 0x6D29;  // + [][...live info...][]
static constexpr uint16_t cmdCfgLMan   = 0xB3C5;  // + [][...manual light cfg...][]
static constexpr uint16_t cmdSysStat   = 0x9D43;  // + [][...sys status...][]

// websocket commands: from Others to ESP32
static constexpr uint16_t cmdRestart   = 0x3B91;
static constexpr uint16_t cmdValidate  = 0xC7A2;
static constexpr uint16_t cmdRollback  = 0x5ED4;
static constexpr uint16_t cmdOtaStart  = 0xF11F;
static constexpr uint16_t cmdOtaStop   = 0xF00F;
static constexpr uint16_t cmdResetWLog = 0xE2B8;
static constexpr uint16_t cmdSetStat   = 0x475A;  // + [Enabled: 1 = true, 0 = false] 

// websocket command buffer sizes
constexpr size_t bsUptime     = 19+1;
constexpr size_t bsStatusInfo = 2 + 4 + 4 + 4 + 4 + 4 + 4 + 1 + 1+bsUptime;
constexpr size_t bsCfgLMan    = 2 + 2 + 2 + 1 + 1;
constexpr size_t bsCfgLAuto   = 2 + 1 + 4 + 4 + 2 + 2 + 2 + 2 + 4 + 4 + 1 + 2;
constexpr size_t bsSysStat    = 6;


static constexpr uint8_t RightCh = 1;  // PWM Channel
static constexpr uint8_t LeftCh  = 2;  // PWM Channel

static constexpr uint8_t btnPins[3] = { BTN_R, BTN_G, BTN_B };

static constexpr int scMax = 150;
volatile int statCount = 0; 

static constexpr uint32_t wifiPendingTimeout = 60UL * 60UL * 1000UL;   // wait 60 minutes for WiFi to become available
enum WiFiState {wifiDisabled, wifiPending, wifiEnabled};
WiFiState wifiState = wifiDisabled;
uint32_t wifiPendingStart = 0;
bool wifiServStarted = false;

struct ClientInfo { uint32_t id; bool wantsStatus; };
ClientInfo PortalClients[DEFAULT_MAX_WS_CLIENTS];
StaticSemaphore_t mutexBuffer;
SemaphoreHandle_t portalMutex = xSemaphoreCreateRecursiveMutexStatic(&mutexBuffer);
inline bool TakePortal(uint32_t ms_time = 2000) 
  { return xSemaphoreTakeRecursive(portalMutex, pdMS_TO_TICKS(ms_time)) == pdTRUE; }
inline void GivePortal() { xSemaphoreGiveRecursive(portalMutex); }

ApplicationData AppData;
LazySettings Settings(&AppData, sizeof(AppData));

AsyncWebServer Server(80);
AsyncWebSocket ThePortal("/portal");

CobLamp Lamp;
SparkFunVEML7700 LightSens;
LampCtrl AutoCtrl(Lamp, LightSens);
GpioKeyboard Buttons;

TMP275 TmpSens1(0x49, Wire1);
TMP275 TmpSens2(0x4B, Wire1);
BME280 Weather(BME280::DEFAULT_ADDR, Wire1);


// ----- Basic Functions ------------------------------------------

void onShutdown();

static inline void put16(uint8_t* buff, int pos, uint16_t val) {
  buff[pos] = val & 0xFF; buff[pos + 1] = val >> 8;
}

bool getUptimeStr(char* buffer, size_t &len) {
  int res; if (!buffer || len < bsUptime) { len = 0; return false; }
  int64_t us = esp_timer_get_time(); // microseconds since boot
  uint64_t seconds = (uint64_t)(us / 1000000ULL);
  uint32_t secs = seconds % 60ULL;
  uint32_t mins = (seconds / 60ULL) % 60ULL;
  uint32_t hour = (seconds / 3600ULL) % 24ULL;
  uint32_t days = seconds / 86400ULL;
  if (days > 0) {
    const char* dstr = (days == 1) ? "day" : "days";
    res = snprintf(buffer, len, "%lu %s\n%02lu:%02lu:%02lu", (unsigned long)days, dstr, (unsigned long)hour,
      (unsigned long)mins, (unsigned long)secs);
  } else {
    res = snprintf(buffer, len, "%02lu:%02lu:%02lu", (unsigned long)hour, (unsigned long)mins, (unsigned long)secs);
  }
  if (res < 0 || (size_t)res >= len) { len = 0; return false; }
  len = (size_t)res; return true;
}

void ShowI2CDevices(uint8_t busId, TwoWire &bus) {
  byte error, addr;
  uint8_t count = 0;
  PrintF("[SETUP] Scanning I2C%d bus: ", busId);
  for (addr = 0x08; addr <= 0x77; addr++) {
    bus.beginTransmission(addr);
    error = bus.endTransmission();
    if (error == 0) {
      if (count > 0) Print(", ");
      PrintF("0x%02X", addr);
      count++; }
  }
  if (count > 0) PrintLn("."); else PrintLn("none found !");
}


// ----- Buttons & Ctrl LEDs Handler --------------------------------

void updateBtnLeds(bool autoMode) {
  if (autoMode) {
    digitalWrite(LED_R, LOW);
    digitalWrite(LED_B, LOW);
    digitalWrite(LED_G, HIGH);
  } else {
    if (Lamp.isMaxStep()) { 
      digitalWrite(LED_R, LOW); 
      digitalWrite(LED_B, HIGH);
    } else if (Lamp.isMinStep()) { 
      digitalWrite(LED_R, HIGH); 
      digitalWrite(LED_B, LOW); 
    } else {
      digitalWrite(LED_R, HIGH); 
      digitalWrite(LED_B, HIGH); 
    }
    digitalWrite(LED_G, LOW);
  }
}

void bcastCbxAuto(bool autoMode, uint32_t clientId = 0) {
  if (wifiState != wifiEnabled || !DefaultOTA.wifiAvail() || !TakePortal(1000)) return;
  uint8_t buff[3];
  buff[0] = cmdCbxAuto & 0xFF; buff[1] = cmdCbxAuto >> 8;
  buff[2] = (uint8_t)autoMode;
  for (int i = 0; i < DEFAULT_MAX_WS_CLIENTS; i++)
    if (PortalClients[i].id != 0 && PortalClients[i].id != clientId) 
      ThePortal.binary(PortalClients[i].id, buff, sizeof(buff)); 
  GivePortal();          
}

void onModeChange(bool newState) {
  if (newState) {

  } else {

  }
  updateBtnLeds(newState);
}

void setAutoMode(bool newState, uint32_t clientId = 0) {
  bool taken = Settings.take(); 
  if (AppData.AutoCfg.enabled != newState) {
    AppData.AutoCfg.enabled = newState;
    AutoCtrl.update(); Settings.changed();
    onModeChange(newState);
    bcastCbxAuto(newState, clientId);
    if (!newState) delay(10); }
  if (taken) Settings.give();
}

void onButtonsEvent(uint8_t button, KbEvent event, size_t repCount) {
  switch (button) {
    case BTN_R: {
      switch (event) {
        case keySPress: setAutoMode(false); Lamp.setLights(lgMax, lgMax, 0, 0.3); break;
        case keyLPress: setAutoMode(false); Lamp.stepUp(0.3); break;
      }
    } break;

    case BTN_B: {
      switch (event) {
        case keySPress: setAutoMode(false); Lamp.setLights(lgOff, lgOff, 0, 0.3); break;
        case keyLPress: setAutoMode(false); Lamp.stepDown(0.3); break;
      }
    } break;

    case BTN_G: {
      switch (event) {
        case keyPress: setAutoMode(true); break;
      }
    } break;
  }
}


// ----- Web Socket Server: Portal ----------------------------------

int8_t findFreeSlot() {
  for (int i = 0; i < DEFAULT_MAX_WS_CLIENTS; i++)
    if (PortalClients[i].id == 0) return i;
  return -1;
}

int8_t findClientById(uint32_t id) {
  for (int i = 0; i < DEFAULT_MAX_WS_CLIENTS; i++)
    if (PortalClients[i].id == id) return i;
  return -1;
}

bool statusNeeded() {
  for (int i = 0; i < DEFAULT_MAX_WS_CLIENTS; i++)
    if (PortalClients[i].id != 0 && PortalClients[i].wantsStatus) return true;
  return false;  
}

bool getStatusInfo(uint8_t* buff, size_t &len) {
  float fval, bmtmp, bmhum, bmpres; int8_t rssi;
  BinaryWriter Data(buff, len);
  Data.writeUint16(cmdLiveInfo);
  if (!TmpSens1.getTemperature(fval)) fval = 0.0f; Data.writeFloat32(fval);
  if (!TmpSens2.getTemperature(fval)) fval = 0.0f; Data.writeFloat32(fval);
  fval = LightSens.getLux(); if (fval == kVEML7700ValueError) fval = 0.0f; Data.writeFloat32(fval);
  if (!Weather.readSensors(bmtmp, bmhum, bmpres)) { bmtmp = 0.0f; bmhum = 0.0f; bmpres = 0.0f; }
  Data.writeFloat32(bmtmp); Data.writeFloat32(bmhum); Data.writeFloat32(bmpres);
  if (WiFi.status() == WL_CONNECTED) rssi = WiFi.RSSI(); else rssi = 0; Data.writeInt8(rssi);
  size_t up_len = bsUptime; char up_buff[up_len]; 
  if (getUptimeStr(up_buff, up_len)) Data.writeStr8(up_buff, up_len); else Data.writeEmptyStr8();
  if (Data.hasError()) return false;
  len = Data.size(); return true;  
}

bool sendStatusInfo(uint32_t clientId) {
  size_t len = bsStatusInfo; uint8_t buff[len];
  return getStatusInfo(buff, len) && ThePortal.binary(clientId, buff, len);
}

void handleStatusInfo() {
  if (!TakePortal()) return;
  if (statusNeeded()) {
  size_t len = bsStatusInfo; uint8_t buff[len];
  if (getStatusInfo(buff, len))
    for (int i = 0; i < DEFAULT_MAX_WS_CLIENTS; i++)
      if (PortalClients[i].id != 0 && PortalClients[i].wantsStatus) 
        ThePortal.binary(PortalClients[i].id, buff, len); }
  GivePortal();
}

bool sendCfgLMan(uint32_t clientId) {
  if (!clientId || !TakePortal()) return false;
  uint8_t buff[bsCfgLMan];
  buff[0] = cmdCfgLMan & 0xFF; buff[1] = cmdCfgLMan >> 8;
  uint16_t LL = Lamp.getLLight(), RL = Lamp.getRLight();
  buff[2] = LL & 0xFF; buff[3] = LL >> 8; 
  buff[4] = RL & 0xFF; buff[5] = RL >> 8;
  bool taken = Settings.take();
  buff[6] = AppData.cbxBoth; buff[7] = AppData.cbxFine;
  if (taken) Settings.give();
  bool res = ThePortal.binary(clientId, buff, sizeof(buff));
  GivePortal(); return res;
}

bool sendCfgLAuto(uint32_t clientId) {
  if (!clientId || !TakePortal()) return false;
  uint8_t buff[bsCfgLAuto]; BinaryWriter Data(buff, bsCfgLAuto);
  Data.writeUint16(cmdCfgLAuto);
  bool taken = Settings.take();
  Data.writeBool(AppData.AutoCfg.enabled);
  Data.writeUint32(AppData.AutoCfg.trgAmbientOn); Data.writeUint32(AppData.AutoCfg.trgAmbientOff);
  Data.writeUint16(AppData.AutoCfg.LLedMax); Data.writeUint16(AppData.AutoCfg.LLedDim);
  Data.writeUint16(AppData.AutoCfg.RLedMax); Data.writeUint16(AppData.AutoCfg.RLedDim);
  Data.writeFloat32(AppData.AutoCfg.trTimeRise); Data.writeFloat32(AppData.AutoCfg.trTimeFall);
  Data.writeUint8(AppData.AutoCfg.trgMotion);
  Data.writeUint16(AppData.AutoCfg.noMoveOff);
  if (taken) Settings.give();
  bool res = ThePortal.binary(clientId, buff, bsCfgLAuto);
  GivePortal(); return res;
}

bool sendSysStat(uint32_t clientId = 0) {
  if (!TakePortal()) return false;
  bool res; size_t fv_len = strlen(firm_ver); size_t bSize = bsSysStat+fv_len; uint8_t buff[bSize];
  int8_t dts = DefaultOTA.getDefaultTestSessions();
  buff[0] = cmdSysStat & 0xFF; buff[1] = cmdSysStat >> 8;
  buff[2] = DefaultOTA.isStarted(); buff[3] = (dts - DefaultOTA.getRemainingTestSessions())+1; buff[4] = dts;
  buff[5] = fv_len; if (fv_len > 0) memcpy(&buff[6], firm_ver, fv_len);
  if (clientId > 0) res = ThePortal.binary(clientId, buff, bSize);
    else res = ThePortal.binaryAll(buff, bSize);
  GivePortal(); return res;
}

// executed in Lamp thread context
void onLightsChanged(uint16_t LLight, uint32_t LCID, uint16_t RLight, uint32_t RCID) {
  updateBtnLeds(AppData.AutoCfg.enabled);
  if (wifiState != wifiEnabled || !DefaultOTA.wifiAvail() || !TakePortal(5)) return;
  uint8_t Buff[6]; put16(Buff, 0, cmdSetCobs);
  for (int i = 0; i < DEFAULT_MAX_WS_CLIENTS; i++) {
    uint32_t id = PortalClients[i].id; if (!id) continue;
    uint16_t LL = (LCID && id == LCID) ? lgDef : LLight;
    uint16_t RL = (RCID && id == RCID) ? lgDef : RLight;
    if (LL == lgDef && RL == lgDef) continue;
    put16(Buff, 2, LL); put16(Buff, 4, RL);
    ThePortal.binary(id, Buff, sizeof(Buff));
  }
  GivePortal();
}

// executed in AutoCtrl thread context
void onPirDetect(uint8_t event) {
  if (wifiState != wifiEnabled || !DefaultOTA.wifiAvail() || !TakePortal(5)) return;
  uint8_t data[3] = {cmdPirEvt & 0xFF, cmdPirEvt >> 8, event};
  ThePortal.binaryAll(data, sizeof(data));
  GivePortal();
}

void onPortalEvent(AsyncWebSocket *server, AsyncWebSocketClient *client, 
    AwsEventType type, void *arg, uint8_t *data, size_t len) {

  uint32_t clientId = client->id();    
  switch(type) {

    case WS_EVT_CONNECT: {
      if (wifiState != wifiEnabled) { client->close(); break; }
      if (!TakePortal()) { client->close(); break; }
      int8_t idx = findFreeSlot();
      if (idx >= 0) {
        PortalClients[idx].id = clientId;
        PortalClients[idx].wantsStatus = false;
        ResetWiFiLogger(); PrintFLn("[PORTAL] Client %u connected.", clientId);
        sendCfgLMan(clientId); sendCfgLAuto(clientId); sendSysStat(clientId);
      } else {
        PrintLn("[PORTAL] No free slots ! Rejecting client.");
        client->close(); }
      GivePortal();
    } break;

    case WS_EVT_DISCONNECT: {
      bool taken = TakePortal();
      int8_t idx = findClientById(clientId);
      if (idx >= 0) {
        PrintFLn("[PORTAL] Client %u disconnected.", clientId);
        PortalClients[idx].id = 0; }
      if (taken) GivePortal();
    } break;

    case WS_EVT_DATA: {
      AwsFrameInfo *info = (AwsFrameInfo*)arg;
      if (!(info->final && info->index == 0 && info->len == len && info->opcode == WS_BINARY) || len < 2) break;
      uint16_t cmdCode = data[0] | (data[1] << 8);
      if (cmdCode == cmdAlive) { client->binary(data, 2); break; }
      switch (cmdCode) {

        case cmdSetCobs: if (len >= 6) {
          uint16_t LL = data[2] | (data[3] << 8);
          uint16_t RL = data[4] | (data[5] << 8);
          setAutoMode(false);
          Lamp.setLights(LL, RL, clientId);
        } break;

        case cmdCbxBoth: if (len >= 3) {
          bool taken = Settings.take(); 
          AppData.cbxBoth = data[2]; Settings.changed(); 
          if (taken) Settings.give();
          if (!TakePortal(100)) break;
          for (int i = 0; i < DEFAULT_MAX_WS_CLIENTS; i++)
            if (PortalClients[i].id != 0 && PortalClients[i].id != clientId) 
              ThePortal.binary(PortalClients[i].id, data, 3); 
          GivePortal();
        } break;

        case cmdCbxFine: if (len >= 3) {
          bool taken = Settings.take(); 
          AppData.cbxFine = data[2]; Settings.changed(); 
          if (taken) Settings.give();
          if (!TakePortal(100)) break;
          for (int i = 0; i < DEFAULT_MAX_WS_CLIENTS; i++)
            if (PortalClients[i].id != 0 && PortalClients[i].id != clientId) 
              ThePortal.binary(PortalClients[i].id, data, 3); 
          GivePortal();
        } break;

        case cmdCbxAuto: if (len >= 3) {
          setAutoMode((bool)data[2], clientId);
        } break;        

        case cmdCfgLAuto: {
          if (len == 2) { sendCfgLAuto(clientId); break; }
          BinaryReader Data(data, len, 2); AutoConfig acfg;
          Data.readBool(acfg.enabled);
          Data.readUint32(acfg.trgAmbientOn); Data.readUint32(acfg.trgAmbientOff);
          Data.readUint16(acfg.LLedMax); Data.readUint16(acfg.LLedDim);
          Data.readUint16(acfg.RLedMax); Data.readUint16(acfg.RLedDim);
          Data.readFloat32(acfg.trTimeRise); Data.readFloat32(acfg.trTimeFall);
          Data.readUint8(acfg.trgMotion);
          Data.readUint16(acfg.noMoveOff);
          if (Data.hasError()) break;
          bool taken = Settings.take(); 
          bool oldMode = AppData.AutoCfg.enabled;
          AppData.AutoCfg = acfg; 
          AutoCtrl.update(); Settings.changed();
          if (AppData.AutoCfg.enabled != oldMode) 
            onModeChange(AppData.AutoCfg.enabled); 
          if (TakePortal()) { ThePortal.binaryAll(data, len); GivePortal(); }
          if (taken) Settings.give();
        } break;  

        case cmdSetStat: if (len >= 3) {
          if (!TakePortal()) break;
          int8_t idx = findClientById(clientId);
          bool wantStat = data[2] == 0x01;
          if (idx >= 0) PortalClients[idx].wantsStatus = wantStat;
          if (wantStat) statCount = scMax;
          GivePortal();
        } break;  

        case cmdRestart: { 
          PrintLn("[PORTAL] Restart requested. Restarting...");
          delay(500); ESP.restart();
        } break;

        case cmdResetWLog: { 
          ResetWiFiLogger();
          PrintFLn("[PORTAL] Client %d requested debug messages.", clientId);
          //PrintFLn("Stack = %d", uxTaskGetStackHighWaterMark(thCobAdj));
        } break;

        case cmdValidate:  DefaultOTA.firmwareValidate(); sendSysStat(); break; 
        case cmdRollback:  DefaultOTA.firmwareRollback(); break; 
        case cmdOtaStart:  DefaultOTA.start(); sendSysStat(); break; 
        case cmdOtaStop:   DefaultOTA.stop(); sendSysStat(); break; 
      }

    } break;
      
    case WS_EVT_ERROR: {
      PrintFLn("[PORTAL] Client %u error !", clientId);
    } break;
  }

}


// ----- WiFi Services ----------------------------------

void killWiFi() {
  wifiState = wifiDisabled;
  if (wifiServStarted) {
    xSemaphoreTakeRecursive(portalMutex, portMAX_DELAY);
    for (int i = 0; i < DEFAULT_MAX_WS_CLIENTS; i++) 
      { PortalClients[i].id = 0; PortalClients[i].wantsStatus = false; }
    xSemaphoreGiveRecursive(portalMutex);
    ThePortal.closeAll(); Server.end(); LittleFS.end(); 
    wifiServStarted = false; }
  DefaultOTA.stop(false);
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_OFF);  
}

bool startWiFiServices(bool wait = false) {
  if (wifiServStarted) return true;
  if (wifiState == wifiDisabled || !DefaultOTA.wifiAvail()) return false;
  Print("[SETUP] Mouning file system \"LittleFS\"..."); 
  bool res = LittleFS.begin(true, "/LFS", 5, "littlefs"); PrintResult(res);
  if (!res) { killWiFi(); return false; }
  Print("[SETUP] Starting Web Server...");
  for (int i = 0; i < DEFAULT_MAX_WS_CLIENTS; i++)
    { PortalClients[i].id = 0; PortalClients[i].wantsStatus = false; }
  Server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");
  ThePortal.onEvent(onPortalEvent); Server.addHandler(&ThePortal);
  Server.begin(); PrintDoneLn(); if (wait) delay(300);
  wifiServStarted = true; wifiState = wifiEnabled; return true;
}


void setup() { // --------------------- MAIN PROGRAM SETUP -------------------------------------

  pinMode(BTN_R, INPUT_PULLUP);
  pinMode(BTN_G, INPUT_PULLUP);
  pinMode(BTN_B, INPUT_PULLUP);
  pinMode(LED_R, OUTPUT); digitalWrite(LED_R, LOW);
  pinMode(LED_G, OUTPUT); digitalWrite(LED_G, LOW);
  pinMode(LED_B, OUTPUT); digitalWrite(LED_B, LOW);
  pinMode(PIR1_DP, INPUT);
  pinMode(PIR1_DN, INPUT);
  pinMode(PIR2_DP, INPUT);
  pinMode(PIR2_DN, INPUT);
  ledcAttachChannel(COB1_DIM, 39063, 11, RightCh); ledcWriteChannel(RightCh, 0);
  ledcAttachChannel(COB2_DIM, 39063, 11, LeftCh); ledcWriteChannel(LeftCh, 0);
    
  DefaultOTA.handleInit(wifi_ssid, wifi_pass, ota_pass, wlog_ip, wlog_port, firm_ver);
  wifiState = DefaultOTA.wifiAvail() ? wifiEnabled : wifiPending;

  Wire.begin(I2C0_SDA, I2C0_SCL, 100000);
  Wire1.begin(I2C1_SDA, I2C1_SCL, 100000);
  delay(100);
  ShowI2CDevices(0, Wire);
  ShowI2CDevices(1, Wire1);

  Print("[SETUP] Loading settings...");
  bool res = Settings.load(); PrintResult(res);
  esp_register_shutdown_handler(onShutdown);

  Print("[SETUP] Init temperature sensor 1...");
  res = TmpSens1.begin(12); PrintResult(res);
  Print("[SETUP] Init temperature sensor 2...");
  res = TmpSens2.begin(12); PrintResult(res);
  Print("[SETUP] Init weather sensor...");
  res = Weather.begin(BME280::NORMAL, BME280::STB250, BME280::COEF8, 
    BME280::SMP8, BME280::SMP8, BME280::SMP8); PrintResult(res);
  Print("[SETUP] Init light sensor...");
  res = LightSens.begin(); PrintResult(res);

  Print("[SETUP] Starting Lamp task...");
  res = Lamp.begin(LeftCh, RightCh, 1000, 446, 891, 10, onLightsChanged);
  updateBtnLeds(AppData.AutoCfg.enabled);
  PrintResult(res);

  Print("[SETUP] Starting Lamp control task...");
  res = AutoCtrl.begin(PIR1_DP, PIR1_DN, &AppData.AutoCfg, Settings.accessMutex(), onPirDetect); 
  PrintResult(res);

  Print("[SETUP] Starting Buttons task...");
  res = Buttons.begin(btnPins, 3, onButtonsEvent);
  PrintResult(res);

  startWiFiServices();
  PrintLn("");
}

void loop() { // --------------------- MAIN PROGRAM LOOP -------------------------------------

  static int clean_count = 0, lazy_count = 0;

  if (wifiState == wifiDisabled) { 
    Settings.handleLoop(); 
    delay(1000); 
  } else {
    DefaultOTA.handleLoop();  // it can handle No-WiFi
    if (DefaultOTA.wifiAvail()) {
      wifiPendingStart = 0;  // WiFi is back, stop the timer
      if (wifiState == wifiPending) startWiFiServices(true);  // if we started without WiFi
      if (wifiState == wifiEnabled) {
        // handle WiFi-dependent work
        if (statCount >= scMax && !DefaultOTA.isActive()) { statCount = 0; handleStatusInfo(); }  // at 3000 ms 
      }
    } else {  // wifiUnavailable
      if (!wifiPendingStart) wifiPendingStart = millis();  // WiFi just dropped, start the timer
        else if (millis() - wifiPendingStart >= wifiPendingTimeout) killWiFi();
    }
    // handle non Wifi-dependent work 
    if (wifiServStarted && clean_count >= 50) { clean_count = 0; ThePortal.cleanupClients(); }  // at 1000 ms
    if (lazy_count >= 50)  { lazy_count = 0; Settings.handleLoop(); }  // at 1000 ms
    delay(20); statCount = statCount+1; clean_count++; lazy_count++;
  }
}

void onShutdown() {  // ----------------------- MAIN PROGRAM END ----------------------------
  Settings.save();
}


// ------- TO DO ------------

//  - sa asigur senzorii ca nu dau crash daca nu pot fi accesati
//  - sa fac senzorul de lumina thread safe

//  - sa fac sa-mi arate detectia de miscare in Web
//  - sa-mi arate stack-urile la task-uri
//  - poate sa mai imi arate niste statistici despre memorie ?