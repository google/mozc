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

#ifndef MOZC_BASE_ANDROID_UTIL_H_
#define MOZC_BASE_ANDROID_UTIL_H_

#include <istream>
#include <string>

#include "absl/container/flat_hash_map.h"
#include "absl/strings/string_view.h"

namespace mozc {

class AndroidUtil {
 public:
  // Frequently used property names.
  static constexpr absl::string_view kSystemPropertyOsVersion =
      "ro.build.version.release";
  static constexpr absl::string_view kSystemPropertyModel = "ro.product.model";
  static constexpr absl::string_view kSystemPropertySdkVersion =
      "ro.build.version.sdk";

  AndroidUtil() = delete;
  AndroidUtil(const AndroidUtil&) = delete;
  AndroidUtil& operator=(const AndroidUtil&) = delete;

  // Reads system property from file system.
  // Note that dynamic properties (e.g. ro.build.date)
  // cannot be obtained.
  // If no property is found or something goes wrong,
  // returns |default_value|.
  // Typical usage :
  //   EXPECT_EQ(
  //     AndroidUtil::GetSystemProperty(kAndroidSystemPropertyModel),
  //     "Nexus One");
  // Note : Using ::popen("getprop [property name]", "r") is better solution
  // but currently popen seems to be unstable.
  static std::string GetSystemProperty(absl::string_view key,
                                       absl::string_view default_value);

 private:
  friend class AndroidUtilTestPeer;

  // Reads all valid key-value pairs from `is`. When duplicate keys appear,
  // the first value is retained.
  static absl::flat_hash_map<std::string, std::string> LoadProperties(
      std::istream& is);

  // Parses `line` into a key (`lhs`) and value (`rhs`) and returns true.
  // If `line` is malformed, returns false without modifying `lhs` and `rhs`.
  static bool ParseLine(absl::string_view line, std::string& lhs,
                        std::string& rhs);
};

}  // namespace mozc
#endif  // MOZC_BASE_ANDROID_UTIL_H_
