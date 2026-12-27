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

#include "win32/tip/tip_reconvert_function.h"

#include <ctffunc.h>
#include <guiddef.h>
#include <msctf.h>
#include <wil/com.h>
#include <windows.h>

#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "base/win32/com.h"
#include "base/win32/com_implements.h"
#include "base/win32/scoped_com.h"
#include "client/client.h"
#include "client/client_interface.h"
#include "client/client_mock.h"
#include "protocol/commands.pb.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "win32/tip/tip_dll_module.h"
#include "win32/tip/tip_text_service.h"

namespace mozc {
namespace win32 {

// Do not respond to QueryInterface calls for internal interfaces.
template <>
bool IsIIDOf<tsf::TipTextService>(REFIID riid) {
  return false;
}

namespace tsf {
namespace {

using ::testing::_;
using ::testing::NiceMock;
using ::testing::NotNull;
using ::testing::Return;

// Creates clients that return "記者" as the only reconversion candidate.
class FakeClientFactory : public client::ClientFactoryInterface {
 public:
  std::unique_ptr<client::ClientInterface> NewClient() override {
    auto client = std::make_unique<NiceMock<client::ClientMock>>();
    ON_CALL(*client, EnsureSession()).WillByDefault(Return(true));
    ON_CALL(*client, SendCommandWithContext(_, _, _))
        .WillByDefault([](const commands::SessionCommand& command,
                          const commands::Context& context,
                          commands::Output* output) {
          if (command.type() == commands::SessionCommand::CONVERT_REVERSE) {
            output->mutable_all_candidate_words()->add_candidates()->set_value(
                "記者");
          }
          return true;
        });
    return client;
  }
};

class FakeTextService : public TipComImplements<TipTextService> {
 public:
  FakeTextService(TfClientId client_id, bool* destroyed)
      : client_id_(client_id), destroyed_(destroyed) {}
  ~FakeTextService() override { *destroyed_ = true; }

  TfClientId GetClientID() const override { return client_id_; }
  ITfThreadMgr* GetThreadManager() const override { return nullptr; }
  TipPrivateContext* GetPrivateContext(ITfContext* context) override {
    return nullptr;
  }
  TipThreadContext* GetThreadContext() override { return nullptr; }
  void PostUIUpdateMessage() override {}
  TfGuidAtom input_attribute() const override { return TF_INVALID_GUIDATOM; }
  TfGuidAtom converted_attribute() const override {
    return TF_INVALID_GUIDATOM;
  }
  HWND renderer_callback_window_handle() const override { return nullptr; }
  wil::com_ptr_nothrow<ITfCompositionSink> CreateCompositionSink(
      ITfContext* context) override {
    return nullptr;
  }
  void UpdateLangbar(bool enabled, uint32_t mozc_mode) override {}
  bool IsLangbarInitialized() const override { return false; }

 private:
  const TfClientId client_id_;
  bool* const destroyed_;
};

class FakeEditSession : public TipComImplements<ITfEditSession> {
 public:
  explicit FakeEditSession(absl::FunctionRef<HRESULT(TfEditCookie)> function)
      : function_(function) {}

  STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
    return function_(cookie);
  }

 private:
  absl::FunctionRef<HRESULT(TfEditCookie)> function_;
};

class TipReconvertFunctionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    client::ClientFactory::SetClientFactory(&client_factory_);

    thread_mgr_ = ComCreateInstance<ITfThreadMgrEx>(CLSID_TF_ThreadMgr);
    ASSERT_THAT(thread_mgr_, NotNull());
    // Do not load the text services installed on the machine.
    ASSERT_HRESULT_SUCCEEDED(
        thread_mgr_->ActivateEx(&client_id_, TF_TMAE_NOACTIVATETIP));
    ASSERT_HRESULT_SUCCEEDED(thread_mgr_->CreateDocumentMgr(&document_mgr_));
    TfEditCookie unused_cookie = TF_INVALID_COOKIE;
    ASSERT_HRESULT_SUCCEEDED(document_mgr_->CreateContext(
        client_id_, 0, nullptr, &context_, &unused_cookie));
    ASSERT_HRESULT_SUCCEEDED(document_mgr_->Push(context_.get()));
  }

  void TearDown() override {
    if (document_mgr_) {
      EXPECT_HRESULT_SUCCEEDED(document_mgr_->Pop(TF_POPF_ALL));
    }
    if (client_id_ != TF_CLIENTID_NULL) {
      EXPECT_HRESULT_SUCCEEDED(thread_mgr_->Deactivate());
    }
    client::ClientFactory::SetClientFactory(nullptr);
  }

  // Writes |text| to the document and returns the range of the text.
  wil::com_ptr_nothrow<ITfRange> InsertText(std::wstring_view text) {
    wil::com_ptr_nothrow<ITfRange> range;
    RunEditSession(TF_ES_READWRITE, [&](TfEditCookie cookie) {
      const HRESULT result = context_->GetStart(cookie, &range);
      return FAILED(result)
                 ? result
                 : range->SetText(cookie, 0, text.data(), text.size());
    });
    return range;
  }

  std::wstring GetText(ITfRange* range) {
    wchar_t buffer[64] = {};
    ULONG length = 0;
    RunEditSession(TF_ES_READ, [&](TfEditCookie cookie) {
      return range->GetText(cookie, 0, buffer, std::size(buffer), &length);
    });
    return std::wstring(buffer, length);
  }

  void RunEditSession(DWORD flags,
                      absl::FunctionRef<HRESULT(TfEditCookie)> function) {
    HRESULT result = E_FAIL;
    EXPECT_HRESULT_SUCCEEDED(context_->RequestEditSession(
        client_id_, MakeComPtr<FakeEditSession>(function).get(),
        TF_ES_SYNC | flags, &result));
    EXPECT_HRESULT_SUCCEEDED(result);
  }

  ScopedCOMInitializer com_initializer_;
  FakeClientFactory client_factory_;
  wil::com_ptr_nothrow<ITfThreadMgrEx> thread_mgr_;
  TfClientId client_id_ = TF_CLIENTID_NULL;
  wil::com_ptr_nothrow<ITfDocumentMgr> document_mgr_;
  wil::com_ptr_nothrow<ITfContext> context_;
};

TEST_F(TipReconvertFunctionTest, SetResultAfterFunctionIsReleased) {
  const wil::com_ptr_nothrow<ITfRange> range = InsertText(L"きしゃ");
  ASSERT_THAT(range, NotNull());
  ASSERT_EQ(GetText(range.get()), L"きしゃ");

  bool text_service_destroyed = false;
  wil::com_ptr_nothrow<ITfFnReconversion> function =
      MakeComPtr<TipReconvertFunction>(
          MakeComPtr<FakeTextService>(client_id_, &text_service_destroyed));
  wil::com_ptr_nothrow<ITfCandidateList> candidate_list;
  ASSERT_HRESULT_SUCCEEDED(
      function->GetReconversion(range.get(), &candidate_list));
  ASSERT_THAT(candidate_list, NotNull());

  // WPF releases ITfFnReconversion here.
  function.reset();
  ASSERT_FALSE(text_service_destroyed);

  EXPECT_HRESULT_SUCCEEDED(candidate_list->SetResult(0, CAND_FINALIZED));
  EXPECT_EQ(GetText(range.get()), L"記者");

  candidate_list.reset();
  EXPECT_TRUE(text_service_destroyed);
}

}  // namespace
}  // namespace tsf
}  // namespace win32
}  // namespace mozc
