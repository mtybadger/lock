#include <Arduino.h>
#include <SPI.h>
#include <MFRC522.h>
#include <EEPROM.h>
#include <WiFi.h>
#include <HTTPClient.h>

// RFID Module Pins
#define RST_PIN 22
#define SS_PIN 21

// Latch Lock Control Pin
#define LOCK_PIN 5

// Hardcoded Admin and Reset Tag UIDs (replace with your actual tag UIDs)
// Format: {0xXX, 0xXX, 0xXX, 0xXX}
byte adminTag1[] = {0x04, 0xFF, 0x48, 0x49};  // Replace with your admin tag 1 UID
byte adminTag2[] = {0x04, 0x18, 0x51, 0x49};  // Replace with your admin tag 2 UID
byte resetTag[] = {0x04, 0x2A, 0x57, 0x49};   // Replace with your reset tag UID

// Maximum number of allowed tags (excluding admin/reset)
#define MAX_ALLOWED_TAGS 64

// EEPROM storage configuration
#define EEPROM_SIZE 512
#define EEPROM_MAGIC_NUMBER 0x1234
#define EEPROM_MAGIC_ADDR 0
#define EEPROM_COUNT_ADDR 2
#define EEPROM_DATA_ADDR 4

// Structure to store allowed tag UIDs
struct AllowedTag {
  byte uid[4];
  bool active;
};

// Array to store allowed tags
AllowedTag allowedTags[MAX_ALLOWED_TAGS];
int numAllowedTags = 0;

// System state
bool enrollMode = false;
unsigned long lastTagRead = 0;
const unsigned long TAG_READ_DELAY = 1000; // 1 second delay between reads

// Door lock state
bool doorLocked = true; // Start with door locked
unsigned long doorUnlockTime = 0;
const unsigned long AUTO_LOCK_DELAY = 1000; // 1 second in milliseconds

// WiFi configuration
const char* ssid = "MIT";        // Replace with your WiFi name
const char* password = "hJ#8Xx)f38"; // Replace with your WiFi password
const char* webhook_url = "https://webhook.site/eaa1248c-ab6c-4c0e-82b0-06e101b05b4a"; // Replace with your webhook URL

// WiFi state
bool wifiConnected = false;
unsigned long lastWifiCheck = 0;
const unsigned long WIFI_CHECK_INTERVAL = 30000; // Check WiFi every 30 seconds

// RFID object
MFRC522 mfrc522(SS_PIN, RST_PIN);

// Function declarations
bool isAdminTag(byte* uid);
bool isResetTag(byte* uid);
void handleAdminTag();
void handleResetTag();
void handleRegularTag(byte* uid);
int findTagInAllowed(byte* uid);
void unlockDoor(byte* uid = nullptr);
void lockDoor();
void checkAutoLock();
void saveAllowedTags();
void loadAllowedTags();
void connectToWiFi();
void checkWiFiConnection();
void sendWebLog(const char* message, byte* uid = nullptr);

void setup() {
  Serial.begin(115200);
  SPI.begin();
  mfrc522.PCD_Init();
  
  // Initialize lock control pin
  pinMode(LOCK_PIN, OUTPUT);
  digitalWrite(LOCK_PIN, LOW); // Start with lock CLOSED (no power)
  
  // Initialize EEPROM
  EEPROM.begin(EEPROM_SIZE);
  
  // Initialize allowed tags array
  for (int i = 0; i < MAX_ALLOWED_TAGS; i++) {
    allowedTags[i].active = false;
  }
  
  // Load saved tags from EEPROM
  loadAllowedTags();
  
  // Connect to WiFi
  connectToWiFi();
  
  Serial.println();
  Serial.println("=== ESP32 RFID Door Lock System ===");
  Serial.println("System initialized. Ready to read tags.");
  Serial.println("Admin tags: Enter enroll mode");
  Serial.println("Reset tag: Clear all allowed tags");
  Serial.println("Other tags: Unlock door (if allowed)");
  Serial.printf("Loaded %d allowed tags from memory\n", numAllowedTags);
  Serial.println("Door starts LOCKED - Auto-lock after 1 second");
  if (wifiConnected) {
    Serial.println("WiFi: Connected - Logs will be sent to web");
  } else {
    Serial.println("WiFi: Disconnected - Logs only local");
  }
  Serial.println();
}

void loop() {
  // Check for RFID tags
  if (mfrc522.PICC_IsNewCardPresent() && mfrc522.PICC_ReadCardSerial()) {
    unsigned long now = millis();
    
    // Prevent rapid successive reads
    if (now - lastTagRead < TAG_READ_DELAY) {
      return;
    }
    lastTagRead = now;
    
    // Get the UID
    byte uid[4];
    for (int i = 0; i < 4; i++) {
      uid[i] = mfrc522.uid.uidByte[i];
    }
    
    // Print UID for debugging
    Serial.print("Tag detected - UID: ");
    for (int i = 0; i < 4; i++) {
      Serial.printf("%02X", uid[i]);
      if (i < 3) Serial.print(":");
    }
    Serial.println();
    
    // Check if it's an admin tag
    if (isAdminTag(uid)) {
      handleAdminTag();
    }
    // Check if it's the reset tag
    else if (isResetTag(uid)) {
      handleResetTag();
    }
    // Check if it's an allowed tag
    else {
      handleRegularTag(uid);
    }
    
    // Halt PICC
    mfrc522.PICC_HaltA();
    mfrc522.PCD_StopCrypto1();
  }
  
  // Check for auto-lock
  checkAutoLock();
  
  // Check WiFi connection periodically
  checkWiFiConnection();
  
  // No LED - system runs without visual indicators
}

