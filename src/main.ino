
#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Keypad.h>
#include <SPI.h>
#include <SD.h>
#include <WiFi.h>
#include <PubSubClient.h>

// ==================================================
// Wi-Fi AND MQTT SETTINGS
// ==================================================

const char* WIFI_SSID = "Wokwi-GUEST";
const char* WIFI_PASSWORD = "";

const char* MQTT_SERVER = "broker.emqx.io";
const int MQTT_PORT = 1883;
const char* MQTT_TOPIC = "bit/suggestlink/messages";

WiFiClient espClient;
PubSubClient mqttClient(espClient);

unsigned long lastMqttAttempt = 0;
const unsigned long MQTT_RETRY_INTERVAL = 3000;

// Offline message queue
bool mqttWasConnected = false;
bool sendingPendingMessages = false;

String createPayload();

// ==================================================
// 1. LCD
// ==================================================

LiquidCrystal_I2C lcd(0x27, 20, 4);

// ==================================================
// 2. MICRO SD CARD
// ==================================================

#define SD_CS   5
#define SD_SCK  12
#define SD_MISO 35
#define SD_MOSI 15

bool sdReady = false;
uint32_t suggestionID = 1;

// ==================================================
// 3. COMPONENT PINS
// ==================================================

#define MIC_PIN 34

#define LED_PIN 2
#define BUZZER_PIN 32

#define BTN_COMPLAINT 16
#define BTN_suggestion 17
#define BTN_OTHER 4
#define BTN_SEND 23

// ==================================================
// 4. KEYPAD
// ==================================================

const byte ROWS = 4;
const byte COLS = 4;

char keys[ROWS][COLS] = {
  {'1', '2', '3', 'A'},
  {'4', '5', '6', 'B'},
  {'7', '8', '9', 'C'},
  {'*', '0', '#', 'D'}
};

byte rowPins[ROWS] = {13, 14, 18, 19};
byte colPins[COLS] = {25, 26, 27, 33};

Keypad keypad = Keypad(
  makeKeymap(keys),
  rowPins,
  colPins,
  ROWS,
  COLS
);

// ==================================================
// 5. SUGGESTION DATA
// ==================================================

String category = "";
String draft = "";

bool numberMode = false;

bool recording = false;
bool hasRecording = false;

bool deleteConfirm = false;
bool homeConfirm = false;

unsigned long confirmTimer = 0;

// ==================================================
// 6. MULTI-TAP TEXT INPUT
// ==================================================

const char* keyMap[10] = {
  " 0",
  ".,?!1",
  "ABC2",
  "DEF3",
  "GHI4",
  "JKL5",
  "MNO6",
  "PQRS7",
  "TUV8",
  "WXYZ9"
};

bool tapPending = false;

char pendingKey = 0;
char pendingChar = 0;

int pendingIndex = 0;

unsigned long lastTap = 0;

const unsigned long TAP_DELAY = 900;

// ==================================================
// 7. RECORDING BUFFER
// ==================================================

const int MAX_SAMPLES = 3000;

uint16_t audioSamples[MAX_SAMPLES];

int sampleCount = 0;

unsigned long lastSample = 0;

const unsigned long SAMPLE_INTERVAL = 10;

// ==================================================
// 8. STAR KEY
// ==================================================

unsigned long starPressedAt = 0;

bool starLongHandled = false;

const unsigned long LONG_PRESS_TIME = 1500;

// ==================================================
// 9. PHYSICAL BUTTON DEBOUNCE
// ==================================================

struct Button {
  int pin;
  bool lastReading;
  bool stableState;
  unsigned long lastChange;
};

Button complaintBtn = {16, HIGH, HIGH, 0};
Button suggestionBtn = {17, HIGH, HIGH, 0};
Button otherBtn = {4, HIGH, HIGH, 0};
Button sendBtn = {23, HIGH, HIGH, 0};

bool buttonPressed(Button &button) {

  bool reading = digitalRead(button.pin);

  if (reading != button.lastReading) {
    button.lastReading = reading;
    button.lastChange = millis();
  }

  if (millis() - button.lastChange >= 40) {

    if (reading != button.stableState) {

      button.stableState = reading;

      if (button.stableState == LOW) {
        return true;
      }
    }
  }

  return false;
}

