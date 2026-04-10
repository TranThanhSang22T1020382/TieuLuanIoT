#include <WiFi.h>
#include <PubSubClient.h>
#include <DHT.h>
#include <LiquidCrystal_I2C.h>
#include <ArduinoJson.h>

// ================= WIFI =================
const char* WIFI_SSID = "Wokwi-GUEST";
const char* WIFI_PASS = "";

// ================= MQTT =================
const char* MQTT_SERVER = "broker.hivemq.com";
const int   MQTT_PORT   = 1883;

const char* TOPIC_ENV = "iot/chan-nuoi/env";
const char* TOPIC_CMD = "iot/chan-nuoi/cmd";

// ================= PIN =================
#define DHTPIN    4
#define DHTTYPE   DHT22
#define MQ2_PIN   34
#define FAN_PIN   18   // LED tượng trưng quạt

DHT dht(DHTPIN, DHTTYPE);
LiquidCrystal_I2C lcd(0x27, 16, 2);

WiFiClient espClient;
PubSubClient mqttClient(espClient);

// ================= NGƯỠNG =================
const float TEMP_THRESHOLD = 30.0;
const float HUM_THRESHOLD  = 80.0;
const int   GAS_THRESHOLD  = 60;

// ================= TIME =================
unsigned long lastSensorReadMs = 0;
unsigned long lastPublishMs    = 0;
unsigned long lastLcdMs        = 0;
unsigned long modeMsgUntilMs   = 0;
unsigned long lastReconnectTry = 0;

const unsigned long SENSOR_INTERVAL_MS  = 2000;
const unsigned long PUBLISH_INTERVAL_MS = 3000;
const unsigned long LCD_INTERVAL_MS     = 800;

// ================= STATE =================
bool autoMode = true;
bool manualFanCmd = false;
bool fanState = false;

float temperature = 0.0;
float humidity = 0.0;
int gasRaw = 0;
int gasPercent = 0;

bool dhtOk = false;
int mq2Baseline = 0;

// để node-red biết khi nào vừa phát sinh cảnh báo mới
bool dangerNow = false;
bool dangerPrev = false;
bool alertEdge = false;

// ================= HELPER =================
String modeName() {
  return autoMode ? "AUTO" : "THU CONG";
}

bool isDanger() {
  return (temperature > TEMP_THRESHOLD ||
          humidity > HUM_THRESHOLD ||
          gasPercent > GAS_THRESHOLD);
}

void applyFanLogic() {
  if (autoMode) {
    // AUTO → theo sensor
    fanState = isDanger();
  } else {
    // MANUAL → theo nút
    fanState = manualFanCmd;
  }

  digitalWrite(FAN_PIN, fanState ? HIGH : LOW);
}

void showModeMessage() {
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("CHUYEN CHE DO");
  lcd.setCursor(0, 1);
  lcd.print(autoMode ? "AUTO" : "THU CONG");
  modeMsgUntilMs = millis() + 3000;
}

void connectWiFi() {
  Serial.print("Dang ket noi WiFi");
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }

  Serial.println();
  Serial.print("WiFi OK - IP: ");
  Serial.println(WiFi.localIP());
}

void mqttCallback(char* topic, byte* payload, unsigned int length) {
  String msg;
  for (unsigned int i = 0; i < length; i++) {
    msg += (char)payload[i];
  }

  Serial.println("===== NHAN LENH MQTT =====");
  Serial.print("Topic: ");
  Serial.println(topic);
  Serial.print("Payload: ");
  Serial.println(msg);

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, msg);
  if (err) {
    Serial.print("Loi parse JSON: ");
    Serial.println(err.c_str());
    return;
  }

  bool oldMode = autoMode;

  if (doc.containsKey("auto")) {
    autoMode = doc["auto"].as<bool>();
  }

  // ===== NHẬN LỆNH FAN =====
if (doc.containsKey("fan")) {
  manualFanCmd = doc["fan"].as<bool>();

  Serial.print("Lenh FAN tu Node-RED: ");
  Serial.println(manualFanCmd ? "BAT" : "TAT");

  // nếu đang manual thì áp dụng ngay
  if (!autoMode) {
    fanState = manualFanCmd;
    digitalWrite(FAN_PIN, fanState ? HIGH : LOW);
  }
}

  if (oldMode != autoMode) {
    Serial.print("Da chuyen che do -> ");
    Serial.println(modeName());
    showModeMessage();
  }

  applyFanLogic();
}

void connectMQTT() {
  if (mqttClient.connected()) return;

  String clientId = "ESP32-IOT-" + String((uint32_t)ESP.getEfuseMac(), HEX);

  Serial.print("Dang ket noi MQTT...");
  if (mqttClient.connect(clientId.c_str())) {
    Serial.println(" OK");
    mqttClient.subscribe(TOPIC_CMD);
    Serial.print("Subscribe: ");
    Serial.println(TOPIC_CMD);
  } else {
    Serial.print(" THAT BAI, state=");
    Serial.println(mqttClient.state());
  }
}

int readMQ2RawAveraged() {
  const int samples = 20;
  long total = 0;

  for (int i = 0; i < samples; i++) {
    total += analogRead(MQ2_PIN);
    delay(5);
  }

  return total / samples;
}

void calibrateMQ2() {
  Serial.println("Dang hieu chuan MQ-2...");
  long total = 0;
  const int samples = 60;

  for (int i = 0; i < samples; i++) {
    total += analogRead(MQ2_PIN);
    delay(20);
  }

  mq2Baseline = total / samples;
  Serial.print("MQ-2 baseline = ");
  Serial.println(mq2Baseline);
}

