#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include "DHT.h"

// --- CONFIGURAÇÕES DE REDE E SERVIDOR NODE.JS ---
const char* ssid = "SENAI-DEV2";
const char* password = "desenvolvimento";
// Substitua pelo endereço ngrok ou IP da rede local onde o Node.js está rodando
const char* SERVER_URL = "http://192.168.0.101:3000/api/telemetria";

// --- DEFINIÇÃO DE PINOS ---
#define PIN_BOTOEIRA   14
#define PIN_SENSOR_PTA 27
#define PIN_DHT        15
#define PIN_RELE       26
#define PIN_LED_ALARM  25
#define PIN_BUZZER     33

#define DHTTYPE DHT22
DHT dht(PIN_DHT, DHTTYPE);

// --- VARIÁVEIS DE CONTROLE ---
bool modoArmado = true;          // true = Trancado/Armado (Fora de aula) | false = Liberado (Em aula)
bool fechaduraDestravada = false;
unsigned long tempoDestravamento = 0;
const unsigned long DURACAO_RELE = 5000; // 5 segundos destravado

bool portaAberta = false;
bool portaAbertaAnterior = false;
unsigned long tempoPortaAbriu = 0;
const unsigned long LIMITE_PORTA_ABERTA = 15000; // 15 segundos de tolerância antes de alarme

bool alarmeAtivo = false;
bool alarmeAtivoAnterior = false;
bool modoArmadoAnterior = true;
String motivoAlarme = "Nenhum";

bool wifiConectadoAnterior = false;
int estadoServidorAnterior = -1; // -1 = inicial, 0 = falha, 1 = conectado
float ultimaTempLog = -999.0;
float ultimaUmidLog = -999.0;

unsigned long ultimoEnvioTelemetria = 0;
unsigned long ultimaTentativaWifi = 0;

// --- PROTÓTIPOS DAS FUNÇÕES ---
void acionarFechadura(String origem);
void trancarEArmar(String origem);
void enviarTelemetria(String eventoLog);

void setup() {
  Serial.begin(115200);

  pinMode(PIN_BOTOEIRA, INPUT_PULLUP);
  pinMode(PIN_SENSOR_PTA, INPUT_PULLUP); // LOW = Fechada, HIGH = Aberta
  pinMode(PIN_RELE, OUTPUT);
  pinMode(PIN_LED_ALARM, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);

  digitalWrite(PIN_RELE, LOW);
  digitalWrite(PIN_LED_ALARM, LOW);
  noTone(PIN_BUZZER);

  dht.begin();

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  unsigned long inicioConexao = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - inicioConexao < 10000)) {
    delay(250);
  }

  if (WiFi.status() == WL_CONNECTED) {
    wifiConectadoAnterior = true;
    Serial.println("[REDE] Conectado ao Wi-Fi | IP: " + WiFi.localIP().toString());
  } else {
    wifiConectadoAnterior = false;
    Serial.println("[REDE] Falha ao conectar ao Wi-Fi.");
  }
}

void acionarFechadura(String origem) {
  if (!fechaduraDestravada) {
    Serial.println("[COMPONENTE] Rele/Fechadura: DESTRAVADA (" + origem + ")");
  }
  fechaduraDestravada = true;
  tempoDestravamento = millis();
  digitalWrite(PIN_RELE, HIGH);

  alarmeAtivo = false;
  motivoAlarme = "Nenhum";

  enviarTelemetria("ABERTURA_AUTORIZADA: " + origem);
}

void trancarEArmar(String origem) {
  bool estavaDestravada = fechaduraDestravada;
  fechaduraDestravada = false;
  alarmeAtivo = false;
  motivoAlarme = "Nenhum";
  modoArmado = true;
  digitalWrite(PIN_RELE, LOW);
  digitalWrite(PIN_LED_ALARM, LOW);
  noTone(PIN_BUZZER);
  if (estavaDestravada) {
    Serial.println("[COMPONENTE] Rele/Fechadura: TRANCADA (" + origem + ")");
  }
}

