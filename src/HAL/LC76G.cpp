#include "LC76G.hpp"
#include "DebugConfig.hpp"
#include <numeric>
#include <string.h>
#include <cstring>

bool LC76G::begin(TwoWire* wire) {
    _wire = wire;
    _state = STATE_IDLE;
    if (ENABLE_GPS_DEBUG) {
        Serial.println("Initializing LC76G...");
        if (_storage.exists("/gpsLog.txt"))
            _storage.remove("/gpsLog.txt");
        dataFile = _storage.openFile("/gpsLog.txt", FILE_WRITE);
    }
    return true;
}

void LC76G::pollResponseTimeouts() {
    uint32_t now = millis();

    // Callbacks may queue another command, which can reallocate _responses.
    // Track the original entries by index and erase each expired entry before
    // invoking its callback so no iterator or reference survives user code.
    size_t remaining = _responses.size();
    size_t index = 0;
    while (remaining > 0 && index < _responses.size()) {
        const PendingResponse response = _responses[index];
        --remaining;

        if ((now - response.sendTimeMs) > response.timeoutMs) {
            _responses.erase(_responses.begin() + index);
            if (response.callback) {
                response.callback(0, nullptr, response.userContext);
            }
        } else {
            ++index;
        }
    }
}

void LC76G::processSentence(Sentence s) {
    if (ENABLE_GPS_DEBUG) {
        Serial.write(s.data, s.length);
        dataFile.write(s.data,s.length);
    }

    for (auto it = _responses.begin(); it != _responses.end(); ++it) {
        uint16_t index = getCommand(it->commandId);
        if (index == INVALID_COMMAND) continue;   // no table entry, nothing to match against

        if(COMMANDS[index].response) {  // <- check that response is valid before comparing it
            if (std::strncmp(s.data, COMMANDS[index].response, std::strlen(COMMANDS[index].response)) == 0) {
                // Decode the response. Both decode and callback are optional:
                // several table entries pair a non-null `response` with a null
                // `decode` (SAVE_TO_NVRAM, GET_NMEA_RATE), and sendCommand is
                // called with a null callback in a few places. Calling either
                // unconditionally branches to address 0.
                uint8_t buffer[5] = {0};
                int numArgs = 0;

                bool decoded = true;
                if (COMMANDS[index].decode) {
                    decoded = COMMANDS[index].decode(s, numArgs, buffer);
                }

                if (decoded && it->commandId == GET_NMEA_MSG_RATE && numArgs == -1) {
                    if (ENABLE_GPS_DEBUG) {
                        Serial.println("[LC76G] Ignoring echoed PAIR063 query.");
                    }
                    return;
                }

                if (!decoded) {
                    if (ENABLE_GPS_DEBUG) {
                        Serial.print("[LC76G] failed to decode response: ");
                        Serial.write(s.data, s.length);
                    }
                    ResponseCallback callback = it->callback;
                    void* userContext = it->userContext;
                    // Callbacks can enqueue commands and reallocate _responses.
                    _responses.erase(it);
                    if (callback) callback(0, nullptr, userContext);
                    return;
                }

                if (it->commandId == SET_NMEA_MSG_RATE &&
                    numArgs == 1 && buffer[0] == 1) {
                    if (ENABLE_GPS_DEBUG) {
                        Serial.println("[LC76G] NMEA rate update still processing.");
                    }
                    return;
                }

                ResponseCallback callback = it->callback;
                void* userContext = it->userContext;
                // Erase before callbacks, which may enqueue commands and reallocate _responses.
                _responses.erase(it);
                if (callback) callback(numArgs, buffer, userContext);
                return;
            }
        }
    }

  // Not a response → normal telemetry handling
  for (uint16_t i = 0; i < s.length; ++i) {
      _gps.encode(s.data[i]);
  }
}

void LC76G::update() {
    stateMachine();

    pollResponseTimeouts();

    if (_ringCount > 0) {
        processSentence(_sentences[_ringTail]);
        _ringTail = (_ringTail + 1) % MAX_QUEUED_SENTENCES;
        _ringCount--;
    }
}

