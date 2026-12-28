#ifndef FLIGHT_LOG_H
#define FLIGHT_LOG_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// A flight log holds the raw UDP packets of one flight with their timing, so a
// flight can be replayed through the same parsing and video code as a live one.
//
// File layout, all integers little-endian:
//   header: "TELLOREC", u32 version, u64 start time (Unix, milliseconds)
//   record: u64 microseconds since start, u8 type, u32 length, payload

enum FlightRecordType {
    RECORD_TELEMETRY = 1, // packet received on the data socket
    RECORD_CAMERA = 2,    // packet received on the camera socket
    RECORD_COMMAND = 3    // packet sent to the drone, including stick positions
};

struct FlightRecord {
    uint64_t time_us;
    uint8_t type;
    std::vector<uint8_t> payload;
};

class FlightRecorder {
public:
    FlightRecorder() : file(nullptr), stopping(false), recording(false), dropped(0) {}
    ~FlightRecorder() { stop(); }
    FlightRecorder(const FlightRecorder&) = delete;
    FlightRecorder& operator=(const FlightRecorder&) = delete;

    // Never overwrites: fails if the file already exists.
    bool start(const char *path);
    void stop();

    // Safe to call from any thread. Only copies into memory, so a slow disk
    // cannot delay the thread that sends stick commands.
    void record(FlightRecordType type, const uint8_t *data, size_t size);

private:
    static const size_t MAX_PENDING_BYTES = 32 * 1024 * 1024;

    FILE *file;
    std::thread writer;
    std::mutex mutex;
    std::condition_variable wake;
    std::vector<uint8_t> pending;
    bool stopping;
    std::atomic<bool> recording;
    unsigned long dropped;
    std::chrono::steady_clock::time_point start_time;

    void write_loop();
};

class FlightLogReader {
public:
    FlightLogReader() : file(nullptr) {}
    ~FlightLogReader() { close(); }
    FlightLogReader(const FlightLogReader&) = delete;
    FlightLogReader& operator=(const FlightLogReader&) = delete;

    bool open(const char *path);
    // Returns false at the end, or at a record cut short by a crash.
    bool next(FlightRecord &record);
    void close();

private:
    FILE *file;
};

#endif // FLIGHT_LOG_H
