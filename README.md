# Esteira Automatizada de Triagem de Resíduos com IoT e LoRa

Projeto final desenvolvido para a disciplina de **Internet das Coisas (IdC)** no **Instituto de Ciência e Tecnologia da UNIFESP (ICT-UNIFESP — São José dos Campos)**, sob orientação do **Prof. Dr. Gabriel de Freitas Fernandes**.

---

## Visão Geral

O projeto consiste em uma **esteira transportadora automatizada para triagem de resíduos**, concebida desde o início com todo o seu mecanismo focado no transporte, detecção, classificação e separação automática entre resíduos **úmidos (orgânicos)** e **secos (não-orgânicos)**.

Além da eletrônica e da comunicação sem fio via **LoRa** e **MQTT**, o projeto contemplou o desenvolvimento completo de um **protótipo de Placa de Circuito Impresso (PCI)** e a modelagem/fabricação em **impressão 3D** de toda a estrutura mecânica da esteira, engrenagens de acionamento e encapsulamento do circuito.

---

## Arquitetura do Sistema

Toda a comunicação da esteira parte de um nó **LoRa Sender**, que lê os sensores e controla os atuadores, enviando os pacotes para um **LoRa Receiver** (gateway). O Receiver converte as informações recebidas para JSON e as publica via **MQTT** no broker online **HiveMQ**, de onde o **Node-RED** consome os dados para exibição em um **dashboard em tempo real** e para persistência em banco de dados **PostgreSQL**.

```mermaid
flowchart LR
    S["Sensores e Atuadores<br/>(IR, YL-83, DHT11, Motor 6V, Servo)"] --> TX["LoRa Sender<br/>(Heltec WiFi LoRa 32 V3)"]
    TX -- "LoRa 915 MHz" --> RX["LoRa Receiver<br/>(Heltec WiFi LoRa 32 V3)"]
    RX -- "Wi-Fi / MQTT" --> MQTT["Broker MQTT<br/>(broker.hivemq.com)"]
    MQTT --> NR["Node-RED<br/>(Dashboard em Tempo Real)"]
    NR --> DB["PostgreSQL<br/>(Banco: esteira_iot)"]
    NR -. "Comando PWM/RPM<br/>(recebido no Receiver)" .-> MQTT
```

### Interação com o Dashboard (Node-RED) e Controle de Velocidade
- O dashboard no Node-RED exibe em tempo real as leituras de telemetria (umidade, temperatura, RPM, tempo de operação) e a contagem acumulada de resíduos orgânicos e não-orgânicos, gravando o histórico no **PostgreSQL**.
- O painel também previa um controle deslizante para ajustar o **PWM/RPM da esteira**. Embora o repasse desse comando do Receiver para o Sender tenha sido posteriormente abandonado, o fluxo MQTT para recebimento desse valor no **LoRa Receiver** foi mantido.

### Tópicos MQTT

| Tópico | Direção | Descrição |
|---|---|---|
| `unifesp/argagu/waste/bin1/event` | Receiver → Node-RED | Evento de classificação (`umido` / `seco`), RSSI, SNR e uptime |
| `unifesp/argagu/waste/bin1/telemetry` | Receiver → Node-RED | Telemetria periódica (`temperatura`, `umidade`, `rpm`, `tempo`, `pwm`, `pulsos`) |
| `unifesp/argagu/waste/bin1/cmd/speed` | Node-RED → Receiver | Recebimento do valor de PWM (`0–255`) enviado pelo slider do dashboard |
| `unifesp/argagu/waste/bin1/receiver/status` | Receiver → Broker | Status `online` / `offline` via Last Will (LWT) |

---

## Hardware, Sensores e Prototipagem

### Componentes Eletrônicos

| Componente | Função no Projeto |
|---|---|
| **Heltec WiFi LoRa 32 (V3)** (×2) | Microcontroladores ESP32-S3 com rádio LoRa SX1262 (915 MHz) atuando como **Sender** e **Receiver** |
| **Sensor Infravermelho (IR-08H)** | Detecta a presença/aproximação de resíduos na esteira |
| **Sensor de Umidade (YL-83)** | Determina se o resíduo é úmido (orgânico) ou seco (não-orgânico) |
| **Sensor DHT11** | Monitora a temperatura e a umidade na região do motor |
| **Motor DC 6 V + Driver L298N + Encoder** | Movimenta a esteira transportadora e acompanha pulsos/rotação |
| **Servomotor (MG996R)** | Direciona o resíduo classificado para o compartimento correspondente |

