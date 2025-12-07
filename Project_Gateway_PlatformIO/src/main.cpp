#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include "time.h"
#include <SPIFFS.h>

// ===============================
// WiFi
// ===============================
const char* ssid     = "NorNhu";
const char* password = "12345678";

// ===============================
// Google Script URL
// ===============================
String scriptURL = "https://script.google.com/macros/s/AKfycbyRJrd7CveW6kiobUixWg7WDzxKqefmG8bGwPSXmusvT--zjW6NbShR9DzGdegkXtroOw/exec";

// ===============================
// NTP
// ===============================
const char* ntpServer = "pool.ntp.org";
const long gmtOffset_sec = 7 * 3600;
const int daylightOffset_sec = 0;

// ===============================
// WebServer
// ===============================
WebServer server(80);

// State
String currentMode = "AUTO";
bool gateOpen = false;
bool lightOn = false;

// ===============================
// HTML FILE (UI)
// ===============================
// const char INDEX_HTML[] PROGMEM = R"=====(

// )=====";

const int MAX_SLOTS = 4;   // จำนวนที่จอดทั้งหมด (ปรับได้ตามจริง)
int currentCars = 0;       // จำนวนรถที่ “คิดว่า” จอดอยู่ตอนนี้

// ===============================
// Helper
// ===============================
bool containsIgnoreCase(String s, String t) {
  s.toLowerCase(); t.toLowerCase();
  return s.indexOf(t) >= 0;
}

// ===============================
// TIME
// ===============================
String getTimeString() {
  struct tm t;
  if (!getLocalTime(&t)) return "NTP_ERR";
  char buf[32];
  strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &t);
  return String(buf);
}

// Google Sheet logging
void sendToGoogle(String eventType, String raw) {
  if (WiFi.status() != WL_CONNECTED) return;

  HTTPClient http;
  http.begin(scriptURL);
  http.addHeader("Content-Type", "application/json");

  String json = "{\"event\":\""+eventType+"\",\"raw\":\""+raw+"\",\"timestamp\":\""+getTimeString()+"\"}";
  http.POST(json);
  http.end();
}


// ===============================
// Web handlers
// ===============================
// void handleRoot() {
//   server.send_P(200, "text/html", INDEX_HTML);
// }
void handleRoot() {
  File file = SPIFFS.open("/index.html", "r");
  if (!file) {
    server.send(500, "text/plain", "index.html not found");
    return;
  }
  server.streamFile(file, "text/html");
  file.close();
}

void handleSetMode() {
  String b = server.arg("plain");
  if (containsIgnoreCase(b,"manual")) currentMode="MANUAL";
  else currentMode="AUTO";

  Serial.println("MODE:" + currentMode);
  server.send(200,"text/plain","OK");
}

void handleGate() {
  String b = server.arg("plain");
  String action = "TOGGLE";

  if (containsIgnoreCase(b,"open")) { gateOpen = true; action="OPEN"; }
  else if (containsIgnoreCase(b,"close")) { gateOpen=false; action="CLOSE"; }
  else gateOpen = !gateOpen;

  Serial.println("GATE:" + action);
  server.send(200,"text/plain","OK");
}

void handleLight() {
  String b = server.arg("plain");
  lightOn = containsIgnoreCase(b,"true");

  Serial.println(String("LIGHT:")+(lightOn?"ON":"OFF"));
  server.send(200,"text/plain","OK");
}

void handleStatus(){
  String j="{\"mode\":\""+currentMode+"\",\"gateOpen\":"+(gateOpen?"true":"false")+",\"lightOn\":"+(lightOn?"true":"false")+"}";
  server.send(200,"application/json",j);
}


