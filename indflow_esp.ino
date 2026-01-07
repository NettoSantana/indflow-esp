#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>

Preferences prefs;

// =====================================================
// WIFI — LISTA DE REDES (PROTÓTIPO)
// =====================================================
struct WifiCred {
  const char* ssid;
  const char* pass;
};

WifiCred redes[] = {
  {"Netto Santana", "12345678"},
  {"JPCLIM", "jpclim2020"}
};

const int TOTAL_REDES = sizeof(redes) / sizeof(redes[0]);
int wifiIndexAtual = 0;

unsigned long wifiStartAttempt = 0;
const unsigned long WIFI_TIMEOUT_MS = 8000;

// =====================================================
// ENDPOINTS (PROD + DEV)
// =====================================================
String endpointProdProducao   = "https://web-production-a1350.up.railway.app/machine/update";
String endpointProdUtilidades = "https://web-production-a1350.up.railway.app/utilidades/update";

String endpointDevProducao    = "https://dev-indflow-production.up.railway.app/machine/update";
String endpointDevUtilidades  = "https://dev-indflow-production.up.railway.app/utilidades/update";

// =====================================================
// PINOS PRODUÇÃO
// =====================================================
const int PIN_STATUS = 15;
const int PIN_PULSO  = 18;

// =====================================================
// PINOS UTILIDADES
// =====================================================
const int GERADOR_LIGADO = 4;
const int GERADOR_FALHA  = 5;
const int COMP_LIGADO   = 19;
const int COMP_FALHA    = 21;

// =====================================================
// VARIÁVEIS PRODUÇÃO
// =====================================================
String machine_id   = "maquina01";
String machine_name = "MAQUINA 01";

volatile unsigned long producao_turno = 0;
volatile bool mudou_estado = false;

bool status_auto = false;

// =====================================================
// PRESENÇA
// =====================================================
bool sensor_presente = false;
unsigned long lastStateChangeMs = 0;
const unsigned long STABLE_MS = 30;

// =====================================================
// TEMPO ENTRE CICLOS (DEBUG)
// =====================================================
unsigned long lastCycleTime = 0;
unsigned long totalCycleTime = 0;
unsigned long cycleSamples  = 0;

// =====================================================
// ENVIO (AGORA 5s)
// =====================================================
unsigned long lastSendMs = 0;
const unsigned long SEND_INTERVAL_MS = 5000; // 5 segundos

// =====================================================
// UTILIDADES
// =====================================================
struct Utilidade {
  const char* id;
  int ligado;
  int falha;
  int last_ligado;
  int last_falha;
  bool pendente;
};

Utilidade gerador    = {"util_ger01", 0, 0, -1, -1, false};
Utilidade compressor = {"util_comp01", 0, 0, -1, -1, false};

// =====================================================
// ISR
// =====================================================
void IRAM_ATTR isrMudou() {
  mudou_estado = true;
}

// =====================================================
// WIFI — CONEXÃO MULTI-REDE
// =====================================================
void connectWiFi() {

  if (WiFi.status() == WL_CONNECTED) return;

  if (wifiStartAttempt == 0) {
    WiFi.begin(redes[wifiIndexAtual].ssid, redes[wifiIndexAtual].pass);
    wifiStartAttempt = millis();
    return;
  }

  if (millis() - wifiStartAttempt > WIFI_TIMEOUT_MS) {
    WiFi.disconnect();
    wifiIndexAtual = (wifiIndexAtual + 1) % TOTAL_REDES;
    wifiStartAttempt = 0;
  }
}

// =====================================================
// FLASH
// =====================================================
void salvarFlash(unsigned long valor) {
  prefs.putULong("producao", valor);
}

// =====================================================
// HTTP HELPERS
// =====================================================
bool postJson(const String& url, const String& payload) {
  if (WiFi.status() != WL_CONNECTED) return false;

  HTTPClient http;
  http.setTimeout(1200);
  http.begin(url);
  http.addHeader("Content-Type", "application/json");

  int code = http.POST(payload);
  http.end();

  return (code >= 200 && code < 300);
}

// =====================================================
// ENVIO — PRODUÇÃO (PROD + DEV)
// =====================================================
void enviarProducao(unsigned long valor) {
  if (WiFi.status() != WL_CONNECTED) return;

  StaticJsonDocument<256> json;
  json["machine_id"]     = machine_id;
  json["nome"]           = machine_name;
  json["status"]         = status_auto ? "AUTO" : "MANUAL";
  json["producao_turno"] = valor;
  json["tempo_medio_ms"] = (cycleSamples > 0) ? (totalCycleTime / cycleSamples) : 0;

  String payload;
  serializeJson(json, payload);

  bool okProd = postJson(endpointProdProducao, payload);
  bool okDev  = postJson(endpointDevProducao,  payload);

  if (okProd || okDev) {
    lastSendMs = millis();
    Serial.println("→ Produção enviada (5s) [PROD+DEV]");
  } else {
    Serial.println("→ ERRO: produção falhou em PROD e DEV");
  }
}

