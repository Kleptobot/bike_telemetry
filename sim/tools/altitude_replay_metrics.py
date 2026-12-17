#!/usr/bin/env python3
"""Compute the Phase 0 altitude/vario baseline from an OBike ride CSV."""

import argparse
import csv
import datetime
import json
import math
import statistics
from pathlib import Path


def load_rows(path):
    with open(path, newline="", encoding="utf-8-sig") as source:
        rows = []
        for row in csv.DictReader(source):
            if row.get("time", "").startswith("#"):
                continue
            rows.append(row)
    if not rows:
        raise ValueError(f"{path}: no trackpoint rows")
    return rows


def value(row, key):
    text = row.get(key, "")
    if text == "":
        return None
    result = float(text)
    return result if math.isfinite(result) else None


def valid(row, key):
    return value(row, key) == 1


def ride_timestamp_seconds(value):
    parsed = datetime.datetime.fromisoformat(value.replace("Z", "+00:00"))
    # CSVLogger writes the RTC's UTC fields with the configured offset suffix.
    # Match the replay's UTC timestamp rather than applying that suffix again.
    return parsed.replace(tzinfo=datetime.timezone.utc).timestamp()


def median_gps(rows, index, radius=2):
    samples = [
        value(rows[i], "gpsaltitude")
        for i in range(max(0, index - radius), min(len(rows), index + radius + 1))
        if valid(rows[i], "gpsvalid")
    ]
    return statistics.median(samples) if samples else None


def linear_fit(points):
    xs = [point[0] for point in points]
    ys = [point[1] for point in points]
    mean_x = statistics.fmean(xs)
    mean_y = statistics.fmean(ys)
    ss_x = sum((x - mean_x) ** 2 for x in xs)
    ss_y = sum((y - mean_y) ** 2 for y in ys)
    covariance = sum((x - mean_x) * (y - mean_y) for x, y in points)
    slope = covariance / ss_x if ss_x else 0.0
    correlation = covariance / math.sqrt(ss_x * ss_y) if ss_x and ss_y else 0.0
    return {"slope_pa_per_c": slope, "correlation": correlation}


def summary(rows):
    altitude_errors = []
    baro_errors = []
    pressure_temperature = []
    p0_values = []
    vario_values = []
    imu_vertical_velocity = []
    grades = []
    vams = []
    powers = []
    timestamp_seconds = [
        ride_timestamp_seconds(row["time"])
        for row in rows
    ]
    gaps = [
        current - previous
        for previous, current in zip(timestamp_seconds, timestamp_seconds[1:])
        if current - previous > 2.0
    ]

    for index, row in enumerate(rows):
        gps = median_gps(rows, index)
        altitude = value(row, "altitude")
        baro_altitude = value(row, "baroalt")
        if gps is not None and altitude is not None:
            altitude_errors.append(altitude - gps)
        if gps is not None and baro_altitude is not None:
            baro_errors.append(baro_altitude - gps)

        pressure = value(row, "baropressurepa")
        temperature = value(row, "barotemperaturec")
        if valid(row, "baropressurevalid") and valid(row, "barotemperaturevalid"):
            if pressure is not None and temperature is not None:
                pressure_temperature.append((temperature, pressure))

        for field, collection in (
            ("barop0pa", p0_values),
            ("vario", vario_values),
            ("imuverticalvelocity", imu_vertical_velocity),
            ("grade", grades),
            ("vam", vams),
            ("estimatedpower", powers),
        ):
            number = value(row, field)
            if number is not None:
                collection.append(number)

    if not pressure_temperature:
        raise ValueError("no valid pressure/temperature pairs")

    return {
        "trackpoint_count": len(rows),
        "timing_gaps_over_2s": {
            "count": len(gaps),
            "maximum_seconds": max(gaps) if gaps else 0.0,
        },
        "reference": "centered 5-row median of valid gpsaltitude samples",
        "fused_altitude_error_vs_smoothed_gps_m": {
            "stddev": statistics.pstdev(altitude_errors) if altitude_errors else None,
            "min": min(altitude_errors) if altitude_errors else None,
            "max": max(altitude_errors) if altitude_errors else None,
        },
        "raw_baro_altitude_error_vs_smoothed_gps_m": {
            "stddev": statistics.pstdev(baro_errors) if baro_errors else None,
            "mean": statistics.fmean(baro_errors) if baro_errors else None,
        },
        "p0_pa": {"min": min(p0_values), "max": max(p0_values)},
        "pressure_vs_temperature_method": (
            "ordinary least squares using all valid per-row pressure/temperature pairs"
        ),
        "pressure_vs_temperature": linear_fit(pressure_temperature),
        "vario_ms": {"stddev": statistics.pstdev(vario_values)},
        "imu_vertical_velocity_ms": {
            "mean": statistics.fmean(imu_vertical_velocity)
        },
        "total_ascent_descent_m": {
            "ascent": value(rows[-1], "totalascent"),
            "descent": value(rows[-1], "totaldescent"),
        },
        "grade_pct": {"min": min(grades), "max": max(grades)},
        "vam_m_per_hour": {"min": min(vams), "max": max(vams)},
        "estimated_power_w": {"max": max(powers)},
    }


def replay_comparison(rows, replay_path):
    replay_rows = load_rows(replay_path)
    if len(rows) != len(replay_rows):
        raise ValueError(
            f"replay row count {len(replay_rows)} does not match ride row count {len(rows)}"
        )

    output = {}
    imu_trace_present = bool(replay_rows) and all(
        value(row, "imu_trace_present") == 1 for row in replay_rows
    )
    for logged, replayed in (
        ("altitude", "replay_altitude"),
        ("vario", "replay_vario"),
        ("barop0pa", "replay_barop0pa"),
        ("baroalt", "replay_baroalt"),
    ):
        errors = []
        for source, result in zip(rows, replay_rows):
            source_ms = round(ride_timestamp_seconds(source["time"]) * 1000)
            replay_ms = value(result, "time")
            if replay_ms is None or int(replay_ms) != source_ms:
                raise ValueError("replay timestamps do not align with the ride CSV")
            expected = value(source, logged)
            actual = value(result, replayed)
            if expected is not None and actual is not None:
                errors.append(actual - expected)
        output[logged] = {
            "count": len(errors),
            "mean_absolute_error": statistics.fmean(abs(err) for err in errors)
            if errors
            else None,
            "rmse": math.sqrt(statistics.fmean(err * err for err in errors))
            if errors
            else None,
            "max_absolute_error": max(map(abs, errors)) if errors else None,
        }
    return {
        "imu_trace_present": imu_trace_present,
        "altitude_comparison_note": (
            "Includes paired 10 Hz IMU samples."
            if imu_trace_present
            else "No 10 Hz IMU trace supplied; altitude comparison excludes IMU updates."
        ),
        "channels": output,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ride_csv")
    parser.add_argument("--replay", help="AltitudeReplay output CSV to compare")
    parser.add_argument("--output", help="write JSON metrics to this path")
    args = parser.parse_args()

    rows = load_rows(args.ride_csv)
    result = {"baseline": summary(rows)}
    if args.replay:
        result["replay_comparison"] = replay_comparison(rows, args.replay)

    encoded = json.dumps(result, indent=2, sort_keys=True) + "\n"
    if args.output:
        output_path = Path(args.output)
        output_path.parent.mkdir(parents=True, exist_ok=True)
        output_path.write_text(encoded, encoding="utf-8")
        print(f"wrote {output_path}")
    else:
        print(encoded, end="")


if __name__ == "__main__":
    main()