// ===============================
// SETUP
// ===============================
void setup() {
  Serial.begin(9600);
  SPIFFS.begin(true);   // true = format ถ้า mount ไม่ได้
  Serial.println("\nConnecting WiFi...");
  WiFi.begin(ssid,password);
  while(WiFi.status()!=WL_CONNECTED){
    delay(300);
    Serial.print(".");
  }

  Serial.println("\nWiFi Connected!");
  Serial.print("OPEN BROWSER: http://");
  Serial.println(WiFi.localIP());      // ⭐ URL อยู่ตรงนี้

  configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);

  server.on("/",handleRoot);
  server.on("/setMode",HTTP_POST,handleSetMode);
  server.on("/gate",HTTP_POST,handleGate);
  server.on("/light",HTTP_POST,handleLight);
  server.on("/status",HTTP_GET,handleStatus);
  server.begin();

  Serial.println("WebServer Ready.");
}

// ===============================
// LOOP
// ===============================
void loop() {
  server.handleClient();

  if (Serial.available()) {
    String line = Serial.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) return;

    // ------------------ เก็บค่าระยะล่าสุด ------------------
    static int lastD1 = 1000;   // Distance 1 = sensor entry
    static int lastD2 = 1000;   // Distance 2 = sensor exit

    const int THRESH = 10;      // ต้องเท่ากับ distanceThreshold ฝั่ง Arduino

    bool isD1 = false;
    bool isD2 = false;
    int d = 0;

    if (line.indexOf("Distance 1:") >= 0) {
      d = line.substring(12).toInt();
      lastD1 = d;
      isD1 = true;
      // Serial.print("ESP32 D1 = "); Serial.println(d);
    }
    else if (line.indexOf("Distance 2:") >= 0) {
      d = line.substring(12).toInt();
      lastD2 = d;
      isD2 = true;
      // Serial.print("ESP32 D2 = "); Serial.println(d);
    } else {
      // ไม่ใช่ข้อมูล Distance (เช่น Light:, Gate closed ฯลฯ) → ข้าม
      // ถ้าอยากให้ log GATE_CLOSE เข้า sheet ก็มาเช็คตรงนี้ได้
      return;
    }

    // ------------------ STATE MACHINE ------------------
    // กำลังมี event อยู่หรือเปล่า (คันเดียว)
    static bool entryInProgress = false;   // true = รถ "เข้า" กำลังดำเนินอยู่
    static bool exitInProgress  = false;   // true = รถ "ออก" กำลังดำเนินอยู่

    // สำหรับ ENTRY: เคยไปเหยียบ sensor exit แล้วหรือยัง
    static bool entrySawExit = false;

    // สำหรับ EXIT: เคยไปเหยียบ sensor entry แล้วหรือยัง
    static bool exitSawEntry = false;

    // -------- 1) เริ่มเหตุการณ์ใหม่ (ถ้ายังไม่มี event ใดกำลังทำอยู่) --------
    if (!entryInProgress && !exitInProgress) {

      // เริ่มจาก Sensor Entry → "รถเข้า"
      if (isD1 && d < THRESH) {
        if (currentCars < MAX_SLOTS) {
          entryInProgress = true;
          entrySawExit    = false;
          Serial.println("START ENTRY FLOW");
          // จุดนี้คือ "มีรถเข้า" แต่ยังไม่ log entry / ไม่แก้ slot จนกว่าจะไปถึง sensor exit แล้วออกจากบริเวณ
        } else {
          Serial.println("IGNORE ENTRY (PARKING FULL)");
        }
      }

      // เริ่มจาก Sensor Exit → "รถออก"
      else if (isD2 && d < THRESH) {
        if (currentCars > 0) {
          exitInProgress = true;
          exitSawEntry   = false;
          Serial.println("START EXIT FLOW");
        } else {
          Serial.println("IGNORE EXIT (NO CAR INSIDE)");
        }
      }
    }

    // -------- 2) เคสรถเข้า (ENTRY FLOW) --------
    if (entryInProgress) {
      // ถ้ารถไปถึง sensor exit แล้ว → จำไว้ว่าเคยไปแล้ว
      if (isD2 && d < THRESH) {
        entrySawExit = true;
        // Serial.println("ENTRY: CAR AT EXIT SENSOR");
      }

      // เงื่อนไขจบ flow เข้า:
      // ต้องเคยไปเหยียบ sensor exit แล้ว (entrySawExit == true)
      // และตอนนี้ "ออกจากบริเวณ exit แล้ว" (D2 >= THRESH)
      // จะเสริม D1 >= THRESH ด้วยก็ได้ถ้าอยากให้พ้นทั้งโซน
      if (entrySawExit &&
          lastD2 >= THRESH &&
          lastD1 >= THRESH) {

        // ถึงตอนนี้แหละ ค่อยถือว่า "รถเข้าจริง" → log + แก้จำนวน
        if (currentCars < MAX_SLOTS) {
          currentCars++;   // มีรถเข้า เพิ่มจำนวนรถ
          sendToGoogle("ENTRY", line);
          Serial.print("LOG ENTRY, cars = ");
          Serial.println(currentCars);
        } else {
          Serial.println("ENTRY END BUT PARKING FULL → NO LOG");
        }

        // จบ event
        entryInProgress = false;
        entrySawExit    = false;
        Serial.println("END ENTRY FLOW");
      }
    }

    // -------- 3) เคสรถออก (EXIT FLOW) --------
    if (exitInProgress) {
      // ถ้ารถไปถึง sensor entry แล้ว → จำไว้ว่าเคยไปแล้ว
      if (isD1 && d < THRESH) {
        exitSawEntry = true;
        // Serial.println("EXIT: CAR AT ENTRY SENSOR");
      }

      // เงื่อนไขจบ flow ออก:
      // ต้องเคยไปเหยียบ sensor entry แล้ว (exitSawEntry == true)
      // และตอนนี้ "ออกจากบริเวณ entry แล้ว" (D1 >= THRESH)
      // เสริม D2 >= THRESH ด้วยเพื่อให้พ้นทั้งโซน
      if (exitSawEntry &&
          lastD1 >= THRESH &&
          lastD2 >= THRESH) {

        if (currentCars > 0) {
          currentCars--;   // รถออก ลดจำนวนรถ
          sendToGoogle("EXIT", line);
          Serial.print("LOG EXIT, cars = ");
          Serial.println(currentCars);
        } else {
          Serial.println("EXIT END BUT NO CAR INSIDE → NO LOG");
        }

        exitInProgress = false;
        exitSawEntry   = false;
        Serial.println("END EXIT FLOW");
      }
    }

    // GATE_CLOSE ยังส่งปกติ (ถ้าจะใช้)
    // if (line.indexOf("Gate closed")>=0) {
    //   sendToGoogle("GATE_CLOSE", line);
    // }
  }
}

