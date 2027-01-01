// SPDX-License-Identifier: BSD-2-Clause
// Copyright (c) 2021 Billy Laws (libadrenotools, src/driver.cpp); cut down for this port (README.md)
// libdriver.so: for SDL and the renderer it is a Vulkan library like the system's, once driver_open has found the way in.
#include <dlfcn.h>
#include <string>
#include <sys/stat.h>
#include <vulkan/vulkan_core.h>
#include "android_linker_ns.h"
#include "hook.h"

static PFN_vkGetInstanceProcAddr real;
static bool taken;

#define OUT extern "C" __attribute__((visibility("default")))

OUT PFN_vkVoidFunction vkGetInstanceProcAddr(VkInstance i, const char* name) { return real ? real(i, name) : nullptr; }

// After the first call into it: is it the chosen driver that answers, or did the device's own have to?
OUT bool driver_taken() { return taken; }

// null: done; else what is wrong. The second library and its namespaces stay for as long as the app runs.
OUT const char* driver_open(const char* hooks, const char* dir, const char* name) {
    static std::string said, h, d, n;
    static DriverHook param;
    if (real) return nullptr;
    h = hooks; d = dir; n = name;
    struct stat st{};
    if (stat((d + n).c_str(), &st)) return "the driver file is not there";
    if (!linkernsbypass_load_status()) return "this Android does not let a driver be chosen";
    auto failed = [&](const char* what) { const char* e = dlerror(); said = std::string(what) + ": " + (e ? e : "?"); return said.c_str(); };
    auto* ns = android_create_namespace("laststory-vulkan", h.c_str(), nullptr, ANDROID_NAMESPACE_TYPE_SHARED, nullptr, nullptr);
    if (!ns || !linkernsbypass_link_namespace_to_default_all_libs(ns)) return failed("no namespace");
    void* impl = linkernsbypass_namespace_dlopen("libhook_impl.so", RTLD_NOW, ns);          // first, or the hook would call itself
    if (!impl) return failed("hook_impl");
    auto init = reinterpret_cast<void (*)(const void*)>(dlsym(impl, "init_hook_param"));
    if (!init) return failed("init_hook_param");
    param = {h.c_str(), d.c_str(), n.c_str(), &taken};
    init(&param);
    if (!linkernsbypass_namespace_dlopen("libmain_hook.so", RTLD_GLOBAL, ns)) return failed("main_hook");
    void* vk = linkernsbypass_namespace_dlopen_unique("/system/lib64/libvulkan.so", nullptr, RTLD_NOW | RTLD_LOCAL, ns);
    if (!vk) return failed("libvulkan.so");
    real = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(vk, "vkGetInstanceProcAddr"));
    return real ? nullptr : failed("vkGetInstanceProcAddr");
}