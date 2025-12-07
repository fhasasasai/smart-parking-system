# server.py

from flask import Flask, request, jsonify
import cv2
import numpy as np
import easyocr
import time
import gspread
from oauth2client.service_account import ServiceAccountCredentials
import os
import re
import smtplib
from email.mime.text import MIMEText

# ใช้ PyDrive สำหรับอัปโหลด Google Drive ด้วย OAuth user
from pydrive.auth import GoogleAuth
from pydrive.drive import GoogleDrive

# ============================
#       CONFIG
# ============================

# โฟลเดอร์ใน "ไดรฟ์ของฉัน" ที่จะเก็บรูป
FOLDER_ID = "1D5XC0bI5-aGOJZ6lLKqe-HnYE8aCSIXR"

# Spreadsheet ID ของ Google Sheet
SPREADSHEET_KEY = "1_1pHJn6yMn6kNMvm66dLyfKY07PNL1aPkgySWbBDUm4"

# ชื่อไฟล์ credentials
SERVICE_FILE = "service.json"           # ของ Service Account (ใช้กับ Google Sheet)
OAUTH_CREDENTIAL_FILE = "credentials.json"   # token ที่ PyDrive จะสร้างเก็บเอง
CLIENT_SECRETS_FILE = "client_secrets.json"  # OAuth client (ดาวน์โหลดจาก Google Cloud)

# โฟลเดอร์เก็บไฟล์รูปชั่วคราวในเครื่อง
LOCAL_IMAGE_DIR = "images"


# ============================
#       SETUP SYSTEM
# ============================

app = Flask(__name__)

# OCR
reader = easyocr.Reader(['en', 'th'])

# --- Setup Google Drive (OAuth user) ---
gauth = GoogleAuth()

# บอก PyDrive ให้ใช้ client_secrets.json ไฟล์นี้
gauth.DEFAULT_SETTINGS['client_config_file'] = CLIENT_SECRETS_FILE

# โหลด credentials เก่า ถ้ามี
gauth.LoadCredentialsFile(OAUTH_CREDENTIAL_FILE)
if gauth.credentials is None:
    # ครั้งแรกจะเด้ง browser ให้ login อนุญาต
    gauth.LocalWebserverAuth()
elif gauth.access_token_expired:
    gauth.Refresh()
else:
    gauth.Authorize()
# เซฟ credentials ไว้ใช้ครั้งต่อไป
gauth.SaveCredentialsFile(OAUTH_CREDENTIAL_FILE)

drive = GoogleDrive(gauth)

# --- Setup Google Sheet (Service Account) ---
scope = ["https://www.googleapis.com/auth/spreadsheets"]
creds = ServiceAccountCredentials.from_json_keyfile_name(SERVICE_FILE, scope)
client = gspread.authorize(creds)
sheet = client.open_by_key(SPREADSHEET_KEY).sheet1

# สร้างโฟลเดอร์รูปในเครื่อง ถ้ายังไม่มี
os.makedirs(LOCAL_IMAGE_DIR, exist_ok=True)


# ============================
#       HELPER FUNCTIONS
# ============================

def normalize_plate(plate):
    """ทำความสะอาดข้อความป้ายทะเบียน"""
    if plate is None:
        return None

    plate = plate.strip()
    plate = plate.replace(" ", "").replace("|", "").replace(".", "")
    plate = plate.replace(":", "").replace("-", "")
    plate = plate.replace("l", "1").replace("I", "1")
    plate = plate.replace("O", "0").replace("o", "0")

    # เอาเฉพาะ ก-ฮ A-Z a-z 0-9
    plate = re.sub(r"[^ก-ฮA-Za-z0-9]", "", plate)
    return plate or None


def ocr_plate(image_path, conf_threshold=0.3):
    """อ่านป้ายทะเบียนจากรูปด้วย easyocr แล้วคืนข้อความที่ normalize แล้ว"""
    img = cv2.imread(image_path)
    if img is None:
        return None

    # อ่านข้อความทั้งหมดในภาพ
    results = reader.readtext(img, detail=1)

    texts = []
    for bbox, text, conf in results:
        if conf >= conf_threshold:
            texts.append(text)

    if not texts:
        return None

    raw = "".join(texts)
    return normalize_plate(raw)


