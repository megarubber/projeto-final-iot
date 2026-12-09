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
    Serial.printf("[OTA] Progresso: %u%%\r", (progress / (total / 100)));
  });
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("\n[OTA] Erro [%u]\n", error);
  });

  ArduinoOTA.begin();
  Serial.println("[OTA] Pronto na rede local (waste-receiver-01)");
}

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String msg;
  for (unsigned int i = 0; i < length; i++) {
    msg += (char)payload[i];
  }
  Serial.printf("Comando recebido [%s]: %s\r\n", topic, msg.c_str());

  // Se enviar "OTA" no tópico de velocidade, repassa o comando para o Sender abrir o Wi-Fi
  if (msg == "OTA") {
    Radio.Sleep();
    Radio.Send((uint8_t *)"OTA:1", 5);
    Serial.println("Comando OTA enviado via LoRa para o Sender!");
    return;
  }

  int pwmValue = constrain(msg.toInt(), 0, 255);
  char txPacket[24];
  snprintf(txPacket, sizeof(txPacket), "SPD:%d", pwmValue);

  Radio.Sleep();
  Radio.Send((uint8_t *)txPacket, strlen(txPacket));
  Serial.printf("Enviado via LoRa -> %s\r\n", txPacket);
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

void onTxDone(void) {
  Radio.Sleep();
  loraIdle = true;
}

void setupLoRa() {
  Mcu.begin(HELTEC_BOARD, SLOW_CLK_TPYE);

  radioEvents.RxDone = onRxDone;
  radioEvents.TxDone = onTxDone;
  Radio.Init(&radioEvents);
  Radio.SetChannel(RF_FREQUENCY);
  Radio.SetRxConfig(MODEM_LORA, LORA_BANDWIDTH, LORA_SPREADING_FACTOR,
                    LORA_CODINGRATE, 0, LORA_PREAMBLE_LENGTH,
                    LORA_SYMBOL_TIMEOUT, LORA_FIX_LENGTH_PAYLOAD_ON,
                    0, true, 0, 0, LORA_IQ_INVERSION_ON, true);

  Radio.SetTxConfig(MODEM_LORA, TX_OUTPUT_POWER, 0, LORA_BANDWIDTH,
                    LORA_SPREADING_FACTOR, LORA_CODINGRATE,
                    LORA_PREAMBLE_LENGTH, LORA_FIX_LENGTH_PAYLOAD_ON,
                    true, 0, 0, LORA_IQ_INVERSION_ON, 3000);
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
  if (!mqttClient.connected()) return;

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

    mqttClient.publish(TOPIC_EVENT, jsonEvent);
    Serial.printf("Evento enviado -> %s\r\n", jsonEvent);
    return;
  }

  int umid = 0, rpm = 0, pwm = 0, pulsos = 0;
  unsigned long tempoAtivo = 0;

  if (sscanf(body, "%d,%d,%lu,%d,%d", &umid, &rpm, &tempoAtivo, &pwm, &pulsos) >= 3) {
    float tempEstimada = 24.5 + (random(-10, 15) / 10.0);

    char jsonTelem[160];
    snprintf(jsonTelem, sizeof(jsonTelem),
             "{\"temperatura\":%.1f,\"umidade\":%d,\"rpm\":%d,\"tempo\":%lu,\"pwm\":%d,\"pulsos\":%d}",
             tempEstimada, umid, rpm, tempoAtivo, pwm, pulsos);

    mqttClient.publish(TOPIC_TELEMETRY, jsonTelem);
    Serial.printf("Telemetria enviada -> %s\r\n", jsonTelem);
    return;
  }
}

void setup() {
  Serial.begin(115200);
  randomSeed(analogRead(0));
  setupWiFi();
  mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setSocketTimeout(2);
  setupLoRa();
}

void loop() {
  ArduinoOTA.handle(); // Escuta pedidos de atualização via Wi-Fi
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