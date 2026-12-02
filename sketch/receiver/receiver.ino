#include <WiFi.h>
#include <WebServer.h>
#include <LittleFS.h>
#include <Update.h>
#include <PubSubClient.h>
#include <LoRaWan_APP.h>
#include <mbedtls/md.h>

#define FW_VERSION 1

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
#define FOTA_BANDWIDTH       2       // igual no sender! (0 = 125 kHz, mais lento)
#define FOTA_CHUNK           192
#define FOTA_ACK_TIMEOUT_MS  800     // use ~1500 se FOTA_BANDWIDTH for 0
static const char* FOTA_KEY = "TROQUE-ESTA-CHAVE-SECRETA-123"; // igual no sender!
#define SENDER_BIN "/sender.bin"

#define FR_BEGIN  0xF1
#define FR_READY  0xF2
#define FR_DATA   0xF3
#define FR_ACK    0xF4
#define FR_END    0xF5
#define FR_DONE   0xF6
#define FR_ABORT  0xF7

// ---------------- Rede ----------------
const char* WIFI_SSID     = "SEU_WIFI";
const char* WIFI_PASSWORD = "SUA_SENHA_WIFI";

const char* MQTT_SERVER = "10.94.74.140";
const uint16_t MQTT_PORT = 1883;
const char* MQTT_USER = "SEU_USUARIO_MQTT";
const char* MQTT_PASS = "SUA_SENHA_MQTT";
const char* MQTT_ID   = "waste-receiver-01";

const char* WEB_USER = "admin";
const char* WEB_PASS = "TROQUE-ESTA-SENHA";

const char* TOPIC_EVENT       = "waste/bin1/event";
const char* TOPIC_TELEMETRY   = "waste/bin1/telemetry";
const char* TOPIC_STATUS      = "waste/bin1/receiver/status";
const char* TOPIC_CMD_SPEED   = "waste/bin1/cmd/speed";
const char* TOPIC_CMD_FOTA    = "waste/bin1/cmd/fota";     // "start" | "abort"
const char* TOPIC_FOTA_STATUS = "waste/bin1/fota/status";

// ---------------- Estado LoRa ----------------
static RadioEvents_t radioEvents;
char rxPacket[RX_BUFFER_SIZE];
uint8_t txBin[FOTA_CHUNK + 8];
char txPacket[BUFFER_SIZE];
volatile uint16_t rxLen = 0;
volatile bool loraIdle  = true;
volatile bool newPacket = false;
int16_t lastRssi = 0;
int8_t  lastSnr  = 0;

WiFiClient wifiClient;
PubSubClient mqttClient(wifiClient);
WebServer server(80);
unsigned long lastReconnectAttempt = 0;

String pendingSpeedCmd = "";
String pendingFotaCmd  = "";
int senderFw = -1;

// ---------------- Estado FOTA ----------------
enum FotaState : uint8_t { FOTA_IDLE, FOTA_WAIT_READY, FOTA_SENDING, FOTA_WAIT_VERIFY };
FotaState fstate = FOTA_IDLE;
bool fotaRequested = false;
bool fotaRestoreBw = false;
File fotaFile;
uint32_t fotaSize = 0;
uint16_t fotaSeq = 0, fotaTotal = 0;
uint8_t fotaHmac[32];
unsigned long fotaLastTx = 0, fotaStartedAt = 0, lastFotaPub = 0;
uint8_t fotaRetries = 0;
const char* fotaMsg = "idle";

// ---------------- Rádio ----------------
void applyRadio(uint8_t bw) {
  Radio.SetRxConfig(MODEM_LORA, bw, LORA_SPREADING_FACTOR,
                    LORA_CODINGRATE, 0, LORA_PREAMBLE_LENGTH,
                    LORA_SYMBOL_TIMEOUT, LORA_FIX_LENGTH_PAYLOAD_ON,
                    0, true, 0, 0, LORA_IQ_INVERSION_ON, true);
  Radio.SetTxConfig(MODEM_LORA, TX_OUTPUT_POWER, 0, bw,
                    LORA_SPREADING_FACTOR, LORA_CODINGRATE,
                    LORA_PREAMBLE_LENGTH, LORA_FIX_LENGTH_PAYLOAD_ON,
                    true, 0, 0, LORA_IQ_INVERSION_ON, 3000);
}

