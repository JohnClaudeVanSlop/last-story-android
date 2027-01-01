// SPDX-License-Identifier: BSD-2-Clause
// Copyright (c) 2021 Billy Laws (libadrenotools)
// Comes before the system's functions of these names in the namespace of the second Vulkan library (-z global).
#include "hook.h"
__attribute__((visibility("default"))) void* android_dlopen_ext(const char* filename, int flags, const android_dlextinfo* extinfo) { return hook_android_dlopen_ext(filename, flags, extinfo); }
__attribute__((visibility("default"))) void* android_load_sphal_library(const char* filename, int flags) { return hook_android_load_sphal_library(filename, flags); }