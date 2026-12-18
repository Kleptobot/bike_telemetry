# OBike host simulator.
#
#   mingw32-make            build (SDL if available, otherwise headless-only)
#   mingw32-make headless   force the no-SDL build
#   mingw32-make run        build and launch
#   mingw32-make clean
#
# Deliberately links the SAME vendored library sources the firmware uses
# (Adafruit_GFX, ArduinoJson, TinyGPSPlus) out of .pio/libdeps rather than
# vendoring a second copy, so the simulator cannot drift from the device
# build. Run `pio run` once first to populate that directory.

# Locate a host compiler. If g++ is not on PATH, fall back to the MinGW-w64
# that `winget install BrechtSanders.WinLibs.POSIX.UCRT` drops into LOCALAPPDATA,
# so the build works without the user having to edit their PATH.
# $(LOCALAPPDATA) arrives with backslashes, which the shell strips as escapes.
LOCALAPPDATA_FWD := $(subst \,/,$(LOCALAPPDATA))
WINLIBS := $(LOCALAPPDATA_FWD)/Microsoft/WinGet/Packages/BrechtSanders.WinLibs.POSIX.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe/mingw64/bin
ifeq ($(shell command -v g++ 2>/dev/null),)
  ifneq ($(wildcard $(WINLIBS)/g++.exe),)
    CXX := $(WINLIBS)/g++.exe
    export PATH := $(WINLIBS):$(PATH)
  endif
endif
CXX      ?= g++
ROOT     := ..
LIBDEPS  := $(ROOT)/.pio/libdeps/seeed-xiao-afruitnrf52-nrf52840-sense
GFX      := $(LIBDEPS)/Adafruit GFX Library
AJSON    := $(LIBDEPS)/ArduinoJson/src
TINYGPS  := $(LIBDEPS)/TinyGPSPlus/src
YXML     := $(LIBDEPS)/LibYxml

BUILD    := build
BIN      := $(BUILD)/obike-sim

INCLUDES := -Istubs -Ihost -I$(ROOT)/src -I"$(GFX)" -I"$(AJSON)" -I"$(TINYGPS)" -I"$(YXML)"
CXXFLAGS := -std=gnu++17 -DARDUINO=10800 -DOBIKE_SIMULATOR=1 -g -O1 -Wall -Wextra -Wno-unused-parameter $(INCLUDES)
LDFLAGS  :=

# --- SDL detection --------------------------------------------------------
# Preference order:
#   1. a local SDL2 unpacked under third_party/ (see tools/get-sdl2.sh)
#   2. sdl2-config on PATH
#   3. a bare -lSDL2 probe
# If none work the build silently drops to headless, which still runs.
SDL_LOCAL := $(firstword $(wildcard third_party/SDL2-*/x86_64-w64-mingw32))
ifneq ($(SDL_LOCAL),)
  SDL_CFLAGS := -I$(SDL_LOCAL)/include -I$(SDL_LOCAL)/include/SDL2 -Dmain=SDL_main
  # Deliberately NOT -mwindows: that hides the console, and the firmware's
  # Serial output is half the point of running the simulator.
  SDL_LIBS   := -L$(SDL_LOCAL)/lib -lmingw32 -lSDL2main -lSDL2
  SDL_DLL    := $(SDL_LOCAL)/bin/SDL2.dll
else
  SDL_CFLAGS := $(shell sdl2-config --cflags 2>/dev/null)
  SDL_LIBS   := $(shell sdl2-config --libs 2>/dev/null)
  ifeq ($(strip $(SDL_LIBS)),)
    HAVE_SDL := $(shell echo "int main(){return 0;}" | $(CXX) -x c++ - -lSDL2main -lSDL2 -o /dev/null 2>/dev/null && echo yes)
    ifeq ($(HAVE_SDL),yes)
      SDL_LIBS := -lmingw32 -lSDL2main -lSDL2
    endif
  endif
endif
ifneq ($(strip $(SDL_LIBS)),)
  CXXFLAGS += -DSIM_USE_SDL $(SDL_CFLAGS)
  LDFLAGS  += $(SDL_LIBS)
endif

