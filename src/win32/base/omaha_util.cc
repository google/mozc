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

#include "win32/base/omaha_util.h"

#include <wil/resource.h>
#include <windows.h>

#include <cwchar>
#include <string>
#include <string_view>

namespace mozc {
namespace win32 {
#if defined(GOOGLE_JAPANESE_INPUT_BUILD)
namespace {
const wchar_t kClientStateKey[] =
    L"Software\\Google\\Update\\ClientState\\"
    L"{DDCCD2A9-025E-4142-BCEB-F467B88CF830}";
const wchar_t kChannelKeyName[] = L"ap";

LONG OpenClientStateKey(HKEY* key, REGSAM base_sam) {
  const REGSAM sam_desired = base_sam | KEY_WOW64_32KEY;
  return ::RegCreateKeyExW(HKEY_LOCAL_MACHINE, kClientStateKey, 0, nullptr,
                           REG_OPTION_NON_VOLATILE, sam_desired, nullptr,
                           key, nullptr);
}

// Writes a null-terminated string |value| as a REG_SZ value.
LONG SetStringValue(HKEY key, const wchar_t* name, const wchar_t* value) {
  return ::RegSetValueExW(key, name, 0, REG_SZ,
                          reinterpret_cast<const BYTE*>(value),
                          (std::wcslen(value) + 1) * sizeof(wchar_t));
}

LONG SetDWORDValue(HKEY key, const wchar_t* name, DWORD value) {
  return ::RegSetValueExW(key, name, 0, REG_DWORD,
                          reinterpret_cast<const BYTE*>(&value), sizeof(value));
}
}  // namespace

// Writes a REG_SZ channel name into "ap" in Mozc's client state key.
bool OmahaUtil::WriteChannel(const std::wstring& value) {
  wil::unique_hkey key;
  LONG result = OpenClientStateKey(key.put(), KEY_READ | KEY_WRITE);
  if (ERROR_SUCCESS != result) {
    return false;
  }
  result = SetStringValue(key.get(), kChannelKeyName, value.c_str());
  if (ERROR_SUCCESS != result) {
    return false;
  }
  return true;
}

// Reads a REG_SZ channel name from "ap" in Mozc's client state key.
std::wstring OmahaUtil::ReadChannel() {
  wil::unique_hkey key;
  LONG result = OpenClientStateKey(key.put(), KEY_READ);
  if (ERROR_SUCCESS != result) {
    return L"";
  }
  wchar_t buf[512];
  DWORD type = REG_NONE;
  DWORD num_bytes = sizeof(buf);
  result = ::RegQueryValueExW(key.get(), kChannelKeyName, nullptr, &type,
                              reinterpret_cast<BYTE*>(buf), &num_bytes);
  if (ERROR_SUCCESS != result) {
    return L"";
  }
  if (type != REG_SZ && type != REG_EXPAND_SZ) {
    return L"";
  }
  // The stored string is not necessarily null-terminated.
  const std::wstring_view value(buf, num_bytes / sizeof(wchar_t));
  return std::wstring(value.substr(0, value.find(L'\0')));
}

bool OmahaUtil::ClearOmahaError() {
  wil::unique_hkey key;
  LONG result = OpenClientStateKey(key.put(), KEY_READ | KEY_WRITE);
  if (ERROR_SUCCESS != result) {
    return false;
  }
  result = SetDWORDValue(key.get(), L"InstallerResult", 0);
  if (ERROR_SUCCESS != result) {
    return false;
  }
  result = SetStringValue(key.get(), L"InstallerResultUIString", L"");
  if (ERROR_SUCCESS != result) {
    return false;
  }
  return true;
}

bool OmahaUtil::WriteOmahaError(const std::wstring& ui_message,
                                const std::wstring& header) {
  wil::unique_hkey key;
  LONG result = OpenClientStateKey(key.put(), KEY_READ | KEY_WRITE);
  if (ERROR_SUCCESS != result) {
    return false;
  }
  result = SetDWORDValue(key.get(), L"InstallerResult", 1);
  if (ERROR_SUCCESS != result) {
    return false;
  }

  // Leaves Mozc version in addition to UI message for customer support.
  const std::wstring& message =
      !header.empty() ? header + L"\r\n" + ui_message : ui_message;

  // This message will be displayed by Omaha meta installer in the error
  // dialog.
  result =
      SetStringValue(key.get(), L"InstallerResultUIString", message.c_str());
  if (ERROR_SUCCESS != result) {
    return false;
  }
  return true;
}

bool OmahaUtil::ClearChannel() {
  wil::unique_hkey key;
  LONG result = OpenClientStateKey(key.put(), KEY_READ | KEY_WRITE);
  if (ERROR_SUCCESS != result) {
    // The parent key is already deleted. It's OK.
    return true;
  }
  if (ReadChannel().empty()) {
    // The value does not exist. It's OK.
    return true;
  }
  result = ::RegDeleteValueW(key.get(), kChannelKeyName);
  if (ERROR_SUCCESS != result) {
    return false;
  }
  return true;
}

#else  // !GOOGLE_JAPANESE_INPUT_BUILD

bool OmahaUtil::WriteChannel(const std::wstring& value) { return true; }

// Reads a REG_SZ channel name from "ap" in Mozc's client state key.
std::wstring OmahaUtil::ReadChannel() { return L""; }

bool OmahaUtil::ClearOmahaError() { return true; }

bool OmahaUtil::WriteOmahaError(const std::wstring& ui_message,
                                const std::wstring& header) {
  return true;
}

bool OmahaUtil::ClearChannel() { return true; }

#endif  // GOOGLE_JAPANESE_INPUT_BUILD

}  // namespace win32
}  // namespace mozc
