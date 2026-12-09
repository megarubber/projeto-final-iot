#include <ESP32Servo.h>

#define ENCODER_C1        18
#define ENCODER_C2        16
#define IR_SENSOR_PIN     32   // OUT do IR-08H
#define MOISTURE_PIN      35   // AO do YL-83 (classificação úmido/seco)
#define SERVO_PIN         25   // 34 é só entrada, não controla servo

const int moistureThreshold = 2500;  // abaixo disso = resíduo úmido
const int openBinAngle      = 180;
const int closedBinAngle    = 0;
const unsigned long settleMs = 300; // tempo para o objeto assentar antes de ler a umidade

Servo binServo;

byte Encoder_C1Last;
volatile int pulses = 0;
volatile bool direction = false;
bool isRunning = true;   // estado virtual da esteira (apenas log)
int lastBinAngle = -1;

void IRAM_ATTR updatePulses() {
  int Lstate = digitalRead(ENCODER_C1);
  if ((Encoder_C1Last == LOW) && Lstate == HIGH) {
    int val = digitalRead(ENCODER_C2);
    if (val == LOW && direction)
      direction = false;
    else if (val == HIGH && !direction)
      direction = true;
  }
  Encoder_C1Last = Lstate;

  if (!direction) pulses++;
  else pulses--;
}

void stopConveyor() {
  isRunning = false;
  Serial.println("[ESTEIRA] PARADA");
}

void conveyorForward() {
  isRunning = true;
  Serial.println("[ESTEIRA] RODANDO");
}

void setBin(int angle) {
  if (angle == lastBinAngle) return;
  binServo.write(angle);
  lastBinAngle = angle;
}

void setup() {
  Serial.begin(9600);

  pinMode(IR_SENSOR_PIN, INPUT);
  pinMode(MOISTURE_PIN, INPUT);
  pinMode(ENCODER_C1, INPUT);
  pinMode(ENCODER_C2, INPUT);
  attachInterrupt(digitalPinToInterrupt(ENCODER_C1), updatePulses, CHANGE);

  binServo.attach(SERVO_PIN);
  binServo.write(closedBinAngle);        // vai para a posição original
  lastBinAngle = closedBinAngle;
  delay(1000); 
  conveyorForward();
}

void loop() {
  bool detected = (digitalRead(IR_SENSOR_PIN) == LOW); // LOW = objeto detectado
  
  int moistureValue = analogRead(MOISTURE_PIN);
  //Serial.print("YL-83 (analogico): ");
  //Serial.println(moistureValue);
  
  if (detected) {
    if (isRunning) {
      Serial.println("Objeto detectado");
      stopConveyor();
      delay(settleMs);
    }

    if (moistureValue < moistureThreshold) {
      Serial.println("Wet waste");
      setBin(openBinAngle);
    } else {
      Serial.println("Dry waste");
      setBin(closedBinAngle);
    }
  } else {
    if (!isRunning) {
      Serial.println("Nada detectado");
      conveyorForward();
    }
  }

  delay(50);
}