// ==================================================
// 10. BUZZER
// ==================================================

void beep(int frequency = 2000, int duration = 60) {

  unsigned long cycles =
      (unsigned long)frequency * duration / 1000;

  int halfPeriod = 500000 / frequency;

  for (unsigned long i = 0; i < cycles; i++) {

    digitalWrite(BUZZER_PIN, HIGH);
    delayMicroseconds(halfPeriod);

    digitalWrite(BUZZER_PIN, LOW);
    delayMicroseconds(halfPeriod);
  }
}

// ==================================================
// 11. LCD DISPLAY
// ==================================================

void showScreen(
  String line0,
  String line1 = "",
  String line2 = "",
  String line3 = ""
) {

  String lines[4] = {
    line0, line1, line2, line3
  };

  for (int i = 0; i < 4; i++) {

    while (lines[i].length() < 20) {
      lines[i] += " ";
    }

    lcd.setCursor(0, i);
    lcd.print(lines[i].substring(0, 20));
  }
}

// ==================================================
// 12. HOME SCREEN
// ==================================================

void showHome() {

  showScreen(
    "   BiT SUGGESTLINK",
    "Select category:",
    "Complaint|suggestion",
    "other"
  );
}

// ==================================================
// 13. TEXT DISPLAY
// ==================================================

void showCompose() {

  String mode = numberMode ? "[123]" : "[ABC]";

  String line0 = category + " " + mode;

  String visibleText = draft;

  if (tapPending) {
    visibleText += pendingChar;
  }

  showScreen(
    line0,
    visibleText.substring(0, 20),
    visibleText.length() > 20
      ? visibleText.substring(20, 40) : "",
    recording
      ? "RECORDING..."
      : hasRecording
        ? "Voice ready"
        : "A:Rec B:Stop C:Play"
  );
}

// ==================================================
// 14. CATEGORY SELECTION
// ==================================================

void selectCategory(String selected) {

  if (recording) return;

  category = selected;

  draft = "";

  numberMode = false;

  tapPending = false;

  hasRecording = false;

  sampleCount = 0;

  deleteConfirm = false;
  homeConfirm = false;

  beep();

  showCompose();
}

// ==================================================
// 15. MULTI-TAP TEXT FUNCTIONS
// ==================================================

void commitTap() {

  if (tapPending) {

    if (draft.length() < 150) {
      draft += pendingChar;
    }

    tapPending = false;
    pendingKey = 0;
  }
}

void typeNumber(char key) {

  int number = key - '0';

  if (numberMode) {

    commitTap();

    if (draft.length() < 150) {
      draft += key;
    }

    showCompose();
    return;
  }

  const char* group = keyMap[number];

  int groupLength = strlen(group);

  if (tapPending &&
      pendingKey == key &&
      millis() - lastTap < TAP_DELAY) {

    pendingIndex++;

    if (pendingIndex >= groupLength) {
      pendingIndex = 0;
    }

  } else {

    commitTap();

    pendingIndex = 0;
  }

  pendingKey = key;

  pendingChar = group[pendingIndex];

  tapPending = true;

  lastTap = millis();

  showCompose();
}

void backspace() {

  if (tapPending) {

    tapPending = false;
    pendingKey = 0;
  }

  else if (draft.length() > 0) {

    draft.remove(draft.length() - 1);
  }

  showCompose();
}

// ==================================================
// 16. START RECORDING
// ==================================================

void startRecording() {

  if (category == "") {

    showScreen("Select category first");

    delay(1000);

    showHome();

    return;
  }

  if (recording) return;

  commitTap();

  sampleCount = 0;

  hasRecording = false;

  recording = true;

  lastSample = millis();

  digitalWrite(LED_PIN, HIGH);

  showScreen(
    "Recording started",
    "Speak / turn knob",
    "Press B to stop"
  );

  beep();
}

// ==================================================
// 17. STOP RECORDING
// ==================================================

void stopRecording() {

  if (!recording) return;

  recording = false;

  hasRecording = sampleCount > 0;

  digitalWrite(LED_PIN, LOW);

  showScreen(
    "Recording stopped",
    "Samples:",
    String(sampleCount),
    "Not saved yet!"
  );

  beep();

  delay(1000);

  showCompose();
}