// =====================================================
// ENVIO — UTILIDADES (PROD + DEV)
// =====================================================
void enviarUtilidade(Utilidade &u) {
  if (!u.pendente) return;
  if (WiFi.status() != WL_CONNECTED) return;

  StaticJsonDocument<200> json;
  json["machine_id"] = u.id;
  json["ligado"]     = u.ligado;
  json["falha"]      = u.falha;

  String payload;
  serializeJson(json, payload);

  bool okProd = postJson(endpointProdUtilidades, payload);
  bool okDev  = postJson(endpointDevUtilidades,  payload);

  // só limpa pendente se pelo menos 1 foi OK
  if (okProd || okDev) {
    u.last_ligado = u.ligado;
    u.last_falha  = u.falha;
    u.pendente    = false;
  }
}

// =====================================================
// TASK CONTAGEM — CORE 1
// =====================================================
void taskContagem(void* pv) {

  for (;;) {

    status_auto = (digitalRead(PIN_STATUS) == LOW);

    if (mudou_estado) {
      mudou_estado = false;
      lastStateChangeMs = millis();
    }

    if (millis() - lastStateChangeMs >= STABLE_MS) {

      bool leitura_atual = (digitalRead(PIN_PULSO) == LOW);

      if (leitura_atual != sensor_presente) {
        bool antes = sensor_presente;
        sensor_presente = leitura_atual;

        if (antes && !sensor_presente && status_auto) {

          producao_turno++;
          salvarFlash(producao_turno);

          unsigned long agora = millis();

          if (lastCycleTime > 0) {
            unsigned long delta = agora - lastCycleTime;
            totalCycleTime += delta;
            cycleSamples++;

            Serial.printf(
              "Peça: %lu | Δt: %lu ms | Média: %lu ms\n",
              producao_turno,
              delta,
              totalCycleTime / cycleSamples
            );
          } else {
            Serial.printf("Peça: %lu | primeira contagem\n", producao_turno);
          }

          lastCycleTime = agora;
        }
      }
    }

    // UTILIDADES
    int gL = (digitalRead(GERADOR_LIGADO) == LOW);
    int gF = (digitalRead(GERADOR_FALHA)  == LOW);

    if (gL != gerador.last_ligado || gF != gerador.last_falha) {
      gerador.ligado = gL;
      gerador.falha  = gF;
      gerador.pendente = true;
    }

    int cL = (digitalRead(COMP_LIGADO) == LOW);
    int cF = (digitalRead(COMP_FALHA)  == LOW);

    if (cL != compressor.last_ligado || cF != compressor.last_falha) {
      compressor.ligado = cL;
      compressor.falha  = cF;
      compressor.pendente = true;
    }

    vTaskDelay(1);
  }
}

// =====================================================
// TASK ENVIO — CORE 0
// =====================================================
void taskEnvio(void* pv) {

  for (;;) {

    connectWiFi();

    if (millis() - lastSendMs >= SEND_INTERVAL_MS) {
      enviarProducao(producao_turno);
      enviarUtilidade(gerador);
      enviarUtilidade(compressor);
    }

    vTaskDelay(100 / portTICK_PERIOD_MS);
  }
}

// =====================================================
// SETUP
// =====================================================
void setup() {
  Serial.begin(115200);

  pinMode(PIN_STATUS, INPUT_PULLUP);
  pinMode(PIN_PULSO,  INPUT_PULLUP);

  pinMode(GERADOR_LIGADO, INPUT_PULLUP);
  pinMode(GERADOR_FALHA,  INPUT_PULLUP);
  pinMode(COMP_LIGADO,    INPUT_PULLUP);
  pinMode(COMP_FALHA,     INPUT_PULLUP);

  attachInterrupt(digitalPinToInterrupt(PIN_PULSO), isrMudou, CHANGE);

  prefs.begin("indflow", false);
  producao_turno = prefs.getULong("producao", 0);

  WiFi.mode(WIFI_STA);

  sensor_presente = (digitalRead(PIN_PULSO) == LOW);
  lastStateChangeMs = millis();

  xTaskCreatePinnedToCore(taskContagem, "taskContagem", 8192, NULL, 2, NULL, 1);
  xTaskCreatePinnedToCore(taskEnvio,    "taskEnvio",    8192, NULL, 1, NULL, 0);

  Serial.println("IndFlow iniciado — envio fixo a cada 5s (PROD + DEV)");
}

void loop() {
  vTaskDelay(portMAX_DELAY);
}