### Mapeamento de Pinos (Heltec WiFi LoRa 32 V3 — Sender / PCI)

Conforme o documento [Mapa_Pinos_Heltec_PCI_IOT.pdf](Projeto_PCI/Mapa_Pinos_Heltec_PCI_IOT.pdf) e o firmware [sender.ino](sketch/sender/sender.ino):

| Constante (`sender.ino`) | GPIO | Pino na PCI / Conector | Função |
|---|---|---|---|
| `PRG_BUTTON_PIN` | `GPIO 0` | Botão `PRG` (onboard) | Ativa modo OTA sob demanda (segurar por 2 s) |
| `DHT_PIN` | `GPIO 1` | `J1.12` ← `J11.2` | DHT11 (`DATA`, pull-up `R7` de 10 kΩ) |
| `SERVO_PIN` | `GPIO 2` | `J1.13` ← `J6.3` | Servomotor MG996R (`PWM`) |
| `IR_SENSOR_PIN` | `GPIO 4` | `J1.15` ← `J7.3` | Sensor Infravermelho (`DO`) |
| `MOTOR_IN1_PIN` | `GPIO 5` | `J1.16` ← `J10.5` | Driver L298N (`IN1`) |
| `MOTOR_IN2_PIN` | `GPIO 6` | `J1.17` ← `J10.6` | Driver L298N (`IN2`) |
| `MOISTURE_PIN` | `GPIO 7` | `J1.18` ← `J8.3` | Sensor de Umidade YL-83 (`ADC` / `AO`) |
| `MOTOR_ENA_PIN` | `GPIO 19` | `J2.18` ← `J10.4` | Driver L298N (`ENA` / `PWM`) |
| `ENCODER_C1` | `GPIO 47` | `J2.13` ← `J9.3` | Encoder — canal A |
| `ENCODER_C2` | `GPIO 48` | `J2.14` ← `J9.4` | Encoder — canal B |

### Estrutura Mecânica (Impressão 3D) e PCI
- **Impressão 3D (`Arquivos Esteira/`):** modelagem completa da esteira, de todas as engrenagens necessárias ao tracionamento e do encapsulamento do circuito eletrônico (arquivos `.blend` e `.stl`).
- **Placa de Circuito Impresso (`Projeto_PCI/`):** protótipo desenvolvido no KiCad para concentrar os soquetes da placa Heltec V3, alimentação externa e conectores de sensores e atuadores, acompanhado do mapa de pinos (`Mapa_Pinos_Heltec_PCI_IOT.pdf`).

---

## Estrutura do Repositório

```text
projeto-final-iot/
├── sketch/
│   ├── sender/            # Firmware do nó sensor-atuador (esteira + LoRa TX)
│   ├── receiver/          # Firmware do gateway LoRa RX -> Wi-Fi / MQTT
│   └── examples/          # Códigos de teste individuais (DHT11, YL-83, LM35, motor, LoRa, OTA)
├── flows/                 # Fluxos do Node-RED e dashboard (v1, v1_1, v2)
├── database/              # Schema SQL da tabela telemetria (PostgreSQL)
├── Projeto_PCI/           # Esquemático, layout KiCad, imagem da PCI e mapa de pinos
├── Arquivos Esteira/      # Modelos 3D (.blend e .stl) da esteira e encapsulamento
└── Slides/                # Apresentação do projeto
```

---

## Análise de Falhas, Desafios na Apresentação e Lições Aprendidas

### Funcionamento Prévio em Testes Separados
Um ponto importante a destacar é que **o sistema completo funcionou integralmente em um momento anterior à apresentação**, quando os módulos estavam montados separadamente: a esteira ligava o motor, o sensor infravermelho detectava o resíduo, o sistema realizava a classificação, acionava o servomotor para direcionar o descarte e religava o motor para conduzir o resíduo ao compartimento correto.

Na ocasião, não registramos um vídeo desse funcionamento porque acreditávamos que, estando tudo validado separadamente, bastaria transferir o circuito para a PCI para que o conjunto continuasse operando da mesma forma.

### Falha no Retorno para a Protoboard (Sensor Infravermelho)
Quando a PCI não apresentou o funcionamento esperado e tentamos retornar a montagem para a protoboard para a demonstração, um dos sensores essenciais do sistema — o **sensor infravermelho**, responsável por detectar a aproximação do resíduo — **parou de funcionar**.