// ==================================================
// 18. CAPTURE POTENTIOMETER SAMPLES
// ==================================================

void captureSample() {

  if (!recording) return;

  if (millis() - lastSample >= SAMPLE_INTERVAL) {

    lastSample = millis();

    if (sampleCount < MAX_SAMPLES) {

      audioSamples[sampleCount] =
          analogRead(MIC_PIN);

      sampleCount++;

    } else {

      stopRecording();
    }
  }
}

// ==================================================
// 19. PLAYBACK SIMULATION
// ==================================================

void playRecording() {

  if (recording || !hasRecording || sampleCount <= 0) {

    showScreen("No recording available");
    beep(500, 180);
    delay(1000);
    showCompose();
    return;
  }

  showScreen(
    "Simulated voice",
    "Listen to beeps...",
    "Buzzer playback"
  );

  Serial.println("----- BUZZER PLAYBACK SIMULATION -----");

  int points = 24;
  int step = max(1, sampleCount / points);

  for (int i = 0; i < sampleCount; i += step) {

    int frequency = map(audioSamples[i], 0, 4095, 500, 2200);

    beep(frequency, 45);
    delay(25);

    Serial.print("Sample: ");
    Serial.print(audioSamples[i]);
    Serial.print("  Tone: ");
    Serial.println(frequency);

    if (i + step >= sampleCount) {
      break;
    }
  }

  beep(1600, 100);

  Serial.println("----- END BUZZER PLAYBACK -----");

  showScreen("Playback finished");
  delay(1000);
  showCompose();
}

// ==================================================
// 20. DELETE SUGGESTION
// ==================================================

void deleteDraft() {

  if (recording) {

    showScreen("Stop recording first");

    delay(1000);

    showCompose();

    return;
  }

  if (!deleteConfirm ||
      millis() - confirmTimer > 3000) {

    deleteConfirm = true;

    confirmTimer = millis();

    showScreen(
      "Delete suggestion?",
      "Text + voice",
      "Press D again",
      "to confirm"
    );

    return;
  }

  draft = "";

  category = "";

  sampleCount = 0;

  hasRecording = false;

  tapPending = false;

  deleteConfirm = false;

  beep();

  showHome();
}

// ==================================================
// 21. RETURN HOME
// ==================================================

void requestHome() {

  if (category == "") {

    showHome();

    return;
  }

  if (recording) {

    showScreen("Stop recording first");

    delay(1000);

    showCompose();

    return;
  }

  homeConfirm = true;

  confirmTimer = millis();

  showScreen(
    "Leave this draft?",
    "D: Discard draft",
    "#: Stay here",
    "Unsaved data!"
  );
}

void confirmHome(char key) {

  if (!homeConfirm) return;

  if (millis() - confirmTimer > 5000) {

    homeConfirm = false;

    showCompose();

    return;
  }

  if (key == 'D') {

    draft = "";
    category = "";

    sampleCount = 0;
    hasRecording = false;

    tapPending = false;

    homeConfirm = false;

    showHome();
  }

  else if (key == '#') {

    homeConfirm = false;

    showCompose();
  }
}

// ==================================================
// 22. FIND NEXT AVAILABLE SUGGESTION ID
// ==================================================

void findNextID() {

  suggestionID = 1;

  while (suggestionID < 100000) {

    String folder = "/S" + String(suggestionID);

    if (!SD.exists(folder)) {
      break;
    }

    suggestionID++;
  }
}

// ==================================================
// 23. JSON TEXT ESCAPING
// ==================================================

String jsonEscape(const String &input) {

  String output;
  output.reserve(input.length() + 10);

  for (unsigned int i = 0; i < input.length(); i++) {

    char c = input.charAt(i);

    if (c == '\\' || c == '"') {
      output += '\\';
      output += c;
    }
    else if (c == '\n') {
      output += "\\n";
    }
    else if (c == '\r') {
      output += "\\r";
    }
    else if (c == '\t') {
      output += "\\t";
    }
    else {
      output += c;
    }
  }

  return output;
}

