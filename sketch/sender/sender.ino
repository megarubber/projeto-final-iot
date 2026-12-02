#include <ESP32Servo.h>
#include <LoRaWan_APP.h>
#include <Update.h>
#include <mbedtls/md.h>

#define FW_VERSION 1   // incremente a cada novo firmware (aparece no STAT)

// ---------------- LoRa ----------------
#define RF_FREQUENCY                915000000
#define TX_OUTPUT_POWER             5
#define LORA_BANDWIDTH              0
#define LORA_SPREADING_FACTOR       7
#define LORA_CODINGRATE             1
#define LORA_PREAMBLE_LENGTH        8
#define LORA_SYMBOL_TIMEOUT         0
#define LORA_FIX_LENGTH_PAYLOAD_ON  false
#define LORA_IQ_INVERSION_ON        false
#define BUFFER_SIZE                 64
#define RX_BUFFER_SIZE              256

// ---------------- FOTA ----------------
#define FOTA_BANDWIDTH    2        // 0=125k, 1=250k, 2=500k (igual no receiver!)
#define FOTA_TIMEOUT_MS   20000    // sem frames por 20 s = aborta e volta ao normal
static const char* FOTA_KEY = "TROQUE-ESTA-CHAVE-SECRETA-123"; // igual no receiver!

#define FR_BEGIN  0xF1
#define FR_READY  0xF2
#define FR_DATA   0xF3
#define FR_ACK    0xF4
#define FR_END    0xF5
#define FR_DONE   0xF6
#define FR_ABORT  0xF7

char txPacket[BUFFER_SIZE];
char rxPacket[RX_BUFFER_SIZE];
uint8_t txBin[16];
volatile uint16_t rxLen = 0;
volatile bool rxFlag = false;
volatile bool loraIdle = true;
static RadioEvents_t radioEvents;

// ---------------- Pinos (Heltec V3) ----------------
#define MOISTURE_PIN      1
#define ENCODER_C1        2
#define ENCODER_C2        3
#define IR_SENSOR_PIN     4
#define MOTOR_CONVEYOR_A  5
#define MOTOR_CONVEYOR_B  6
#define SERVO_PIN         33

// ---------------- Parâmetros ----------------
const int moistureThreshold = 3000;
const int openBinAngle      = 180;
const int closedBinAngle    = 0;
const int MAX_MOTOR_RPM     = 120;
const unsigned long settleMs = 300;
const unsigned long pushMs   = 2000;

Servo binServo;

// ---------------- Estado ----------------
volatile byte encoderC1Last = 0;
volatile int pulses = 0;
volatile bool direction = false;

int conveyorSpeed = 200;
bool isRunning = false;
bool armed = true;
unsigned long lastTick = 0, activeMs = 0, lastStat = 0;

enum State { RUNNING, SETTLING, PUSHING };
State state = RUNNING;
unsigned long stateStart = 0;
char pendingMsg[BUFFER_SIZE] = "";

// Estado do FOTA
volatile bool fotaActive = false;
volatile bool fotaNeedRx = false;
bool fotaSwitchBw = false;
bool fotaAbortPending = false;
bool rebootPending = false;
bool fotaVerified = false;
bool hmacInit = false;
mbedtls_md_context_t hmacCtx;
uint8_t fotaHmac[32];
uint32_t fotaSize = 0, fotaReceived = 0;
uint16_t fotaExpected = 0;
unsigned long fotaLastRx = 0;

// ---------------- Encoder ----------------
void IRAM_ATTR updatePulses() {
  int s = digitalRead(ENCODER_C1);
  if (encoderC1Last == LOW && s == HIGH) {
    int val = digitalRead(ENCODER_C2);
    if (val == LOW && direction) direction = false;
    else if (val == HIGH && !direction) direction = true;
  }
  encoderC1Last = s;
  if (!direction) pulses++;
  else pulses--;
}

