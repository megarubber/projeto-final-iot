#include <ESP32Servo.h>
#include <LoRaWan_APP.h>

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

char txPacket[BUFFER_SIZE];
char rxPacket[BUFFER_SIZE];
bool loraIdle = true;
static RadioEvents_t radioEvents;

// ---------------- Pinos (Heltec V3) ----------------
// Evitar: GPIO 8-14 (rádio LoRa), 17/18 (OLED), 19/20 (USB), 0 (PRG)
#define MOISTURE_PIN      1    // AO do YL-83 (ADC1)
#define ENCODER_C1        2
#define ENCODER_C2        3
#define IR_SENSOR_PIN     4    // OUT do IR-08H
#define MOTOR_CONVEYOR_A  5
#define MOTOR_CONVEYOR_B  6
#define SERVO_PIN         47   // pino com saída, sinal do MG996R

// ---------------- Parâmetros ----------------
const int moistureThreshold = 3000; // abaixo disso = úmido (calibre com o Serial)
const int openBinAngle      = 180;
const int closedBinAngle    = 0;
const int MAX_MOTOR_RPM     = 120;
const unsigned long settleMs = 300;   // objeto assenta antes da leitura
const unsigned long pushMs   = 2000;  // motor ligado após classificar

Servo binServo;

// ---------------- Estado ----------------
volatile byte encoderC1Last = 0;
volatile int pulses = 0;
volatile bool direction = false;

int conveyorSpeed = 200;        // PWM 0-255 (pode ser alterado por "SPD:" via LoRa)
bool isRunning = false;
bool armed = true;              // só classifica de novo depois que o IR liberar
unsigned long lastTick = 0, activeMs = 0, lastStat = 0;

enum State { RUNNING, SETTLING, PUSHING };
State state = RUNNING;
unsigned long stateStart = 0;

char pendingMsg[BUFFER_SIZE] = ""; // mensagem LoRa aguardando rádio livre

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

// ---------------- LoRa callbacks ----------------
void onTxDone() {
  Serial.println("TX done");
  loraIdle = true;
  Radio.Rx(300); // janela para receber comando de velocidade
}

void onTxTimeout() {
  Radio.Sleep();
  Serial.println("TX timeout");
  loraIdle = true;
}

void onRxDone(uint8_t *payload, uint16_t size, int16_t rssi, int8_t snr) {
  if (size >= BUFFER_SIZE) size = BUFFER_SIZE - 1;
  memcpy(rxPacket, payload, size);
  rxPacket[size] = '\0';

  if (strncmp(rxPacket, "SPD:", 4) == 0) {
    conveyorSpeed = constrain(atoi(rxPacket + 4), 0, 255);
    Serial.printf("Nova velocidade PWM: %d\r\n", conveyorSpeed);
  }

  Radio.Sleep();
  loraIdle = true;
}

void onRxTimeout() {
  Radio.Sleep();
  loraIdle = true;
}

void sendLora(const char* msg) {
  if (!loraIdle) return;
  snprintf(txPacket, BUFFER_SIZE, "%s", msg);
  Serial.printf("Sending: %s\r\n", txPacket);
  Radio.Send((uint8_t *)txPacket, strlen(txPacket));
  loraIdle = false;
}

void sendTelemetry() {
  int rawMoisture = analogRead(MOISTURE_PIN);
  int humidityPct = constrain(map(rawMoisture, 4095, 1000, 0, 100), 0, 100);
  int estRpm = isRunning ? map(conveyorSpeed, 0, 255, 0, MAX_MOTOR_RPM) : 0;
  unsigned long uptimeSec = activeMs / 1000;

  char statMsg[BUFFER_SIZE];
  snprintf(statMsg, sizeof(statMsg), "WASTE:%d,%d,%lu,%d,%d",
           humidityPct, estRpm, uptimeSec, conveyorSpeed, pulses);
  sendLora(statMsg);
}

// ---------------- Setup ----------------
void setup() {
  Serial.begin(115200);

  pinMode(MOTOR_CONVEYOR_A, OUTPUT);
  pinMode(MOTOR_CONVEYOR_B, OUTPUT);
  pinMode(MOISTURE_PIN, INPUT);
  pinMode(IR_SENSOR_PIN, INPUT);
  pinMode(ENCODER_C1, INPUT);
  pinMode(ENCODER_C2, INPUT);
  attachInterrupt(digitalPinToInterrupt(ENCODER_C1), updatePulses, CHANGE);

  binServo.setPeriodHertz(50);
  binServo.attach(SERVO_PIN, 500, 2500);
  binServo.write(closedBinAngle);   // posição original
  delay(1000);

  Mcu.begin(HELTEC_BOARD, SLOW_CLK_TPYE);

  radioEvents.TxDone    = onTxDone;
  radioEvents.TxTimeout = onTxTimeout;
  radioEvents.RxDone    = onRxDone;
  radioEvents.RxTimeout = onRxTimeout;
  Radio.Init(&radioEvents);
  Radio.SetChannel(RF_FREQUENCY);
  Radio.SetTxConfig(MODEM_LORA, TX_OUTPUT_POWER, 0, LORA_BANDWIDTH,
                    LORA_SPREADING_FACTOR, LORA_CODINGRATE,
                    LORA_PREAMBLE_LENGTH, LORA_FIX_LENGTH_PAYLOAD_ON,
                    true, 0, 0, LORA_IQ_INVERSION_ON, 3000);
  Radio.SetRxConfig(MODEM_LORA, LORA_BANDWIDTH, LORA_SPREADING_FACTOR,
                    LORA_CODINGRATE, 0, LORA_PREAMBLE_LENGTH,
                    LORA_SYMBOL_TIMEOUT, LORA_FIX_LENGTH_PAYLOAD_ON,
                    0, true, 0, 0, LORA_IQ_INVERSION_ON, false);

  conveyorForward();
  lastTick = millis();
}

// ---------------- Loop ----------------
void loop() {
  Radio.IrqProcess();

  unsigned long now = millis();
  if (isRunning) activeMs += (now - lastTick);
  lastTick = now;

  // Reenvia mensagem de resíduo pendente
  if (pendingMsg[0] != '\0' && loraIdle) {
    sendLora(pendingMsg);
    pendingMsg[0] = '\0';
  }

  // Telemetria a cada 2 s
  if (now - lastStat >= 2000 && loraIdle) {
    lastStat = now;
    sendTelemetry();
  }

  bool detected = (digitalRead(IR_SENSOR_PIN) == LOW); // LOW = objeto

  switch (state) {
    case RUNNING:
      if (!detected) armed = true;      // IR liberou, pode classificar de novo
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
          delay(2500);
          binServo.write(openBinAngle/2);
        } else {
          Serial.println("Dry waste");
          binServo.write(closedBinAngle);
          snprintf(pendingMsg, BUFFER_SIZE, "WASTE:DRY");
          delay(2500);
          binServo.write(openBinAngle/2);
        }

        delay(600); // dá tempo do servo chegar antes de empurrar o resíduo

        conveyorForward();              // liga o motor por 2 s
        Serial.println("Motor ligado por 2 s");
        stateStart = millis();
        armed = false;
        state = PUSHING;
      }
      break;

    case PUSHING:
      if (now - stateStart >= pushMs) {
        Serial.println("Fim do empurrão: aguardando próximo resíduo");
        state = RUNNING;                // esteira continua rodando
      }
      break;
  }

  delay(20);
}