void sendBin(size_t len) {
  Radio.Sleep();
  Radio.Send(txBin, len);
  loraIdle = false;
}

void onRxDone(uint8_t *payload, uint16_t size, int16_t rssi, int8_t snr) {
  if (size >= RX_BUFFER_SIZE) size = RX_BUFFER_SIZE - 1;
  memcpy(rxPacket, payload, size);
  rxPacket[size] = '\0';
  rxLen     = size;
  lastRssi  = rssi;
  lastSnr   = snr;
  newPacket = true;
  Radio.Sleep();
  loraIdle = true;
}

void onTxDone() {
  if (fstate == FOTA_IDLE) Serial.println("Comando enviado ao Sender");
  loraIdle = true;
}

void onTxTimeout() {
  Radio.Sleep();
  loraIdle = true;
}

void setupLoRa() {
  Mcu.begin(HELTEC_BOARD, SLOW_CLK_TPYE);
  radioEvents.RxDone    = onRxDone;
  radioEvents.TxDone    = onTxDone;
  radioEvents.TxTimeout = onTxTimeout;
  Radio.Init(&radioEvents);
  Radio.SetChannel(RF_FREQUENCY);
  applyRadio(LORA_BANDWIDTH);
}

// ---------------- Status FOTA ----------------
void buildStatus(char* out, size_t n) {
  const char* st = (fstate == FOTA_IDLE) ? (fotaRequested ? "waiting" : "idle")
                 : (fstate == FOTA_WAIT_READY) ? "handshake"
                 : (fstate == FOTA_SENDING) ? "sending" : "verifying";
  int pct = fotaTotal ? (int)((uint32_t)fotaSeq * 100 / fotaTotal) : 0;
  size_t fileSize = 0;
  File f = LittleFS.open(SENDER_BIN, "r");
  if (f) { fileSize = f.size(); f.close(); }
  snprintf(out, n,
           "{\"state\":\"%s\",\"msg\":\"%s\",\"pct\":%d,\"rx_fw\":%d,\"sender_fw\":%d,\"file_size\":%u}",
           st, fotaMsg, pct, FW_VERSION, senderFw, (unsigned)fileSize);
}

void publishFotaStatus(bool force) {
  if (!mqttClient.connected()) return;
  unsigned long now = millis();
  if (!force && now - lastFotaPub < 2000) return;
  lastFotaPub = now;
  char buf[256];
  buildStatus(buf, sizeof(buf));
  mqttClient.publish(TOPIC_FOTA_STATUS, buf);
}

// ---------------- FOTA: lógica ----------------
bool fotaPrepare() {
  File f = LittleFS.open(SENDER_BIN, "r");
  if (!f || f.size() == 0) { fotaMsg = "sem firmware do sender salvo"; return false; }
  fotaSize = f.size();

  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
  mbedtls_md_hmac_starts(&ctx, (const unsigned char*)FOTA_KEY, strlen(FOTA_KEY));
  uint8_t buf[512];
  int n;
  while ((n = f.read(buf, sizeof(buf))) > 0) mbedtls_md_hmac_update(&ctx, buf, n);
  mbedtls_md_hmac_finish(&ctx, fotaHmac);
  mbedtls_md_free(&ctx);
  f.close();

  fotaTotal = (fotaSize + FOTA_CHUNK - 1) / FOTA_CHUNK;
  return true;
}

bool startFota() {
  if (fotaRequested || fstate != FOTA_IDLE) { fotaMsg = "ja em andamento"; return false; }
  if (!fotaPrepare()) return false;
  fotaSeq = 0;
  fotaRequested = true;
  fotaStartedAt = millis();
  fotaMsg = "aguardando janela do sender";
  publishFotaStatus(true);
  return true;
}