bool isAdminTag(byte* uid) {
  return (memcmp(uid, adminTag1, 4) == 0) || (memcmp(uid, adminTag2, 4) == 0);
}

bool isResetTag(byte* uid) {
  return memcmp(uid, resetTag, 4) == 0;
}

void handleAdminTag() {
  enrollMode = !enrollMode;
  Serial.println(enrollMode ? "ENROLL MODE: ON - Tap a tag to add/remove" : "ENROLL MODE: OFF");
  sendWebLog(enrollMode ? "ENROLL MODE: ON" : "ENROLL MODE: OFF");
}

void handleResetTag() {
  // Clear all allowed tags
  for (int i = 0; i < MAX_ALLOWED_TAGS; i++) {
    allowedTags[i].active = false;
  }
  numAllowedTags = 0;
  
  // Save to EEPROM
  saveAllowedTags();
  
  Serial.println("RESET: All allowed tags cleared!");
  sendWebLog("RESET: All allowed tags cleared!");
}

void handleRegularTag(byte* uid) {
  if (enrollMode) {
    // Add or remove tag from allowed list
    int tagIndex = findTagInAllowed(uid);
    
    if (tagIndex >= 0) {
      // Tag exists, toggle its status
      allowedTags[tagIndex].active = !allowedTags[tagIndex].active;
      String statusMessage = allowedTags[tagIndex].active ? "ENABLED" : "DISABLED";
      String actionMessage = allowedTags[tagIndex].active ? "ALLOWED" : "REMOVED";
      
      Serial.printf("Tag %s: %s\n", statusMessage.c_str(), actionMessage.c_str());
      
      // Create web log message with tag UID
      String webMessage = "TAG " + statusMessage + ": " + actionMessage;
      sendWebLog(webMessage.c_str(), uid);
      
      // Save to EEPROM
      saveAllowedTags();
    } else {
      // Tag doesn't exist, add it if there's space
      if (numAllowedTags < MAX_ALLOWED_TAGS) {
        for (int i = 0; i < 4; i++) {
          allowedTags[numAllowedTags].uid[i] = uid[i];
        }
        allowedTags[numAllowedTags].active = true;
        numAllowedTags++;
        Serial.println("Tag ADDED to allowed list");
        
        // Send web log for tag addition
        sendWebLog("TAG ADDED to allowed list", uid);
        
        // Save to EEPROM
        saveAllowedTags();
      } else {
        Serial.println("ERROR: Maximum allowed tags reached!");
        sendWebLog("ERROR: Maximum allowed tags reached!", uid);
      }
    }
  } else {
    // Check if tag is allowed
    int tagIndex = findTagInAllowed(uid);
    
    if (tagIndex >= 0 && allowedTags[tagIndex].active) {
      // Tag is allowed, unlock door (if locked)
      if (doorLocked) {
        unlockDoor(uid);
      } else {
        Serial.println("Door already unlocked");
        sendWebLog("Door already unlocked", uid);
      }
    } else {
      // Tag not allowed
      Serial.println("ACCESS DENIED: Tag not in allowed list");
      sendWebLog("ACCESS DENIED: Tag not in allowed list", uid);
    }
  }
}

int findTagInAllowed(byte* uid) {
  for (int i = 0; i < numAllowedTags; i++) {
    if (memcmp(uid, allowedTags[i].uid, 4) == 0) {
      return i;
    }
  }
  return -1;
}

void unlockDoor(byte* uid) {
  doorLocked = false;
  Serial.println("=== DOOR UNLOCKED ===");
  digitalWrite(LOCK_PIN, HIGH); // Turn ON power to lock (OPEN)
  sendWebLog("DOOR UNLOCKED", uid);
  doorUnlockTime = millis(); // Start auto-lock timer
}

void lockDoor() {
  doorLocked = true;
  Serial.println("=== DOOR LOCKED ===");
  digitalWrite(LOCK_PIN, LOW); // Turn OFF power to lock (CLOSED)
  sendWebLog("DOOR LOCKED");
  doorUnlockTime = 0; // Reset timer
}

void checkAutoLock() {
  // Only check auto-lock if door is unlocked and timer is running
  if (!doorLocked && doorUnlockTime > 0) {
    unsigned long now = millis();
    
    // Check if 1 second has passed
    if (now - doorUnlockTime >= AUTO_LOCK_DELAY) {
      lockDoor();
    }
  }
}