void loop() {
  unsigned long agora = millis();
  bool wifiConectado = (WiFi.status() == WL_CONNECTED);

  // 0. RECONEXÃO AUTOMÁTICA DE WI-FI SEM TRAVAR A BORDA
  if (wifiConectado != wifiConectadoAnterior) {
    wifiConectadoAnterior = wifiConectado;
    if (wifiConectado) {
      Serial.println("[REDE] Wi-Fi reconectado | IP: " + WiFi.localIP().toString());
    } else {
      Serial.println("[REDE] Wi-Fi desconectado.");
      estadoServidorAnterior = -1;
    }
  }
  if (!wifiConectado && (agora - ultimaTentativaWifi >= 5000)) {
    ultimaTentativaWifi = agora;
    WiFi.disconnect();
    WiFi.reconnect();
  }

  // 1. LEITURA DA BOTOEIRA INTERNA DE SAÍDA
  if (digitalRead(PIN_BOTOEIRA) == LOW) {
    if (!fechaduraDestravada) {
      acionarFechadura("Botoeira Interna");
    }
    delay(200);
  }

  // 2. CONTROLE DE TEMPO DO RELÉ (5 SEGUNDOS)
  if (fechaduraDestravada && (agora - tempoDestravamento >= DURACAO_RELE)) {
    fechaduraDestravada = false;
    digitalWrite(PIN_RELE, LOW);
    Serial.println("[COMPONENTE] Rele/Fechadura: TRANCADA (5s expirados)");
    enviarTelemetria("PORTA_TRANCADA_AUTO");
  }

  // 3. LEITURA DO SENSOR DE PORTA (HIGH = Aberta, LOW = Fechada)
  portaAberta = (digitalRead(PIN_SENSOR_PTA) == HIGH);

  // Transição: Fechada -> Aberta
  if (portaAberta && !portaAbertaAnterior) {
    tempoPortaAbriu = agora;
    Serial.println("[COMPONENTE] Sensor Porta: ABERTA");

    if (modoArmado && !fechaduraDestravada) {
      alarmeAtivo = true;
      motivoAlarme = "INTRUSAO DETECTADA (Porta aberta em modo Armado!)";
      enviarTelemetria("INTRUSAO");
    }
  }

  // Transição: Aberta -> Fechada
  if (!portaAberta && portaAbertaAnterior) {
    Serial.println("[COMPONENTE] Sensor Porta: FECHADA");
    if (motivoAlarme.startsWith("PORTA ESQUECIDA")) {
      alarmeAtivo = false;
      motivoAlarme = "Nenhum";
    }
  }
  portaAbertaAnterior = portaAberta;

  // Porta mantida aberta além do tempo limite (15s)
  if (portaAberta && (agora - tempoPortaAbriu >= LIMITE_PORTA_ABERTA) && !alarmeAtivo) {
    alarmeAtivo = true;
    motivoAlarme = "PORTA ESQUECIDA ABERTA (> 15s)";
    enviarTelemetria("PORTA_ABERTA_TEMPO");
  }

  // 4. ATUAÇÃO DO ALARME SONORO E VISUAL
  if (alarmeAtivo != alarmeAtivoAnterior) {
    alarmeAtivoAnterior = alarmeAtivo;
    if (alarmeAtivo) {
      Serial.println("[COMPONENTE] LED/Buzzer Alarme: ATIVO (" + motivoAlarme + ")");
    } else {
      Serial.println("[COMPONENTE] LED/Buzzer Alarme: DESATIVADO");
    }
  }

  if (alarmeAtivo) {
    bool pulso = (agora / 300) % 2 == 0;
    digitalWrite(PIN_LED_ALARM, pulso ? HIGH : LOW);
    if (pulso) {
      tone(PIN_BUZZER, 1000);
    } else {
      noTone(PIN_BUZZER);
    }
  } else {
    digitalWrite(PIN_LED_ALARM, LOW);
    noTone(PIN_BUZZER);
  }

  // Log de alteração do modo armado
  if (modoArmado != modoArmadoAnterior) {
    modoArmadoAnterior = modoArmado;
    Serial.println(String("[COMPONENTE] Modo Sistema: ") + (modoArmado ? "ARMADO" : "DESARMADO"));
  }

  // 5. SINCRONIZAÇÃO COM O SERVIDOR A CADA 2 SEGUNDOS
  if (agora - ultimoEnvioTelemetria >= 2000) {
    ultimoEnvioTelemetria = agora;
    enviarTelemetria("MONITORAMENTO_ROTINA");
  }
}