// ---------------- Motor ----------------
void stopConveyor() {
  analogWrite(MOTOR_CONVEYOR_A, 0);
  digitalWrite(MOTOR_CONVEYOR_B, LOW);
  isRunning = false;
}

void conveyorForward() {
  analogWrite(MOTOR_CONVEYOR_A, conveyorSpeed);
  digitalWrite(MOTOR_CONVEYOR_B, LOW);
  isRunning = (conveyorSpeed > 0);
}

// ---------------- Rádio ----------------
void applyRadio(uint8_t bw) {
  Radio.SetTxConfig(MODEM_LORA, TX_OUTPUT_POWER, 0, bw,
                    LORA_SPREADING_FACTOR, LORA_CODINGRATE,
                    LORA_PREAMBLE_LENGTH, LORA_FIX_LENGTH_PAYLOAD_ON,
                    true, 0, 0, LORA_IQ_INVERSION_ON, 3000);
  Radio.SetRxConfig(MODEM_LORA, bw, LORA_SPREADING_FACTOR,
                    LORA_CODINGRATE, 0, LORA_PREAMBLE_LENGTH,
                    LORA_SYMBOL_TIMEOUT, LORA_FIX_LENGTH_PAYLOAD_ON,
                    0, true, 0, 0, LORA_IQ_INVERSION_ON, false);
}

void onTxDone() {
  Serial.println("TX done");
  loraIdle = true;
  if (fotaActive) fotaNeedRx = true;
  else Radio.Rx(300);             // janela para comandos do receiver
}

void onTxTimeout() {
  Radio.Sleep();
  Serial.println("TX timeout");
  loraIdle = true;
  if (fotaActive) fotaNeedRx = true;
}

void onRxDone(uint8_t *payload, uint16_t size, int16_t rssi, int8_t snr) {
  if (size >= RX_BUFFER_SIZE) size = RX_BUFFER_SIZE - 1;
  memcpy(rxPacket, payload, size);
  rxPacket[size] = '\0';
  rxLen = size;
  rxFlag = true;                  // processado no loop()
  loraIdle = true;
  if (fotaActive) fotaNeedRx = true;
  else Radio.Sleep();
}

void onRxTimeout() {
  loraIdle = true;
  if (fotaActive) fotaNeedRx = true;
  else Radio.Sleep();
}

void sendLora(const char* msg) {
  if (!loraIdle) return;
  snprintf(txPacket, BUFFER_SIZE, "%s", msg);
  Serial.printf("Sending: %s\r\n", txPacket);
  Radio.Send((uint8_t *)txPacket, strlen(txPacket));
  loraIdle = false;
}

void sendBin(size_t len) {
  Radio.Sleep();
  Radio.Send(txBin, len);
  loraIdle = false;
  fotaNeedRx = false;
}

void sendTelemetry() {
  int rawMoisture = analogRead(MOISTURE_PIN);
  int humidityPct = constrain(map(rawMoisture, 4095, 1000, 0, 100), 0, 100);
  int estRpm = isRunning ? map(conveyorSpeed, 0, 255, 0, MAX_MOTOR_RPM) : 0;
  unsigned long uptimeSec = activeMs / 1000;

  char statMsg[BUFFER_SIZE];
  snprintf(statMsg, sizeof(statMsg), "STAT:%d,%d,%lu,%d,%d,%d",
           humidityPct, estRpm, uptimeSec, conveyorSpeed, (int)pulses, FW_VERSION);
  sendLora(statMsg);
}