void saveAllowedTags() {
  // Write magic number to verify data integrity
  EEPROM.put(EEPROM_MAGIC_ADDR, EEPROM_MAGIC_NUMBER);
  
  // Write count of allowed tags
  EEPROM.put(EEPROM_COUNT_ADDR, numAllowedTags);
  
  // Write each allowed tag
  for (int i = 0; i < numAllowedTags; i++) {
    int addr = EEPROM_DATA_ADDR + (i * sizeof(AllowedTag));
    EEPROM.put(addr, allowedTags[i]);
  }
  
  // Commit changes to flash
  EEPROM.commit();
  
  Serial.printf("Saved %d allowed tags to EEPROM\n", numAllowedTags);
}

void loadAllowedTags() {
  // Check magic number
  uint16_t magic;
  EEPROM.get(EEPROM_MAGIC_ADDR, magic);
  
  if (magic != EEPROM_MAGIC_NUMBER) {
    Serial.println("No valid data in EEPROM, starting fresh");
    numAllowedTags = 0;
    return;
  }
  
  // Read count of allowed tags
  int16_t tagCount; // Use signed int to match the variable type
  EEPROM.get(EEPROM_COUNT_ADDR, tagCount);
  
  // Validate count
  if (tagCount < 0 || tagCount > MAX_ALLOWED_TAGS) {
    Serial.printf("Invalid tag count in EEPROM: %d, starting fresh\n", tagCount);
    numAllowedTags = 0;
    return;
  }
  
  numAllowedTags = tagCount;
  
  // Read each allowed tag
  for (int i = 0; i < numAllowedTags; i++) {
    int addr = EEPROM_DATA_ADDR + (i * sizeof(AllowedTag));
    EEPROM.get(addr, allowedTags[i]);
  }
  
  Serial.printf("Loaded %d allowed tags from EEPROM\n", numAllowedTags);
}

void connectToWiFi() {
  Serial.print("Connecting to WiFi: ");
  Serial.println(ssid);
  
  // Disconnect and clear any existing connection
  WiFi.disconnect(true);
  delay(1000);
  
  // Set WiFi mode and begin connection
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  
  // Wait for connection (max 15 seconds)
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 30) {
    delay(500);
    Serial.print(".");
    attempts++;
  }
  
  if (WiFi.status() == WL_CONNECTED) {
    wifiConnected = true;
    Serial.println();
    Serial.println("WiFi connected!");
    Serial.print("IP address: ");
    Serial.println(WiFi.localIP());
    Serial.print("Signal strength: ");
    Serial.print(WiFi.RSSI());
    Serial.println(" dBm");
  } else {
    wifiConnected = false;
    Serial.println();
    Serial.println("WiFi connection failed!");
  } 
}

void checkWiFiConnection() {
  unsigned long now = millis();
  
  // Check WiFi connection every 30 seconds
  if (now - lastWifiCheck >= WIFI_CHECK_INTERVAL) {
    lastWifiCheck = now;
    
    if (WiFi.status() != WL_CONNECTED) {
      if (wifiConnected) {
        Serial.println("WiFi disconnected - attempting to reconnect");
        wifiConnected = false;
      }
      // Only try to reconnect if we're not already trying
      static unsigned long lastReconnectAttempt = 0;
      if (now - lastReconnectAttempt >= 10000) { // Try every 10 seconds
        lastReconnectAttempt = now;
        connectToWiFi();
      }
    } else if (!wifiConnected) {
      wifiConnected = true;
      Serial.println("WiFi reconnected!");
      Serial.print("IP address: ");
      Serial.println(WiFi.localIP());
      Serial.print("Signal strength: ");
      Serial.print(WiFi.RSSI());
      Serial.println(" dBm");
    }
  }
}

void sendWebLog(const char* message, byte* uid) {
  if (!wifiConnected) {
    return; // Don't try to send if WiFi is not connected
  }
  
  HTTPClient http;
  http.begin(webhook_url);
  http.addHeader("Content-Type", "application/json");
  
  // Create JSON payload
  String jsonPayload = "{";
  jsonPayload += "\"timestamp\":\"" + String(millis()) + "\",";
  jsonPayload += "\"message\":\"" + String(message) + "\",";
  jsonPayload += "\"door_locked\":" + String(doorLocked ? "true" : "false") + ",";
  jsonPayload += "\"enroll_mode\":" + String(enrollMode ? "true" : "false");
  
  // Add tag UID if provided
  if (uid != nullptr) {
    jsonPayload += ",\"tag_uid\":\"";
    for (int i = 0; i < 4; i++) {
      jsonPayload += String(uid[i], HEX);
      if (i < 3) jsonPayload += ":";
    }
    jsonPayload += "\"";
  }
  
  jsonPayload += "}";
  
  int httpResponseCode = http.POST(jsonPayload);
  
  if (httpResponseCode > 0) {
    Serial.printf("Web log sent: %s (HTTP %d)\n", message, httpResponseCode);
  } else {
    Serial.printf("Web log failed: %s (HTTP %d)\n", message, httpResponseCode);
  }
  
  http.end();
}