void enviarTelemetria(String eventoLog) {
  if (WiFi.status() != WL_CONNECTED) {
    return;
  }

  float tempLida = dht.readTemperature();
  float umidLida = dht.readHumidity();
  if (!isnan(tempLida) && !isnan(umidLida)) {
    if (fabs(tempLida - ultimaTempLog) >= 0.5 || fabs(umidLida - ultimaUmidLog) >= 2.0) {
      ultimaTempLog = tempLida;
      ultimaUmidLog = umidLida;
      Serial.printf("[COMPONENTE] DHT22: %.1f C | %.1f %%\n", tempLida, umidLida);
    }
  }
  float temp = isnan(tempLida) ? 24.5 : tempLida;
  float umid = isnan(umidLida) ? 55.0 : umidLida;

  String semaforo = "NORMAL";
  int codigoEstado = 0; // 0 = Trancada | 1 = Aberta/Destravada | 2 = Alarme/Violacao
  if (alarmeAtivo) {
    semaforo = "CRITICO";
    codigoEstado = 2;
  } else if (fechaduraDestravada || portaAberta) {
    semaforo = "ATENCAO";
    codigoEstado = 1;
  } else if (temp > 28.0) {
    semaforo = "ATENCAO";
  }

  WiFiClient client;
  HTTPClient http;
  http.setTimeout(2000);
  if (!http.begin(client, SERVER_URL)) {
    if (estadoServidorAnterior != 0) {
      estadoServidorAnterior = 0;
      Serial.println("[SERVIDOR] URL invalida.");
    }
    return;
  }
  http.addHeader("Content-Type", "application/json");

  JsonDocument doc;
  String ipLocal = WiFi.localIP().toString();
  String macAddr = WiFi.macAddress();

  doc["grupo_id"] = "grupo_03";
  doc["nome_subsistema"] = "Controle_Acesso_Porta";
  doc["ip"] = ipLocal;
  doc["ip_local"] = ipLocal;
  doc["mac"] = macAddr;
  doc["mac_address"] = macAddr;
  doc["firmware_versao"] = "v1.0-LAN";
  doc["temperatura"] = temp;
  doc["umidade"] = umid;
  doc["humidade"] = umid;
  doc["variavel_principal_nome"] = "Estado_Porta_Codigo";
  doc["variavel_principal_valor"] = codigoEstado;
  doc["rele_ativo"] = fechaduraDestravada;
  doc["fechaduraDestravada"] = fechaduraDestravada;
  doc["status_alerta"] = semaforo;
  doc["alerta_critico"] = alarmeAtivo;
  doc["evento_auditoria"] = eventoLog;
  doc["portaAberta"] = portaAberta;
  doc["alarmeAtivo"] = alarmeAtivo;
  doc["motivoAlarme"] = motivoAlarme;
  doc["modoArmado"] = modoArmado;
  doc["modo_armado"] = modoArmado;

  String payload;
  serializeJson(doc, payload);
  int httpCode = http.POST(payload);

  if (httpCode == 200 || httpCode == 201) {
    if (estadoServidorAnterior != 1) {
      estadoServidorAnterior = 1;
      Serial.printf("[SERVIDOR] Conectado em %s (HTTP %d)\n", SERVER_URL, httpCode);
    }

    String resposta = http.getString();
    JsonDocument resDoc;
    DeserializationError err = deserializeJson(resDoc, resposta);
    if (!err) {
      String cmd = resDoc["comando"] | "";
      if (cmd == "LIGAR") {
        if (!fechaduraDestravada) acionarFechadura("Dashboard Web");
      } else if (cmd == "PARAR") {
        trancarEArmar("Comando Remoto / G7");
      } else if (cmd == "ARMAR") {
        modoArmado = true;
      } else if (cmd == "DESARMAR") {
        modoArmado = false;
        alarmeAtivo = false;
        motivoAlarme = "Nenhum";
      } else if (cmd == "SILENCIAR") {
        alarmeAtivo = false;
        motivoAlarme = "Nenhum";
      }

      if (!resDoc["modo_armado"].isNull()) {
        modoArmado = resDoc["modo_armado"].as<bool>();
      } else if (!resDoc["modoArmado"].isNull()) {
        modoArmado = resDoc["modoArmado"].as<bool>();
      }
      if ((resDoc["comandoLiberar"] | false) && !fechaduraDestravada) {
        acionarFechadura("Dashboard Remoto");
      }
      if (resDoc["comandoSilenciar"] | false) {
        alarmeAtivo = false;
        motivoAlarme = "Nenhum";
      }
    }
  } else {
    if (estadoServidorAnterior != 0) {
      estadoServidorAnterior = 0;
      if (httpCode <= 0) {
        Serial.printf("[SERVIDOR] Falha na conexao com %s: %s (%d)\n",
                      SERVER_URL, http.errorToString(httpCode).c_str(), httpCode);
      } else {
        Serial.printf("[SERVIDOR] Erro HTTP em %s: %d\n", SERVER_URL, httpCode);
      }
    }
  }
  http.end();
}