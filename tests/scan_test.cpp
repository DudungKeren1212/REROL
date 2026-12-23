#include "EnchantScan.h"
#include <cstdio>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <chrono>
int main(int, char **argv) {
    int fd = open("/tmp/scantest/image.bin", O_RDONLY);
    struct stat st; fstat(fd, &st);
    auto *base = (uint8_t *) mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    uintptr_t b = (uintptr_t) base;
    // segments (va,size,flags): flags 5 = R+X, 6 = RW
    std::vector<enchantscan::Range> text, data;
    text.push_back({b + 0, b + 325609904});
    data.push_back({b + 325626288, b + 325626288 + 9946704});
    data.push_back({b + 335585296, b + 335585296 + 3141200});
    // packet vtable slots 0/1 at known va 0x13b8f3b0 -> read from image
    uint64_t s0 = enchantscan::rd64(b + 0x13b8f3b0), s1 = enchantscan::rd64(b + 0x13b8f3b8);
    printf("slot0=%llx slot1=%llx\n", (unsigned long long) s0, (unsigned long long) s1);
    auto t0 = std::chrono::steady_clock::now();
    enchantscan::Result r;
    bool ok = enchantscan::find(text, data, s0, s1, r);
    auto t1 = std::chrono::steady_clock::now();
    printf("ok=%d vt=%llx sites=%u fn=%llx modelPlayerOff=%x seedOff=%x  (%.0f ms)\n", ok,
           (unsigned long long) (r.vtableAddress - b), r.packetSites, (unsigned long long) (r.function - b),
           r.modelPlayerOffset, r.seedOffset, std::chrono::duration<double, std::milli>(t1 - t0).count());
}
