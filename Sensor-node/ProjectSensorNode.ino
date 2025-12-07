#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Servo.h>

// LCD
LiquidCrystal_I2C lcd(0x27, 16, 2);   // A5->SLC A4->SDA + ->VCC - ->GND

// Servo
Servo myservo;

// Ultrasonic Pins
const int trigPin1 = 9;
const int echoPin1 = 10;
const int trigPin2 = 6;
const int echoPin2 = 7;

// Parking slots
int Slot = 4;
int flag1 = 0;
int flag2 = 0;

// Distance threshold
const int distanceThreshold = 10;

// Traffic Light Pins
const int RED_LED = 13;
const int GREEN_LED = 11;

// ===== LDR Light System =====
const int LIGHT_LED = 8;        // ไฟถนน
const int LDR_PIN = A0;         // LDR
int lightSensor = 0;
const int lightThreshold = 600;
// ============================

// ===== Manual Mode =====
bool manualMode = false;

void setup() {
  Serial.begin(9600);
  Serial.println("HELLO FROM ARDUINO");

  lcd.init();
  lcd.backlight();

  pinMode(trigPin1, OUTPUT);
  pinMode(echoPin1, INPUT);
  pinMode(trigPin2, OUTPUT);
  pinMode(echoPin2, INPUT);

  myservo.attach(2);
  myservo.write(100); // Gate closed

  pinMode(RED_LED, OUTPUT);
  pinMode(GREEN_LED, OUTPUT);
  pinMode(LIGHT_LED, OUTPUT);

  digitalWrite(RED_LED, HIGH);
  digitalWrite(GREEN_LED, LOW);

  lcd.setCursor(0, 0);
  lcd.print("    ARDUINO    ");
  lcd.setCursor(0, 1);
  lcd.print(" PARKING SYSTEM ");
  delay(1800);
  lcd.clear();
}

// Measure distance
long getDistance(int trigPin, int echoPin) {
  digitalWrite(trigPin, LOW);
  delayMicroseconds(2);
  digitalWrite(trigPin, HIGH);
  delayMicroseconds(10);
  digitalWrite(trigPin, LOW);
  long duration = pulseIn(echoPin, HIGH);
  return duration * 0.034 / 2;
}

void smoothServoMove(int startPos, int endPos) {
  int step = (startPos < endPos) ? 1 : -1;
  for (int pos = startPos; pos != endPos; pos += step) {
    myservo.write(pos);
    delay(5);
  }
  myservo.write(endPos);
}

void gateOpenLights() {
  digitalWrite(GREEN_LED, HIGH);
  digitalWrite(RED_LED, LOW);
}

void gateCloseLights() {
  digitalWrite(GREEN_LED, LOW);
  digitalWrite(RED_LED, HIGH);
}

