// SPDX-License-Identifier: BSD-2-Clause
// Copyright (c) 2021 Billy Laws; cut down for this port (README.md)
#pragma once
#include <android/dlext.h>
#ifdef __cplusplus
extern "C" {
#endif
struct DriverHook { const char *hooks, *dir, *name; bool* taken; };      // where these libraries are; the driver's folder (with a / at its end), its file there; was it taken?
void init_hook_param(const void* param);
void* hook_android_dlopen_ext(const char* filename, int flags, const android_dlextinfo* extinfo);
void* hook_android_load_sphal_library(const char* filename, int flags);
#ifdef __cplusplus
}
#endif