LC76G::State LC76G::stateMachine() {
    uint16_t reg;

    switch (_state) {
    
    case STATE_IDLE:
        if (_errorCount > 20) {
            _errorCount = 0;
            Recovery_I2c();
        }
        if (millis() - _lastI2cAction > i2c_DELAY) {
            if(_txQueue.empty()) {
                _mode = MODE_RECEIVE;
            } else {
                TxCommand& cmd = _txQueue.front();
                memset(_txBuffer,0,MAX_BUFFER);
                memcpy(_txBuffer, cmd.data.data(), cmd.data.size());
                if (ENABLE_GPS_DEBUG) {
                    Serial.write(cmd.data.data(),cmd.data.size());
                }
                _txLength = cmd.data.size();
                _txQueue.pop();
                _mode = MODE_TRANSMIT;
            }
            _lastCycleStartMs = millis();
            _state=STATE_STEP1A_SEND;
        }
        break;
    
    case STATE_STEP1A_SEND:
        // Step 1a: Request length/buffer size register
        reg = REG_TX_LEN;
        if (_mode != MODE_RECEIVE) {
            reg = REG_RX_LEN;
        }
        // Ask: "How much data is available to read?"
        if (sendReadRequest(reg, 4)) {
            _state=STATE_STEP1A_DELAY;
        } else {
            _state=STATE_ERROR;
        }
        break;
    
    case STATE_STEP1A_DELAY:
        if (millis() - _stateEntry > i2c_DELAY)
            _state=STATE_STEP1B_READ;
        break;
    
    case STATE_STEP1B_READ:
        // Step 1b: Read length/buffer size
        if (i2cRead(ADDR_READ, _lengthBytes, 4)) {
            uint16_t length = _lengthBytes[0] | (_lengthBytes[1] << 8);
            
            if (_mode == MODE_RECEIVE) {
                if (length == 0) {
                    ++_dbgZeroLenPolls;
                    _state=STATE_IDLE;
                    break;      // break, not return: the _stateEntry bookkeeping
                                // at the bottom of this function must still run
                }
                // Limit to max read size
                _transactionLength = min(length, (uint16_t)MAX_BUFFER);
            } else {
                // MODE_TRANSMIT - check buffer size
                if (_txLength > length) {
                    _state=STATE_ERROR;
                    break;
                }
                _transactionLength = _txLength;
            }
            
            _state=STATE_STEP1B_DELAY;
        } else {
            _state=STATE_ERROR;
        }
        break;
    
    case STATE_STEP1B_DELAY:
        if (millis() - _stateEntry > i2c_DELAY)
            _state=STATE_STEP2A_SEND;
        break;
    
    case STATE_STEP2A_SEND:
        // Step 2a: Request buffer access
        if (_mode == MODE_RECEIVE) {
            // Say: "I want to read N bytes from TX buffer"
            if (sendReadRequest(REG_TX_BUF, _transactionLength)) {
                _state=STATE_STEP2A_DELAY;
            } else {
                _state=STATE_ERROR;
            }
        } else {
            // Say: "I want to write N bytes to RX buffer"
            if (sendWriteRequest(REG_RX_BUF, _transactionLength)) {
                _state=STATE_STEP2A_DELAY;
            } else {
                _state=STATE_ERROR;
            }
        }
        break;
    
    case STATE_STEP2A_DELAY:
        if (millis() - _stateEntry > i2c_DELAY)
            _state = STATE_STEP2B_TRANSACT;
        break;
    
    case STATE_STEP2B_TRANSACT:
        // Step 2b: Read or write data
        if (_mode == MODE_RECEIVE) {
            memset(_rxBuffer, 0, sizeof(_rxBuffer));
            if (readResponse(_rxBuffer, _transactionLength)) {
                // Drain-health instrumentation: the gap between completed
                // buffer reads is the module's worst-case wait.
                ++_dbgDrainCycles;
                _dbgBytesDrained += _transactionLength;
                const uint32_t nowMs = millis();
                if (_lastDrainOkMs != 0) {
                    const uint32_t gap = nowMs - _lastDrainOkMs;
                    if (gap > _dbgMaxDrainGapMs) _dbgMaxDrainGapMs = gap;
                    if (_drainGapWindowCount == DRAIN_GAP_WINDOW_SIZE) {
                        _drainGapWindowSumMs -=
                            _drainGapWindowMs[_drainGapWindowNext];
                    } else {
                        ++_drainGapWindowCount;
                    }
                    _drainGapWindowMs[_drainGapWindowNext] = gap;
                    _drainGapWindowSumMs += gap;
                    _drainGapWindowNext =
                        (_drainGapWindowNext + 1) % DRAIN_GAP_WINDOW_SIZE;
                }
                _lastDrainOkMs = nowMs;
                _state=STATE_PROCESS_RECEIVE;
            } else {
                _state=STATE_ERROR;
            }
        } else {
            if (writeData(_txBuffer, _transactionLength)) {
                if (_transactionLength>0)_state=STATE_COMPLETE_TRANSMIT;
                else _state=STATE_COMPLETE_RECEIVE;
            } else {
                _state=STATE_ERROR;
            }
        }
        break;
    
    case STATE_PROCESS_RECEIVE:
        // _CR is deliberately NOT reset here. Reads are capped at MAX_BUFFER
        // (64) bytes and NMEA sentences routinely exceed that, so a sentence
        // whose '\r' lands at the end of one read and '\n' at the start of the
        // next must carry the flag across. Clearing it here dropped every
        // sentence that straddled a read boundary -- GSV worst of all. The
        // per-character else-branch below already maintains it correctly.
        for(int i=0; i<_transactionLength;i++){
            if (_rxBuffer[i] == '$') _$found = true;             // check for '$'
            if(_$found) {
                // Add bounds check to prevent buffer overflow
                if (_NMEAlength < MAX_NMEA_LEN) {
                    _NMEAbuffer[_NMEAlength++] = _rxBuffer[i];  // push char to assembly buffer (only if '$' has been seen)
                } else {
                    // Buffer full, reset and start over
                    _$found = false;
                    _NMEAlength = 0;
                }
            }
            if(_rxBuffer[i] == '\n') {                           // LF found
                if (_CR) {
                    addSentence();                               // add sentence to queue
                } else {
                    _CR = false;                                 // CR not found
                }
            };  
            if(_rxBuffer[i] == '\r') _CR = true;                 // CR found
            else _CR = false;                                    // CR not found
        }
        
        _state=STATE_COMPLETE_RECEIVE;
        break;
    
    case STATE_COMPLETE_RECEIVE:
        if (millis() - _stateEntry > i2c_DELAY)
            _state=STATE_IDLE;
        break;

    case STATE_COMPLETE_TRANSMIT:
        if (millis() - _stateEntry > i2c_DELAY)
            _state=STATE_IDLE;
        break;
    
    case STATE_ERROR:
        if (_mode == MODE_RECEIVE) {
            _rxLength = 0;
        }
        if (millis() - _stateEntry > i2c_DELAY) {
            _errorCount +=1;
            _state=STATE_IDLE;
        }
        break;
    }

    if(_state != _state_prev) {
        _stateEntry = millis();
    }
    _state_prev = _state;

    return _state;
}

