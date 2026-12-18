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

#include "testing/gunit.h"

namespace mozc {
namespace {

TEST(CollocationUtilTest, GetNormalizedScript) {
  std::string result;
  CollocationUtil::GetNormalizedScript("あいうえお", true, &result);
  EXPECT_EQ(result, "あいうえお");

  CollocationUtil::GetNormalizedScript("あいうえお", false, &result);
  EXPECT_EQ(result, "あいうえお");

  CollocationUtil::GetNormalizedScript("1個", true, &result);
  EXPECT_EQ(result, "個");
  CollocationUtil::GetNormalizedScript("1個", false, &result);
  EXPECT_EQ(result, "1個");

  CollocationUtil::GetNormalizedScript("１個", true, &result);
  EXPECT_EQ(result, "個");
  CollocationUtil::GetNormalizedScript("１個", false, &result);
  EXPECT_EQ(result, "１個");

  CollocationUtil::GetNormalizedScript("", true, &result);
  EXPECT_EQ(result, "");
  CollocationUtil::GetNormalizedScript("", false, &result);
  EXPECT_EQ(result, "");

  CollocationUtil::GetNormalizedScript("＄", true, &result);
  EXPECT_EQ(result, "");
  CollocationUtil::GetNormalizedScript("＄", false, &result);
  EXPECT_EQ(result, "");

  CollocationUtil::GetNormalizedScript("等々", true, &result);
  EXPECT_EQ(result, "等々");
  CollocationUtil::GetNormalizedScript("等々", false, &result);
  EXPECT_EQ(result, "等々");

  CollocationUtil::GetNormalizedScript("％%％", true, &result);
  EXPECT_EQ(result, "%%%");
  CollocationUtil::GetNormalizedScript("％%％", false, &result);
  EXPECT_EQ(result, "%%%");

  // "零" is intentionally not treated as a number in CollocationUtil.
  CollocationUtil::GetNormalizedScript("零細", true, &result);
  EXPECT_EQ(result, "零細");
  CollocationUtil::GetNormalizedScript("零細", false, &result);
  EXPECT_EQ(result, "零細");
}

TEST(CollocationUtilTest, IsNumber) {
  EXPECT_TRUE(CollocationUtil::IsNumber(U'0'));
  EXPECT_TRUE(CollocationUtil::IsNumber(U'9'));
  EXPECT_TRUE(CollocationUtil::IsNumber(U'０'));
  EXPECT_TRUE(CollocationUtil::IsNumber(U'９'));
  EXPECT_TRUE(CollocationUtil::IsNumber(U'〇'));
  EXPECT_TRUE(CollocationUtil::IsNumber(U'一'));
  EXPECT_TRUE(CollocationUtil::IsNumber(U'九'));
  EXPECT_TRUE(CollocationUtil::IsNumber(U'十'));
  EXPECT_TRUE(CollocationUtil::IsNumber(U'百'));
  EXPECT_TRUE(CollocationUtil::IsNumber(U'千'));
  EXPECT_TRUE(CollocationUtil::IsNumber(U'万'));
  EXPECT_TRUE(CollocationUtil::IsNumber(U'億'));
  EXPECT_TRUE(CollocationUtil::IsNumber(U'兆'));

  EXPECT_FALSE(CollocationUtil::IsNumber(U'零'));
  EXPECT_FALSE(CollocationUtil::IsNumber(U'壱'));
  EXPECT_FALSE(CollocationUtil::IsNumber(U'あ'));
  EXPECT_FALSE(CollocationUtil::IsNumber(U'個'));
  EXPECT_FALSE(CollocationUtil::IsNumber(U'a'));
}

}  // namespace
}  // namespace mozc
