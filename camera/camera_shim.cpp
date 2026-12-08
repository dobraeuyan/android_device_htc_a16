#define LOG_TAG "camera.a16"

#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <hardware/camera.h>
#include <hardware/camera_common.h>
#include <hardware/hardware.h>
#include <stdlib.h>
#include <string>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

extern "C" __attribute__((visibility("default"))) camera_module_t HMI = {};

namespace {

constexpr const char kRealHalPath[] = "/vendor/lib/hw/camera.msm8909.so";
constexpr const char kTorchBrightness[] = "/sys/class/leds/flashlight/brightness";

constexpr int kTorchCurrent = 127;
constexpr size_t kLegacyHmiSize = 0xb0;
constexpr size_t kMaxOpenDevices = 4;
constexpr const char kBackCameraId[] = "0";

pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;

camera_module_t* gRealModule = nullptr;
void* gRealHandle = nullptr;
int (*gRealOpen)(const hw_module_t*, const char*, hw_device_t**) = nullptr;
int (*gRealGetCameraInfo)(int, struct camera_info*) = nullptr;
int (*gRealSetCallbacks)(const camera_module_callbacks_t*) = nullptr;

const camera_module_callbacks_t* gCallbacks = nullptr;
bool gTorchOn = false;
bool gCamera0Open = false;

struct OpenDevice {
    hw_device_t* dev;
    int (*realClose)(hw_device_t*);
    camera_device_ops_t* realOps;
    camera_device_ops_t wrappedOps;
    bool backCamera;
};
OpenDevice gOpenDevices[kMaxOpenDevices] = {};

OpenDevice* FindOpenDevice(struct camera_device* device) {
    hw_device_t* hwDev = reinterpret_cast<hw_device_t*>(device);
    for (size_t i = 0; i < kMaxOpenDevices; i++) {
        if (gOpenDevices[i].dev == hwDev) {
            return &gOpenDevices[i];
        }
    }
    return nullptr;
}

int ShimSetParameters(struct camera_device* device, const char* params) {
    pthread_mutex_lock(&gLock);
    OpenDevice* slot = FindOpenDevice(device);
    int (*realSetParams)(struct camera_device*, const char*) =
            (slot != nullptr && slot->realOps != nullptr) ? slot->realOps->set_parameters : nullptr;
    pthread_mutex_unlock(&gLock);

    if (realSetParams == nullptr) {
        return -ENOSYS;
    }
    return realSetParams(device, params);
}

void ReplaceParamValue(std::string& params, const char* key, const char* oldVal, const char* newVal) {
    std::string target = std::string(key) + oldVal;
    size_t pos = params.find(target);
    if (pos != std::string::npos && (pos == 0 || params[pos - 1] == ';')) {
        size_t end = pos + target.size();
        if (end == params.size() || params[end] == ';') {
            params.replace(pos + strlen(key), strlen(oldVal), newVal);
        }
    }
}

void RemoveFromParamList(std::string& params, const char* key, const char* token) {
    size_t pos = params.find(key);
    if (pos == std::string::npos || (pos > 0 && params[pos - 1] != ';')) {
        return;
    }
    size_t valStart = pos + strlen(key);
    size_t valEnd = params.find(';', valStart);
    if (valEnd == std::string::npos) {
        valEnd = params.size();
    }
    std::string list = params.substr(valStart, valEnd - valStart);
    std::string out;
    size_t i = 0;
    while (i < list.size()) {
        size_t comma = list.find(',', i);
        if (comma == std::string::npos) {
            comma = list.size();
        }
        std::string item = list.substr(i, comma - i);
        if (item != token) {
            if (!out.empty()) {
                out.push_back(',');
            }
            out += item;
        }
        i = comma + 1;
    }
    params.replace(valStart, valEnd - valStart, out);
}

char* ShimGetParameters(struct camera_device* device) {
    pthread_mutex_lock(&gLock);
    OpenDevice* slot = FindOpenDevice(device);
    char* (*realGetParams)(struct camera_device*) =
            (slot != nullptr && slot->realOps != nullptr) ? slot->realOps->get_parameters : nullptr;
    void (*realPutParams)(struct camera_device*, char*) =
            (slot != nullptr && slot->realOps != nullptr) ? slot->realOps->put_parameters : nullptr;
    pthread_mutex_unlock(&gLock);

    if (realGetParams == nullptr) {
        return nullptr;
    }
    char* raw = realGetParams(device);
    if (raw == nullptr) {
        return nullptr;
    }
    std::string fixed(raw);
    if (realPutParams != nullptr) {
        realPutParams(device, raw);
    }
    RemoveFromParamList(fixed, "video-size-values=", "1920x1080");
    ReplaceParamValue(fixed, "video-size=", "1920x1080", "1280x720");
    ReplaceParamValue(fixed, "preferred-preview-size-for-video=", "1920x1080", "1280x720");
    return strdup(fixed.c_str());
}

void ShimPutParameters(struct camera_device* device, char* params) {
    (void)device;
    free(params);
}

int WriteBrightness(int value) {
    int fd = open(kTorchBrightness, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return -errno;
    }
    char buf[8];
    int len = snprintf(buf, sizeof(buf), "%d", value);
    int res = 0;
    if (write(fd, buf, len) != len) {
        res = -errno;
    }
    close(fd);
    return res;
}

void NotifyTorchStatus(int status) {
    const camera_module_callbacks_t* callbacks;
    pthread_mutex_lock(&gLock);
    callbacks = gCallbacks;
    pthread_mutex_unlock(&gLock);

    if (callbacks != nullptr && callbacks->torch_mode_status_change != nullptr) {
        callbacks->torch_mode_status_change(callbacks, kBackCameraId, status);
    }
}

int ShimClose(hw_device_t* device);

void TrackOpenedDevice(hw_device_t* device, bool backCamera) {
    pthread_mutex_lock(&gLock);
    for (size_t i = 0; i < kMaxOpenDevices; i++) {
        if (gOpenDevices[i].dev == nullptr) {
            gOpenDevices[i].dev = device;
            gOpenDevices[i].realClose = device->close;
            gOpenDevices[i].backCamera = backCamera;
            device->close = ShimClose;
            camera_device_t* camDev = reinterpret_cast<camera_device_t*>(device);
            gOpenDevices[i].realOps = camDev->ops;
            if (camDev->ops != nullptr) {
                gOpenDevices[i].wrappedOps = *camDev->ops;
                gOpenDevices[i].wrappedOps.set_parameters = ShimSetParameters;
                gOpenDevices[i].wrappedOps.get_parameters = ShimGetParameters;
                gOpenDevices[i].wrappedOps.put_parameters = ShimPutParameters;
                camDev->ops = &gOpenDevices[i].wrappedOps;
            }
            pthread_mutex_unlock(&gLock);
            return;
        }
    }
    pthread_mutex_unlock(&gLock);
    LOGE("no free device slot, close of camera will not be tracked");
}

int ShimOpen(const hw_module_t* module, const char* id, hw_device_t** device) {
    (void)module;
    if (gRealOpen == nullptr) {
        return -ENODEV;
    }
    int res = gRealOpen(&gRealModule->common, id, device);
    if (res != 0 || device == nullptr || *device == nullptr) {
        return res;
    }

    bool backCamera = (id != nullptr && strcmp(id, kBackCameraId) == 0);
    TrackOpenedDevice(*device, backCamera);

    if (backCamera) {
        pthread_mutex_lock(&gLock);
        gCamera0Open = true;
        if (gTorchOn) {
            WriteBrightness(0);
            gTorchOn = false;
        }
        pthread_mutex_unlock(&gLock);
        LOGI("camera %s opened, torch unavailable", id);
        NotifyTorchStatus(TORCH_MODE_STATUS_NOT_AVAILABLE);
    }
    return res;
}

int ShimClose(hw_device_t* device) {
    int (*realClose)(hw_device_t*) = nullptr;
    bool backCamera = false;

    pthread_mutex_lock(&gLock);
    for (size_t i = 0; i < kMaxOpenDevices; i++) {
        if (gOpenDevices[i].dev == device) {
            realClose = gOpenDevices[i].realClose;
            backCamera = gOpenDevices[i].backCamera;
            camera_device_t* camDev = reinterpret_cast<camera_device_t*>(device);
            if (gOpenDevices[i].realOps != nullptr) {
                camDev->ops = gOpenDevices[i].realOps;
            }
            gOpenDevices[i].dev = nullptr;
            gOpenDevices[i].realClose = nullptr;
            gOpenDevices[i].realOps = nullptr;
            break;
        }
    }
    if (backCamera) {
        gCamera0Open = false;
    }
    pthread_mutex_unlock(&gLock);

    int res = (realClose != nullptr) ? realClose(device) : 0;

    if (backCamera) {
        LOGI("camera %s closed, torch available", kBackCameraId);
        NotifyTorchStatus(TORCH_MODE_STATUS_AVAILABLE_OFF);
    }
    return res;
}

int ShimGetCameraInfo(int cameraId, struct camera_info* info) {
    if (gRealGetCameraInfo == nullptr) {
        return -ENODEV;
    }
    int res = gRealGetCameraInfo(cameraId, info);
    if (res == 0 && info != nullptr) {
        info->device_version = CAMERA_DEVICE_API_VERSION_1_0;
        info->resource_cost = 100;
        info->conflicting_devices = nullptr;
        info->conflicting_devices_length = 0;
    }
    return res;
}

int ShimSetCallbacks(const camera_module_callbacks_t* callbacks) {
    pthread_mutex_lock(&gLock);
    gCallbacks = callbacks;
    pthread_mutex_unlock(&gLock);

    if (gRealSetCallbacks != nullptr) {
        return gRealSetCallbacks(callbacks);
    }
    return 0;
}

int ShimInit() {
    return 0;
}

int ShimSetTorchMode(const char* cameraId, bool enabled) {
    if (cameraId == nullptr) {
        return -EINVAL;
    }
    if (strcmp(cameraId, kBackCameraId) != 0) {
        return -ENOSYS;
    }

    int statusToNotify = -1;
    int res;

    pthread_mutex_lock(&gLock);
    if (enabled) {
        if (gCamera0Open) {
            pthread_mutex_unlock(&gLock);
            return -EBUSY;
        }
        res = WriteBrightness(kTorchCurrent);
        if (res == 0) {
            gTorchOn = true;
            statusToNotify = TORCH_MODE_STATUS_AVAILABLE_ON;
        }
    } else {
        res = WriteBrightness(0);
        if (res == 0) {
            gTorchOn = false;
            statusToNotify = TORCH_MODE_STATUS_AVAILABLE_OFF;
        }
    }
    pthread_mutex_unlock(&gLock);

    if (res != 0) {
        LOGE("torch %s failed: %s (%d)", enabled ? "on" : "off", strerror(-res), res);
        return res;
    }
    LOGI("torch %s", enabled ? "on" : "off");
    NotifyTorchStatus(statusToNotify);
    return 0;
}

hw_module_methods_t gMethods = { ShimOpen };

}