uint16_t LC76G::getReceivedData(uint8_t* buffer, uint16_t maxLength) {
    uint16_t copyLength = min(_transactionLength, maxLength);
    if (copyLength > 0) {
        memcpy(buffer, _rxBuffer, copyLength);
    }
    return copyLength;
}

bool LC76G::queueCommand(const uint8_t* data, uint16_t length) {
    if (length > MAX_BUFFER) {
        return false;
    }

    _txQueue.emplace(data, length);
    
    return true;
}

bool LC76G::i2cWrite(uint8_t addr, const uint8_t* data, uint16_t length) {
    ++_dbgTxCount;
    _wire->beginTransmission(addr);
    _wire->write(data, length);
    return (_wire->endTransmission() == 0);
}

bool LC76G::i2cRead(uint8_t addr, uint8_t* data, uint16_t length) {
    ++_dbgTxCount;
    uint16_t received = _wire->requestFrom(addr, length);
    if (received != length) {
        return false;
    }
    
    for (uint16_t i = 0; i < length; i++) {
        data[i] = _wire->read();
    }
    return true;
}

// High-level helper: Send a read request to a register
bool LC76G::sendReadRequest(uint16_t reg, uint16_t length) {
    // Build command: CMD_READ | register | length
    uint32_t requestCmd[2];
    requestCmd[0] = ((uint32_t)CMD_READ << 16) | reg;
    requestCmd[1] = length;
    
    return i2cWrite(ADDR_CR_OR_CW, (uint8_t*)requestCmd, CMD_LENGTH);
}

bool LC76G::sendWriteRequest(uint16_t reg, uint16_t length) {
    // Build command: CMD_WRITE | register | length
    uint32_t requestCmd[2];
    requestCmd[0] = ((uint32_t)CMD_WRITE << 16) | reg;
    requestCmd[1] = length;
    
    return i2cWrite(ADDR_CR_OR_CW, (uint8_t*)requestCmd, CMD_LENGTH);
}

// High-level helper: Read a response from the module
bool LC76G::readResponse(uint8_t* buffer, uint16_t length) { return i2cRead(ADDR_READ, buffer, length); }

// High-level helper: Write data to the module
bool LC76G::writeData(const uint8_t* buffer, uint16_t length) { return i2cWrite(ADDR_WRITE, buffer, length); }

