
from flask import Flask, render_template, request, jsonify
import sqlite3
import json
from pathlib import Path
from datetime import datetime
import threading
import paho.mqtt.client as mqtt

app = Flask(__name__)

DATABASE = Path(__file__).parent / "suggestions.db"

MQTT_BROKER = "broker.emqx.io"
MQTT_PORT = 1883
MQTT_TOPIC = "bit/suggestlink/messages"


def get_db_connection():
    connection = sqlite3.connect(DATABASE)
    connection.row_factory = sqlite3.Row
    return connection


def initialize_database():
    connection = get_db_connection()

    connection.execute("""
        CREATE TABLE IF NOT EXISTS messages (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            category TEXT NOT NULL,
            message_text TEXT,
            audio_file TEXT,
            created_at TEXT NOT NULL,
            message_type TEXT DEFAULT 'Text',
            voice_present INTEGER DEFAULT 0,
            voice_sample_count INTEGER DEFAULT 0,
            voice_audio_transmitted INTEGER DEFAULT 0
        )
    """)

    existing_columns = [
        row["name"] for row in
        connection.execute("PRAGMA table_info(messages)").fetchall()
    ]

    new_columns = {
        "message_type": "TEXT DEFAULT 'Text'",
        "voice_present": "INTEGER DEFAULT 0",
        "voice_sample_count": "INTEGER DEFAULT 0",
        "voice_audio_transmitted": "INTEGER DEFAULT 0"
    }

    for column, definition in new_columns.items():
        if column not in existing_columns:
            connection.execute(
                f"ALTER TABLE messages ADD COLUMN {column} {definition}"
            )

    connection.commit()
    connection.close()


def save_message(data):
    category = data.get("category", "Other")
    message_text = data.get("message", "")

    if category == "Comment":
        category = "Suggestion"

    if category not in ["Suggestion", "Complaint", "Other"]:
        print("MQTT message rejected: Invalid category")
        return

    if not isinstance(message_text, str):
        message_text = ""

    voice_present = bool(data.get("voice_present", False))
    message_type = data.get("message_type")

    if message_type not in ["Text", "Voice", "Both"]:
        message_type = "Voice" if voice_present else "Text"

    voice_sample_count = data.get("voice_sample_count", 0)

    if not isinstance(voice_sample_count, int):
        voice_sample_count = 0

    voice_audio_transmitted = bool(
        data.get("voice_audio_transmitted", False)
    )

    connection = get_db_connection()

    connection.execute("""
        INSERT INTO messages (
            category,
            message_text,
            audio_file,
            created_at,
            message_type,
            voice_present,
            voice_sample_count,
            voice_audio_transmitted
        )
        VALUES (?, ?, ?, ?, ?, ?, ?, ?)
    """, (
        category,
        message_text,
        None,
        datetime.now().isoformat(timespec="seconds"),
        message_type,
        int(voice_present),
        voice_sample_count,
        int(voice_audio_transmitted)
    ))

    connection.commit()
    connection.close()

    print("MQTT MESSAGE SAVED TO DASHBOARD DATABASE")
    print("Category:", category)
    print("Type:", message_type)
    print("Message:", message_text)


def on_connect(client, userdata, flags, reason_code, properties):
    if reason_code == 0:
        print("Connected to MQTT broker!")
        client.subscribe(MQTT_TOPIC)
        print("Subscribed to:", MQTT_TOPIC)
    else:
        print("MQTT connection failed:", reason_code)


def on_message(client, userdata, msg):
    try:
        data = json.loads(msg.payload.decode("utf-8"))
        print("MQTT message received:", data)
        save_message(data)

    except Exception as error:
        print("Error processing MQTT message:", error)


def start_mqtt():
    client = mqtt.Client(
        callback_api_version=mqtt.CallbackAPIVersion.VERSION2,
        client_id="BiT_SuggestLink_Dashboard"
    )

    client.on_connect = on_connect
    client.on_message = on_message

    client.connect_async(MQTT_BROKER, MQTT_PORT, 60)
    client.loop_start()

    return client


@app.route("/")
def home():
    return render_template("index.html")


@app.route("/api/messages", methods=["GET"])
def get_messages():
    connection = get_db_connection()

    messages = connection.execute(
        "SELECT * FROM messages ORDER BY id DESC"
    ).fetchall()

    connection.close()

    return jsonify([dict(message) for message in messages])


@app.route("/api/messages", methods=["POST"])
def receive_message():
    data = request.get_json(silent=True)

    if not isinstance(data, dict):
        return jsonify({"error": "Invalid message data"}), 400

    category = data.get("category", "Other")

    if category not in ["Suggestion", "Complaint", "Other"]:
        return jsonify({"error": "Invalid category"}), 400

    save_message(data)

    return jsonify({"status": "success"}), 201


initialize_database()

if __name__ == "__main__":
    mqtt_client = start_mqtt()
    app.run(debug=False, host="0.0.0.0", port=5000)
