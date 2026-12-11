#include <DHT.h>
#include <ESP32Servo.h>
#include <LoRaWan_APP.h>
#include <WiFi.h>
#include <ArduinoOTA.h>
#include <driver/gpio.h>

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
volatile bool loraIdle = true;
static RadioEvents_t radioEvents;

// ---------------- Pinos (Heltec WiFi LoRa 32 V3 — conforme PCI_IOT) ----------------
#define PRG_BUTTON_PIN    0    // Botão PRG da placa Heltec
#define MOISTURE_PIN      1    // J8 pino 3  -> J1 pino 18 (GPIO 1  - AO do YL-83)
#define MOTOR_IN2_PIN     2    // J10 pino 6 -> J1 pino 17 (GPIO 2  - IN2 do L298N)
#define MOTOR_IN1_PIN     3    // J10 pino 5 -> J1 pino 16 (GPIO 3  - IN1 do L298N)
#define IR_SENSOR_PIN     4    // J7 pino 3  -> J1 pino 15 (GPIO 4  - OUT do IR-08H)
#define SERVO_PIN         6    // J6 pino 3  -> J1 pino 13 (GPIO 6  - sinal do MG996R)
#define DHT_PIN           7    // J11 pino 2 -> J1 pino 12 (GPIO 7  - DATA do DHT11)
#define MOTOR_ENA_PIN     19   // J10 pino 4 -> J2 pino 18 (GPIO 19 - ENA PWM do L298N)
#define ENCODER_C1        47   // J9 pino 3  -> J2 pino 13 (GPIO 47 - Encoder A)
#define ENCODER_C2        48   // J9 pino 4  -> J2 pino 14 (GPIO 48 - Encoder B)

#define DHTTYPE           DHT11

// ---------------- Parâmetros ----------------
const int moistureThreshold   = 3000;
const int openBinAngle        = 180;
const int neutralBinAngle     = 90;
const int closedBinAngle      = 0;
const int MAX_MOTOR_RPM       = 120;
const unsigned long settleMs    = 300;
const unsigned long servoMoveMs = 600;
const unsigned long pushMs      = 2000;
const unsigned long prgHoldMs   = 2000;

DHT dht(DHT_PIN, DHTTYPE);
Servo binServo;

// ---------------- Estado ----------------
volatile byte encoderC1Last = 0;
volatile int pulses = 0;
volatile bool direction = false;

int conveyorSpeed = 200;
bool isRunning = false;
bool armed = true;
float lastTemperature = 25.0;
unsigned long lastTick = 0, activeMs = 0, lastStat = 0;
unsigned long prgPressStart = 0;

enum State { RUNNING, SETTLING, SERVO_MOVE, PUSHING };
State state = RUNNING;
unsigned long stateStart = 0;

char pendingMsg[BUFFER_SIZE] = "";

// ---------------- Encoder ----------------
void IRAM_ATTR updatePulses() {
  int s = gpio_get_level((gpio_num_t)ENCODER_C1);
  if (encoderC1Last == LOW && s == HIGH) {
    int val = gpio_get_level((gpio_num_t)ENCODER_C2);
    if (val == LOW && direction) direction = false;
    else if (val == HIGH && !direction) direction = true;
  }
  encoderC1Last = s;

  if (!direction) pulses++;
  else pulses--;
}

// ---------------- Motor (L298N com ENA + IN1 + IN2) ----------------
void stopConveyor() {
  analogWrite(MOTOR_ENA_PIN, 0);
  digitalWrite(MOTOR_IN1_PIN, LOW);
  digitalWrite(MOTOR_IN2_PIN, LOW);
  isRunning = false;
}

void conveyorForward() {
  digitalWrite(MOTOR_IN1_PIN, HIGH);
  digitalWrite(MOTOR_IN2_PIN, LOW);
  analogWrite(MOTOR_ENA_PIN, conveyorSpeed);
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

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 40) { // Timeout de 20 s
    delay(500);
    Serial.print(".");
    attempts++;
  }

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("\n[OTA] Falha ao conectar no Wi-Fi. Retornando a operacao normal...");
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    attachInterrupt(digitalPinToInterrupt(ENCODER_C1), updatePulses, CHANGE);
    otaMode = false;
    loraIdle = true;
    state = RUNNING;
    binServo.write(neutralBinAngle);
    conveyorForward();
    lastTick = millis();
    return;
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
    if (total > 0) {
      Serial.printf("[OTA] Progresso: %u%%\r", (unsigned int)((uint64_t)progress * 100 / total));
    }
  });
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("\n[OTA] Erro [%u]\n", error);
  });

  ArduinoOTA.begin();
  Serial.println("[OTA] Pronto! Selecione 'waste-sender-01' na Arduino IDE.");
}

