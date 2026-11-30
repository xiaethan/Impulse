"""Simulate one piece of raw oarlock samples and store them in raw_data_simulation.

The stream matches the live oarlock: 20 samples a second, the same rate as the
ADS1220. Each row is what the firmware prints before any stroke is calculated.

  raw_value   strain-gauge counts. The unloaded bridge sits near -347000, the
              same neighborhood as the esp32_test capture. Gate force makes
              the reading more negative, because force = raw_counts / 1000.
  angle       oar angle in degrees from square. 0 is perpendicular to the boat.
              The catch is negative (blade toward the bow). The finish is
              positive (blade toward the stern).
  accel_*     accelerometer, in g, in the oar frame. The chip is fixed to the
              oar, 35 mm outboard of the pin, so these axes yaw with the oar
              and include the chip's own rotation about the pin.
  gyro_*      gyroscope, in degrees/second, in that same oar frame.

The encoder angle is what the screen uses to turn this back into the boat's
forward acceleration.
"""

from __future__ import annotations

import math
import os
import random
from datetime import datetime, timedelta
from zoneinfo import ZoneInfo

import psycopg

HZ = 20
SECONDS = 90
DT = 1.0 / HZ
CATCH_DEG = -58.0
FINISH_DEG = 36.0
DRIVE_S = 0.70
PEAK_FORCE_N = 680.0
FORCE_PEAK_AT = 0.22
BASELINE_COUNTS = -347_000
COUNTS_PER_NEWTON = -1000
IMU_FROM_PIN_M = 0.035
G = 9.80665


def _cross(a, b):
    return (
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    )


def sensor_frame(angle_deg, surge, sway, heave, pitch_deg, roll_deg, roll_rate, pitch_rate, yaw_rate, oar_rate, prev_rate, dt):
    """What the oar-mounted IMU reports for one boat-frame sample.

    Surge, sway, and heave are in g. Rates are degrees/second. The returned
    acceleration is specific force in g, and the gyro is degrees/second,
    both along the oar's axes.
    """
    theta = math.radians(angle_deg)
    shaft = (-math.sin(theta), math.cos(theta), 0.0)
    side = (-math.cos(theta), -math.sin(theta), 0.0)
    pitch = math.radians(pitch_deg)
    roll = math.radians(roll_deg)
    rate = (
        math.radians(roll_rate),
        math.radians(pitch_rate),
        math.radians(yaw_rate + oar_rate),
    )
    if prev_rate is None or dt <= 0.0:
        alpha = (0.0, 0.0, 0.0)
    else:
        alpha = tuple((rate[i] - prev_rate[i]) / dt for i in range(3))
    radius = tuple(IMU_FROM_PIN_M * shaft[i] for i in range(3))
    spin = _cross(rate, radius)
    rotational = tuple(_cross(alpha, radius)[i] + _cross(rate, spin)[i] for i in range(3))
    linear = (surge * G, sway * G, heave * G)
    at_chip = tuple(linear[i] + rotational[i] for i in range(3))
    specific = (
        at_chip[0] / G + math.sin(pitch),
        at_chip[1] / G + math.sin(roll),
        at_chip[2] / G + math.cos(pitch) * math.cos(roll),
    )
    accel = (
        specific[0] * shaft[0] + specific[1] * shaft[1] + specific[2] * shaft[2],
        specific[0] * side[0] + specific[1] * side[1] + specific[2] * side[2],
        specific[2],
    )
    rate_deg = tuple(math.degrees(v) for v in rate)
    gyro = (
        rate_deg[0] * shaft[0] + rate_deg[1] * shaft[1] + rate_deg[2] * shaft[2],
        rate_deg[0] * side[0] + rate_deg[1] * side[1] + rate_deg[2] * side[2],
        rate_deg[2],
    )
    return accel, gyro, rate


