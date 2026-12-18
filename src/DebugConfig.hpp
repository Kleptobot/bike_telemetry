#ifndef DEBUGCONFIG_H
#define DEBUGCONFIG_H

#ifndef DEBUG_INVALIDATE
#define DEBUG_INVALIDATE 0
#endif

#ifndef DEBUG_GPS
#define DEBUG_GPS 0 
#endif

#ifndef DEBUG_INPUTS
#define DEBUG_INPUTS 0
#endif

#ifndef DEBUG_BLUETOOTH
#define DEBUG_BLUETOOTH 0
#endif

// Writes a bounded Bluetooth event trace to /bt_diag.csv on the SD card.
#ifndef DEBUG_BT_DIAG
#define DEBUG_BT_DIAG 0
#endif

// Writes unfiltered 10 Hz IMU samples to /imu_trace.csv on the SD card.
#ifndef DEBUG_IMU_TRACE
#define DEBUG_IMU_TRACE 0
#endif

// Writes raw and compensated DPS368 FIFO samples to /dps_trace.csv.
#ifndef DEBUG_DPS_TRACE
#define DEBUG_DPS_TRACE 0
#endif

#ifndef DEBUG_I2C
#define DEBUG_I2C 0
#endif

extern const bool ENABLE_INVALIDATE_DEBUG;
extern const bool ENABLE_GPS_DEBUG;
extern const bool ENABLE_INPUTS_DEBUG;
extern const bool ENABLE_BLUETOOTH_DEBUG;
extern const bool ENABLE_BT_DIAG;
extern const bool ENABLE_IMU_TRACE;
extern const bool ENABLE_DPS_TRACE;
extern const bool ENABLE_I2C_DEBUG;

#endif /* DEBUGCONFIG_H */