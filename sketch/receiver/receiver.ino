#include <WiFi.h>
#include <PubSubClient.h>
#include <LoRaWan_APP.h>

#define RF_FREQUENCY                915000000
#define LORA_BANDWIDTH              0
#define LORA_SPREADING_FACTOR       7
#define LORA_CODINGRATE             1
#define LORA_PREAMBLE_LENGTH        8
#define LORA_SYMBOL_TIMEOUT         0
#define LORA_FIX_LENGTH_PAYLOAD_ON  false
#define LORA_IQ_INVERSION_ON        false
#define BUFFER_SIZE                 30

static RadioEvents_t radioEvents;
char rxPacket[BUFFER_SIZE];
volatile bool loraIdle  = true;
volatile bool newPacket = false;
int16_t lastRssi = 0;
int8_t  lastSnr  = 0;

const char* WIFI_SSID     = "Jonas";
const char* WIFI_PASSWORD = "12345678";

const char*    MQTT_SERVER = "broker.hivemq.com"; // IP Pi local: "172.21.216.159"   Server online: "broker.hivemq.com"
const uint16_t MQTT_PORT   = 1883;
const char*    MQTT_ID     = "waste-receiver-01";

const char* TOPIC_EVENT  = "unifesp/argagu/waste/bin1/event";
const char* TOPIC_STATUS = "unifesp/argagu/waste/bin1/receiver/status";
const char* TOPIC_SPEED  = "unifesp/argagu/waste/bin1/cmd/speed";

WiFiClient wifiClient;
PubSubClient mqttClient(wifiClient);
unsigned long lastReconnectAttempt = 0;

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String msg;
  for (unsigned int i = 0; i < length; i++) {
    msg += (char)payload[i];
  }
  Serial.printf("Comando recebido [%s]: %s\r\n", topic, msg.c_str());
  int pwmValue = msg.toInt();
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

void setupLoRa() {
  Mcu.begin(HELTEC_BOARD, SLOW_CLK_TPYE);

  radioEvents.RxDone = onRxDone;
  Radio.Init(&radioEvents);
  Radio.SetChannel(RF_FREQUENCY);
  Radio.SetRxConfig(MODEM_LORA, LORA_BANDWIDTH, LORA_SPREADING_FACTOR,
                    LORA_CODINGRATE, 0, LORA_PREAMBLE_LENGTH,
                    LORA_SYMBOL_TIMEOUT, LORA_FIX_LENGTH_PAYLOAD_ON,
                    0, true, 0, 0, LORA_#include <WiFi.h>
#include <PubSubClient.h>
#include <LoRaWan_APP.h>

#define RF_FREQUENCY                915000000
#define LORA_BANDWIDTH              0
#define LORA_SPREADING_FACTOR       7
#define LORA_CODINGRATE             1
#define LORA_PREAMBLE_LENGTH        8
#define LORA_SYMBOL_TIMEOUT         0
…}IQ_INVERSION_ON, true);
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
  } else {
    Serial.println("\nWi-Fi not connected (will keep retrying in background).");
  }
}

bool connectMqtt() {
  if (WiFi.status() != WL_CONNECTED) return false;

  String clientId = String(MQTT_ID) + "-" + String(random(0xffff), HEX);

  // Last Will: broker publishes "offline" if the receiver drops
  bool ok = mqttClient.connect(clientId.c_str(), nullptr, nullptr,
                               TOPIC_STATUS, 0, true, "offline");
  if (ok) {
    Serial.println("MQTT connected");
    mqttClient.publish(TOPIC_STATUS, "on#include <WiFi.h>
#include <PubSubClient.h>
#include <LoRaWan_APP.h>

#define RF_FREQUENCY                915000000
#define LORA_BANDWIDTH              0
#define LORA_SPREADING_FACTOR       7
#define LORA_CODINGRATE             1
#define LORA_PREAMBLE_LENGTH        8
#define LORA_SYMBOL_TIMEOUT         0
…}line", true);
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
  if (strncmp(rxPacket, "WASTE:", 6) != 0) {
    Serial.printf("Ignoring unknown packet: %s\r\n", rxPacket);
    return;
  }

  const char* rawType = rxPacket + 6;      // "WET" or "DRY"
  const char* tipo = rawType;
  if (strcmp(rawType, "WET") == 0) {
    tipo = "umido";
  } else if (strcmp(rawType, "DRY") == 0) {
    tipo = "seco";
  }

  char json[128];
  snprintf(json, sizeof(json),
           "{\"tipo\":\"%s\",\"rssi\":%d,\"snr\":%d,\"uptime_ms\":%lu}",
           tipo, lastRssi, lastSnr, millis());

  Serial.printf("Packet: %s -> %s | RSSI %d | SNR %d\r\n", rxPacket, json, lastRssi, lastSnr);

  if (mqttClient.connected()) {
    mqttClient.publish(TOPIC_EVENT, json);
  } else {
    Serial.println("MQTT offline, event lost");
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