def upload_to_drive(file_path, filename):
    """
    อัปโหลดไฟล์เข้าโฟลเดอร์ FOLDER_ID ในไดรฟ์ของคุณเอง (OAuth user)
    แล้วคืนลิงก์ดูไฟล์ (view link)
    """
    gfile = drive.CreateFile({
        "title": filename,
        "parents": [{"id": FOLDER_ID}],
    })
    gfile.SetContentFile(file_path)
    gfile.Upload()

    # ให้ทุกคนที่มีลิงก์เปิดดูได้ (อ่านอย่างเดียว)
    gfile.InsertPermission({
        "type": "anyone",
        "value": "anyone",
        "role": "reader"
    })

    web_link = f"https://drive.google.com/file/d/{gfile['id']}/view"
    return web_link


# ---------- LOGIC: หา record ล่าสุด + enter/exit ----------

def get_last_record(plate):
    """
    ดึง record ล่าสุดของทะเบียนนั้นจาก Google Sheet
    คืน dict: {"plate": ..., "type": ..., "timestamp": ..., "image_url": ...}
    หรือ None ถ้าไม่เคยมี
    """
    # หา cell ทั้งหมดในคอลัมน์ A ที่มีข้อความ = plate
    matches = sheet.findall(plate, in_column=1)
    if not matches:
        return None

    last_cell = matches[-1]  # แถวสุดท้ายที่เจอ
    row_values = sheet.row_values(last_cell.row)

    record = {
        "plate": row_values[0] if len(row_values) > 0 else None,
        "type": row_values[1] if len(row_values) > 1 else None,
        "timestamp": row_values[2] if len(row_values) > 2 else None,
        "image_url": row_values[3] if len(row_values) > 3 else None,
    }
    return record


def determine_entry_exit(plate):
    """
    Decide next event: enter or exit.
    Rules:
    - If plate not found → enter
    - If last = exit → enter
    - If last = enter (หรืออย่างอื่น) → exit
    """
    last = get_last_record(plate)

    if last is None:
        return "enter"  # first time seen

    last_type = (last["type"] or "").lower()

    if last_type == "exit":
        return "enter"
    else:
        return "exit"


def log_to_sheet(plate, timestamp_str, image_url):
    """บันทึกข้อมูลลง Google Sheet: plate, status, timestamp, image_url"""

    # ถ้ายังไม่มี header เลย → เพิ่มหัวตารางก่อน
    all_values = sheet.get_all_values()
    if not all_values:
        sheet.append_row(["plate", "status", "timestamp", "image_url"],
                         value_input_option="RAW")

    # ใช้ logic enter/exit ตาม record ล่าสุด
    status = determine_entry_exit(plate)

    # สร้างข้อมูลแถวใหม่
    row = [plate, status, timestamp_str, image_url]

    # เพิ่มแถวลงชีท
    sheet.append_row(row, value_input_option="RAW")
    
# ============================
#       EMAIL NOTIFICATION
# ============================

def send_email(plate, image_url, time_str):
    sender = "theface69embedded@gmail.com"
    password = "iafl ibud vjin wzlq"   # app password 16 chars
    receiver = "theface69embedded@gmail.com"

    subject = f"🚗 License Plate Detected: {plate}"
    body = f"""
แจ้งเตือนตรวจพบป้ายทะเบียนรถ: {plate}

เวลา: {time_str}
ภาพหลักฐาน: {image_url}

จากระบบ ESP32 Plate Recognition
"""

    msg = MIMEText(body, "plain", "utf-8")
    msg["Subject"] = subject
    msg["From"] = sender
    msg["To"] = receiver

    try:
        server = smtplib.SMTP_SSL("smtp.gmail.com", 465)
        server.login(sender, password)
        server.sendmail(sender, receiver, msg.as_string())
        server.quit()
        print("📧 Email sent!")
    except Exception as e:
        print("❌ Email error:", e)


# ============================
#       ROUTES
# ============================