void loop() {

  // ============= รับคำสั่งจาก ESP32 =============
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();

    if (cmd == "MODE:MANUAL") {
      manualMode = true;
    } 
    else if (cmd == "MODE:AUTO") {
      manualMode = false;
    }
    else if (cmd == "GATE:OPEN") {
      gateOpenLights();
      smoothServoMove(100, 0);
    }
    else if (cmd == "GATE:CLOSE") {
      smoothServoMove(0, 100);
      gateCloseLights();
      Serial.println("Gate closed");
    }
    else if (cmd == "LIGHT:ON") {
      digitalWrite(LIGHT_LED, HIGH);
    }
    else if (cmd == "LIGHT:OFF") {
      digitalWrite(LIGHT_LED, LOW);
    }
  }

  // ============= MANUAL MODE =============
  if (manualMode) {
    // ไม่อ่าน sensor ไม่ขยับประตูเอง
    lcd.setCursor(0, 0);
    lcd.print("MANUAL MODE     ");

    lcd.setCursor(0, 1);
    lcd.print("Slot:");
    lcd.print(Slot);
    lcd.print("     ");
    delay(200);

    return;
  }

  // ============= AUTO MODE (แก้ส่วนนี้) =============

  long distance1 = getDistance(trigPin1, echoPin1);
  long distance2 = getDistance(trigPin2, echoPin2);

  Serial.print("Distance 1: ");
  Serial.println(distance1);
  Serial.print("Distance 2: ");
  Serial.println(distance2);

  // ----- LDR ไฟถนน (เหมือนเดิม) -----
  lightSensor = analogRead(LDR_PIN);
  Serial.print("Light: ");
  Serial.println(lightSensor);

  if (lightSensor < lightThreshold) {
    digitalWrite(LIGHT_LED, HIGH);
  } else {
    digitalWrite(LIGHT_LED, LOW);
  }

  // ----- ตัวแปรสถานะสำหรับลำดับการผ่าน sensor -----
  static bool entryInProgress     = false;  // รถกำลัง "เข้า" (เริ่มจากเซนเซอร์ 1)
  static bool exitInProgress      = false;  // รถกำลัง "ออก" (เริ่มจากเซนเซอร์ 2)
  static bool entrySawSensor2     = false;  // เข้า: เคยผ่านเซนเซอร์ 2 แล้ว
  static bool exitSawSensor1      = false;  // ออก: เคยผ่านเซนเซอร์ 1 แล้ว

  // ----- เริ่มเคส "เข้า" (1 -> 2) -----
  if (!entryInProgress && !exitInProgress) {
    // มีรถมาที่เซนเซอร์ 1
    if (distance1 < distanceThreshold) {
      if (Slot > 0) {
        // เริ่มลำดับการ "เข้า"
        entryInProgress = true;
        entrySawSensor2 = false;

        gateOpenLights();
        smoothServoMove(100, 0);  // เปิดประตู
        Slot--;                   // จองที่จอดไว้ก่อน

      } else {
        // SORRY: ไม่มีที่จอดแล้ว
        lcd.clear();
        lcd.setCursor(0, 0);
        lcd.print("     SORRY     ");
        lcd.setCursor(0, 1);
        lcd.print(" PARKING FULL  ");
        delay(2000);
        lcd.clear();
      }
    }
    // ----- เริ่มเคส "ออก" (2 -> 1) -----
    else if (distance2 < distanceThreshold) {
      if (Slot < 4) {
        // เริ่มลำดับการ "ออก"
        exitInProgress = true;
        exitSawSensor1 = false;

        gateOpenLights();
        smoothServoMove(100, 0);  // เปิดประตู
        Slot++;                   // คืนที่จอด

      } else {
        // SORRY: ไม่มีรถให้ออก
        lcd.clear();
        lcd.setCursor(0, 0);
        lcd.print("     SORRY     ");
        lcd.setCursor(0, 1);
        lcd.print(" NO CAR INSIDE ");
        delay(2000);
        lcd.clear();
      }
    }
  }

  // ----- อัปเดตเคส "เข้า" (ต้องผ่าน 1 -> 2 แล้วออกจากทั้งคู่ก่อนค่อยปิด) -----
  if (entryInProgress) {
    // ถ้าเคยเห็นรถที่เซนเซอร์ 2 แล้ว ให้จำไว้
    if (distance2 < distanceThreshold) {
      entrySawSensor2 = true;
    }

    // ถ้าเคยผ่าน sensor 2 แล้ว และตอนนี้ทั้ง 1 และ 2 เคลียร์ → รถผ่านพ้นแล้ว
    if (entrySawSensor2 &&
        distance1 >= distanceThreshold &&
        distance2 >= distanceThreshold) {

      delay(2000);                     // หน่วงนิดนึงก่อนปิด (กันหนีบ)
      smoothServoMove(0, 100);         // ปิดประตู
      gateCloseLights();
      entryInProgress = false;

      Serial.println("Gate closed");
    }
  }

  // ----- อัปเดตเคส "ออก" (ต้องผ่าน 2 -> 1 แล้วออกจากทั้งคู่ก่อนค่อยปิด) -----
  if (exitInProgress) {
    // ถ้าเคยเห็นรถที่เซนเซอร์ 1 แล้ว ให้จำไว้
    if (distance1 < distanceThreshold) {
      exitSawSensor1 = true;
    }

    // ถ้าเคยผ่าน sensor 1 แล้ว และตอนนี้ทั้ง 1 และ 2 เคลียร์ → รถออกพ้นแล้ว
    if (exitSawSensor1 &&
        distance1 >= distanceThreshold &&
        distance2 >= distanceThreshold) {

      delay(2000);                     // หน่วงนิดนึงก่อนปิด
      smoothServoMove(0, 100);         // ปิดประตู
      gateCloseLights();
      exitInProgress = false;

      Serial.println("Gate closed");
    }
  }

  // ----- แสดงผลบน LCD (เหมือนเดิม) -----
  lcd.setCursor(0, 0);
  lcd.print("Slots: ");
  lcd.print(Slot);
  lcd.print("    ");

  lcd.setCursor(0, 1);
  lcd.print("Light:");
  if (lightSensor < lightThreshold) lcd.print("ON ");
  else lcd.print("OFF");

  delay(300);
}
