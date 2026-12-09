#include <ESP32Servo.h>
#include <LoRaWan_APP.h>
#include <WiFi.h>
#include <ArduinoOTA.h>

// ---------------- Wi-Fi & OTA ----------------
const char* WIFI_SSID     = "Jonas";
const char* WIFI_PASSWORD = "12345678";
bool otaMode = false;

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
#define PRG_BUTTON_PIN    0    // Botão PRG da placa Heltec
#define MOISTURE_PIN      1    // AO do YL-83 (ADC1)
#define ENCODER_C1        2
#define ENCODER_C2        3
#define IR_SENSOR_PIN     4    // OUT do IR-08H
#define MOTOR_CONVEYOR_A  5
#define MOTOR_CONVEYOR_B  6
#define SERVO_PIN         47   // sinal do MG996R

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

// ---------------- Modo OTA sob demanda ----------------
void enterOtaMode() {
  if (otaMode) return;
  otaMode = true;

  stopConveyor(); // Para a esteira por segurança
  Radio.Sleep();  // Desliga o rádio LoRa
  detachInterrupt(digitalPinToInterrupt(ENCODER_C1)); // Evita interrupções durante escrita na Flash

  Serial.println("\n[OTA] Entrando em modo de atualizacao...");
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }

  Serial.print("\n[OTA] Wi-Fi conectado! IP: ");
  Serial.println(WiFi.localIP());

  ArduinoOTA.setHostname("waste-sender-01");
  ArduinoOTA.setPassword("unifesp123");

  ArduinoOTA.onStart([]() {
    Serial.println("[OTA] Gravando novo firmware no Sender...");
  });
  ArduinoOTA.onEnd([]() {
    Serial.println("\n[OTA] Atualizacao concluida! Reiniciando esteira...");
  });
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    Serial.printf("[OTA] Progresso: %u%%\r", (progress / (total / 100)));
  });
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("\n[OTA] Erro [%u]\n", error);
  });

  ArduinoOTA.begin();
  Serial.println("[OTA] Pronto! Selecione 'waste-sender-01' na Arduino IDE.");
}

// ---------------- LoRa callbacks ----------------
void onTxDone() {
  Serial.println("TX done");
  loraIdle = true;
  Radio.Rx(300);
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
    if (isRunning) conveyorForward();
    Serial.printf("Nova velocidade PWM: %d\r\n", conveyorSpeed);
  } else if (strncmp(rxPacket, "OTA:1", 5) == 0) {
    enterOtaMode();
    return;
  }

  Radio.Sleep();
  loraIdle = true;
}

void onRxTimeout() {
  Radio.Sleep();
  loraIdle = true;
}

void sendLora(const char* msg) {
  if (!loraIdle || otaMode) return;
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

  pinMode(PRG_BUTTON_PIN, INPUT_PULLUP);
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
  // Se estiver em modo OTA, dedica o ESP32 exclusivamente à gravação Wi-Fi
  if (otaMode) {
    ArduinoOTA.handle();
    return;
  }

  // Ativa modo OTA se segurar o botão PRG (GPIO 0) ou digitar "OTA" no Serial
  if (digitalRead(PRG_BUTTON_PIN) == LOW) {
    delay(50);
    if (digitalRead(PRG_BUTTON_PIN) == LOW) {
      enterOtaMode();
      return;
    }
  }
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();
    if (cmd == "OTA") {
      enterOtaMode();
      return;
    }
  }

  Radio.IrqProcess();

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
          delay(2500);
          binServo.write(openBinAngle/2);
        } else {
          Serial.println("Dry waste");
          binServo.write(closedBinAngle);
          snprintf(pendingMsg, BUFFER_SIZE, "WASTE:DRY");
          delay(2500);
          binServo.write(openBinAngle/2);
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