int gasToPercent(int raw) {
  int delta = raw - mq2Baseline;
  if (delta < 0) delta = 0;

  int percent = map(delta, 0, 500, 0, 100);
  percent = constrain(percent, 0, 100);
  return percent;
}

void readSensors() {
  float t = dht.readTemperature();
  float h = dht.readHumidity();

  if (isnan(t) || isnan(h)) {
    dhtOk = false;
  } else {
    dhtOk = true;
    temperature = t;
    humidity = h;
  }

  gasRaw = readMQ2RawAveraged();
  gasPercent = gasToPercent(gasRaw);

  dangerPrev = dangerNow;
  dangerNow = isDanger();
  alertEdge = (!dangerPrev && dangerNow); // chỉ true khi vừa mới vượt ngưỡng

  applyFanLogic();
}

void printTerminal() {
  Serial.println("========== DU LIEU HE THONG ==========");
  Serial.print("Che do       : ");
  Serial.println(modeName());

  if (dhtOk) {
    Serial.print("Nhiet do     : ");
    Serial.print(temperature, 1);
    Serial.println(" C");

    Serial.print("Do am        : ");
    Serial.print(humidity, 1);
    Serial.println(" %");
  } else {
    Serial.println("DHT22        : Loi doc DHT22");
  }

  Serial.print("MQ2 raw      : ");
  Serial.println(gasRaw);

  Serial.print("Gas (%)      : ");
  Serial.println(gasPercent);

  Serial.print("Den/Quat     : ");
  Serial.println(fanState ? "BAT" : "TAT");

  Serial.print("Canh bao     : ");
  Serial.println(dangerNow ? "NGUY HIEM" : "AN TOAN");

  Serial.print("Canh bao moi : ");
  Serial.println(alertEdge ? "CO" : "KHONG");

  Serial.println("=====================================");
}

void updateLCD() {
  if (millis() < modeMsgUntilMs) return;

  lcd.clear();

  if (!dhtOk) {
    lcd.setCursor(0, 0);
    lcd.print("Loi doc DHT22");
    lcd.setCursor(0, 1);
    lcd.print("Gas:");
    lcd.print(gasPercent);
    lcd.print("% ");
    lcd.print(fanState ? "ON" : "OFF");
    return;
  }

  lcd.setCursor(0, 0);
  lcd.print("T:");
  lcd.print(temperature, 1);
  lcd.print("C H:");
  lcd.print(humidity, 0);
  lcd.print("%");

  lcd.setCursor(0, 1);
  lcd.print("G:");
  lcd.print(gasPercent);
  lcd.print("% ");
  lcd.print(autoMode ? "A" : "M");
  lcd.print(" ");
  lcd.print(fanState ? "ON" : "OFF");
}

void publishData() {
  JsonDocument doc;


  doc["temperature"] = dhtOk ? round(temperature * 10.0) / 10.0 : 0;
  doc["humidity"]    = dhtOk ? round(humidity * 10.0) / 10.0 : 0;
  doc["gas"]         = gasPercent;
  doc["gasRaw"]      = gasRaw;
  doc["fan"]         = fanState;
  doc["auto"]        = autoMode;
  doc["danger"]      = dangerNow;
  doc["alertEdge"]   = alertEdge;   // Node-RED dùng cờ này để chỉ gửi cảnh báo khi mới phát sinh

  if (dangerNow) {
    String alertMsg = "CANH BAO: ";
    bool first = true;

    if (temperature > TEMP_THRESHOLD) {
      alertMsg += "Nhiet do cao";
      first = false;
    }

    if (humidity > HUM_THRESHOLD) {
      if (!first) alertMsg += " | ";
      alertMsg += "Do am cao";
      first = false;
    }

    if (gasPercent > GAS_THRESHOLD) {
      if (!first) alertMsg += " | ";
      alertMsg += "Gas cao";
    }

    doc["alertText"] = alertMsg;
  } else {
    doc["alertText"] = "Moi truong an toan";
  }

  char payload[320];
  serializeJson(doc, payload);

  bool ok = mqttClient.publish(TOPIC_ENV, payload, true);

  Serial.print("Publish MQTT: ");
  Serial.println(ok ? "OK" : "THAT BAI");
  Serial.print("Payload: ");
  Serial.println(payload);

  // reset cờ sau khi publish để lần sau chỉ bật lại khi có cạnh mới
  alertEdge = false;
}

void setup() {
  Serial.begin(115200);
  delay(500);

  Serial.println("\n===== HE THONG BAT DAU =====");

  pinMode(FAN_PIN, OUTPUT);
  digitalWrite(FAN_PIN, LOW);

  analogReadResolution(12);
  analogSetPinAttenuation(MQ2_PIN, ADC_11db);

  dht.begin();

  lcd.init();
  lcd.backlight();
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("HE THONG IOT");
  lcd.setCursor(0, 1);
  lcd.print("DANG KHOI DONG");

  connectWiFi();

  mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);

  calibrateMQ2();
  showModeMessage();
}

void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    connectWiFi();
  }

  if (!mqttClient.connected()) {
    unsigned long now = millis();
    if (now - lastReconnectTry > 2000) {
      lastReconnectTry = now;
      connectMQTT();
    }
  } else {
    mqttClient.loop();
  }

  unsigned long now = millis();

  if (now - lastSensorReadMs >= SENSOR_INTERVAL_MS) {
    lastSensorReadMs = now;
    readSensors();
  }

  if (now - lastPublishMs >= PUBLISH_INTERVAL_MS) {
    lastPublishMs = now;
    publishData();
    printTerminal();
  }

  if (now - lastLcdMs >= LCD_INTERVAL_MS) {
    lastLcdMs = now;
    updateLCD();
  }
}