# --- Sources --------------------------------------------------------------
# Firmware sources that compile unmodified on the host. Note what is ABSENT:
#   src/HAL/HAL.cpp     replaced by host/SimHAL.cpp
#   src/HAL/LC76G.cpp   I2C GNSS transport; the sim feeds NMEA directly
# Everything else -- including the CSC/CPS/HRM parsers and both loggers --
# is the real thing.
FW_SRCS := \
  $(ROOT)/src/App.cpp \
  $(ROOT)/src/App/SettingsStore.cpp \
  $(ROOT)/src/App/InputCallbacks.cpp \
  $(ROOT)/src/App/TelemetryPublisher.cpp \
  $(ROOT)/src/App/RideController.cpp \
  $(ROOT)/src/main.cpp \
  $(ROOT)/src/display/Display.cpp \
  $(ROOT)/src/Fusion/AltitudeFusion.cpp \
  $(ROOT)/src/Fusion/FitnessFusion.cpp \
  $(ROOT)/src/Fusion/FtpEstimator.cpp \
  $(ROOT)/src/Fusion/Fusion.cpp \
  $(ROOT)/src/HAL/InputSystem.cpp \
  $(ROOT)/src/HAL/DpsDiagnostics.cpp \
  $(ROOT)/src/HAL/ImuDiagnostics.cpp \
  $(ROOT)/src/HAL/Sensors.cpp \
  $(ROOT)/src/HAL/SDCard.cpp \
  $(ROOT)/src/HAL/button.cpp \
  $(ROOT)/src/HAL/Bluetooth/BluetoothSystem.cpp \
  $(ROOT)/src/HAL/Bluetooth/BluetoothDiagnostics.cpp \
  $(ROOT)/src/HAL/Bluetooth/BT_Device.cpp \
  $(ROOT)/src/HAL/Bluetooth/csc.cpp \
  $(ROOT)/src/HAL/Bluetooth/cps.cpp \
  $(ROOT)/src/HAL/Bluetooth/hrm.cpp \
  $(ROOT)/src/Loggers/FITLogger.cpp \
  $(ROOT)/src/Loggers/FITWriter.cpp \
  $(ROOT)/src/Loggers/FitLogParser.cpp \
  $(ROOT)/src/Loggers/TCXLogger.cpp \
  $(ROOT)/src/Loggers/TcxLogParser.cpp \
  $(ROOT)/src/Loggers/CSVLogger.cpp \
  $(ROOT)/src/Loggers/CsvLogParser.cpp \
  $(ROOT)/src/ui/UIManager.cpp \
  $(ROOT)/src/ui/Screens/BikeStatsScreen.cpp \
  $(ROOT)/src/ui/Screens/BiometricsScreen.cpp \
  $(ROOT)/src/ui/Screens/DisplayEditScreen.cpp \
  $(ROOT)/src/ui/Screens/GPSScreen.cpp \
  $(ROOT)/src/ui/Screens/LogListScreen.cpp \
  $(ROOT)/src/ui/Screens/LogSummaryScreen.cpp \
  $(ROOT)/src/ui/Screens/TimeEditScreen.cpp \
  $(ROOT)/src/ui/Widgets/DateWidget.cpp \
  $(ROOT)/src/ui/Widgets/DurationWidget.cpp \
  $(ROOT)/src/ui/Widgets/SelectableText.cpp \
  $(ROOT)/src/ui/Widgets/SelectableTextIcon.cpp \
  $(ROOT)/src/ui/Widgets/TimeWidget.cpp

STUB_SRCS := \
  stubs/Arduino.cpp \
  stubs/SdFat.cpp \
  stubs/RTClib.cpp \
  stubs/bluefruit.cpp \
  stubs/Dps3xx.cpp \
  stubs/Adafruit_ST7789.cpp \
  stubs/Adafruit_MCP23X17.cpp

HOST_SRCS := host/SimHAL.cpp host/SimLC76G.cpp host/main.cpp

LIB_SRCS := "$(GFX)/Adafruit_GFX.cpp" "$(TINYGPS)/TinyGPS++.cpp" "$(YXML)/yxml.c"

# LIB_SRCS is kept OUT of the prerequisite list: those paths contain spaces
# ("Adafruit GFX Library"), which make cannot express as prerequisites. They
# are vendored and effectively immutable, so losing change-tracking on them
# costs nothing; they are still passed to the compiler in the recipe.
SRCS := $(FW_SRCS) $(STUB_SRCS) $(HOST_SRCS)

.PHONY: all headless run altitude-replay imu-diagnostics-smoke dps-diagnostics-smoke clean
all: $(BIN)

$(BIN): $(SRCS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(SRCS) $(LIB_SRCS) -o $(BIN) $(LDFLAGS)
ifneq ($(SDL_DLL),)
	@cp -f "$(SDL_DLL)" $(BUILD)/ 2>/dev/null || true
endif
	@echo "built $(BIN)"

headless:
	@$(MAKE) all SDL_LIBS= SDL_CFLAGS=

ALTITUDE_REPLAY_BIN := $(BUILD)/AltitudeReplay.exe
ALTITUDE_REPLAY_SRCS := \
  tests/AltitudeReplay.cpp \
  $(ROOT)/src/Fusion/Fusion.cpp \
  $(ROOT)/src/Fusion/AltitudeFusion.cpp \
  $(ROOT)/src/Fusion/FitnessFusion.cpp \
  stubs/Arduino.cpp

altitude-replay: $(ALTITUDE_REPLAY_BIN)

$(ALTITUDE_REPLAY_BIN): $(ALTITUDE_REPLAY_SRCS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(ALTITUDE_REPLAY_SRCS) -o $@
	@echo "built $@"

IMU_DIAGNOSTICS_SMOKE_BIN := $(BUILD)/ImuDiagnostics_smoke.exe
IMU_DIAGNOSTICS_SMOKE_SRCS := \
  tests/ImuDiagnostics_smoke.cpp \
  $(ROOT)/src/HAL/ImuDiagnostics.cpp \
  stubs/Arduino.cpp \
  stubs/SdFat.cpp

imu-diagnostics-smoke: $(IMU_DIAGNOSTICS_SMOKE_BIN)
	./$(IMU_DIAGNOSTICS_SMOKE_BIN)

$(IMU_DIAGNOSTICS_SMOKE_BIN): $(IMU_DIAGNOSTICS_SMOKE_SRCS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(IMU_DIAGNOSTICS_SMOKE_SRCS) -o $@
	@echo "built $@"

DPS_DIAGNOSTICS_SMOKE_BIN := $(BUILD)/DpsDiagnostics_smoke.exe
DPS_DIAGNOSTICS_SMOKE_SRCS := \
  tests/DpsDiagnostics_smoke.cpp \
  $(ROOT)/src/HAL/DpsDiagnostics.cpp \
  stubs/Arduino.cpp \
  stubs/SdFat.cpp

dps-diagnostics-smoke: $(DPS_DIAGNOSTICS_SMOKE_BIN)
	./$(DPS_DIAGNOSTICS_SMOKE_BIN)

$(DPS_DIAGNOSTICS_SMOKE_BIN): $(DPS_DIAGNOSTICS_SMOKE_SRCS)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) $(DPS_DIAGNOSTICS_SMOKE_SRCS) -o $@
	@echo "built $@"

run: $(BIN)
	./$(BIN)

clean:
	rm -rf $(BUILD)