// ==================================================
// 24. CREATE MQTT PAYLOAD
// ==================================================

String createPayload() {

  String dashboardCategory = category;

  if (dashboardCategory == "suggestion") {
    dashboardCategory = "Suggestion";
  }

  String messageType;

  if (draft.length() > 0 && hasRecording) {
    messageType = "Both";
  }
  else if (hasRecording) {
    messageType = "Voice";
  }
  else {
    messageType = "Text";
  }

  String payload = "{";

  payload += "\"category\":\"" + jsonEscape(dashboardCategory) + "\",";
  payload += "\"message_type\":\"" + messageType + "\",";
  payload += "\"message\":\"" + jsonEscape(draft) + "\",";
  payload += "\"voice_present\":";
  payload += (hasRecording ? "true" : "false");
  payload += ",";
  payload += "\"voice_sample_count\":";
  payload += String(hasRecording ? sampleCount : 0);
  payload += ",";
  payload += "\"voice_audio_transmitted\":false";

  payload += "}";

  return payload;
}

// ==================================================
// 25. FINAL SAVE TO MICRO SD
// ==================================================

bool saveToSD() {

  if (!sdReady) return false;

  findNextID();

  String folder = "/S" + String(suggestionID);

  if (!SD.mkdir(folder)) {
    return false;
  }

  File info = SD.open(folder + "/info.txt", FILE_WRITE);

  if (!info) return false;

  info.println("BiT SuggestLink");

  info.println("Suggestion ID: " + String(suggestionID));

  info.println("Category: " + category);

  info.println("Text: " + draft);

  info.println("Voice: " +
               String(hasRecording ? "Yes" : "No"));

  info.println("Sample count: " + String(sampleCount));

  info.close();

  if (hasRecording) {

    File audio = SD.open(
      folder + "/audio.csv",
      FILE_WRITE
    );

    if (!audio) return false;

    for (int i = 0; i < sampleCount; i++) {
      audio.println(audioSamples[i]);
    }

    audio.close();
  }

  // Save MQTT payload for later transmission

  File payloadFile = SD.open(
    folder + "/payload.json",
    FILE_WRITE
  );

  if (!payloadFile) {
    Serial.println("Failed to save MQTT payload.");
    return false;
  }

  payloadFile.print(createPayload());
  payloadFile.close();

  Serial.println("======================");

  Serial.println("SUGGESTION SAVED");

  Serial.println("ID: " + String(suggestionID));

  Serial.println("Category: " + category);

  Serial.println("Text: " + draft);

  Serial.println("Voice: " +
                 String(hasRecording ? "Yes" : "No"));

  Serial.println("Folder: " + folder);

  Serial.println("MQTT payload saved.");

  Serial.println("======================");

  return true;
}

// ==================================================
// 26. OFFLINE MESSAGE QUEUE
// ==================================================

bool sendPendingMessages() {

  if (!mqttClient.connected()) {
    Serial.println("MQTT unavailable. Messages remain on SD.");
    return false;
  }

  if (sendingPendingMessages) return false;

  sendingPendingMessages = true;

  bool allSent = true;

  for (uint32_t id = 1; id <= suggestionID; id++) {

    String folder = "/S" + String(id);

    String payloadPath = folder + "/payload.json";

    String sentPath = folder + "/sent.txt";

    // Skip folders that do not exist

    if (!SD.exists(folder)) continue;

    // Skip messages already sent

    if (SD.exists(sentPath)) continue;

    // Skip folders without a saved MQTT payload

    if (!SD.exists(payloadPath)) continue;

    File payloadFile = SD.open(payloadPath, FILE_READ);

    if (!payloadFile) {

      Serial.println("Could not read pending message.");

      allSent = false;

      break;
    }

    String payload = payloadFile.readString();

    payloadFile.close();

    if (payload.length() == 0) {

      Serial.println("Empty MQTT payload.");

      allSent = false;

      break;
    }

    Serial.print("Sending pending message ID: ");
    Serial.println(id);

    if (!mqttClient.connected()) {

      allSent = false;

      break;
    }

    bool published = mqttClient.publish(
      MQTT_TOPIC,
      payload.c_str()
    );

    if (!published) {

      Serial.println("Publish failed. Message remains pending.");

      allSent = false;

      break;
    }

    // Mark message as sent after successful publish

    File sentFile = SD.open(sentPath, FILE_WRITE);

    if (!sentFile) {

      Serial.println("Could not create sent marker.");

      allSent = false;

      break;
    }

    sentFile.println("sent");

    sentFile.close();

    Serial.print("Message ID ");
    Serial.print(id);
    Serial.println(" sent successfully.");

    mqttClient.loop();

    delay(100);
  }

  sendingPendingMessages = false;

  return allSent;
}