int LC76G::Recovery_I2c() {
    uint8_t dummy_data = 0;
    if (i2cWrite(ADDR_CR_OR_CW, &dummy_data, 1)) {
        return 1;
    }

    if (i2cWrite(ADDR_READ, &dummy_data, 1)) {
        return 2;
    }

    if (i2cWrite(ADDR_WRITE, &dummy_data, 1)) {
        return 3;
    }

    _lastI2cAction = millis();

    return 0;
}

/**
 * Calculates the 8-bit XOR checksum for a byte array.
 * @param data Pointer to the array of unsigned characters (bytes).
 * @param length The length of the array.
 * @return The calculated 8-bit checksum.
 */
uint8_t LC76G::calculate_xor_checksum(const uint8_t* data, size_t length) {
    uint8_t checksum = 0;
    for (size_t i = 0; i < length; ++i) {
        checksum ^= data[i]; // XOR each byte with the running total
    }
    return checksum;
}

/**
 * formats a command for sending to the LC76G
 * if present queues an expected response
 * @param cmdId command to send
 * @param cb callback to fire on response
 * @param userCtx context of the response
 * @param payload payload to send with the cmd
 */
void LC76G::sendCommand(CmdId cmdId, ResponseCallback cb = nullptr, void* userCtx = nullptr, const void* payload = nullptr) {
    char buffer[64];  // allow for body + framing
    int length = 0;

    uint16_t index = getCommand(cmdId);
    if (index == INVALID_COMMAND) {
        if (ENABLE_GPS_DEBUG) {
            Serial.print("[LC76G] unknown command id: ");
            Serial.println((int)cmdId);
        }
        return;
    }

    //call this command's build function
    length = COMMANDS[index].build(buffer,sizeof(buffer),COMMANDS[index].cmd,payload);

    // snprintf returns the length it *would* have written, so a truncated
    // build reports more than the buffer holds. Checksumming that length
    // would read past the end of `buffer`.
    if (length < 0 || (size_t)length >= sizeof(buffer)) {
        if (ENABLE_GPS_DEBUG) {
            Serial.println("[LC76G] command body too long, dropped");
        }
        return;
    }

    // Compute checksum over the command body only (no '$', '*', or CRLF)
    uint8_t checksum = calculate_xor_checksum(reinterpret_cast<const uint8_t*>(buffer), length);

    // Format full NMEA sentence. Sized for the largest body plus the six
    // framing characters ('$', '*', two hex digits, CR, LF) and a NUL.
    char buffer2[sizeof(buffer) + 8];
    length = snprintf(buffer2, sizeof(buffer2), "$%s*%02X\r\n", buffer, checksum);
    if (length < 0 || (size_t)length >= sizeof(buffer2)) {
        if (ENABLE_GPS_DEBUG) {
            Serial.println("[LC76G] framed sentence too long, dropped");
        }
        return;
    }

    if (ENABLE_GPS_DEBUG) {
        Serial.print("[LC76G TX] ");
        Serial.write(buffer2, length);
    }

    queueCommand(reinterpret_cast<const uint8_t*>(buffer2), length);

    _responses.push_back({
        cmdId,
        cb,
        userCtx,
        millis(),
        COMMANDS[index].timeoutMs
    });
}

/**
 * check for well formed sentence in assembly area, iff well formed add to sentence buffer
 */
void LC76G::addSentence() {
    if (_NMEAlength > 3 && _NMEAlength <= MAX_NMEA_LEN) {
        if (_NMEAbuffer[0] == '$' && _NMEAbuffer[_NMEAlength - 2] == '\r' && _NMEAbuffer[_NMEAlength - 1] == '\n') {
            // If ring buffer is full, overwrite the oldest entry (advance tail)
            if (_ringCount == MAX_QUEUED_SENTENCES) {
                _ringTail = (_ringTail + 1) % MAX_QUEUED_SENTENCES;
                _ringCount--;
            }

            memcpy(_sentences[_ringHead].data, _NMEAbuffer, _NMEAlength);
            _sentences[_ringHead].data[_NMEAlength] = '\0';
            _sentences[_ringHead].length = _NMEAlength;

            _ringHead = (_ringHead + 1) % MAX_QUEUED_SENTENCES;
            _ringCount++;

            memset(_NMEAbuffer, 0, sizeof(_NMEAbuffer));
            _$found = false;
            _NMEAlength = 0;
        } else if (_NMEAlength >= MAX_NMEA_LEN - 1) {
            memset(_NMEAbuffer, 0, sizeof(_NMEAbuffer));
            _$found = false;
            _NMEAlength = 0;
        }
    } else if (_NMEAlength > MAX_NMEA_LEN) {
        memset(_NMEAbuffer, 0, sizeof(_NMEAbuffer));
        _$found = false;
        _NMEAlength = 0;
    }
}