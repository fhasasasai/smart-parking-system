from flask import Flask, request
import cv2
import numpy as np
import easyocr
import time
from pydrive.auth import GoogleAuth
from pydrive.drive import GoogleDrive
import gspread
from oauth2client.service_account import ServiceAccountCredentials
import os
import smtplib
from email.mime.text import MIMEText
import re

# ============================
#       SETUP SYSTEM
# ============================
app = Flask(__name__)

# OCR
reader = easyocr.Reader(['en', 'th'])

# Google Drive
FOLDER_ID = "1D5XC0bI5-aGOJZ6lLKqe-HnYE8aCSIXR"
gauth = GoogleAuth()
gauth.LocalWebserverAuth()
drive = GoogleDrive(gauth)

# Google Sheet
scope = ["https://www.googleapis.com/auth/spreadsheets"]
creds = ServiceAccountCredentials.from_json_keyfile_name("service.json", scope)
client = gspread.authorize(creds)
sheet = client.open_by_key("1_1pHJn6yMn6kNMvm66dLyfKY07PNL1aPkgySWbBDUm4").sheet1



# ============================
#       HELPER FUNCTIONS
# ============================

def normalize_plate(plate):
    """Normalize license plate to avoid variations."""
    if plate is None:
        return None

    plate = plate.strip()

    # Remove common OCR noise
    plate = plate.replace(" ", "")
    plate = plate.replace("|", "")
    plate = plate.replace(".", "")
    plate = plate.replace(":", "")
    plate = plate.replace("-", "")

    # Fix common OCR mistakes
    plate = plate.replace("l", "1")
    plate = plate.replace("I", "1")
    plate = plate.replace("O", "0")
    plate = plate.replace("o", "0")

    # Remove anything not Thai/English/digits
    plate = re.sub(r"[^ก-ฮA-Za-z0-9]", "", plate)

    return plate


def upload_to_drive(filepath, filename):
    """Upload image to Google Drive folder."""
    gfile = drive.CreateFile({'title': filename, 'parents': [{'id': FOLDER_ID}]})
    gfile.SetContentFile(filepath)
    gfile.Upload()
    return gfile['alternateLink']


def detect_plate(img):
    """Run EasyOCR and return plate text."""
    results = reader.readtext(img)
    for box, text, prob in results:
        if len(text) >= 3:
            return text
    return None


def get_last_record(plate):
    """
    Return last record of the plate from Google Sheet.
    Columns:
    A=license, B=type, C=timestamp, D=image_url, E=status
    """
    data = sheet.get_all_records()
    last = None
    for row in data:
        if row["license"] == plate:
            last = row
    return last   # None if not found


def determine_entry_exit(plate):
    """
    Decide next event: enter or exit.
    Rules:
    - If plate not found → enter
    - If last = exit → enter
    - If last = enter → exit
    """
    last = get_last_record(plate)

    if last is None:
        return "enter"  # first time seen

    last_type = last["type"]

    if last_type == "exit":
        return "enter"
    else:
        return "exit"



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
#       API: /upload
# ============================

@app.route('/upload', methods=['POST'])
def upload():
    jpg = request.data
    print("📸 Received:", len(jpg), "bytes")

    # Decode
    img = cv2.imdecode(np.frombuffer(jpg, np.uint8), cv2.IMREAD_COLOR)

    # Save temp file
    timestamp = int(time.time())
    filename = f"plate_{timestamp}.jpg"
    filepath = os.path.join(".", filename)
    cv2.imwrite(filepath, img)

    # Detect plate
    plate_raw = detect_plate(img)
    plate = normalize_plate(plate_raw)

    print(f"Raw plate: {plate_raw}")
    print(f"Normalized plate: {plate}")

    if plate:
        print("✅ Plate detected:", plate)

        # Upload image to Google Drive
        image_url = upload_to_drive(filepath, filename)

        # Decide enter/exit
        type_ = determine_entry_exit(plate)

        # Add to Google Sheet
        time_str = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(timestamp))
        sheet.append_row([plate, type_, time_str, image_url, "success"])

        # Email notify
        send_email(plate, image_url, time_str)

        return "success"

    else:
        print("❌ No plate detected — skipping Drive/Sheet update")
        return "fail"



# RUN SERVER
app.run(host="0.0.0.0", port=5000)