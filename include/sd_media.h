#pragma once
#include <stdint.h>

// The UI owns SD between jobs. A mount or unmount job has exclusive access
// until poll() returns its result, including the potentially slow FAT scan.
namespace SdMedia {
enum class Job { Probe, Mount, Unmount };
enum class Result { Absent, Present, Mounted, Failed, Unmounted };
struct Info {
    Result result = Result::Absent;
    uint32_t hz = 0;
    uint64_t capacity = 0, total = 0, used = 0;
    uint64_t identity = 0;
    unsigned attempts = 0;
};
bool begin(int cs, int clk, int miso, int mosi);
uint32_t workerStackFree();
void submit(Job job);
bool poll(Info& result);
bool matches(uint64_t identity);
int detectPin(); // -1 when no switch is fitted
}