void fotaFail(const char* msg) {
  fotaMsg = msg;
  if (fotaFile) fotaFile.close();
  if (fstate == FOTA_SENDING || fstate == FOTA_WAIT_VERIFY) {
    txBin[0] = FR_ABORT;
    sendBin(1);                 // a banda original volta após o TxDone
  }
  fstate = FOTA_IDLE;
  fotaRequested = false;
  Serial.printf("FOTA falhou: %s\r\n", msg);
  publishFotaStatus(true);
}

void abortFota() {
  if (fstate != FOTA_IDLE) fotaFail("cancelado pelo usuario");
  else if (fotaRequested) { fotaRequested = false; fotaMsg = "cancelado"; publishFotaStatus(true); }
}

void fotaDone() {
  if (fotaFile) fotaFile.close();
  fstate = FOTA_IDLE;
  fotaRequested = false;
  senderFw = -1;                // será atualizado no próximo STAT
  fotaMsg = "concluido, sender reiniciando";
  Serial.println("FOTA concluido");
  publishFotaStatus(true);
}

void fotaSendBegin() {
  txBin[0] = FR_BEGIN;
  memcpy(txBin + 1, &fotaSize, 4);
  memcpy(txBin + 5, fotaHmac, 32);
  delay(40);                    // deixa o sender abrir a janela de RX
  sendBin(37);
  fstate = FOTA_WAIT_READY;
  fotaLastTx = millis();
  fotaMsg = "handshake";
}

void fotaSendData() {
  delay(10);
  fotaFile.seek((uint32_t)fotaSeq * FOTA_CHUNK);
  int n = fotaFile.read(txBin + 4, FOTA_CHUNK);
  if (n <= 0) { fotaFail("erro lendo arquivo"); return; }
  txBin[0] = FR_DATA;
  txBin[1] = fotaSeq & 0xFF;
  txBin[2] = fotaSeq >> 8;
  txBin[3] = n;
  sendBin(4 + n);
  fotaLastTx = millis();
}

void fotaSendEnd() {
  txBin[0] = FR_END;
  sendBin(1);
  fstate = FOTA_WAIT_VERIFY;
  fotaLastTx = millis();
  fotaRetries = 0;
  fotaMsg = "verificando";
}

void fotaOnPacket() {
  uint8_t* p = (uint8_t*)rxPacket;

  switch (fstate) {
    case FOTA_WAIT_READY:
      if (p[0] == FR_READY && rxLen >= 2) {
        if (p[1] == 0) {
          Radio.Sleep();
          applyRadio(FOTA_BANDWIDTH);
          fotaRestoreBw = true;
          delay(80);            // sender também precisa trocar de banda
          fotaFile = LittleFS.open(SENDER_BIN, "r");
          if (!fotaFile) { fotaFail("erro abrindo arquivo"); break; }
          fotaSeq = 0;
          fotaRetries = 0;
          fstate = FOTA_SENDING;
          fotaMsg = "enviando";
          fotaSendData();
        } else {
          fotaMsg = (p[1] == 1) ? "sender ocupado, tentando de novo" : "sender sem espaco/particao OTA";
          fstate = FOTA_IDLE;   // mantém o pedido; tenta no próximo STAT
        }
      }
      break;

    case FOTA_SENDING:
      if (p[0] == FR_ACK && rxLen >= 4) {
        uint16_t seq = p[1] | (p[2] << 8);
        uint8_t st = p[3];
        if (st == 2) { fotaFail("sender: erro de gravacao"); break; }
        if (st == 0 && seq == fotaSeq) {
          fotaSeq++;
          fotaRetries = 0;
          if (fotaSeq >= fotaTotal) fotaSendEnd();
          else fotaSendData();
        }
      }
      break;

    case FOTA_WAIT_VERIFY:
      if (p[0] == FR_DONE && rxLen >= 2) {
        if (p[1] == 0) fotaDone();
        else if (p[1] == 2) fotaFail("sender: assinatura (HMAC) invalida");
        else fotaFail("sender: falha ao finalizar");
      }
      break;

    default: break;
  }
}