def connect():
    url = os.environ.get("DATABASE_URL")
    if url:
        return psycopg.connect(url)
    return psycopg.connect(
        host="localhost",
        port=5432,
        dbname="impulse",
        user="ethanxia",
        password=os.environ.get("PGPASSWORD"),
    )


def drive_force(u: float, peak: float) -> float:
    """Front-loaded gate force. It spikes just after the catch, then falls to the finish."""
    if u <= 0.0:
        return 0.0
    shape = (u / FORCE_PEAK_AT) * math.exp(1.0 - u / FORCE_PEAK_AT)
    return peak * shape


def eased(u: float) -> float:
    """Zero angular velocity at both ends of the drive and the recovery."""
    u = min(1.0, max(0.0, u))
    return (1.0 - math.cos(math.pi * u)) / 2.0


def pose(local: float, period: float, catch: float, finish: float, peak: float) -> dict:
    drive = min(DRIVE_S, period * 0.45)
    recovery = period - drive
    if local < drive:
        u = local / drive
        angle = catch + (finish - catch) * eased(u)
        force = drive_force(u, peak)
        surge = -0.20 * math.exp(-u / 0.07) + 0.14 * math.sin(math.pi * u) ** 1.1
        heave = -0.030 * math.exp(-u / 0.08) + 0.020 * math.sin(math.pi * u)
        pitch = 0.9 - 1.5 * u
        yaw = 1.3 * math.sin(math.pi * u)
    else:
        v = (local - drive) / recovery
        angle = finish + (catch - finish) * eased(v)
        force = 14.0 * math.sin(math.pi * v)
        surge = 0.035 * (1.0 - v) - 0.07 * v * v
        heave = 0.008 * math.sin(math.pi * v)
        pitch = -0.6 + 1.5 * v
        yaw = 0.2 * (1.0 - v)
    roll = 2.8 * (force / PEAK_FORCE_N) * math.sin(math.radians(angle))
    sway = 0.055 * (force / PEAK_FORCE_N) * math.sin(math.radians(angle))
    return {
        "angle": angle,
        "force": force,
        "surge": surge,
        "sway": sway,
        "heave": heave,
        "roll": roll,
        "pitch": pitch,
        "yaw": yaw,
        "drive": local < drive,
    }


def simulate(start: datetime) -> list[tuple]:
    rng = random.Random(7)
    rows = []
    stroke = 0
    local = 0.0
    period = 60.0 / 28.0
    stroke_start = True
    previous = None
    prev_rate = None
    for index in range(int(SECONDS * HZ)):
        t = index * DT
        if stroke_start:
            rate = 28.0 + 1.4 * math.sin(stroke / 3.0) + 0.6 * math.sin(stroke / 7.0)
            period = 60.0 / rate
            stroke_start = False
        catch = CATCH_DEG + 1.1 * math.sin(stroke / 2.0)
        finish = FINISH_DEG + 0.9 * math.sin(stroke / 2.5)
        peak = PEAK_FORCE_N * (0.94 + 0.06 * math.sin(stroke / 4.0))
        sample = pose(local, period, catch, finish, peak)
        if previous is None:
            roll_rate = pitch_rate = yaw_rate = oar_rate = 0.0
        else:
            roll_rate = (sample["roll"] - previous["roll"]) / DT
            pitch_rate = (sample["pitch"] - previous["pitch"]) / DT
            yaw_rate = (sample["yaw"] - previous["yaw"]) / DT
            oar_rate = (sample["angle"] - previous["angle"]) / DT
        accel, gyro, prev_rate = sensor_frame(
            sample["angle"],
            sample["surge"],
            sample["sway"],
            sample["heave"],
            sample["pitch"],
            sample["roll"],
            roll_rate,
            pitch_rate,
            yaw_rate,
            oar_rate,
            prev_rate,
            DT,
        )
        accel_x = accel[0] + rng.uniform(-0.008, 0.008)
        accel_y = accel[1] + rng.uniform(-0.008, 0.008)
        accel_z = accel[2] + rng.uniform(-0.008, 0.008)
        gyro_x = gyro[0] + rng.uniform(-0.4, 0.4)
        gyro_y = gyro[1] + rng.uniform(-0.3, 0.3)
        gyro_z = gyro[2] + rng.uniform(-0.3, 0.3)
        raw_value = int(round(BASELINE_COUNTS + sample["force"] * COUNTS_PER_NEWTON + rng.uniform(-180, 180)))
        rows.append(
            (
                start + timedelta(seconds=t),
                raw_value,
                sample["angle"],
                accel_x,
                accel_y,
                accel_z,
                gyro_x,
                gyro_y,
                gyro_z,
            )
        )
        previous = sample
        local += DT
        if local >= period:
            local -= period
            stroke += 1
            stroke_start = True
    return rows


