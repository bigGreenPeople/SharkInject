#pragma once

#ifndef ANDROIDINJECT_LIB_NAME_H
#define ANDROIDINJECT_LIB_NAME_H

#if defined(__aarch64__) || defined(__x86_64__)
static const char *const kLibcPath = "/system/lib64/libc.so";
static const char *const kLinkerPath = "/system/bin/linker64";
static const char *const kLibdlPath = "/system/lib64/libdl.so";
static const char *const kApexLibcPath = "/apex/com.android.runtime/lib64/bionic/libc.so";
static const char *const kApexLinkerPath = "/apex/com.android.runtime/bin/linker64";
static const char *const kApexLibdlPath = "/apex/com.android.runtime/lib64/bionic/libdl.so";
#else
static const char *const kLibcPath = "/system/lib/libc.so";
static const char *const kLinkerPath = "/system/bin/linker";
static const char *const kLibdlPath = "/system/lib/libdl.so";
static const char *const kApexLibcPath = "/apex/com.android.runtime/lib/bionic/libc.so";
static const char *const kApexLinkerPath = "/apex/com.android.runtime/bin/linker";
static const char *const kApexLibdlPath = "/apex/com.android.runtime/lib/bionic/libdl.so";
#endif

#endif // ANDROIDINJECT_LIB_NAME_H
