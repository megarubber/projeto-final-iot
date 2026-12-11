#include <WiFi.h>
#include <PubSubClient.h>
#include <LoRaWan_APP.h>
#include <ArduinoOTA.h>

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

static RadioEvents_t radioEvents;
char rxPacket[BUFFER_SIZE];
volatile bool loraIdle  = true;
volatile bool newPacket = false;
int16_t lastRssi = 0;
int8_t  lastSnr  = 0;

const char* WIFI_SSID     = "Jonas";
const char* WIFI_PASSWORD = "12345678";

const char*    MQTT_SERVER = "broker.hivemq.com"; // IP Pi local: "172.21.216.159"
const uint16_t MQTT_PORT   = 1883;
const char*    MQTT_ID     = "waste-receiver-01";

const char* TOPIC_TELEMETRY = "unifesp/argagu/waste/bin1/telemetry";
const char* TOPIC_EVENT     = "unifesp/argagu/waste/bin1/event";
const char* TOPIC_STATUS    = "unifesp/argagu/waste/bin1/receiver/status";
const char* TOPIC_SPEED     = "unifesp/argagu/waste/bin1/cmd/speed";

WiFiClient wifiClient;
PubSubClient mqttClient(wifiClient);
unsigned long lastReconnectAttempt = 0;
bool otaStarted = false;
int lastMqttPwm = 200;

bool isDigitsOnly(const String& s) {
  if (s.length() == 0) return false;
  for (unsigned int i = 0; i < s.length(); i++) {
    if (!isDigit(s[i])) return false;
  }
  return true;
}

void setupOTA() {
  ArduinoOTA.setHostname("waste-receiver-01");
  ArduinoOTA.setPassword("unifesp123"); // Senha para evitar gravação acidental na rede

  ArduinoOTA.onStart([]() {
    Radio.Sleep(); // Pausa o rádio LoRa durante a escrita na Flash
    Serial.println("\n[OTA] Iniciando atualizacao de firmware...");
  });
  ArduinoOTA.onEnd([]() {
    Serial.println("\n[OTA] Concluido! Reiniciando...");
  });
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    if (total > 0) {
      Serial.printf("[OTA] Progresso: %u%%\r", (unsigned int)((uint64_t)progress * 100 / total));
    }
  });
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("\n[OTA] Erro [%u]\n", error);
    loraIdle = true; // Retoma a recepção LoRa se o OTA falhar
  });

  ArduinoOTA.begin();
  otaStarted = true;
  Serial.println("[OTA] Pronto na rede local (waste-receiver-01)");
}

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String msg;
  msg.reserve(length);
  for (unsigned int i = 0; i < length; i++) {
    msg += (char)payload[i];
  }
  msg.trim();

  Serial.printf("Comando MQTT recebido [%s]: %s\r\n", topic, msg.c_str());

  if (isDigitsOnly(msg)) {
    lastMqttPwm = constrain(msg.toInt(), 0, 255);
    Serial.printf("PWM recebido via MQTT armazenado localmente: %d\r\n", lastMqttPwm);
  } else {
    Serial.printf("Payload PWM ignorado (nao numerico): %s\r\n", msg.c_str());
  }
}

void onRxDone(uint8_t *payload, uint16_t size, int16_t rssi, int8_t snr) {
  if (size >= BUFFER_SIZE) size = BUFFER_SIZE - 1;
  memcpy(rxPacket, payload, size);
  rxPacket[size] = '\0';
  lastRssi  = rssi;
  lastSnr   = snr;
  newPacket = true;
  Radio.Sleep();
  loraIdle = true;
}

void onRxError(void) {
  Serial.println("LoRa RX error (CRC invalido)");
  Radio.Sleep();
  loraIdle = true;
}

void setupLoRa() {
  Mcu.begin(HELTEC_BOARD, SLOW_CLK_TPYE);

  radioEvents.RxDone  = onRxDone;
  radioEvents.RxError = onRxError;
  Radio.Init(&radioEvents);
  Radio.SetChannel(RF_FREQUENCY);
  Radio.SetRxConfig(MODEM_LORA, LORA_BANDWIDTH, LORA_SPREADING_FACTOR,
                    LORA_CODINGRATE, 0, LORA_PREAMBLE_LENGTH,
                    LORA_SYMBOL_TIMEOUT, LORA_FIX_LENGTH_PAYLOAD_ON,
                    0, true, 0, 0, LORA_IQ_INVERSION_ON, true);
}

void setupWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  Serial.print("Connecting to Wi-Fi");
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 20) {
    delay(500);
    Serial.print(".");
    attempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("\nConnected. IP: ");
    Serial.println(WiFi.localIP());
    setupOTA();
  } else {
    Serial.println("\nWi-Fi not connected (will keep retrying in background).");
  }
}

bool connectMqtt() {
  if (WiFi.status() != WL_CONNECTED) return false;

  String clientId = String(MQTT_ID) + "-" + String(random(0xffff), HEX);

  bool ok = mqttClient.connect(clientId.c_str(), nullptr, nullptr,
                               TOPIC_STATUS, 0, true, "offline");
  if (ok) {
    Serial.println("MQTT connected");
    mqttClient.publish(TOPIC_STATUS, "online", true);
    mqttClient.subscribe(TOPIC_SPEED);
  } else {
    Serial.printf("MQTT failed, rc=%d\r\n", mqttClient.state());
  }
  return ok;
}

void maintainMqtt() {
  if (mqttClient.connected()) {
    mqttClient.loop();
    return;
  }
  unsigned long now = millis();
  if (now - lastReconnectAttempt > 5000) {
    lastReconnectAttempt = now;
    connectMqtt();
  }
}

void publishPacket() {
  Serial.printf("LoRa RX [%d dBm | SNR %d]: %s\r\n", lastRssi, lastSnr, rxPacket);

  if (!mqttClient.connected()) {
    Serial.println("MQTT offline, pacote descartado.");
    return;
  }

  if (strncmp(rxPacket, "WASTE:", 6) != 0) {
    Serial.printf("Ignoring unknown packet: %s\r\n", rxPacket);
    return;
  }

  const char* body = rxPacket + 6;

  if (strcmp(body, "WET") == 0 || strcmp(body, "DRY") == 0) {
    const char* tipo = (strcmp(body, "WET") == 0) ? "umido" : "seco";

    char jsonEvent[128];
    snprintf(jsonEvent, sizeof(jsonEvent),
             "{\"tipo\":\"%s\",\"rssi\":%d,\"snr\":%d,\"uptime_ms\":%lu}",
             tipo, lastRssi, lastSnr, millis());

    if (mqttClient.publish(TOPIC_EVENT, jsonEvent)) {
      Serial.printf("Evento enviado -> %s\r\n", jsonEvent);
    } else {
      Serial.println("Erro ao publicar evento no MQTT!");
    }
    return;
  }

  float temp = 0.0f;
  int umid = 0, rpm = 0, pwm = 0, pulsos = 0;
  unsigned long tempoAtivo = 0;

  if (sscanf(body, "%f,%d,%d,%lu,%d,%d", &temp, &umid, &rpm, &tempoAtivo, &pwm, &pulsos) == 6) {
    char jsonTelem[160];
    snprintf(jsonTelem, sizeof(jsonTelem),
             "{\"temperatura\":%.1f,\"umidade\":%d,\"rpm\":%d,\"tempo\":%lu,\"pwm\":%d,\"pulsos\":%d}",
             temp, umid, rpm, tempoAtivo, pwm, pulsos);

    if (mqttClient.publish(TOPIC_TELEMETRY, jsonTelem)) {
      Serial.printf("Telemetria enviada -> %s\r\n", jsonTelem);
    } else {
      Serial.println("Erro ao publicar telemetria no MQTT!");
    }
    return;
  }

  Serial.printf("Pacote de telemetria malformado: %s\r\n", body);
}

void setup() {
  Serial.begin(115200);
  randomSeed(esp_random());
  setupWiFi();
  mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setSocketTimeout(2);
  setupLoRa();
}

void loop() {
  if (WiFi.status() == WL_CONNECTED && !otaStarted) {
    setupOTA();
  }
  if (otaStarted) {
    ArduinoOTA.handle(); // Escuta pedidos de atualização via Wi-Fi
  }

  Radio.IrqProcess();
  maintainMqtt();

  if (newPacket) {
    newPacket = false;
    publishPacket();
  }

  if (loraIdle) {
    loraIdle = false;
    Radio.Rx(0);
  }
}