// ==================================================
// 27. PUBLISH MESSAGE TO MQTT
// ==================================================

bool publishSuggestion() {

  if (!mqttClient.connected()) {

    Serial.println("MQTT not connected. Message remains pending on SD.");

    return false;
  }

  // Send all unsent messages in ID order

  sendPendingMessages();

  String sentPath = "/S" + String(suggestionID) + "/sent.txt";

  // Check whether the current message was marked as sent

  return SD.exists(sentPath);
}

// ==================================================
// 28. PHYSICAL SEND BUTTON
// ==================================================

void sendSuggestion() {

  if (recording) {

    showScreen(
      "Recording active!",
      "Press B to stop",
      "Then press Send"
    );

    delay(1200);

    showCompose();

    return;
  }

  commitTap();

  if (category == "" ||
      (draft.length() == 0 && !hasRecording)) {

    showScreen("Empty suggestion!");

    beep(500, 200);

    delay(1000);

    showCompose();

    return;
  }

  showScreen(
    "Saving suggestion...",
    "Please wait"
  );

  bool saved = saveToSD();

  if (!saved) {

    showScreen(
      "Save failed!",
      "Check SD card",
      "Draft retained"
    );

    beep(500, 300);

    delay(1500);

    showCompose();

    return;
  }

  bool mqttSent = publishSuggestion();

  if (mqttSent) {

    showScreen(
      "SUGGESTION SENT!",
      "ID: " + String(suggestionID),
      "Saved + MQTT sent"
    );

    beep(2000, 100);

    delay(1800);

  } else {

    showScreen(
      "SAVED TO SD CARD",
      "MQTT not connected",
      "Not sent online"
    );

    beep(900, 100);

    delay(2200);
  }

  draft = "";

  category = "";

  sampleCount = 0;

  hasRecording = false;

  recording = false;

  tapPending = false;

  numberMode = false;

  deleteConfirm = false;

  homeConfirm = false;

  digitalWrite(LED_PIN, LOW);

  showHome();
}

// ==================================================
// 29. KEYPAD EVENT HANDLER
// ==================================================

void keypadEvent(KeypadEvent key) {

  KeyState state = keypad.getState();

  if (key == '*') {

    if (state == PRESSED) {

      starPressedAt = millis();

      starLongHandled = false;
    }

    else if (state == HOLD) {

      if (!starLongHandled &&
          millis() - starPressedAt >= LONG_PRESS_TIME) {

        starLongHandled = true;

        requestHome();
      }
    }

    else if (state == RELEASED) {

      if (!starLongHandled &&
          category != "" &&
          !homeConfirm) {

        backspace();
      }
    }

    return;
  }

  if (state != PRESSED) return;

  beep(2500, 15);

  if (homeConfirm) {

    confirmHome(key);

    return;
  }

  if (deleteConfirm) {

    if (key == 'D') {

      deleteDraft();

    } else {

      deleteConfirm = false;

      showCompose();
    }

    return;
  }

  switch (key) {

    case 'A':
      startRecording();
      break;

    case 'B':
      stopRecording();
      break;

    case 'C':
      playRecording();
      break;

    case 'D':
      deleteDraft();
      break;

    case '#':

      if (category != "") {

        commitTap();

        numberMode = !numberMode;

        showCompose();
      }

      break;

    default:

      if (key >= '0' && key <= '9' &&
          category != "") {

        typeNumber(key);
      }

      break;
  }
}

// ==================================================
// 30. Wi-Fi CONNECTION
// ==================================================