@app.route("/upload", methods=["POST"])
def upload():
    """
    Flow:
    1. รับรูปจาก ESP32 / client
    2. เซฟเป็นไฟล์ชั่วคราวในโฟลเดอร์ LOCAL_IMAGE_DIR
    3. OCR หา plate
        - ถ้าไม่เจอ: ลบไฟล์ local แล้วตอบกลับ status=no_plate
        - ถ้าเจอ:
            3.1 อัปโหลดขึ้น Google Drive
            3.2 บันทึกลง Google Sheet
            3.3 ลบไฟล์ local
    """
    ts = int(time.time())
    ts_str = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(ts))

    # ----- รับไฟล์จาก request -----
    upload_file = None
    if "image" in request.files:
        upload_file = request.files["image"]
    elif "file" in request.files:
        upload_file = request.files["file"]

    if upload_file is None:
        # กรณีส่งเป็น raw bytes (เช่น ESP32 POST binary)
        if not request.data:
            print("[ERROR] No file received in request")
            return jsonify({"status": "error", "message": "no file"}), 400
        filename = f"capture_{ts}.jpg"
        temp_path = os.path.join(LOCAL_IMAGE_DIR, filename)
        with open(temp_path, "wb") as f:
            f.write(request.data)
        print(f"[INFO] Image received (raw bytes) → {temp_path}")
    else:
        # กรณีส่งมาเป็น multipart/form-data
        ext = os.path.splitext(upload_file.filename)[1] or ".jpg"
        filename = f"capture_{ts}{ext}"
        temp_path = os.path.join(LOCAL_IMAGE_DIR, filename)
        upload_file.save(temp_path)
        print(f"[INFO] Image received (multipart) → {temp_path}")

    # ----- OCR หาเลขทะเบียน -----
    plate = ocr_plate(temp_path)

    if not plate:
        print(f"[NO PLATE] OCR found nothing for file: {temp_path}")
        if os.path.exists(temp_path):
            os.remove(temp_path)
        return jsonify({"status": "no_plate"}), 200

    print(f"[OK] Plate detected: {plate}")

    # ----- ถ้ามีทะเบียน -> อัปโหลด Drive -----
    drive_filename = f"{plate}_{ts}.jpg"
    drive_link = upload_to_drive(temp_path, drive_filename)
    print(f"[UPLOAD] Uploaded to Google Drive → {drive_link}")

    # ----- บันทึกลง Google Sheet -----
    try:
        log_to_sheet(plate, ts_str, drive_link)
        print(f"[SHEET] Logged plate={plate} at {ts_str}")
    except Exception as e:
        print(f"[ERROR] Logging to sheet failed: {e}")

    # ----- ลบไฟล์ local -----
    if os.path.exists(temp_path):
        os.remove(temp_path)
        print(f"[CLEANUP] Deleted local file → {temp_path}")


    # # ----- รับไฟล์จาก request -----
    # upload_file = None
    # if "image" in request.files:
    #     upload_file = request.files["image"]
    # elif "file" in request.files:
    #     upload_file = request.files["file"]

    # if upload_file is None:
    #     # กรณีส่งเป็น raw bytes (เช่น ESP32 POST binary)
    #     if not request.data:
    #         return jsonify({"status": "error", "message": "no file"}), 400
    #     filename = f"capture_{ts}.jpg"
    #     temp_path = os.path.join(LOCAL_IMAGE_DIR, filename)
    #     with open(temp_path, "wb") as f:
    #         f.write(request.data)
    # else:
    #     # กรณีส่งมาเป็น multipart/form-data
    #     ext = os.path.splitext(upload_file.filename)[1] or ".jpg"
    #     filename = f"capture_{ts}{ext}"
    #     temp_path = os.path.join(LOCAL_IMAGE_DIR, filename)
    #     upload_file.save(temp_path)

    # # ----- OCR หาเลขทะเบียน -----
    # plate = ocr_plate(temp_path)

    # if not plate:
    #     # ไม่พบป้ายทะเบียน -> ลบไฟล์ในเครื่องแล้วจบ
    #     if os.path.exists(temp_path):
    #         os.remove(temp_path)
    #     return jsonify({"status": "no_plate"}), 200

    # # ----- ถ้ามีทะเบียน -> อัปโหลด Drive -----
    # drive_filename = f"{plate}_{ts}.jpg"
    # drive_link = upload_to_drive(temp_path, drive_filename)

    # # ----- บันทึกลง Google Sheet -----
    # try:
    #     log_to_sheet(plate, ts_str, drive_link)
    # except Exception as e:
    #     # ถ้า sheet มีปัญหา ก็ยังถือว่า plate ถูกอ่านและอัปโหลดแล้ว
    #     print("Error logging to sheet:", e)

    # # ----- ลบไฟล์ local -----
    # if os.path.exists(temp_path):
    #     os.remove(temp_path)

    # Email notify
    send_email(plate, drive_link, ts_str)
        
    return jsonify({
        "status": "ok",
        "timestamp": ts_str,
        "plate": plate,
        "drive_link": drive_link
    }), 200


# ============================
#       MAIN
# ============================

if __name__ == "__main__":
    # ปรับ host/port ตามต้องการ เช่น host="0.0.0.0" ถ้าจะให้ device อื่นยิงเข้าได้
    app.run(host="0.0.0.0", port=5000, debug=True)
