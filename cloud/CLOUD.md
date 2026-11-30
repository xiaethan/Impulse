Razer Blade 14 will host AI model for chatbot. 3070 has 8 GB VRAM. Will expose ports to query the database. 

AWS S3
- we hold session data in json files, each session writes to a json that we dump to the cloud. 
- we load json files through the dashboard for historical data lookup. 


Oarlock:
- Detect session start
- open new json file
- write to json file
- close json file
- end session
- dump json file to cloud


Don't expose Ollama's port 11434 directly to the public internet. Put it behind authenticated access, preferably a private VPN or secure tunnel, and only allow your backend to communicate with it.



Layer	                Technology
Oarlock hardware	    Custom PCB + ESP32
Screen hardware	        ESP32
Local communication	    WebSockets initially; benchmark ESP-NOW
Live data	            25–100 Hz
Oarlock buffering	    RAM ring buffer
Screen recording	    microSD + NDJSON
Cloud upload	        HTTPS
Historical storage	    AWS S3

BLE fallback? if no packet within 1-2 seconds, fall back to BLE? 


S3 as storage
- .json files for web logging

RDS PostgreSQL 