void fotaTick() {
  unsigned long now = millis();
  switch (fstate) {
    case FOTA_IDLE:
      if (fotaRequested && now - fotaStartedAt > 120000) fotaFail("sender nao respondeu");
      break;
    case FOTA_WAIT_READY:
      if (now - fotaLastTx > 1500) fstate = FOTA_IDLE;      // tenta de novo no próximo STAT
      break;
    case FOTA_SENDING:
      if (now - fotaLastTx > FOTA_ACK_TIMEOUT_MS) {
        if (++fotaRetries > 12) fotaFail("sem ACK do sender");
        else fotaSendData();
      }
      break;
    case FOTA_WAIT_VERIFY:
      if (now - fotaLastTx > 4000) {
        if (++fotaRetries > 3) fotaFail("sem confirmacao final (confira a versao do sender)");
        else { txBin[0] = FR_END; sendBin(1); fotaLastTx = now; }
      }
      break;
  }
}

// ---------------- MQTT ----------------
void onMqttMessage(char* topic, byte* payload, unsigned int length) {
  String msg = "";
  for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];

  if (strcmp(topic, TOPIC_CMD_SPEED) == 0) {
    pendingSpeedCmd = "SPD:" + msg;
    Serial.printf("Comando agendado para LoRa: %s\r\n", pendingSpeedCmd.c_str());
  } else if (strcmp(topic, TOPIC_CMD_FOTA) == 0) {
    pendingFotaCmd = msg;       // tratado no loop()
  }
}

bool connectMqtt() {
  if (WiFi.status() != WL_CONNECTED) return false;
  bool ok = mqttClient.connect(MQTT_ID, MQTT_USER, MQTT_PASS, TOPIC_STATUS, 0, true, "offline");
  if (ok) {
    Serial.println("MQTT connected");
    mqttClient.publish(TOPIC_STATUS, "online", true);
    mqttClient.subscribe(TOPIC_CMD_SPEED);
    mqttClient.subscribe(TOPIC_CMD_FOTA);
  } else {
    Serial.printf("MQTT failed, rc=%d\r\n", mqttClient.state());
  }
  return ok;
}

void maintainMqtt() {
  if (mqttClient.connected()) { mqttClient.loop(); return; }
  unsigned long now = millis();
  if (now - lastReconnectAttempt > 5000) {
    lastReconnectAttempt = now;
    connectMqtt();
  }
}

void publishPacket() {
  char json[200];

  if (strncmp(rxPacket, "WASTE:", 6) == 0) {
    const char* wasteType = rxPacket + 6;
    snprintf(json, sizeof(json),
             "{\"type\":\"%s\",\"rssi\":%d,\"snr\":%d,\"uptime_ms\":%lu}",
             wasteType, lastRssi, lastSnr, millis());
    Serial.printf("Event: %s | RSSI %d | SNR %d\r\n", rxPacket, lastRssi, lastSnr);
    if (mqttClient.connected()) mqttClient.publish(TOPIC_EVENT, json);
  }
  else if (strncmp(rxPacket, "STAT:", 5) == 0) {
    // Formato do sender: STAT:umid,rpm,uptime,pwm,pulsos[,fw]
    int umid = 0, rpm = 0, pwm = 0, pulses = 0, fw = -1;
    unsigned long activeSec = 0;
    int n = sscanf(rxPacket + 5, "%d,%d,%lu,%d,%d,%d", &umid, &rpm, &activeSec, &pwm, &pulses, &fw);
    if (n >= 5) {
      if (n == 6) senderFw = fw;
      snprintf(json, sizeof(json),
               "{\"umid\":%d,\"rpm\":%d,\"active_s\":%lu,\"pwm\":%d,\"pulses\":%d,\"fw\":%d,\"rssi\":%d}",
               umid, rpm, activeSec, pwm, pulses, senderFw, lastRssi);
      Serial.printf("Telemetry: %s\r\n", json);
      if (mqttClient.connected()) mqttClient.publish(TOPIC_TELEMETRY, json);
    }
  }
  else Serial.println("Ignoring unknown packet");
}

