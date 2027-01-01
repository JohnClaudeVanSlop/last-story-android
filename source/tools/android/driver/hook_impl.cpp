// SPDX-License-Identifier: BSD-2-Clause
// Copyright (c) 2021 Billy Laws (libadrenotools, src/hook/hook_impl.cpp); cut down for this port (README.md)
// Android's Vulkan library asks for the device's driver ("vulkan.*.so") here, and gets the player's.
#include <cstring>
#include <dlfcn.h>
#include <initializer_list>
#include <android/log.h>
#include "android_linker_ns.h"
#include "hook.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "laststory-driver", __VA_ARGS__)

static const DriverHook* param;

__attribute__((visibility("default"))) void init_hook_param(const void* p) { param = static_cast<const DriverHook*>(p); }

__attribute__((visibility("default"))) void* hook_android_dlopen_ext(const char* filename, int flags, const android_dlextinfo* extinfo) {
    if (!filename || !std::strstr(filename, "vulkan.")) return android_dlopen_ext(filename, flags, extinfo);
    LOGI("asked for %s", filename);
    auto own = [&](const char* why) { LOGI("the device's own driver instead: %s", why); return android_dlopen_ext(filename, flags, extinfo); };
    if (!extinfo || !extinfo->library_namespace || !(extinfo->flags & ANDROID_DLEXT_USE_NAMESPACE)) return own("no namespace given");
    auto* ns = android_create_namespace(filename, param->dir, param->hooks, ANDROID_NAMESPACE_TYPE_SHARED, nullptr, extinfo->library_namespace);
    if (!ns) return own("no namespace made");
    android_link_namespaces(ns, nullptr, "libandroid.so");           // unlikely to be in the driver's
    auto info = *extinfo;
    info.library_namespace = ns;
    if (void* h = android_dlopen_ext(param->name, flags, &info)) { LOGI("the chosen driver: %s%s", param->dir, param->name); *param->taken = true; return h; }
    const char* e = dlerror();
    return own(e ? e : "?");
}

__attribute__((visibility("default"))) void* hook_android_load_sphal_library(const char* filename, int flags) {
    for (const char* name : {"sphal", "vendor", "default"})          // system/core/libvndksupport/linker.cpp
        if (auto* ns = android_get_exported_namespace(name)) {
            android_dlextinfo info{};
            info.flags = ANDROID_DLEXT_USE_NAMESPACE;
            info.library_namespace = ns;
            return hook_android_dlopen_ext(filename, flags, &info);
        }
    return nullptr;
}