__attribute__((constructor)) static void ShimConstructor() {
    gRealHandle = dlopen(kRealHalPath, RTLD_NOW | RTLD_LOCAL);
    if (gRealHandle == nullptr) {
        LOGE("dlopen(%s) failed: %s", kRealHalPath, dlerror());
        return;
    }
    gRealModule = static_cast<camera_module_t*>(dlsym(gRealHandle, "HMI"));
    if (gRealModule == nullptr) {
        LOGE("no HMI symbol in %s", kRealHalPath);
        return;
    }

    memcpy(&HMI, gRealModule, kLegacyHmiSize);

    gRealOpen = (HMI.common.methods != nullptr) ? HMI.common.methods->open : nullptr;
    gRealGetCameraInfo = HMI.get_camera_info;
    gRealSetCallbacks = HMI.set_callbacks;

    HMI.common.module_api_version = CAMERA_MODULE_API_VERSION_2_4;
    HMI.common.methods = &gMethods;
    HMI.get_camera_info = ShimGetCameraInfo;
    HMI.set_callbacks = ShimSetCallbacks;
    HMI.set_torch_mode = ShimSetTorchMode;
    HMI.init = ShimInit;

    LOGI("real HAL loaded (api 0x%04x), exposing 2.4 with set_torch_mode",
            gRealModule->common.module_api_version);
}
