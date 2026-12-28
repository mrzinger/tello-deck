#include "flight_log.h"
#include <string.h>

static const char MAGIC[8] = {'T', 'E', 'L', 'L', 'O', 'R', 'E', 'C'};
static const uint32_t VERSION = 1;
static const size_t HEADER_SIZE = 20;
static const size_t RECORD_HEADER_SIZE = 13;
static const uint32_t MAX_PAYLOAD = 65536;

static void put_le(uint8_t *out, uint64_t value, int bytes)
{
    for (int i = 0; i < bytes; ++i) out[i] = value >> (8 * i) & 0xFF;
}

static uint64_t get_le(const uint8_t *in, int bytes)
{
    uint64_t value = 0;
    for (int i = 0; i < bytes; ++i) value |= static_cast<uint64_t>(in[i]) << (8 * i);
    return value;
}

bool FlightRecorder::start(const char *path)
{
    stop();
    file = fopen(path, "wbx");
    if (file == nullptr) return false;

    uint8_t header[HEADER_SIZE];
    memcpy(header, MAGIC, sizeof(MAGIC));
    put_le(&header[8], VERSION, 4);
    put_le(&header[12], std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count(), 8);
    if (fwrite(header, 1, sizeof(header), file) != sizeof(header)) {
        fclose(file);
        file = nullptr;
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex);
        pending.clear();
        stopping = false;
        dropped = 0;
        start_time = std::chrono::steady_clock::now();
        recording = true;
    }
    writer = std::thread(&FlightRecorder::write_loop, this);
    return true;
}

void FlightRecorder::stop()
{
    if (!writer.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(mutex);
        recording = false;
        stopping = true;
    }
    wake.notify_one();
    writer.join();
    if (fclose(file) != 0) fprintf(stderr, "Could not finish writing the flight log\n");
    file = nullptr;
    if (dropped > 0) fprintf(stderr, "Flight log dropped %lu packets\n", dropped);
}

void FlightRecorder::record(FlightRecordType type, const uint8_t *data, size_t size)
{
    if (!recording || size > MAX_PAYLOAD) return;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!recording) return;
        if (pending.size() + RECORD_HEADER_SIZE + size > MAX_PENDING_BYTES) {
            ++dropped;
            return;
        }
        uint8_t header[RECORD_HEADER_SIZE];
        put_le(&header[0], std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start_time).count(), 8);
        header[8] = type;
        put_le(&header[9], size, 4);
        pending.insert(pending.end(), header, header + sizeof(header));
        pending.insert(pending.end(), data, data + size);
    }
    wake.notify_one();
}

void FlightRecorder::write_loop()
{
    std::vector<uint8_t> batch;
    for (;;) {
        bool last;
        {
            std::unique_lock<std::mutex> lock(mutex);
            wake.wait(lock, [this] { return stopping || !pending.empty(); });
            batch.swap(pending);
            last = stopping;
        }
        // Flush every batch so that a crash loses at most the last packets.
        if (fwrite(batch.data(), 1, batch.size(), file) != batch.size() || fflush(file) != 0) {
            perror("Flight log stopped, could not write to disk");
            std::lock_guard<std::mutex> lock(mutex);
            recording = false;
            pending.clear();
            return;
        }
        batch.clear();
        if (last) return;
    }
}

bool FlightLogReader::open(const char *path)
{
    close();
    file = fopen(path, "rb");
    if (file == nullptr) return false;
    uint8_t header[HEADER_SIZE];
    if (fread(header, 1, sizeof(header), file) != sizeof(header) ||
        memcmp(header, MAGIC, sizeof(MAGIC)) != 0 || get_le(&header[8], 4) != VERSION) {
        close();
        return false;
    }
    return true;
}

bool FlightLogReader::next(FlightRecord &record)
{
    if (file == nullptr) return false;
    uint8_t header[RECORD_HEADER_SIZE];
    if (fread(header, 1, sizeof(header), file) != sizeof(header)) return false;
    const uint32_t size = get_le(&header[9], 4);
    if (size > MAX_PAYLOAD) return false;
    record.time_us = get_le(&header[0], 8);
    record.type = header[8];
    record.payload.resize(size);
    return fread(record.payload.data(), 1, size, file) == size;
}

void FlightLogReader::close()
{
    if (file != nullptr) fclose(file);
    file = nullptr;
}