def summarize(rows: list[tuple]) -> None:
    """Print one line per stroke so the catch, the force peak, and the finish are visible."""
    stroke = 0
    local_rows: list[tuple] = []
    period = 60.0 / 28.0
    local = 0.0
    stroke_start = True

    def flush(group: list[tuple]) -> None:
        if not group:
            return
        angles = [row[2] for row in group]
        raws = [row[1] for row in group]
        catch_i = min(range(len(group)), key=lambda i: angles[i])
        finish_i = max(range(len(group)), key=lambda i: angles[i])
        peak_i = min(range(len(group)), key=lambda i: raws[i])
        catch_ax = group[catch_i][3]
        mid = group[len(group) // 3]
        print(
            f"stroke {stroke:3d}  catch {angles[catch_i]:6.1f}°  finish {angles[finish_i]:5.1f}°  "
            f"peak raw {raws[peak_i]:8d} at {angles[peak_i]:6.1f}°  "
            f"sensor ax catch {catch_ax:+.3f} g  early drive {mid[3]:+.3f} g"
        )

    for row in rows:
        if stroke_start:
            rate = 28.0 + 1.4 * math.sin(stroke / 3.0) + 0.6 * math.sin(stroke / 7.0)
            period = 60.0 / rate
            stroke_start = False
        local_rows.append(row)
        local += DT
        if local >= period:
            flush(local_rows)
            local_rows = []
            local -= period
            stroke += 1
            stroke_start = True
    flush(local_rows)


def main() -> None:
    start = datetime(2026, 11, 28, 9, 0, tzinfo=ZoneInfo("America/New_York"))
    rows = simulate(start)
    with connect() as conn:
        with conn.cursor() as cur:
            cur.execute("DROP TABLE IF EXISTS raw_sensor_data")
            cur.execute(
                """
                CREATE TABLE IF NOT EXISTS raw_data_simulation (
                  id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
                  sampled_at timestamptz NOT NULL,
                  raw_value integer NOT NULL,
                  angle double precision NOT NULL,
                  accel_x double precision NOT NULL,
                  accel_y double precision NOT NULL,
                  accel_z double precision NOT NULL,
                  gyro_x double precision NOT NULL,
                  gyro_y double precision NOT NULL,
                  gyro_z double precision NOT NULL
                )
                """
            )
            cur.execute(
                """
                CREATE INDEX IF NOT EXISTS raw_data_simulation_sampled_at_idx
                  ON raw_data_simulation (sampled_at)
                """
            )
            cur.execute("TRUNCATE raw_data_simulation RESTART IDENTITY")
            with cur.copy(
                "COPY raw_data_simulation "
                "(sampled_at, raw_value, angle, accel_x, accel_y, accel_z, gyro_x, gyro_y, gyro_z) "
                "FROM STDIN"
            ) as copy:
                for row in rows:
                    copy.write_row(row)
        conn.commit()
    print(f"wrote {len(rows)} samples at {HZ} Hz to raw_data_simulation, starting {start.isoformat()}")
    summarize(rows)


if __name__ == "__main__":
    main()