void connectWiFi() {

  Serial.println("Connecting to Wokwi WiFi...");

  WiFi.mode(WIFI_STA);

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  unsigned long startAttempt = millis();

  while (WiFi.status() != WL_CONNECTED &&
         millis() - startAttempt < 15000) {

    delay(500);

    Serial.print(".");
  }

  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {

    Serial.println("WiFi connected!");

    Serial.print("IP address: ");

    Serial.println(WiFi.localIP());

  } else {

    Serial.println("WiFi connection failed.");

    Serial.println("Local keypad and SD functions remain available.");
  }
}

// ==================================================
// 31. MQTT CONNECTION
// ==================================================

void connectMQTT() {

  if (mqttClient.connected()) return;

  if (WiFi.status() != WL_CONNECTED) return;

  if (millis() - lastMqttAttempt < MQTT_RETRY_INTERVAL) return;

  lastMqttAttempt = millis();

  Serial.print("Connecting to MQTT broker...");

  String clientId = "BiTSuggestLink-";

  clientId += String((uint32_t)ESP.getEfuseMac(), HEX);

  if (mqttClient.connect(clientId.c_str())) {

    Serial.println(" connected!");

  } else {

    Serial.print(" failed, state: ");

    Serial.println(mqttClient.state());
  }
}

// ==================================================
// 32. SETUP
// ==================================================

void setup() {

  Serial.begin(115200);

  pinMode(LED_PIN, OUTPUT);

  pinMode(BUZZER_PIN, OUTPUT);

  pinMode(BTN_COMPLAINT, INPUT_PULLUP);

  pinMode(BTN_suggestion, INPUT_PULLUP);

  pinMode(BTN_OTHER, INPUT_PULLUP);

  pinMode(BTN_SEND, INPUT_PULLUP);

  analogReadResolution(12);

  Wire.begin(21, 22);

  lcd.init();

  lcd.backlight();

  showScreen(
    "BiT SUGGESTLINK",
    "Initializing..."
  );

  keypad.setDebounceTime(50);

  keypad.setHoldTime(LONG_PRESS_TIME);

  keypad.addEventListener(keypadEvent);

  SPI.begin(
    SD_SCK,
    SD_MISO,
    SD_MOSI,
    SD_CS
  );

  sdReady = SD.begin(SD_CS, SPI);

  if (sdReady) {

    Serial.println("SD CARD READY");

    findNextID();

    showScreen(
      "SD card ready",
      "System starting..."
    );

  } else {

    Serial.println("SD CARD FAILED");

    showScreen(
      "SD initialization",
      "FAILED!"
    );
  }

  mqttClient.setServer(MQTT_SERVER, MQTT_PORT);

  mqttClient.setBufferSize(1024);

  connectWiFi();

  if (WiFi.status() == WL_CONNECTED) {

    connectMQTT();
  }

  delay(1500);

  showHome();
}

// ==================================================
// 33. MAIN LOOP
// ==================================================

void loop() {

  if (WiFi.status() == WL_CONNECTED) {

    if (!mqttClient.connected()) {

      mqttWasConnected = false;

      connectMQTT();

    } else {

      mqttClient.loop();

      // Detect a new MQTT connection

      if (!mqttWasConnected) {

        mqttWasConnected = true;

        Serial.println("======================");

        Serial.println("MQTT RECONNECTED");

        Serial.println("Checking pending messages...");

        Serial.println("======================");

        sendPendingMessages();
      }
    }

  } else {

    mqttWasConnected = false;
  }

  captureSample();

  if (tapPending &&
      millis() - lastTap >= TAP_DELAY) {

    commitTap();

    showCompose();
  }

  if (buttonPressed(complaintBtn)) {

    selectCategory("Complaint");
  }

  if (buttonPressed(suggestionBtn)) {

    selectCategory("suggestion");
  }

  if (buttonPressed(otherBtn)) {

    selectCategory("Other");
  }

  if (buttonPressed(sendBtn)) {

    sendSuggestion();
  }

  keypad.getKeys();

  if (deleteConfirm &&
      millis() - confirmTimer > 3000) {

    deleteConfirm = false;

    showCompose();
  }

  if (homeConfirm &&
      millis() - confirmTimer > 5000) {

    homeConfirm = false;

    showCompose();
  }
}
