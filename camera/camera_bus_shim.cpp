#include <dlfcn.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

struct mct_bus_msg_t {
    uint32_t sessionid;
    uint32_t type;
    uint32_t size;
    void* msg;
    uint32_t thread_wait_time;
};

struct CachedAec {
    float real_gain;
    float lux_idx;
    uint32_t is_valid;
    uint32_t has_cache;
};

using PostBusMsgFn = int (*)(void*, mct_bus_msg_t*);

static PostBusMsgFn gRealPostBusMsg = nullptr;
static CachedAec gCachedAec[8];

static constexpr uintptr_t kOemCamPicSizesPatchOff = 0xeb30;

__attribute__((constructor)) static void PatchOemCam5MpTable() {
    void* sym = dlsym(RTLD_NEXT, "mct_module_post_bus_msg");
    if (sym == nullptr) {
        return;
    }
    Dl_info info = {};
    if (dladdr(sym, &info) == 0 || info.dli_fbase == nullptr) {
        return;
    }
    uintptr_t base = reinterpret_cast<uintptr_t>(info.dli_fbase);
    uint8_t* slot = reinterpret_cast<uint8_t*>(base + kOemCamPicSizesPatchOff);
    int32_t cur[4] = {};
    memcpy(cur, slot, sizeof(cur));
    if (cur[0] != 2592 || cur[1] != 1944 || cur[2] != 2592 || cur[3] != 1620) {
        return;
    }
    long pageSize = sysconf(_SC_PAGESIZE);
    if (pageSize <= 0) {
        return;
    }
    uintptr_t page = (base + kOemCamPicSizesPatchOff) & ~static_cast<uintptr_t>(pageSize - 1);
    if (mprotect(reinterpret_cast<void*>(page), static_cast<size_t>(pageSize),
                 PROT_READ | PROT_WRITE) != 0) {
        return;
    }
    int32_t repl[2] = {2560, 1920};
    memcpy(slot + 8, repl, sizeof(repl));
    mprotect(reinterpret_cast<void*>(page), static_cast<size_t>(pageSize), PROT_READ);
}

static void FillAecMsg(uint8_t dst[0x84], float real_gain, float lux_idx, uint32_t is_valid) {
    memset(dst, 0, 0x84);
    memcpy(dst + 0x00, &real_gain, sizeof(real_gain));
    memcpy(dst + 0x28, &real_gain, sizeof(real_gain));
    memcpy(dst + 0x4c, &is_valid, sizeof(is_valid));
    memcpy(dst + 0x58, &lux_idx, sizeof(lux_idx));
    uint32_t aec_valid = (real_gain > 0.0f && lux_idx > 0.0f) ? 1u : 0u;
    memcpy(dst + 0x80, &aec_valid, sizeof(aec_valid));
}

extern "C" __attribute__((visibility("default")))
int mct_module_post_bus_msg(void* module, mct_bus_msg_t* bus_msg) {
    if (gRealPostBusMsg == nullptr) {
        gRealPostBusMsg = reinterpret_cast<PostBusMsgFn>(
                dlsym(RTLD_NEXT, "mct_module_post_bus_msg"));
        if (gRealPostBusMsg == nullptr) {
            return 0;
        }
    }

    if (bus_msg != nullptr && bus_msg->type == 10 && bus_msg->size == 0x60 &&
        bus_msg->msg != nullptr) {
        const uint8_t* src = reinterpret_cast<const uint8_t*>(bus_msg->msg);
        uint8_t dst[0x84];

        float real_gain = 0.0f;
        float lux_idx = 0.0f;
        uint32_t is_valid = 0;

        memcpy(&real_gain, src + 0x00, sizeof(real_gain));
        memcpy(&is_valid, src + 0x38, sizeof(is_valid));
        memcpy(&lux_idx, src + 0x44, sizeof(lux_idx));

        uint32_t sid = bus_msg->sessionid & 7u;
        if (real_gain > 0.0f && lux_idx > 0.0f) {
            gCachedAec[sid].real_gain = real_gain;
            gCachedAec[sid].lux_idx = lux_idx;
            gCachedAec[sid].is_valid = is_valid ? is_valid : 1u;
            gCachedAec[sid].has_cache = 1u;
        } else if (gCachedAec[sid].has_cache) {
            if (real_gain <= 0.0f) {
                real_gain = gCachedAec[sid].real_gain;
            }
            if (lux_idx <= 0.0f) {
                lux_idx = gCachedAec[sid].lux_idx;
            }
            if (is_valid == 0u) {
                is_valid = gCachedAec[sid].is_valid;
            }
        }

        FillAecMsg(dst, real_gain, lux_idx, is_valid);

        mct_bus_msg_t patched = *bus_msg;
        patched.size = sizeof(dst);
        patched.msg = dst;
        return gRealPostBusMsg(module, &patched);
    }

    int ret = gRealPostBusMsg(module, bus_msg);

    if (bus_msg != nullptr && bus_msg->type == 1) {
        uint32_t sid = bus_msg->sessionid & 7u;
        if (gCachedAec[sid].has_cache) {
            uint8_t dst[0x84];
            FillAecMsg(dst, gCachedAec[sid].real_gain, gCachedAec[sid].lux_idx,
                       gCachedAec[sid].is_valid);
            mct_bus_msg_t seed;
            memset(&seed, 0, sizeof(seed));
            seed.sessionid = bus_msg->sessionid;
            seed.type = 10;
            seed.size = sizeof(dst);
            seed.msg = dst;
            gRealPostBusMsg(module, &seed);
        }
    }

    return ret;
}