// void loop() {
//   server.handleClient();

//   if (Serial.available()) {
//     String line = Serial.readStringUntil('\n');
//     line.trim();
//     if (line.length()==0) return;

//     // ENTRY: Distance 1
//     if (line.indexOf("Distance 1:")>=0) {
//       int d = line.substring(12).toInt();
//       if (d < 10) {
//         if (currentCars < MAX_SLOTS) {
//           currentCars++;   // มีรถเข้า เพิ่มจำนวนรถ
//           sendToGoogle("ENTRY", line);
//           Serial.print("LOG ENTRY, cars = ");
//           Serial.println(currentCars);
//         } else {
//           // ที่จอดเต็ม → ไม่ส่งขึ้น Google Sheet
//           Serial.println("IGNORE ENTRY (PARKING FULL)");
//         }
//       }
//     }

//     // EXIT: Distance 2
//     if (line.indexOf("Distance 2:")>=0) {
//       int d = line.substring(12).toInt();
//       if (d < 10) {
//         if (currentCars > 0) {
//           currentCars--;   // รถออก ลดจำนวนรถ
//           sendToGoogle("EXIT", line);
//           Serial.print("LOG EXIT, cars = ");
//           Serial.println(currentCars);
//         } else {
//           // ไม่มีรถข้างใน → ไม่ส่งขึ้น Google Sheet
//           Serial.println("IGNORE EXIT (NO CAR INSIDE)");
//         }
//       }
//     }

//     // GATE_CLOSE ยังส่งปกติ (ถ้าไม่อยากให้ log ในบางเงื่อนไขก็บอกได้)
//     // if (line.indexOf("Gate closed")>=0) {
//     //   sendToGoogle("GATE_CLOSE", line);
//     // }
//   }
// }