// ---------------- LoRa callbacks ----------------
void onTxDone() {
  Radio.Sleep();
  Serial.println("TX done");
  loraIdle = true;
}

void onTxTimeout() {
  Radio.Sleep();
  Serial.println("TX timeout");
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
  float t = dht.readTemperature();
  if (!isnan(t)) {
    lastTemperature = t;
  } else {
    Serial.println("Falha ao ler DHT11 (mantendo ultima temperatura valida)");
  }

  int rawMoisture = analogRead(MOISTURE_PIN);
  int humidityPct = constrain(map(rawMoisture, 4095, 1000, 0, 100), 0, 100);
  int estRpm = isRunning ? map(conveyorSpeed, 0, 255, 0, MAX_MOTOR_RPM) : 0;
  unsigned long uptimeSec = activeMs / 1000;

  noInterrupts();
  int pulsesSnapshot = pulses;
  interrupts();

  char statMsg[BUFFER_SIZE];
  snprintf(statMsg, sizeof(statMsg), "WASTE:%.1f,%d,%d,%lu,%d,%d",
           lastTemperature, humidityPct, estRpm, uptimeSec, conveyorSpeed, pulsesSnapshot);
  sendLora(statMsg);
}

// ---------------- Setup ----------------
void setup() {
  Serial.begin(115200);
  Serial.setTimeout(20);

  pinMode(PRG_BUTTON_PIN, INPUT_PULLUP);
  pinMode(MOTOR_ENA_PIN, OUTPUT);
  pinMode(MOTOR_IN1_PIN, OUTPUT);
  pinMode(MOTOR_IN2_PIN, OUTPUT);
  pinMode(MOISTURE_PIN, INPUT);
  pinMode(IR_SENSOR_PIN, INPUT);
  pinMode(ENCODER_C1, INPUT);
  pinMode(ENCODER_C2, INPUT);
  attachInterrupt(digitalPinToInterrupt(ENCODER_C1), updatePulses, CHANGE);

  dht.begin();

  ESP32PWM::allocateTimer(0);
  binServo.setPeriodHertz(50);
  binServo.attach(SERVO_PIN, 500, 2500);
  binServo.write(neutralBinAngle);
  delay(1000);

  Mcu.begin(HELTEC_BOARD, SLOW_CLK_TPYE);

  radioEvents.TxDone    = onTxDone;
  radioEvents.TxTimeout = onTxTimeout;
  Radio.Init(&radioEvents);
  Radio.SetChannel(RF_FREQUENCY);
  Radio.SetTxConfig(MODEM_LORA, TX_OUTPUT_POWER, 0, LORA_BANDWIDTH,
                    LORA_SPREADING_FACTOR, LORA_CODINGRATE,
                    LORA_PREAMBLE_LENGTH, LORA_FIX_LENGTH_PAYLOAD_ON,
                    true, 0, 0, LORA_IQ_INVERSION_ON, 3000);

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

  // Ativa modo OTA se segurar o botão PRG (GPIO 0) por 2 s ou digitar "OTA" no Serial
  if (digitalRead(PRG_BUTTON_PIN) == LOW) {
    if (prgPressStart == 0) {
      prgPressStart = millis();
    } else if (millis() - prgPressStart >= prgHoldMs) {
      prgPressStart = 0;
      enterOtaMode();
      return;
    }
  } else {
    prgPressStart = 0;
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
        } else {
          Serial.println("Dry waste");
          binServo.write(closedBinAngle);
          snprintf(pendingMsg, BUFFER_SIZE, "WASTE:DRY");
        }

        stateStart = now;
        state = SERVO_MOVE;
      }
      break;

    case SERVO_MOVE:
      if (now - stateStart >= servoMoveMs) {
        conveyorForward();
        Serial.println("Servo posicionado: motor ligado por 2 s");
        stateStart = now;
        armed = false;
        state = PUSHING;
      }
      break;

    case PUSHING:
      if (now - stateStart >= pushMs) {
        binServo.write(neutralBinAngle);
        Serial.println("Fim do empurrão: servo na posição normal, esteira em standby");
        state = RUNNING;
      }
      break;
  }

  delay(20);
}