Mesmo monitorando os dados no Monitor Serial e ajustando a sensibilidade e a distância de detecção, o sensor passou a indicar permanentemente que nenhum objeto passava à sua frente. As causas prováveis levantadas foram:
- Possível **queima do sensor** durante os testes na PCI com falha;
- **Mau contato na protoboard** ou falha de continuidade nos **jumpers** durante a remontagem rápida.

Esse problema comprometeu diretamente a demonstração prática na protoboard.

### Possíveis Causas de Falha na PCI

#### Adendo Técnico (Impressão da Placa)
Segundo o técnico de laboratório **Muriel**, existe a possibilidade de o defeito na PCI ter sido causado por um **erro de espelhamento durante a impressão da placa**. Como o próprio software de geração/impressão já realiza automaticamente o espelhamento da camada inferior, uma inversão adicional aplicada manualmente — possivelmente em um momento de pressa durante o auxílio na impressão — comprometeria toda a correspondência das trilhas da placa.

#### Análise Técnica — Relato do Gabriel
> Considerando todos os arquivos utilizados e desenvolvidos pelos membros da equipe, os quais estão disponibilizados no GitHub, a forma como trabalhamos especialmente durante a montagem da PCI e a forma como tudo ocorreu no dia da apresentação, acreditamos que o não funcionamento pode estar atrelado a alguma das principais teorias desenvolvidas por nós, trataremos agora das principais delas.
>
> Um pequeno erro na configuração da impressão da PCI, onde podemos ter selecionado o espelhamento nas duas camadas da impressão, criando um duplo espelhamento da parte inferior e provocando um grave problema no projeto da PCI.
>
> O segundo possível motivo de erro que acreditamos ser uma das principais teorias para o não funcionamento está relacionado ao modelo físico da PCI. A primeira possibilidade que pensamos em relação a isso é um incremento na resistência interna quando submetido a correntes um pouco maiores, fazendo com que a conectividade exista, mas não seja adequada para o pleno funcionamento da PCI. A segunda possibilidade nesse quesito é a solda realizada com estanho de baixa qualidade (é uma possibilidade, apesar de confiarmos na solda escolhida), que também provoca problema na conectividade dos componentes com a PCI.
>
> Todas as principais possibilidades de erro faladas aqui são possíveis e provavelmente uma delas foi a responsável pelo não funcionamento adequado no momento da apresentação, porém não temos tempo ou meios de testar isso no momento. Caso o projeto fosse realizado novamente faríamos uma nova impressão da PCI visando solucionar a situação.

---

## Reflexão sobre a Disciplina

### Relato Individual — Gabriel
> Agora em vista da matéria em si, individualmente tive uma experiência de certa forma conturbada, por sentir que havia iniciado com conhecimento abaixo do restante, especialmente tendo em vista que sou aluno da Engenharia Biomédica me aventurando por matérias que despertavam meu interesse. Apesar do início, com as aulas e a progressão lenta e em grupo da matéria, sinto que aprendi muito mais na prática do que poderia apenas na teoria, a evolução foi notável não apenas em IOT, mas em matérias que utilizam de equipamentos e métodos similares. Os ensinamentos do professor foram essenciais, não apenas pela presença forte da prática na matéria, mas também o fato de podermos ser guiados pelo exemplo, vendo a dedicação e os métodos utilizados pelo professor e aplicando ele no nosso contexto e projeto.

### Relato Individual — Guilherme
> Tendo em vista que eu já possuía um conhecimento básico de Arduino, não foi muito difícil adaptar-me a UC. Tive dificuldades quando houve momentos em que se fazia necessário o uso de certas ferramentas (como o osciloscópio), mas foram pequenas coisas que não afetaram a prática em si. Infelizmente, não consegui dedicar ao projeto final da disciplina o tempo que gostaria, devido à falta de disponibilidade e à dependência dos poucos dias fixos de aula ao longo das semanas. A minha parte favorita foi a produção da PCI, já que foi algo que nunca tinha feito, e foi uma pena não ter funcionado durante o dia da apresentação final. Apesar disso, a experiência foi muito válida e certamente serviu como incentivo para explorar ainda mais esse tipo de projeto. É algo que pretendo levar para meus próximos trabalhos no meio Maker e de eletrônica em geral.
