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

#include "gui/base/stats_config_util.h"

#ifdef _WIN32
// clang-format off
#include <windows.h>
#include <lmcons.h>
#include <sddl.h>
#include <shlobj.h>
#include <time.h>
#include <wil/resource.h>
// clang-format on
#endif  // _WIN32

#ifdef __APPLE__
#include <sys/stat.h>

#include <cstdint>
#include <fstream>
#include <string>

#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "base/file_util.h"
#include "base/mac/mac_util.h"
#include "base/system_util.h"
#endif  // __APPLE__

#include "base/port.h"

namespace mozc {
namespace gui {
namespace {

#ifdef _WIN32

constexpr wchar_t kOmahaGUID[] = L"{DDCCD2A9-025E-4142-BCEB-F467B88CF830}";
constexpr wchar_t kOmahaUsageKey[] =
    L"Software\\Google\\Update\\ClientState\\"
    L"{DDCCD2A9-025E-4142-BCEB-F467B88CF830}";
constexpr wchar_t kOmahaUsageKeyForEveryone[] =
    L"Software\\Google\\Update\\ClientStateMedium\\"
    L"{DDCCD2A9-025E-4142-BCEB-F467B88CF830}";

constexpr wchar_t kSendStatsName[] = L"usagestats";

class WinStatsConfigUtilImpl {
 public:
  static bool IsEnabled();
  static bool SetEnabled(bool val);
};

// Reads a REG_DWORD value named |name| in |key|.
LONG QueryDWORDValue(HKEY key, const wchar_t* name, DWORD* value) {
  DWORD type = REG_NONE;
  DWORD size = sizeof(*value);
  const LONG result = ::RegQueryValueExW(key, name, nullptr, &type,
                                         reinterpret_cast<BYTE*>(value), &size);
  if (result != ERROR_SUCCESS) {
    return result;
  }
  return type == REG_DWORD ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}

bool WinStatsConfigUtilImpl::IsEnabled() {
  if constexpr (port::IsChannelDev()) {
    return true;
  } else {
    constexpr REGSAM sam_desired = KEY_QUERY_VALUE | KEY_WOW64_32KEY;
    // Like the crash handler, check the "ClientStateMedium" key first.
    // Then we check "ClientState" key.
    {
      wil::unique_hkey key_medium;
      LONG result =
          ::RegOpenKeyExW(HKEY_LOCAL_MACHINE, kOmahaUsageKeyForEveryone, 0,
                          sam_desired, key_medium.put());
      if (result == ERROR_SUCCESS && key_medium) {
        DWORD value = 0;
        result = QueryDWORDValue(key_medium.get(), kSendStatsName, &value);
        if (result == ERROR_SUCCESS) {
          return (value != 0);
        }
      }
    }  // Close |key_medium|

    wil::unique_hkey key;
    LONG result = ::RegOpenKeyExW(HKEY_LOCAL_MACHINE, kOmahaUsageKey, 0,
                                  sam_desired, key.put());
    if (result != ERROR_SUCCESS || !key) {
      return false;
    }
    DWORD value = 0;
    result = QueryDWORDValue(key.get(), kSendStatsName, &value);
    if (result != ERROR_SUCCESS) {
      return false;
    }
    return (value != 0);
  }
}

bool WinStatsConfigUtilImpl::SetEnabled(bool val) {
  if constexpr (port::IsChannelDev()) {
    // On Dev channel, usage stats and crash report should be always sent.
    val = true;
  }
  // We always returns true in DevChannel.
  constexpr bool kReturnCodeInError = port::IsChannelDev();

  wil::unique_hkey key;
  constexpr REGSAM sam_desired = KEY_WRITE | KEY_WOW64_32KEY;
  LONG result = ::RegCreateKeyExW(HKEY_LOCAL_MACHINE, kOmahaUsageKey, 0,
                                  nullptr, REG_OPTION_NON_VOLATILE, sam_desired,
                                  nullptr, key.put(), nullptr);
  if (ERROR_SUCCESS != result) {
    return kReturnCodeInError;
  }

  const DWORD data = val ? 1 : 0;
  result = ::RegSetValueExW(key.get(), kSendStatsName, 0, REG_DWORD,
                            reinterpret_cast<const BYTE*>(&data), sizeof(data));
  if (ERROR_SUCCESS != result) {
    return kReturnCodeInError;
  }

  return true;
}

#endif  // _WIN32

#ifdef __APPLE__
constinit absl::Mutex g_mutex(absl::kConstInit);

std::string GetConfigFilePath() {
  return absl::StrCat(SystemUtil::GetUserProfileDirectory(),
                      "/.usagestats.db");  // hidden file
}

class MacStatsConfigUtilImpl {
 public:
  static bool IsEnabled();
  static bool SetEnabled(bool val);
};

bool MacStatsConfigUtilImpl::IsEnabled() {
  if constexpr (port::IsChannelDev()) {
    return true;
  } else {
    absl::MutexLock l(g_mutex);
    constexpr bool kDefaultValue = false;

    const std::string config_file = GetConfigFilePath();
    std::ifstream ifs(config_file.c_str(), std::ios::binary | std::ios::in);

    if (!ifs.is_open()) {
      return kDefaultValue;
    }

    uint32_t value = kDefaultValue;
    if (!ifs.read(reinterpret_cast<char*>(&value), sizeof(value))) {
      return kDefaultValue;
    }

    // The value of usage stats is a 32-bit int and 1 (true) means
    // "sending the usage stats to Google".  When the meaning of the
    // value changed, we should fix mac/ActivatePane.m too.
    // TODO(mukai): export MacStatsConfigUtilImpl and share the code
    // among them.
    return static_cast<bool>(value);
  }
}

bool MacStatsConfigUtilImpl::SetEnabled(bool val) {
  if constexpr (port::IsChannelDev()) {
    return true;
  } else {
    absl::MutexLock l(g_mutex);
    const uint32_t value = static_cast<uint32_t>(val);

    const std::string config_file = GetConfigFilePath();
    if (FileUtil::FileExists(config_file).ok()) {
      ::chmod(config_file.c_str(), S_IRUSR | S_IWUSR);  // read/write
    }
    std::ofstream ofs(config_file,
                      std::ios::binary | std::ios::out | std::ios::trunc);
    if (!ofs) {
      return false;
    }
    ofs.write(reinterpret_cast<const char*>(&value), sizeof(value));
    if (!ofs.good()) {
      return false;
    }
    return 0 == ::chmod(config_file.c_str(), S_IRUSR);  // read only
  }
}
#endif  // __APPLE__

}  // namespace

bool StatsConfigUtil::IsEnabled() {
  if constexpr (!port::IsGoogleOfficialBuild()) {
    return false;
  } else {
#ifdef _WIN32
    return WinStatsConfigUtilImpl::IsEnabled();
#elif defined(__APPLE__)
    return MacStatsConfigUtilImpl::IsEnabled();
#else   // _WIN32 || __APPLE__
    return false;
#endif  // _WIN32 || __APPLE__
  }
}

bool StatsConfigUtil::SetEnabled(bool val) {
  if constexpr (!port::IsGoogleOfficialBuild()) {
    return true;
  } else {
#ifdef _WIN32
    return WinStatsConfigUtilImpl::SetEnabled(val);
#elif defined(__APPLE__)
    return MacStatsConfigUtilImpl::SetEnabled(val);
#else   // _WIN32 || __APPLE__
    return true;
#endif  // _WIN32 || __APPLE__
  }
}

}  // namespace gui
}  // namespace mozc