void handleNormalPacket() {
  bool isStat = (strncmp(rxPacket, "STAT:", 5) == 0);

  // 1) FOTA pendente: aproveita a janela de RX de 300 ms do sender
  if (fotaRequested && isStat) fotaSendBegin();

  publishPacket();

  // 2) Comando de velocidade (só se o FOTA não ocupou a janela)
  if (fstate == FOTA_IDLE && pendingSpeedCmd.length() > 0) {
    delay(40);
    snprintf(txPacket, BUFFER_SIZE, "%s", pendingSpeedCmd.c_str());
    Radio.Sleep();
    Radio.Send((uint8_t *)txPacket, strlen(txPacket));
    pendingSpeedCmd = "";
    loraIdle = false;
  }
}

// ---------------- Web ----------------
const char PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1"><title>FOTA</title>
<style>body{font-family:sans-serif;max-width:520px;margin:20px auto;padding:0 12px}
fieldset{margin:12px 0}progress{width:100%}button{margin-top:6px}</style></head><body>
<h2>Waste Receiver - FOTA</h2>
<p>Receiver fw: <b id=rf></b> | Sender fw: <b id=sf></b></p>
<fieldset><legend>1. Atualizar o Receiver (Wi-Fi)</legend>
<form method=POST action=/update/receiver enctype=multipart/form-data>
<input type=file name=fw accept=.bin required><br><button>Enviar e reiniciar</button></form></fieldset>
<fieldset><legend>2. Salvar firmware do Sender no Receiver</legend>
<form method=POST action=/update/sender enctype=multipart/form-data>
<input type=file name=fw accept=.bin required><br><button>Salvar</button></form>
<p>Arquivo salvo: <b id=fs></b> bytes</p></fieldset>
<fieldset><legend>3. Enviar ao Sender via LoRa</legend>
<button onclick="post('/fota/start')">Iniciar</button>
<button onclick="post('/fota/abort')">Cancelar</button>
<p id=st></p><progress id=pb max=100 value=0></progress></fieldset>
<script>
function post(u){fetch(u,{method:'POST'}).then(r=>r.text()).then(t=>alert(t))}
function upd(){fetch('/status').then(r=>r.json()).then(j=>{
rf.textContent=j.rx_fw;sf.textContent=j.sender_fw<0?'?':j.sender_fw;fs.textContent=j.file_size;
st.textContent=j.state+' - '+j.msg;pb.value=j.pct})}
setInterval(upd,1500);upd();
</script></body></html>)HTML";

bool webAuth() {
  if (!server.authenticate(WEB_USER, WEB_PASS)) { server.requestAuthentication(); return false; }
  return true;
}

bool recvUpOk = false, recvUpDenied = false;
bool sendUpOk = false, sendUpDenied = false;
File sendUpFile;
size_t sendUpBytes = 0;

void onReceiverUpload() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    recvUpOk = false;
    recvUpDenied = !server.authenticate(WEB_USER, WEB_PASS) || fstate != FOTA_IDLE || fotaRequested;
    if (!recvUpDenied) {
      Serial.printf("OTA receiver: %s\r\n", up.filename.c_str());
      recvUpOk = Update.begin(UPDATE_SIZE_UNKNOWN);
    }
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (!recvUpDenied && recvUpOk && Update.write(up.buf, up.currentSize) != up.currentSize) recvUpOk = false;
  } else if (up.status == UPLOAD_FILE_END) {
    if (!recvUpDenied && recvUpOk) recvUpOk = Update.end(true);
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    recvUpOk = false;
  }
}

void onReceiverDone() {
  if (!webAuth()) return;
  server.send(recvUpOk ? 200 : 500, "text/plain",
              recvUpOk ? "OK, reiniciando..." : "Falha na atualizacao (ou FOTA em andamento)");
  if (recvUpOk) { delay(500); ESP.restart(); }
}

