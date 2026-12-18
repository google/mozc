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

#include "rewriter/collocation_util.h"

#include <string>

#include "absl/strings/str_replace.h"
#include "absl/strings/string_view.h"
#include "base/number_util.h"
#include "base/strings/unicode.h"
#include "base/util.h"

namespace mozc {
void CollocationUtil::GetNormalizedScript(const absl::string_view str,
                                          bool remove_number,
                                          std::string* output) {
  output->clear();
  RemoveExtraCharacters(str, remove_number, output);
  absl::StrReplaceAll({{"％", "%"}, {"～", "〜"}}, output);
}

bool CollocationUtil::IsNumber(char32_t c) {
  // Exclude "零" (U+96F6) so CollocationRewriter preserves existing entries
  // containing "零" (e.g. "涙が零れる", "零細企業") in collocation.txt.
  if (c == 0x96F6) {
    return false;
  }
  switch (NumberUtil::GetNumberCharType(c)) {
    case NumberUtil::NumberCharType::kHalfwidthArabic:
    case NumberUtil::NumberCharType::kFullwidthArabic:
    case NumberUtil::NumberCharType::kKanji:
    case NumberUtil::NumberCharType::kKanjiBigUnit:
      return true;
    case NumberUtil::NumberCharType::kOldKanji:
    case NumberUtil::NumberCharType::kNone:
      return false;
  }
}

void CollocationUtil::RemoveExtraCharacters(const absl::string_view input,
                                            bool remove_number,
                                            std::string* output) {
  for (const char32_t codepoint : Utf8AsChars32(input)) {
    if (((Util::GetScriptType(codepoint) != Util::UNKNOWN_SCRIPT) &&
         (!remove_number || !IsNumber(codepoint))) ||
        codepoint == 0x3005 ||                         // "々"
        codepoint == 0x0025 || codepoint == 0xFF05 ||  // "%", "％"
        codepoint == 0x3006 ||                         // "〆"
        codepoint == 0x301C || codepoint == 0xFF5E) {  // "〜", "～"
      Util::CodepointToUtf8Append(codepoint, output);
    }
  }
}
}  // namespace mozc
