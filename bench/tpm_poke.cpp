// tpm_poke: ask the TPM for 8 random bytes (TPM2_GetRandom, read-only, changes nothing) every few
// seconds and print the local time of each request, to line up with gap_watch's whole-machine
// freezes (E15d: does each firmware-TPM command pause every core?). Uses Windows' TPM Base Services
// (tbs.dll), loaded at run time. No administrator rights needed.
//
//   tpm_poke [--count 40] [--every-ms 3000] [--first-ms 5000]
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <thread>

typedef UINT32(WINAPI* CtxCreate)(const void* params, void** ctx);
typedef UINT32(WINAPI* Submit)(void* ctx, UINT32 locality, UINT32 priority, const BYTE* cmd, UINT32 cmd_len, BYTE* res,
                               UINT32* res_len);
typedef UINT32(WINAPI* CtxClose)(void* ctx);

static std::string local_now() {
    auto w = std::chrono::system_clock::now();
    std::time_t tt = std::chrono::system_clock::to_time_t(w);
    std::tm tm{};
    localtime_s(&tm, &tt);
    long ms = (long)(std::chrono::duration_cast<std::chrono::milliseconds>(w.time_since_epoch()).count() % 1000);
    char b[32];
    std::snprintf(b, sizeof(b), "%02d:%02d:%02d.%03ld", tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
    return b;
}

int main(int argc, char** argv) {
    int count = 40, every_ms = 3000, first_ms = 5000;
    for (int i = 1; i + 1 < argc; ++i) {
        std::string a = argv[i];
        if (a == "--count") count = std::atoi(argv[++i]);
        else if (a == "--every-ms") every_ms = std::atoi(argv[++i]);
        else if (a == "--first-ms") first_ms = std::atoi(argv[++i]);
    }
    if (count > 200) count = 200;
    if (every_ms < 500) every_ms = 500;
    HMODULE lib = LoadLibraryA("tbs.dll");
    if (!lib) {
        std::printf("{\"test\":\"done\",\"error\":\"no tbs.dll\"}\n");
        return 1;
    }
    auto create = (CtxCreate)GetProcAddress(lib, "Tbsi_Context_Create");
    auto submit = (Submit)GetProcAddress(lib, "Tbsip_Submit_Command");
    auto close = (CtxClose)GetProcAddress(lib, "Tbsip_Context_Close");
    if (!create || !submit || !close) {
        std::printf("{\"test\":\"done\",\"error\":\"tbs.dll lacks the functions\"}\n");
        return 1;
    }
    struct {
        UINT32 version;
        UINT32 flags;
    } params = {2, 0x4};  // TBS_CONTEXT_PARAMS2: version 2, includeTpm20
    void* ctx = nullptr;
    UINT32 r = create(&params, &ctx);
    if (r != 0) {
        std::printf("{\"test\":\"done\",\"error\":\"Tbsi_Context_Create 0x%08x\"}\n", r);
        return 1;
    }
    // TPM2_GetRandom(8): tag TPM_ST_NO_SESSIONS, size 12, command code 0x17B, bytesRequested 8
    const BYTE cmd[] = {0x80, 0x01, 0x00, 0x00, 0x00, 0x0C, 0x00, 0x00, 0x01, 0x7B, 0x00, 0x08};
    std::printf("{\"test\":\"start\",\"probe\":\"tpm-poke-1\",\"local\":\"%s\",\"count\":%d,\"every_ms\":%d}\n",
                local_now().c_str(), count, every_ms);
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::milliseconds(first_ms));
    for (int i = 0; i < count; ++i) {
        BYTE res[64] = {};
        UINT32 len = sizeof(res);
        std::string at = local_now();
        auto t0 = std::chrono::steady_clock::now();
        r = submit(ctx, 0, 200, cmd, sizeof(cmd), res, &len);  // locality 0, normal priority
        double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        uint32_t rc = len >= 10 ? ((uint32_t)res[6] << 24 | (uint32_t)res[7] << 16 | (uint32_t)res[8] << 8 | res[9]) : 0xFFFFFFFFu;
        std::printf("{\"test\":\"get_random\",\"i\":%d,\"local\":\"%s\",\"call_us\":%.0f,\"tbs\":%u,\"tpm_rc\":%u}\n", i,
                    at.c_str(), us, r, rc);
        std::fflush(stdout);
        std::this_thread::sleep_for(std::chrono::milliseconds(every_ms));
    }
    close(ctx);
    std::printf("{\"test\":\"done\",\"local\":\"%s\"}\n", local_now().c_str());
    return 0;
}