void onSenderUpload() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    sendUpOk = false;
    sendUpBytes = 0;
    sendUpDenied = !server.authenticate(WEB_USER, WEB_PASS) || fstate != FOTA_IDLE || fotaRequested;
    if (!sendUpDenied) {
      LittleFS.remove(SENDER_BIN);
      sendUpFile = LittleFS.open(SENDER_BIN, "w");
      sendUpOk = (bool)sendUpFile;
    }
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (!sendUpDenied && sendUpOk) {
      if (sendUpBytes == 0 && up.buf[0] != 0xE9) sendUpOk = false;      // não é um .bin de app ESP32
      else if (sendUpFile.write(up.buf, up.currentSize) != up.currentSize) sendUpOk = false;
      sendUpBytes += up.currentSize;
    }
  } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
    if (sendUpFile) sendUpFile.close();
    if (up.status == UPLOAD_FILE_ABORTED) sendUpOk = false;
    if (!sendUpOk && !sendUpDenied) LittleFS.remove(SENDER_BIN);
  }
}

void onSenderDone() {
  if (!webAuth()) return;
  server.send(sendUpOk ? 200 : 400, "text/plain",
              sendUpOk ? "Firmware do sender salvo. Agora clique em Iniciar."
                       : "Falha: arquivo invalido, sem espaco ou FOTA em andamento");
}

void setupWeb() {
  server.on("/", HTTP_GET, []() { if (!webAuth()) return; server.send_P(200, "text/html", PAGE); });
  server.on("/status", HTTP_GET, []() {
    if (!webAuth()) return;
    char buf[256];
    buildStatus(buf, sizeof(buf));
    server.send(200, "application/json", buf);
  });
  server.on("/update/receiver", HTTP_POST, onReceiverDone, onReceiverUpload);
  server.on("/update/sender",   HTTP_POST, onSenderDone,   onSenderUpload);
  server.on("/fota/start", HTTP_POST, []() {
    if (!webAuth()) return;
    server.send(200, "text/plain", startFota() ? "Aguardando a proxima janela do sender..." : fotaMsg);
  });
  server.on("/fota/abort", HTTP_POST, []() {
    if (!webAuth()) return;
    abortFota();
    server.send(200, "text/plain", "Cancelado");
  });
  server.begin();
}

// ---------------- Wi-Fi / setup / loop ----------------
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

void setup() {
  Serial.begin(115200);
  Serial.printf("Receiver FW v%d\r\n", FW_VERSION);

  if (!LittleFS.begin(true)) Serial.println("Falha ao montar LittleFS");

  setupWiFi();
  mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
  mqttClient.setSocketTimeout(2);
  mqttClient.setCallback(onMqttMessage);
  setupWeb();
  setupLoRa();
}

void loop() {
  Radio.IrqProcess();
  server.handleClient();

  if (fstate == FOTA_IDLE) maintainMqtt();               // sem reconexão bloqueante durante o FOTA
  else if (mqttClient.connected()) mqttClient.loop();

  if (pendingFotaCmd.length() > 0) {
    String c = pendingFotaCmd;
    pendingFotaCmd = "";
    if (c == "start") startFota();
    else if (c == "abort") abortFota();
  }

  // volta para 125 kHz depois do FOTA (após o último TX terminar)
  if (fotaRestoreBw && loraIdle && fstate == FOTA_IDLE) {
    Radio.Sleep();
    applyRadio(LORA_BANDWIDTH);
    fotaRestoreBw = false;
  }

  if (newPacket) {
    newPacket = false;
    if (fstate != FOTA_IDLE) fotaOnPacket();
    else handleNormalPacket();
  }

  fotaTick();
  if (fstate != FOTA_IDLE || fotaRequested) publishFotaStatus(false);

  if (loraIdle) {
    loraIdle = false;
    Radio.Rx(0);
  }
}