// ---------------- FOTA ----------------
void fotaHandleBegin(uint8_t* p, uint16_t len) {
  if (len < 37) return;
  uint8_t status = 0;
  uint32_t size;
  memcpy(&size, p + 1, 4);

  bool objectNow = (digitalRead(IR_SENSOR_PIN) == LOW);
  if (state != RUNNING || objectNow) status = 1;        // ocupado
  else if (!Update.begin(size)) status = 2;             // sem espaço/partição

  if (status == 0) {
    memcpy(fotaHmac, p + 5, 32);
    mbedtls_md_init(&hmacCtx);
    mbedtls_md_setup(&hmacCtx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
    mbedtls_md_hmac_starts(&hmacCtx, (const unsigned char*)FOTA_KEY, strlen(FOTA_KEY));
    hmacInit = true;

    fotaSize = size;
    fotaReceived = 0;
    fotaExpected = 0;
    fotaVerified = false;
    fotaLastRx = millis();
    fotaActive = true;
    fotaSwitchBw = true;       // troca a banda depois que o READY sair
    stopConveyor();
    Serial.printf("FOTA: iniciando, %u bytes\r\n", (unsigned)size);
  } else {
    Serial.printf("FOTA: recusado (status %d)\r\n", status);
  }

  txBin[0] = FR_READY;
  txBin[1] = status;
  sendBin(2);
}

void fotaHandleFrame(uint8_t* p, uint16_t len) {
  if (len < 1) return;
  fotaLastRx = millis();

  switch (p[0]) {
    case FR_DATA: {
      if (len < 4) return;
      uint16_t seq = p[1] | (p[2] << 8);
      uint8_t n = p[3];
      if (len < (uint16_t)(4 + n)) return;

      uint8_t st = 0;
      if (seq == fotaExpected) {
        if (fotaReceived + n > fotaSize || Update.write(p + 4, n) != n) {
          st = 2;                                   // erro de gravação
          fotaAbortPending = true;
        } else {
          mbedtls_md_hmac_update(&hmacCtx, p + 4, n);
          fotaReceived += n;
          fotaExpected++;
          if ((fotaExpected % 200) == 0)
            Serial.printf("FOTA: %u/%u bytes\r\n", (unsigned)fotaReceived, (unsigned)fotaSize);
        }
      } else if (seq > fotaExpected) {
        return;                                     // fora de ordem: ignora
      }                                             // seq < expected: duplicata, só reenvia o ACK

      txBin[0] = FR_ACK;
      txBin[1] = seq & 0xFF;
      txBin[2] = seq >> 8;
      txBin[3] = st;
      sendBin(4);
      break;
    }

    case FR_END: {
      uint8_t st = 0;
      if (!fotaVerified) {
        if (fotaReceived != fotaSize) {
          st = 1;
        } else {
          uint8_t calc[32];
          mbedtls_md_hmac_finish(&hmacCtx, calc);
          if (memcmp(calc, fotaHmac, 32) != 0) st = 2;       // assinatura inválida
          else if (!Update.end()) st = 3;                    // falha ao finalizar
          else fotaVerified = true;
        }
      }
      txBin[0] = FR_DONE;
      txBin[1] = st;
      sendBin(2);
      if (st == 0) rebootPending = true;
      else fotaAbortPending = true;
      Serial.printf("FOTA: verificação status %d\r\n", st);
      break;
    }

    case FR_ABORT:
      fotaAbortPending = true;
      break;
  }
}

void fotaFinishAbort() {
  Serial.println("FOTA: abortado, voltando ao normal");
  Update.abort();
  if (hmacInit) { mbedtls_md_free(&hmacCtx); hmacInit = false; }
  fotaActive = false;
  fotaAbortPending = false;
  fotaSwitchBw = false;
  fotaNeedRx = false;
  Radio.Sleep();
  applyRadio(LORA_BANDWIDTH);
  loraIdle = true;
  state = RUNNING;
  conveyorForward();
}

void fotaLoop() {
  if (fotaAbortPending && loraIdle) { fotaFinishAbort(); return; }

  if (rebootPending && loraIdle) {
    Serial.println("FOTA: concluído, reiniciando");
    delay(300);
    ESP.restart();
  }

  if (fotaSwitchBw && loraIdle) {
    Radio.Sleep();
    applyRadio(FOTA_BANDWIDTH);
    fotaSwitchBw = false;
    fotaNeedRx = true;
  }

  if (fotaNeedRx && loraIdle) {
    fotaNeedRx = false;
    Radio.Rx(0);
  }

  if (!fotaAbortPending && !rebootPending && millis() - fotaLastRx > FOTA_TIMEOUT_MS) {
    Serial.println("FOTA: timeout");
    fotaAbortPending = true;
  }
  delay(1);
}

// ---------------- Setup ----------------
void setup() {
  Serial.begin(115200);
  Serial.printf("Sender FW v%d\r\n", FW_VERSION);

  pinMode(MOTOR_CONVEYOR_A, OUTPUT);
  pinMode(MOTOR_CONVEYOR_B, OUTPUT);
  pinMode(MOISTURE_PIN, INPUT);
  pinMode(IR_SENSOR_PIN, INPUT);
  pinMode(ENCODER_C1, INPUT);
  pinMode(ENCODER_C2, INPUT);
  attachInterrupt(digitalPinToInterrupt(ENCODER_C1), updatePulses, CHANGE);

  binServo.setPeriodHertz(50);
  binServo.attach(SERVO_PIN, 500, 2500);
  binServo.write(closedBinAngle);
  delay(1000);

  Mcu.begin(HELTEC_BOARD, SLOW_CLK_TPYE);

  radioEvents.TxDone    = onTxDone;
  radioEvents.TxTimeout = onTxTimeout;
  radioEvents.RxDone    = onRxDone;
  radioEvents.RxTimeout = onRxTimeout;
  Radio.Init(&radioEvents);
  Radio.SetChannel(RF_FREQUENCY);
  applyRadio(LORA_BANDWIDTH);

  conveyorForward();
  lastTick = millis();
}

// ---------------- Loop ----------------
void loop() {
  Radio.IrqProcess();

  if (rxFlag) {
    rxFlag = false;
    uint8_t* p = (uint8_t*)rxPacket;
    if (fotaActive) {
      fotaHandleFrame(p, rxLen);
    } else if (p[0] == FR_BEGIN) {
      fotaHandleBegin(p, rxLen);
    } else if (strncmp(rxPacket, "SPD:", 4) == 0) {
      conveyorSpeed = constrain(atoi(rxPacket + 4), 0, 255);
      Serial.printf("Nova velocidade PWM: %d\r\n", conveyorSpeed);
    }
  }

  if (fotaActive) { fotaLoop(); return; }   // durante o FOTA, nada mais roda

  unsigned long now = millis();
  if (isRunning) activeMs += (now - lastTick);
  lastTick = now;

  if (pendingMsg[0] != '\0' && loraIdle) {
    sendLora(pendingMsg);
    pendingMsg[0] = '\0';
  }

  if (now - lastStat >= 2000 && loraIdle) {
    lastStat = now;
    sendTelemetry();
  }

  bool detected = (digitalRead(IR_SENSOR_PIN) == LOW);

  switch (state) {
    case RUNNING:
      if (!detected) armed = true;
      if (detected && armed) {
        stopConveyor();
        Serial.println("Objeto detectado: esteira parada");
        stateStart = now;
        state = SETTLING;
      }
      break;

    case SETTLING:
      if (now - stateStart >= settleMs) {
        int moistureValue = analogRead(MOISTURE_PIN);
        Serial.printf("YL-83: %d\r\n", moistureValue);

        if (moistureValue < moistureThreshold) {
          Serial.println("Wet waste");
          binServo.write(openBinAngle);
          snprintf(pendingMsg, BUFFER_SIZE, "WASTE:WET");
        } else {
          Serial.println("Dry waste");
          binServo.write(closedBinAngle);
          snprintf(pendingMsg, BUFFER_SIZE, "WASTE:DRY");
        }

        delay(600);
        conveyorForward();
        Serial.println("Motor ligado por 2 s");
        stateStart = millis();
        armed = false;
        state = PUSHING;
      }
      break;

    case PUSHING:
      if (now - stateStart >= pushMs) {
        Serial.println("Fim do empurrão: aguardando próximo resíduo");
        state = RUNNING;
      }
      break;
  }

  delay(20);
}