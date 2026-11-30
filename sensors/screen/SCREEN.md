# Screen

Freenove ESP32-S3 Display, 4.0 inch, model FNK0104 ([Amazon B0H6W1HJSG](https://www.amazon.com/dp/B0H6W1HJSG)). The glass is a 320×480 IPS panel on SPI, with 16 MB flash and 8 MB PSRAM. The USB port on this Mac is `/dev/cu.usbmodem2101`.

`pio device monitor` does not choose a program. It only shows what was last uploaded. The sample replay is `display_out_test.cpp` still running on the board.

## Live chart

From `sensors/screen`:

```bash
pio run -t upload
```

That uploads `display_out.cpp`. The screen reads each raw sample from the oarlock and calculates the stroke: power, catch and finish, stroke rate, oar speed, slip, and drive and recovery. Power is the current stroke. Acceleration is the boat's forward acceleration as it happens, with the oar's rotation taken out of the IMU. A normal upload always selects this program. The replay upload is a separate command, below.

## Wi-Fi link

Power the oarlock first. It hosts a network named `Oarlock-Server`, password `password123`, at `192.168.4.1`. The screen joins that network and reads each sample from `http://192.168.4.1/data`. The chart draws those readings.

Upload the oarlock, then the screen:

```bash
cd sensors/oarlock && pio run -t upload
cd sensors/screen && pio run -t upload
```

## Play the saved recording

From `sensors/screen`:

```bash
pio run -e freenove_s3_replay -t upload
```

The board then plays the stored `esp32_test` rows on its own. Reset it to play them again. To return to the live chart, run `pio run -t upload`.

## Simulator

From `tests/simulator`:

```bash
python3 serve.py
```

That compiles `src/chart.cpp` and `src/display_out.cpp` and opens [http://127.0.0.1:8765](http://127.0.0.1:8765). The page is the frame those files draw, at the 480×320 size in `include/config.h`. Save a change to either file and the preview rebuilds. Stop it with Ctrl-C.
