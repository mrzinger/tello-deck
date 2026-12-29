#include "flight_log.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(condition) \
    do { if (!(condition)) { fprintf(stderr, "%s:%d failed: %s\n", __FILE__, __LINE__, #condition); exit(1); } } while (0)

int main()
{
    char directory[] = "/tmp/tello-test-XXXXXX";
    CHECK(mkdtemp(directory) != nullptr);
    const std::string path = std::string(directory) + "/flight.tellorec";
    const int count = 5000;

    // Records from two threads survive the round trip, in time order.
    {
        FlightRecorder recorder;
        CHECK(recorder.start(path.c_str()));
        auto produce = [&](FlightRecordType type) {
            uint8_t data[1460];
            for (int i = 0; i < count; ++i) {
                memset(data, i & 0xFF, sizeof(data));
                recorder.record(type, data, i % sizeof(data));
            }
        };
        std::thread camera(produce, RECORD_CAMERA);
        produce(RECORD_TELEMETRY);
        camera.join();
        recorder.stop();
        const uint8_t late = 0;
        recorder.record(RECORD_CAMERA, &late, 1); // ignored after stop

        FlightRecorder second;
        CHECK(!second.start(path.c_str())); // an existing flight is never overwritten
    }
    FlightLogReader reader;
    FlightRecord record;
    int seen[4] = {0, 0, 0, 0};
    uint64_t previous = 0;
    CHECK(reader.open(path.c_str()));
    while (reader.next(record)) {
        CHECK(record.type == RECORD_TELEMETRY || record.type == RECORD_CAMERA);
        const int i = seen[record.type]++;
        CHECK(record.payload.size() == static_cast<size_t>(i % 1460));
        for (uint8_t byte : record.payload) CHECK(byte == (i & 0xFF));
        CHECK(record.time_us >= previous);
        previous = record.time_us;
    }
    CHECK(seen[RECORD_TELEMETRY] == count && seen[RECORD_CAMERA] == count);

    // A log cut short by a crash still reads up to the last whole record.
    CHECK(truncate(path.c_str(), 20 + 13 + 0 + 13) == 0);
    CHECK(reader.open(path.c_str()));
    int whole = 0;
    while (reader.next(record)) ++whole;
    CHECK(whole >= 1 && whole <= 2);

    // Other files are refused.
    FILE *file = fopen(path.c_str(), "wb");
    CHECK(file != nullptr);
    fputs("this is not a flight log at all", file);
    fclose(file);
    CHECK(!reader.open(path.c_str()));
    CHECK(!reader.open("/nonexistent"));

    unlink(path.c_str());
    rmdir(directory);
    puts("flight_log_test passed");
    return 0;
}
