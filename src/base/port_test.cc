// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "base/port.h"

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif  // __APPLE__

namespace mozc {
namespace {

#if defined(_WIN32)
static_assert(port::IsWindows());
static_assert(!port::IsLinux());
static_assert(!port::IsLinuxBase());
static_assert(!port::IsAndroid());
static_assert(!port::IsAppleBase());
static_assert(!port::IsMacos());
static_assert(!port::IsIos());
static_assert(!port::IsWasm());
static_assert(!port::IsChromeos());
static_assert(port::IsApplicationBuild());
#endif  // _WIN32

#if defined(__APPLE__)
static_assert(!port::IsWindows());
static_assert(!port::IsLinux());
static_assert(!port::IsLinuxBase());
static_assert(!port::IsAndroid());
static_assert(port::IsAppleBase());
static_assert(!port::IsWasm());
static_assert(!port::IsChromeos());
static_assert(port::IsApplicationBuild());
#if TARGET_OS_OSX
static_assert(port::IsMacos());
static_assert(!port::IsIos());
#elif TARGET_OS_IPHONE
static_assert(!port::IsMacos());
static_assert(port::IsIos());
#endif  // TARGET_OS_IPHONE
#endif  // __APPLE__

#if defined(__linux__)
static_assert(!port::IsWindows());
static_assert(port::IsLinuxBase());
static_assert(!port::IsAppleBase());
static_assert(!port::IsMacos());
static_assert(!port::IsIos());
static_assert(!port::IsWasm());
#if defined(__ANDROID__)
static_assert(!port::IsLinux());
static_assert(port::IsAndroid());
static_assert(!port::IsChromeos());
static_assert(port::IsApplicationBuild());
#elif defined(OS_CHROMEOS)  // __ANDROID__
static_assert(!port::IsLinux());
static_assert(!port::IsAndroid());
static_assert(port::IsChromeos());
static_assert(port::IsApplicationBuild());
#else                                        // OS_CHROMEOS
static_assert(!port::IsAndroid());
static_assert(!port::IsChromeos());
static_assert(port::IsLinux());
static_assert(port::IsApplicationBuild());
#endif  // !OS_CHROMEOS
#endif  // !__linux__

#if defined(__wasm__)
static_assert(!port::IsWindows());
static_assert(!port::IsLinux());
static_assert(!port::IsLinuxBase());
static_assert(!port::IsAndroid());
static_assert(!port::IsAppleBase());
static_assert(!port::IsMacos());
static_assert(!port::IsIos());
static_assert(port::IsWasm());
static_assert(!port::IsChromeos());
static_assert(port::IsApplicationBuild());
#endif  // __wasm__

#if defined(__unix__) && !defined(__linux__) && !defined(__wasm__)
static_assert(!port::IsWindows());
static_assert(!port::IsLinux());
static_assert(!port::IsLinuxBase());
static_assert(!port::IsAndroid());
static_assert(!port::IsAppleBase());
static_assert(!port::IsMacos());
static_assert(!port::IsIos());
static_assert(!port::IsWasm());
static_assert(!port::IsChromeos());
static_assert(port::IsUnix());
static_assert(port::IsApplicationBuild());
#else   // __unix__ && !__linux__ && !__wasm__
static_assert(!port::IsUnix());
#endif  // !__unix__ || __linux__ || __wasm__

#ifdef CHANNEL_DEV
static_assert(port::IsChannelDev());
#else   // CHANNEL_DEV
static_assert(!port::IsChannelDev());
#endif  // CHANNEL_DEV

#ifdef GOOGLE_JAPANESE_INPUT_BUILD
static_assert(port::IsGoogleOfficialBuild());
#else   // GOOGLE_JAPANESE_INPUT_BUILD
static_assert(!port::IsGoogleOfficialBuild());
#endif  // GOOGLE_JAPANESE_INPUT_BUILD

#ifdef NDEBUG
static_assert(!port::IsDebugBuild());
#else   // NDEBUG
static_assert(port::IsDebugBuild());
#endif  // NDEBUG

}  // namespace
}  // namespace mozc
