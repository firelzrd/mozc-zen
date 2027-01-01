// Copyright 2010-2021, Google Inc.
// Copyright 2026, Masahito Suzuki.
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

#include "session/session_handler.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/log/check.h"
#include "absl/random/random.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "base/clock.h"
#include "base/clock_mock.h"
#include "base/port.h"
#include "composer/key_parser.h"
#include "config/config_handler.h"
#include "data_manager/data_manager.h"
#include "data_manager/testing/mock_data_manager.h"
#include "engine/engine.h"
#include "engine/engine_interface.h"
#include "engine/engine_mock.h"
#include "engine/mock_data_engine_factory.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "protocol/engine_builder.pb.h"
#include "protocol/user_dictionary_storage.pb.h"
#include "session/keymap.h"
#include "session/session_handler_test_util.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "testing/test_peer.h"

ABSL_DECLARE_FLAG(int32_t, max_session_size);
ABSL_DECLARE_FLAG(int32_t, create_session_min_interval);
ABSL_DECLARE_FLAG(int32_t, last_command_timeout);
ABSL_DECLARE_FLAG(int32_t, last_create_session_timeout);

namespace mozc {

class EngineReloadAccessorTestPeer : public testing::TestPeer<SessionHandler> {
 public:
  explicit EngineReloadAccessorTestPeer(SessionHandler& handler)
      : testing::TestPeer<SessionHandler>(handler) {}

  PEER_METHOD(IsEngineReloadPathAllowed);
};

class KeyMapManagerAccessorTestPeer : public testing::TestPeer<SessionHandler> {
 public:
  explicit KeyMapManagerAccessorTestPeer(SessionHandler& handler)
      : testing::TestPeer<SessionHandler>(handler) {}

  PEER_VARIABLE(key_map_manager_);
};

namespace {

using ::mozc::session::testing::SessionHandlerTestBase;
using ::testing::Return;

EngineReloadResponse::Status SendMockEngineReloadRequest(
    SessionHandler& handler, const EngineReloadRequest& request) {
  commands::Command command;
  command.mutable_input()->set_type(
      commands::Input::SEND_ENGINE_RELOAD_REQUEST);
  *command.mutable_input()->mutable_engine_reload_request() = request;
  handler.EvalCommand(&command);
  return command.output().engine_reload_response().status();
}

bool CreateSession(SessionHandler& handler, uint64_t* id) {
  commands::Command command;
  command.mutable_input()->set_type(commands::Input::CREATE_SESSION);
  command.mutable_input()->mutable_capability()->set_text_deletion(
      commands::Capability::DELETE_PRECEDING_TEXT);
  handler.EvalCommand(&command);
  if (id != nullptr) {
    *id = command.has_output() ? command.output().id() : 0;
  }
  return (command.output().error_code() == commands::Output::SESSION_SUCCESS);
}

bool DeleteSession(SessionHandler& handler, uint64_t id) {
  commands::Command command;
  command.mutable_input()->set_id(id);
  command.mutable_input()->set_type(commands::Input::DELETE_SESSION);
  return handler.EvalCommand(&command);
}

bool CleanUp(SessionHandler& handler, uint64_t id) {
  commands::Command command;
  command.mutable_input()->set_id(id);
  command.mutable_input()->set_type(commands::Input::CLEANUP);
  return handler.EvalCommand(&command);
}

bool IsGoodSession(SessionHandler& handler, uint64_t id) {
  commands::Command command;
  command.mutable_input()->set_id(id);
  command.mutable_input()->set_type(commands::Input::SEND_KEY);
  command.mutable_input()->mutable_key()->set_special_key(
      commands::KeyEvent::SPACE);
  handler.EvalCommand(&command);
  return (command.output().error_code() == commands::Output::SESSION_SUCCESS);
}

constexpr absl::string_view kMockMagicNumber = "MOCK";
constexpr absl::string_view kOssMagicNumber = "\xEFMOZC\x0D\x0A";
}  // namespace

class SessionHandlerTest : public SessionHandlerTestBase {
 protected:
  SessionHandlerTest() {
    const std::string mock_path =
        testing::GetSourcePath({"data_manager", "testing", "mock_mozc.data"});
    mock_request_.set_file_path(mock_path);
    mock_request_.set_magic_number(kMockMagicNumber);

    const std::string oss_path =
        testing::GetSourcePath({"data_manager", "oss", "mozc.data"});
    oss_request_.set_file_path(oss_path);
    oss_request_.set_magic_number(kOssMagicNumber);

    const std::string invalid_path =
        testing::GetSourcePath({"data_manager", "invalid", "mozc.data"});
    invalid_path_request_.set_file_path(invalid_path);
    invalid_path_request_.set_magic_number(kOssMagicNumber);

    invalid_data_request_.set_file_path(mock_path);
    invalid_data_request_.set_magic_number(kOssMagicNumber);

    mock_version_ = DataManager::CreateFromFile(mock_request_.file_path(),
                                                mock_request_.magic_number())
                        .value()
                        ->GetDataVersion();

    oss_version_ = DataManager::CreateFromFile(oss_request_.file_path(),
                                               oss_request_.magic_number())
                       .value()
                       ->GetDataVersion();
  }

  void SetUp() override {
    SessionHandlerTestBase::SetUp();
    Clock::SetClockForUnitTest(nullptr);

    std::unique_ptr<Engine> engine = Engine::CreateEngine();
    engine->SetAlwaysWaitForTesting(true);
    handler_ = std::make_unique<SessionHandler>(std::move(engine));
  }

  void TearDown() override {
    Clock::SetClockForUnitTest(nullptr);
    SessionHandlerTestBase::TearDown();
  }

  void ClearState() override {
    if (handler_) {
      commands::Command command;
      command.mutable_input()->set_type(commands::Input::CLEAR_USER_PREDICTION);
      handler_->EvalCommand(&command);
    }
    SessionHandlerTestBase::ClearState();
  }

  static std::unique_ptr<Engine> CreateMockDataEngine() {
    return MockDataEngineFactory::Create().value();
  }

  std::unique_ptr<SessionHandler> handler_;

  std::string mock_version_;
  std::string oss_version_;

  EngineReloadRequest mock_request_;
  EngineReloadRequest oss_request_;
  EngineReloadRequest invalid_path_request_;
  EngineReloadRequest invalid_data_request_;
};

TEST_F(SessionHandlerTest, MaxSessionSizeTest) {
  uint32_t expected_session_created_num = 0;
  const int32_t interval_time = 10;  // 10 sec
  absl::SetFlag(&FLAGS_create_session_min_interval, interval_time);
  ClockMock clock(absl::FromUnixSeconds(1000));
  Clock::SetClockForUnitTest(&clock);

  // The oldest item is removed
  const size_t session_size = 3;
  absl::SetFlag(&FLAGS_max_session_size, static_cast<int32_t>(session_size));
  {
    SessionHandler handler(CreateMockDataEngine());

    // Create session_size + 1 sessions
    std::vector<uint64_t> ids;
    for (size_t i = 0; i <= session_size; ++i) {
      uint64_t id = 0;
      EXPECT_TRUE(CreateSession(handler, &id));
      ++expected_session_created_num;
      ids.push_back(id);
      clock.Advance(absl::Seconds(interval_time));
    }

    for (int i = static_cast<int>(ids.size() - 1); i >= 0; --i) {
      if (i > 0) {  // this id is alive
        EXPECT_TRUE(IsGoodSession(handler, ids[i]));
      } else {  // the first id should be removed
        EXPECT_FALSE(IsGoodSession(handler, ids[i]));
      }
    }
  }

  absl::SetFlag(&FLAGS_max_session_size, static_cast<int32_t>(session_size));
  {
    SessionHandler handler(CreateMockDataEngine());

    // Create session_size sessions
    std::vector<uint64_t> ids;
    for (size_t i = 0; i < session_size; ++i) {
      uint64_t id = 0;
      EXPECT_TRUE(CreateSession(handler, &id));
      ++expected_session_created_num;
      ids.push_back(id);
      clock.Advance(absl::Seconds(interval_time));
    }

    absl::BitGen urbg;
    std::shuffle(ids.begin(), ids.end(), urbg);
    const uint64_t oldest_id = ids[0];
    for (size_t i = 0; i < session_size; ++i) {
      EXPECT_TRUE(IsGoodSession(handler, ids[i]));
    }

    // Create new session
    uint64_t id = 0;
    EXPECT_TRUE(CreateSession(handler, &id));
    ++expected_session_created_num;

    // the oldest id no longer exists
    EXPECT_FALSE(IsGoodSession(handler, oldest_id));
  }

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(SessionHandlerTest, CreateSession_ConfigTest) {
  // Setting ATOK to ConfigHandler before all other initializations.
  //  Not using SET_CONFIG command
  // because we're emulating the behavior of initial launch of Mozc
  // decoder, where SET_CONFIG isn't sent.
  config::Config config;
  config.set_session_keymap(config::Config::ATOK);
  config::ConfigHandler::SetConfig(config);

  SessionHandler handler(CreateMockDataEngine());

  // The created session should be using ATOK keymap.
  uint64_t session_id = 0;
  EXPECT_TRUE(CreateSession(handler, &session_id));
  {
    // Move to PRECOMPOSITION mode.
    // On Windows, its initial mode is DIRECT.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(commands::KeyEvent::ON);
    EXPECT_TRUE(handler.EvalCommand(&command));
  }
  {
    // Check if the config in ConfigHandler is respected
    // even without SET_CONFIG command.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(commands::KeyEvent::F7);
    input->mutable_key()->add_modifier_keys(commands::KeyEvent::CTRL);
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().launch_tool_mode(),
              commands::Output::WORD_REGISTER_DIALOG);
  }
}

TEST_F(SessionHandlerTest, CreateSessionMinIntervalTest) {
  constexpr absl::Duration kIntervalTime = absl::Seconds(10);
  absl::SetFlag(&FLAGS_create_session_min_interval,
                absl::ToInt64Seconds(kIntervalTime));
  ClockMock clock(absl::FromUnixSeconds(1000));
  Clock::SetClockForUnitTest(&clock);

  SessionHandler handler(CreateMockDataEngine());

  uint64_t id = 0;
  EXPECT_TRUE(CreateSession(handler, &id));
  EXPECT_FALSE(CreateSession(handler, &id));

  clock.Advance(kIntervalTime - absl::Seconds(1));
  EXPECT_FALSE(CreateSession(handler, &id));

  clock.Advance(absl::Seconds(1));
  EXPECT_TRUE(CreateSession(handler, &id));

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(SessionHandlerTest, CreateSessionNegativeIntervalTest) {
  absl::SetFlag(&FLAGS_create_session_min_interval, 0);
  ClockMock clock(absl::FromTimeT(1000));
  Clock::SetClockForUnitTest(&clock);

  SessionHandler handler(CreateMockDataEngine());

  uint64_t id = 0;
  EXPECT_TRUE(CreateSession(handler, &id));

  // A user can modify their system clock.
  clock.Advance(-absl::Seconds(1));
  EXPECT_TRUE(CreateSession(handler, &id));

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(SessionHandlerTest, LastCreateSessionTimeoutTest) {
  constexpr absl::Duration kTimeout = absl::Seconds(10);
  absl::SetFlag(&FLAGS_last_create_session_timeout,
                absl::ToInt64Seconds(kTimeout));
  ClockMock clock(absl::FromUnixSeconds(1000));
  Clock::SetClockForUnitTest(&clock);

  SessionHandler handler(CreateMockDataEngine());

  uint64_t id = 0;
  EXPECT_TRUE(CreateSession(handler, &id));

  clock.Advance(kTimeout);
  EXPECT_TRUE(CleanUp(handler, id));

  // the session is removed by server
  EXPECT_FALSE(IsGoodSession(handler, id));

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(SessionHandlerTest, LastCommandTimeoutTest) {
  const int32_t timeout = 10;  // 10 sec
  absl::SetFlag(&FLAGS_last_command_timeout, timeout);
  ClockMock clock(absl::FromUnixSeconds(1000));
  Clock::SetClockForUnitTest(&clock);

  SessionHandler handler(CreateMockDataEngine());

  uint64_t id = 0;
  EXPECT_TRUE(CreateSession(handler, &id));

  EXPECT_TRUE(CleanUp(handler, id));
  EXPECT_TRUE(IsGoodSession(handler, id));

  clock.Advance(absl::Seconds(timeout));
  EXPECT_TRUE(CleanUp(handler, id));
  EXPECT_FALSE(IsGoodSession(handler, id));

  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(SessionHandlerTest, ShutdownTest) {
  SessionHandler handler(CreateMockDataEngine());

  uint64_t session_id = 0;
  EXPECT_TRUE(CreateSession(handler, &session_id));

  {
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SHUTDOWN);
    // EvalCommand returns false since the session no longer exists.
    EXPECT_FALSE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().id(), session_id);
  }

  {  // Any command should be rejected after shutdown.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::NO_OPERATION);
    EXPECT_FALSE(handler.EvalCommand(&command));
  }
}

TEST_F(SessionHandlerTest, ClearHistoryTest) {
  SessionHandler handler(CreateMockDataEngine());

  uint64_t session_id = 0;
  EXPECT_TRUE(CreateSession(handler, &session_id));

  {
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::CLEAR_USER_HISTORY);
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().id(), session_id);
  }

  {
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::CLEAR_USER_PREDICTION);
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().id(), session_id);
  }
}

TEST_F(SessionHandlerTest, ElapsedTimeTest) {
  SessionHandler handler(CreateMockDataEngine());

  uint64_t id = 0;

  ClockMock clock(absl::FromUnixSeconds(1000));
  Clock::SetClockForUnitTest(&clock);
  EXPECT_TRUE(CreateSession(handler, &id));
  Clock::SetClockForUnitTest(nullptr);
}

TEST_F(SessionHandlerTest, ConfigTest) {
  config::Config config = config::ConfigHandler::GetCopiedConfig();
  SessionHandler handler(CreateMockDataEngine());

  {
    // Set KOTOERI keymap
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_type(commands::Input::SET_CONFIG);
    config.set_session_keymap(config::Config::KOTOERI);
    *input->mutable_config() = config;
    EXPECT_TRUE(handler.EvalCommand(&command));
    config = config::ConfigHandler::GetCopiedConfig();
    EXPECT_EQ(command.output().config().session_keymap(),
              config::Config::KOTOERI);
  }

  uint64_t session_id = 0;
  EXPECT_TRUE(CreateSession(handler, &session_id));
  {
    // Move to PRECOMPOSITION mode.
    // On Windows, its initial mode is DIRECT.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(commands::KeyEvent::ON);
    EXPECT_TRUE(handler.EvalCommand(&command));
  }
  {
    // KOTOERI doesn't assign anything to ctrl+shift+space (precomposition) so
    // SEND_KEY shouldn't consume it.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(commands::KeyEvent::SPACE);
    input->mutable_key()->add_modifier_keys(commands::KeyEvent::SHIFT);
    input->mutable_key()->add_modifier_keys(commands::KeyEvent::CTRL);
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_FALSE(command.output().consumed());
  }
  {
    // Set ATOK keymap
    // The existing Session should apply it immediately.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SET_CONFIG);
    config.set_session_keymap(config::Config::ATOK);
    *input->mutable_config() = config;
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().id(), command.input().id());
    config = config::ConfigHandler::GetCopiedConfig();
    EXPECT_EQ(command.output().config().session_keymap(), config::Config::ATOK);
  }
  {
    // ATOK assigns a function to ctrl+f7 (precomposition) (KOTOERI doesn't) so
    // TEST_SEND_KEY should consume it.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(commands::KeyEvent::F7);
    input->mutable_key()->add_modifier_keys(commands::KeyEvent::CTRL);
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_EQ(command.output().launch_tool_mode(),
              commands::Output::WORD_REGISTER_DIALOG);
  }
}

// Mozc Zen: the request filter takes settings from the config, so a new
// config filters the current request again (a user's switch applies without
// reloading anything), keeping what the client set.
TEST_F(SessionHandlerTest, ANewConfigFiltersTheRequestAgain) {
  SessionHandler handler(CreateMockDataEngine());
  std::vector<bool> zenz_seen;  // zen_config().zenz() at each filtering
  bool client_field_kept = true;
  handler.SetRequestFilter([&](commands::Request& request) {
    zenz_seen.push_back(
        config::ConfigHandler::GetSharedConfig()->zen_config().zenz());
    client_field_kept = client_field_kept && request.zero_query_suggestion();
  });
  {
    commands::Command command;
    command.mutable_input()->set_type(commands::Input::SET_REQUEST);
    command.mutable_input()->mutable_request()->set_zero_query_suggestion(
        true);
    EXPECT_TRUE(handler.EvalCommand(&command));
  }
  ASSERT_EQ(zenz_seen.size(), 1);
  config::Config config = config::ConfigHandler::GetCopiedConfig();
  for (const bool zenz : {false, true}) {
    commands::Command command;
    command.mutable_input()->set_type(commands::Input::SET_CONFIG);
    config.mutable_zen_config()->set_zenz(zenz);
    *command.mutable_input()->mutable_config() = config;
    EXPECT_TRUE(handler.EvalCommand(&command));
    ASSERT_FALSE(zenz_seen.empty());
    EXPECT_EQ(zenz_seen.back(), zenz);
  }
  EXPECT_EQ(zenz_seen.size(), 3);
  EXPECT_TRUE(client_field_kept);
  // No new config: not filtered again.
  commands::Command command;
  command.mutable_input()->set_type(commands::Input::GET_CONFIG);
  EXPECT_TRUE(handler.EvalCommand(&command));
  EXPECT_EQ(zenz_seen.size(), 3);
}

TEST_F(SessionHandlerTest, UpdateComposition) {
  config::Config config = config::ConfigHandler::GetCopiedConfig();
  config::ConfigHandler::SetConfig(config);
  SessionHandler handler(CreateMockDataEngine());

  uint64_t session_id = 0;
  EXPECT_TRUE(CreateSession(handler, &session_id));
  {
    // Move to PRECOMPOSITION mode.
    // On Windows, its initial mode is DIRECT.
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_KEY);
    input->mutable_key()->set_special_key(commands::KeyEvent::ON);
    EXPECT_TRUE(handler.EvalCommand(&command));
  }
  {
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SEND_COMMAND);
    input->mutable_command()->set_type(
        commands::SessionCommand::UPDATE_COMPOSITION);
    commands::SessionCommand::CompositionEvent* composition_event =
        input->mutable_command()->add_composition_events();
    composition_event->set_composition_string("かん字");
    composition_event->set_probability(1.0);
    EXPECT_TRUE(handler.EvalCommand(&command));
    EXPECT_TRUE(command.output().consumed());
    EXPECT_EQ(command.output().preedit().segment(0).value(), "かん字");
  }
}

TEST_F(SessionHandlerTest, KeyMapTest) {
  const keymap::KeyMapManager* msime_keymap;

  SessionHandler handler(CreateMockDataEngine());

  uint64_t session_id = 0;
  EXPECT_TRUE(CreateSession(handler, &session_id));

  {
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SET_CONFIG);
    input->mutable_config()->set_session_keymap(config::Config::MSIME);
    EXPECT_TRUE(handler.EvalCommand(&command));
    msime_keymap =
        KeyMapManagerAccessorTestPeer(handler).key_map_manager_().get();
  }
  {
    commands::Command command;
    commands::Input* input = command.mutable_input();
    input->set_id(session_id);
    input->set_type(commands::Input::SET_CONFIG);
    input->mutable_config()->set_session_keymap(config::Config::KOTOERI);
    EXPECT_TRUE(handler.EvalCommand(&command));
    // As different keymap is set, the handler's keymap manager should be
    // updated.
    EXPECT_NE(KeyMapManagerAccessorTestPeer(handler).key_map_manager_().get(),
              msime_keymap);
  }
}

TEST_F(SessionHandlerTest, VerifySyncIsCalledTest) {
  // Tests if sync is called for the following input commands.
  commands::Input::CommandType command_types[] = {
      commands::Input::DELETE_SESSION,
      commands::Input::CLEANUP,
  };
  for (size_t i = 0; i < std::size(command_types); ++i) {
    auto engine = std::make_unique<MockEngine>();
    EXPECT_CALL(*engine, Sync()).WillOnce(Return(true));

    // Set up a session handler and a input command.
    SessionHandler handler(std::move(engine));
    commands::Command command;
    command.mutable_input()->set_id(0);
    command.mutable_input()->set_type(command_types[i]);

    handler.EvalCommand(&command);
  }
}

TEST_F(SessionHandlerTest, SyncDataTest) {
  auto engine = std::make_unique<MockEngine>();
  EXPECT_CALL(*engine, Sync()).WillOnce(Return(true));
  EXPECT_CALL(*engine, Wait()).WillOnce(Return(true));

  // Set up a session handler and a input command.
  SessionHandler handler(std::move(engine));
  commands::Command command;
  command.mutable_input()->set_id(0);
  command.mutable_input()->set_type(commands::Input::SYNC_DATA);

  handler.EvalCommand(&command);
}

// Tests the interaction with DataLoader for successful Engine reload event.
TEST_F(SessionHandlerTest, EngineReloadSuccessfulScenarioTest) {
  handler_->SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, mock_request_),
            EngineReloadResponse::ACCEPTED);

  // A new engine should be built on create session event because the session
  // handler currently holds no session.
  commands::Command command;
  command.mutable_input()->set_type(commands::Input::CREATE_SESSION);
  handler_->EvalCommand(&command);
  EXPECT_EQ(command.output().error_code(), commands::Output::SESSION_SUCCESS);
  EXPECT_TRUE(command.output().has_engine_reload_response());
  EXPECT_EQ(command.output().engine_reload_response().status(),
            EngineReloadResponse::RELOADED);
  EXPECT_NE(command.output().id(), 0);

  // When the engine is created first, we wait until the engine gets ready.
  EXPECT_EQ(handler_->GetDataVersion(), mock_version_);

  // New session is created, but Build is not called as the id is the same.
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, mock_request_),
            EngineReloadResponse::ACCEPTED);

  uint64_t id = 0;
  ASSERT_TRUE(DeleteSession(*handler_, id));
  ASSERT_TRUE(CreateSession(*handler_, &id));
  EXPECT_EQ(handler_->GetDataVersion(), mock_version_);
}

// Tests situations to handle multiple new requests.
TEST_F(SessionHandlerTest, EngineUpdateSuccessfulScenarioTest) {
  handler_->SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  // engine_id = 1
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, mock_request_),
            EngineReloadResponse::ACCEPTED);

  // build request is called one per new engine reload request.
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(*handler_, &id));
  EXPECT_EQ(handler_->GetDataVersion(), mock_version_);

  // engine_id = 2
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, oss_request_),
            EngineReloadResponse::ACCEPTED);

  ASSERT_TRUE(DeleteSession(*handler_, id));
  ASSERT_TRUE(CreateSession(*handler_, &id));
  EXPECT_EQ(handler_->GetDataVersion(), oss_version_);
}

// Tests the interaction with DataLoader in the situation where requested data
// is broken.
TEST_F(SessionHandlerTest, EngineReloadInvalidDataTest) {
  handler_->SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  const absl::string_view initial_version = handler_->GetDataVersion();

  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, invalid_path_request_),
            EngineReloadResponse::ACCEPTED);

  // Build() is called, but it returns invalid data, so new data is not used.
  EXPECT_EQ(handler_->GetDataVersion(), initial_version);

  // CreateSession does not contain engine_reload_response.
  commands::Command command;
  command.mutable_input()->set_type(commands::Input::CREATE_SESSION);
  handler_->EvalCommand(&command);
  EXPECT_EQ(command.output().error_code(), commands::Output::SESSION_SUCCESS);
  EXPECT_FALSE(command.output().has_engine_reload_response());
  EXPECT_NE(command.output().id(), 0);

  EXPECT_EQ(handler_->GetDataVersion(), initial_version);

  // Sends the same request again, but the request is already marked as
  // unregistered.
  uint64_t id = 0;
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, invalid_path_request_),
            EngineReloadResponse::ACCEPTED);
  ASSERT_TRUE(DeleteSession(*handler_, id));
  ASSERT_TRUE(CreateSession(*handler_, &id));
  EXPECT_EQ(handler_->GetDataVersion(), initial_version);
}

// Tests the rollback scenario
TEST_F(SessionHandlerTest, EngineRollbackDataTest) {
  handler_->SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  // Sends multiple requests three times.
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, mock_request_),
            EngineReloadResponse::ACCEPTED);
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, invalid_path_request_),
            EngineReloadResponse::ACCEPTED);
  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, invalid_data_request_),
            EngineReloadResponse::ACCEPTED);

  for (int i = 0; i < 3; ++i) {
    // Engine of 3, and 2 are unregistered.
    // The second best id (2, and 1) are used.
    uint64_t id = 0;
    ASSERT_TRUE(CreateSession(*handler_, &id));
    ASSERT_TRUE(DeleteSession(*handler_, id));
  }

  // Finally rollback to the new engine with the first request.
  EXPECT_EQ(handler_->GetDataVersion(), mock_version_);
}

// Tests the interaction with DataLoader in the situation where
// sessions exist in create session event.
TEST_F(SessionHandlerTest, EngineReloadSessionExistsTest) {
  handler_->SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  const absl::string_view initial_version = handler_->engine().GetDataVersion();

  const EngineInterface* old_engine_ptr = &(handler_->engine());

  // As a session is created before data is loaded, engine is not reloaded yet.
  uint64_t id1 = 0;
  ASSERT_TRUE(CreateSession(*handler_, &id1));
  EXPECT_EQ(handler_->GetDataVersion(), initial_version);
  EXPECT_EQ(&handler_->engine(), old_engine_ptr);

  ASSERT_EQ(SendMockEngineReloadRequest(*handler_, mock_request_),
            EngineReloadResponse::ACCEPTED);

  // Another session is created. Since the handler already holds one session
  // (id1), new data manager is not used.
  uint64_t id2 = 0;
  ASSERT_TRUE(CreateSession(*handler_, &id2));
  EXPECT_EQ(&handler_->engine(), old_engine_ptr);
  EXPECT_EQ(handler_->GetDataVersion(), initial_version);
  EXPECT_NE(handler_->GetDataVersion(), mock_version_);

  // All the sessions were deleted.
  ASSERT_TRUE(DeleteSession(*handler_, id1));
  ASSERT_TRUE(DeleteSession(*handler_, id2));

  // A new session is created. Since the handler holds no session, engine
  // reloads the new data manager.
  uint64_t id3 = 0;
  ASSERT_TRUE(CreateSession(*handler_, &id3));
  // New data is reloaded, but the engine is the same object.
  EXPECT_EQ(&handler_->engine(), old_engine_ptr);
  EXPECT_EQ(handler_->GetDataVersion(), mock_version_);
}

TEST_F(SessionHandlerTest, GetServerVersionTest) {
  auto engine = std::make_unique<MockEngine>();
  EXPECT_CALL(*engine, GetDataVersion())
      .WillRepeatedly(Return("24.20240101.01"));

  SessionHandler handler(std::move(engine));
  commands::Command command;
  command.mutable_input()->set_type(commands::Input::GET_SERVER_VERSION);
  handler.EvalCommand(&command);
  EXPECT_EQ(command.output().server_version().data_version(), "24.20240101.01");
}

TEST_F(SessionHandlerTest, ReloadFromMinimalEngine) {
  std::unique_ptr<Engine> engine = Engine::CreateEngine();

  auto data_manager = std::make_unique<testing::MockDataManager>();
  absl::string_view data_version = "ReloadFromMinimalEngine";
  EXPECT_CALL(*data_manager, GetDataVersion())
      .WillRepeatedly(Return(data_version));

  SessionHandler handler(std::move(engine));
  handler.SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  EXPECT_NE(handler.GetDataVersion(), mock_version_);

  ASSERT_EQ(SendMockEngineReloadRequest(handler, mock_request_),
            EngineReloadResponse::ACCEPTED);

  // CreateSession updates the Engine including the Predictor.
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));
  EXPECT_EQ(handler.GetDataVersion(), mock_version_);
}

namespace {
class ReloadMockEngine : public MockEngine {
 public:
  MOCK_METHOD(bool, SendEngineReloadRequest,
              (const EngineReloadRequest& request), (override));
  MOCK_METHOD(bool, SendSupplementalModelReloadRequest,
              (const EngineReloadRequest& request), (override));
};
}  // namespace

TEST_F(SessionHandlerTest, EngineReloadDefaultPlatformBehavior) {
  auto engine = std::make_unique<::testing::StrictMock<ReloadMockEngine>>();
  constexpr bool kAllowsReloadByDefault = port::IsAndroid() || port::IsIos();
  if constexpr (kAllowsReloadByDefault) {
    EXPECT_CALL(*engine, SendEngineReloadRequest(::testing::Property(
                             &EngineReloadRequest::file_path,
                             mock_request_.file_path())))
        .WillOnce(Return(true));
    EXPECT_CALL(*engine, SendSupplementalModelReloadRequest(::testing::Property(
                             &EngineReloadRequest::file_path,
                             mock_request_.file_path())))
        .WillOnce(Return(true));
  } else {
    EXPECT_CALL(*engine, SendEngineReloadRequest).Times(0);
    EXPECT_CALL(*engine, SendSupplementalModelReloadRequest).Times(0);
  }

  SessionHandler handler(std::move(engine));
  EXPECT_EQ(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
                mock_request_.file_path()),
            kAllowsReloadByDefault);

  commands::Command reload_command;
  reload_command.mutable_input()->set_id(42);
  reload_command.mutable_input()->set_type(
      commands::Input::SEND_ENGINE_RELOAD_REQUEST);
  *reload_command.mutable_input()->mutable_engine_reload_request() =
      mock_request_;
  EXPECT_TRUE(handler.EvalCommand(&reload_command));
  EXPECT_EQ(reload_command.output().id(), 42);
  if constexpr (kAllowsReloadByDefault) {
    EXPECT_EQ(reload_command.output().engine_reload_response().status(),
              EngineReloadResponse::ACCEPTED);
  } else {
    EXPECT_FALSE(reload_command.output().has_error_code());
    EXPECT_FALSE(reload_command.output().has_engine_reload_response());
  }

  commands::Command supplemental_command;
  supplemental_command.mutable_input()->set_id(99);
  supplemental_command.mutable_input()->set_type(
      commands::Input::RELOAD_SUPPLEMENTAL_MODEL);
  *supplemental_command.mutable_input()->mutable_engine_reload_request() =
      mock_request_;
  EXPECT_TRUE(handler.EvalCommand(&supplemental_command));
  EXPECT_EQ(supplemental_command.output().id(), 99);
  if constexpr (kAllowsReloadByDefault) {
    EXPECT_EQ(supplemental_command.output().engine_reload_response().status(),
              EngineReloadResponse::ACCEPTED);
  } else {
    EXPECT_FALSE(supplemental_command.output().has_error_code());
    EXPECT_FALSE(supplemental_command.output().has_engine_reload_response());
  }
}

TEST_F(SessionHandlerTest, EngineReloadPathValidationAndErrorHandling) {
  auto engine = std::make_unique<::testing::StrictMock<ReloadMockEngine>>();
  ReloadMockEngine* engine_ptr = engine.get();
  SessionHandler handler(std::move(engine));

  // Missing engine_reload_request fails before path checking.
  commands::Command missing_reload;
  missing_reload.mutable_input()->set_id(10);
  missing_reload.mutable_input()->set_type(
      commands::Input::SEND_ENGINE_RELOAD_REQUEST);
  EXPECT_TRUE(handler.EvalCommand(&missing_reload));
  EXPECT_EQ(missing_reload.output().id(), 0);
  EXPECT_EQ(missing_reload.output().error_code(),
            commands::Output::SESSION_FAILURE);

  commands::Command missing_supplemental;
  missing_supplemental.mutable_input()->set_id(11);
  missing_supplemental.mutable_input()->set_type(
      commands::Input::RELOAD_SUPPLEMENTAL_MODEL);
  EXPECT_TRUE(handler.EvalCommand(&missing_supplemental));
  EXPECT_EQ(missing_supplemental.output().id(), 0);
  EXPECT_EQ(missing_supplemental.output().error_code(),
            commands::Output::SESSION_FAILURE);

  // Empty allow-list makes reload requests no-ops without invoking
  // EngineInterface.
  handler.SetAllowedEngineReloadPaths({});
  EXPECT_FALSE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      mock_request_.file_path()));

  commands::Command rejected_reload;
  rejected_reload.mutable_input()->set_id(12);
  rejected_reload.mutable_input()->set_type(
      commands::Input::SEND_ENGINE_RELOAD_REQUEST);
  *rejected_reload.mutable_input()->mutable_engine_reload_request() =
      mock_request_;
  EXPECT_TRUE(handler.EvalCommand(&rejected_reload));
  EXPECT_EQ(rejected_reload.output().id(), 12);
  EXPECT_FALSE(rejected_reload.output().has_error_code());
  EXPECT_FALSE(rejected_reload.output().has_engine_reload_response());

  commands::Command rejected_supplemental;
  rejected_supplemental.mutable_input()->set_id(13);
  rejected_supplemental.mutable_input()->set_type(
      commands::Input::RELOAD_SUPPLEMENTAL_MODEL);
  *rejected_supplemental.mutable_input()->mutable_engine_reload_request() =
      mock_request_;
  EXPECT_TRUE(handler.EvalCommand(&rejected_supplemental));
  EXPECT_EQ(rejected_supplemental.output().id(), 13);
  EXPECT_FALSE(rejected_supplemental.output().has_error_code());
  EXPECT_FALSE(rejected_supplemental.output().has_engine_reload_response());

  // Specific allowed paths accept only matching paths and reject others.
  handler.SetAllowedEngineReloadPaths({mock_request_.file_path()});
  EXPECT_TRUE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      mock_request_.file_path()));
  EXPECT_FALSE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      "disallowed_path"));

  commands::Command unallowed_path_command;
  unallowed_path_command.mutable_input()->set_id(14);
  unallowed_path_command.mutable_input()->set_type(
      commands::Input::SEND_ENGINE_RELOAD_REQUEST);
  unallowed_path_command.mutable_input()
      ->mutable_engine_reload_request()
      ->set_file_path("disallowed_path");
  EXPECT_TRUE(handler.EvalCommand(&unallowed_path_command));
  EXPECT_EQ(unallowed_path_command.output().id(), 14);
  EXPECT_FALSE(unallowed_path_command.output().has_error_code());
  EXPECT_FALSE(unallowed_path_command.output().has_engine_reload_response());

  EXPECT_CALL(*engine_ptr,
              SendEngineReloadRequest(::testing::Property(
                  &EngineReloadRequest::file_path, mock_request_.file_path())))
      .WillOnce(Return(true))
      .WillOnce(Return(false));
  EXPECT_CALL(*engine_ptr,
              SendSupplementalModelReloadRequest(::testing::Property(
                  &EngineReloadRequest::file_path, mock_request_.file_path())))
      .WillOnce(Return(true))
      .WillOnce(Return(false));

  commands::Command accepted_reload;
  accepted_reload.mutable_input()->set_id(20);
  accepted_reload.mutable_input()->set_type(
      commands::Input::SEND_ENGINE_RELOAD_REQUEST);
  *accepted_reload.mutable_input()->mutable_engine_reload_request() =
      mock_request_;
  EXPECT_TRUE(handler.EvalCommand(&accepted_reload));
  EXPECT_EQ(accepted_reload.output().id(), 20);
  EXPECT_EQ(accepted_reload.output().engine_reload_response().status(),
            EngineReloadResponse::ACCEPTED);

  commands::Command failed_reload = accepted_reload;
  failed_reload.mutable_output()->Clear();
  EXPECT_TRUE(handler.EvalCommand(&failed_reload));
  EXPECT_EQ(failed_reload.output().id(), 0);
  EXPECT_EQ(failed_reload.output().error_code(),
            commands::Output::SESSION_FAILURE);

  commands::Command accepted_supplemental;
  accepted_supplemental.mutable_input()->set_id(21);
  accepted_supplemental.mutable_input()->set_type(
      commands::Input::RELOAD_SUPPLEMENTAL_MODEL);
  *accepted_supplemental.mutable_input()->mutable_engine_reload_request() =
      mock_request_;
  EXPECT_TRUE(handler.EvalCommand(&accepted_supplemental));
  EXPECT_EQ(accepted_supplemental.output().id(), 21);
  EXPECT_EQ(accepted_supplemental.output().engine_reload_response().status(),
            EngineReloadResponse::ACCEPTED);

  commands::Command failed_supplemental = accepted_supplemental;
  failed_supplemental.mutable_output()->Clear();
  EXPECT_TRUE(handler.EvalCommand(&failed_supplemental));
  EXPECT_EQ(failed_supplemental.output().id(), 0);
  EXPECT_EQ(failed_supplemental.output().error_code(),
            commands::Output::SESSION_FAILURE);

  // Replacing allowed paths clears previously allowed entries.
  handler.SetAllowedEngineReloadPaths({"other_allowed_path"});
  EXPECT_FALSE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      mock_request_.file_path()));
  EXPECT_TRUE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      "other_allowed_path"));

  // Wildcard kAllowAllEngineReloadPaths allows any path.
  handler.SetAllowedEngineReloadPaths(
      {SessionHandler::kAllowAllEngineReloadPaths});
  EXPECT_TRUE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      mock_request_.file_path()));
  EXPECT_TRUE(EngineReloadAccessorTestPeer(handler).IsEngineReloadPathAllowed(
      "arbitrary_path"));
}

TEST_F(SessionHandlerTest, AddUserHistory) {
  auto engine = std::make_unique<MockEngine>();
  EXPECT_CALL(*engine, AddUserHistory("とうきょう", "東京"))
      .WillOnce(Return(true));
  EXPECT_CALL(*engine, Reload()).WillRepeatedly(Return(true));

  SessionHandler handler(std::move(engine));

  commands::Command add_command;
  add_command.mutable_input()->set_type(commands::Input::ADD_USER_HISTORY);
  add_command.mutable_input()->mutable_user_history_data()->set_key(
      "とうきょう");
  add_command.mutable_input()->mutable_user_history_data()->set_value("東京");
  EXPECT_TRUE(handler.EvalCommand(&add_command));
  EXPECT_EQ(add_command.output().error_code(),
            commands::Output::SESSION_SUCCESS);

  // When history_learning_level is NO_HISTORY, AddUserHistory is rejected.
  commands::Command config_command;
  config_command.mutable_input()->set_type(commands::Input::SET_CONFIG);
  config::Config config;
  config::ConfigHandler::GetDefaultConfig(&config);
  config.set_history_learning_level(config::Config::NO_HISTORY);
  *config_command.mutable_input()->mutable_config() = config;
  EXPECT_TRUE(handler.EvalCommand(&config_command));

  add_command.mutable_output()->Clear();
  EXPECT_TRUE(handler.EvalCommand(&add_command));
  EXPECT_EQ(add_command.output().error_code(),
            commands::Output::SESSION_FAILURE);
}

// Mozc Zen: the frontends keep the peek (right Shift) from the last output
// and drop it on one without Output.zen_peek. The peek key itself goes on to
// the converter (its release, as a modifier alone), so the outputs of keys
// carry the peek too: otherwise the peek is gone after the first use.
TEST_F(SessionHandlerTest, OutputsOfKeysCarryThePeek) {
  SessionHandler handler(CreateMockDataEngine());
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));

  commands::Command request;
  request.mutable_input()->set_id(id);
  request.mutable_input()->set_type(commands::Input::SET_REQUEST);
  request.mutable_input()->mutable_request()->set_enable_live_conversion(true);
  ASSERT_TRUE(handler.EvalCommand(&request));

  auto send_key = [&](const commands::KeyEvent& key) {
    commands::Command command;
    command.mutable_input()->set_id(id);
    command.mutable_input()->set_type(commands::Input::SEND_KEY);
    *command.mutable_input()->mutable_key() = key;
    EXPECT_TRUE(handler.EvalCommand(&command));
    return command.output();
  };
  commands::KeyEvent on;
  on.set_special_key(commands::KeyEvent::ON);
  send_key(on);
  commands::KeyEvent a;
  a.set_key_code('a');
  send_key(a);
  commands::KeyEvent i;
  i.set_key_code('i');
  const commands::Output typed = send_key(i);
  ASSERT_TRUE(typed.consumed());
  ASSERT_TRUE(typed.has_preedit());
  EXPECT_EQ(typed.zen_peek().text(), "あい");
  EXPECT_EQ(typed.zen_peek().commit(), commands::SessionCommand::COMMIT_PEEK);

  // Right Shift released twice (a modifier alone is sent on its release):
  // consumed with the preedit, so the frontend takes the peek from it.
  commands::KeyEvent shift;
  shift.add_modifier_keys(commands::KeyEvent::SHIFT);
  shift.add_modifier_keys(commands::KeyEvent::RIGHT_SHIFT);
  for (int n = 0; n < 2; ++n) {
    SCOPED_TRACE(n);
    const commands::Output released = send_key(shift);
    ASSERT_TRUE(released.consumed());
    ASSERT_TRUE(released.has_preedit());
    EXPECT_EQ(released.zen_peek().text(), "あい");
  }
}

// Mozc Zen: with live conversion the peek (right Shift) is the reading also
// while a block is selected and from the candidates of Space; Enter with it
// commits the reading.
TEST_F(SessionHandlerTest, ThePeekWhileSelectingIsTheReading) {
  SessionHandler handler(CreateMockDataEngine());
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));

  commands::Command request;
  request.mutable_input()->set_id(id);
  request.mutable_input()->set_type(commands::Input::SET_REQUEST);
  request.mutable_input()->mutable_request()->set_enable_live_conversion(true);
  ASSERT_TRUE(handler.EvalCommand(&request));

  auto send_key = [&](const commands::KeyEvent& key) {
    commands::Command command;
    command.mutable_input()->set_id(id);
    command.mutable_input()->set_type(commands::Input::SEND_KEY);
    *command.mutable_input()->mutable_key() = key;
    EXPECT_TRUE(handler.EvalCommand(&command));
    return command.output();
  };
  auto commit_peek = [&] {
    commands::Command command;
    command.mutable_input()->set_id(id);
    command.mutable_input()->set_type(commands::Input::SEND_COMMAND);
    command.mutable_input()->mutable_command()->set_type(
        commands::SessionCommand::COMMIT_PEEK);
    EXPECT_TRUE(handler.EvalCommand(&command));
    return command.output();
  };
  auto type = [&](const std::string& text) {
    for (const char c : text) {
      commands::KeyEvent key;
      key.set_key_code(c);
      send_key(key);
    }
  };
  auto special = [&](const commands::KeyEvent::SpecialKey special_key) {
    commands::KeyEvent key;
    key.set_special_key(special_key);
    return send_key(key);
  };
  special(commands::KeyEvent::ON);

  for (const commands::KeyEvent::SpecialKey selecting :
       {commands::KeyEvent::RIGHT, commands::KeyEvent::SPACE}) {
    SCOPED_TRACE(selecting);
    type("watashinonamae");
    const commands::Output selected = special(selecting);
    ASSERT_TRUE(selected.has_preedit());
    ASSERT_TRUE(selected.preedit().has_highlighted_position());
    EXPECT_EQ(selected.zen_peek().text(), "わたしのなまえ");
    EXPECT_EQ(selected.zen_peek().commit(),
              commands::SessionCommand::COMMIT_PEEK);
    const commands::Output committed = commit_peek();
    EXPECT_EQ(committed.result().value(), "わたしのなまえ");
    EXPECT_FALSE(committed.has_preedit());
  }
}

// Mozc Zen: FocusFirstBlock / FocusLastBlock select the first / last block
// (what Home and End did before they composed at the start / end), from
// composing, from a selected block and from the candidates of Space.
TEST_F(SessionHandlerTest, FocusFirstAndLastBlock) {
  SessionHandler handler(CreateMockDataEngine());
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));

  commands::Command request;
  request.mutable_input()->set_id(id);
  request.mutable_input()->set_type(commands::Input::SET_REQUEST);
  request.mutable_input()->mutable_request()->set_enable_live_conversion(true);
  ASSERT_TRUE(handler.EvalCommand(&request));
  {
    config::Config config = config::ConfigHandler::GetCopiedConfig();
    config.set_session_keymap(config::Config::CUSTOM);
    config.set_custom_keymap_table(
        "status\tkey\tcommand\n"
        "DirectInput\tON\tIMEOn\n"
        "Precomposition\tASCII\tInsertCharacter\n"
        "Composition\tASCII\tInsertCharacter\n"
        "Composition\tSpace\tConvert\n"
        "Conversion\tASCII\tInsertCharacter\n"
        "Conversion\tRight\tSegmentFocusRight\n"
        "Conversion\tHome\tSegmentFocusFirst\n"
        "Conversion\tCtrl Home\tFocusFirstBlock\n"
        "Conversion\tCtrl End\tFocusLastBlock\n");
    commands::Command command;
    command.mutable_input()->set_type(commands::Input::SET_CONFIG);
    *command.mutable_input()->mutable_config() = config;
    ASSERT_TRUE(handler.EvalCommand(&command));
  }

  auto send_key = [&](const commands::KeyEvent& key) {
    commands::Command command;
    command.mutable_input()->set_id(id);
    command.mutable_input()->set_type(commands::Input::SEND_KEY);
    *command.mutable_input()->mutable_key() = key;
    EXPECT_TRUE(handler.EvalCommand(&command));
    return command.output();
  };
  auto special = [&](const commands::KeyEvent::SpecialKey special_key,
                     const bool ctrl = false) {
    commands::KeyEvent key;
    key.set_special_key(special_key);
    if (ctrl) key.add_modifier_keys(commands::KeyEvent::CTRL);
    return send_key(key);
  };
  auto type = [&](const std::string& text) {
    for (const char c : text) {
      commands::KeyEvent key;
      key.set_key_code(c);
      send_key(key);
    }
  };
  auto highlighted = [](const commands::Output& output) {
    return output.preedit().has_highlighted_position()
               ? static_cast<int>(output.preedit().highlighted_position())
               : -1;
  };
  special(commands::KeyEvent::ON);
  type("watashinonamae");
  // From composing: the first block.
  commands::Output output = special(commands::KeyEvent::HOME, true);
  ASSERT_GE(output.preedit().segment_size(), 2);
  EXPECT_EQ(highlighted(output), 0);
  // From a selected block: the last, then the first again.
  output = special(commands::KeyEvent::END, true);
  const int last = highlighted(output);
  EXPECT_GT(last, 0);
  output = special(commands::KeyEvent::HOME, true);
  EXPECT_EQ(highlighted(output), 0);
  // Home itself composes at the start.
  output = special(commands::KeyEvent::HOME);
  EXPECT_EQ(highlighted(output), -1);
  EXPECT_EQ(output.preedit().cursor(), 0);
  // From the candidates of Space: the last block.
  special(commands::KeyEvent::ESCAPE);
  special(commands::KeyEvent::ESCAPE);
  type("watashinonamae");
  special(commands::KeyEvent::SPACE);
  output = special(commands::KeyEvent::END, true);
  EXPECT_GE(highlighted(output), 0);
  EXPECT_FALSE(output.has_candidate_window());

  config::Config config = config::ConfigHandler::GetCopiedConfig();
  config.set_session_keymap(config::Config::MSIME);
  config.clear_custom_keymap_table();
  commands::Command command;
  command.mutable_input()->set_type(commands::Input::SET_CONFIG);
  *command.mutable_input()->mutable_config() = config;
  EXPECT_TRUE(handler.EvalCommand(&command));
}

// Mozc Zen (live_editor.md §3): while resizing, the block resized and the
// one after it are shown as their readings; once the keys have paused for
// 350 ms, the frontend asks again (Output.redraw_after_ms) and they are shown
// converted. Any other key shows them converted at once.
// Mozc Zen: a key that empties the input without committing (an erase or a
// cancel), held on, does not go on to the application with its repeats; it
// does when pressed again. Backspace and Delete are the exception: held, they
// go on deleting there (BackspaceInInput is the Backspace that stays).
TEST_F(SessionHandlerTest, AnErasersRepeatsAreNotTheApplications) {
  for (const bool live : {false, true}) {
    SCOPED_TRACE(live ? "live conversion" : "no live conversion");
    SessionHandler handler(CreateMockDataEngine());
    uint64_t id = 0;
    ASSERT_TRUE(CreateSession(handler, &id));
    {
      commands::Command command;
      command.mutable_input()->set_id(id);
      command.mutable_input()->set_type(commands::Input::SET_REQUEST);
      command.mutable_input()->mutable_request()->set_enable_live_conversion(
          live);
      ASSERT_TRUE(handler.EvalCommand(&command));
      config::Config config = config::ConfigHandler::GetCopiedConfig();
      config.set_session_keymap(config::Config::MOZC_ZEN);
      command.Clear();
      command.mutable_input()->set_type(commands::Input::SET_CONFIG);
      *command.mutable_input()->mutable_config() = config;
      ASSERT_TRUE(handler.EvalCommand(&command));
    }

    auto send = [&](const commands::Input::CommandType type,
                    const commands::KeyEvent& key) {
      commands::Command command;
      command.mutable_input()->set_id(id);
      command.mutable_input()->set_type(type);
      *command.mutable_input()->mutable_key() = key;
      EXPECT_TRUE(handler.EvalCommand(&command));
      return command.output();
    };
    auto key_of = [](const absl::string_view name, const bool repeat) {
      commands::KeyEvent key;
      EXPECT_TRUE(KeyParser::ParseKey(name, &key)) << name;
      if (repeat) key.set_is_auto_repeat(true);
      return key;
    };
    // Whether the key is the IME's (TestSendKey, as Windows asks first, then
    // SendKey): both say the same.
    auto consumed = [&](const absl::string_view name,
                        const bool repeat = true) {
      const commands::KeyEvent key = key_of(name, repeat);
      const bool tested = send(commands::Input::TEST_SEND_KEY, key).consumed();
      const commands::Output output = send(commands::Input::SEND_KEY, key);
      EXPECT_EQ(tested, output.consumed()) << name;
      return output.consumed();
    };
    auto type = [&](const std::string& text) {
      for (const char c : text) {
        commands::KeyEvent key;
        key.set_key_code(c);
        send(commands::Input::SEND_KEY, key);
      }
    };
    send(commands::Input::SEND_KEY, key_of("ON", false));

    // The keys that stay in the input: held, they delete or cancel all, and
    // their repeats after are swallowed.
    for (const absl::string_view name :
         {"Ctrl u", "Shift Backspace", "Ctrl y", "Escape", "Ctrl z"}) {
      SCOPED_TRACE(name);
      type("ab");
      EXPECT_TRUE(consumed(name, /*repeat=*/false));
      EXPECT_TRUE(consumed(name));
      EXPECT_TRUE(consumed(name));
      EXPECT_TRUE(consumed(name));
      // Another key's repeat is the application's.
      EXPECT_FALSE(consumed("Delete"));
      // Pressed again, the key is the application's, and so are its repeats.
      EXPECT_FALSE(consumed(name, /*repeat=*/false));
      EXPECT_FALSE(consumed(name));
    }

    // Backspace and Delete, held, go on deleting in the application.
    type("ab");
    EXPECT_TRUE(consumed("Backspace", /*repeat=*/false));
    EXPECT_TRUE(consumed("Backspace"));
    EXPECT_FALSE(consumed("Backspace"));
    type("ab");
    consumed("Home", /*repeat=*/false);
    EXPECT_TRUE(consumed("Delete", /*repeat=*/false));
    EXPECT_TRUE(consumed("Delete"));
    EXPECT_FALSE(consumed("Delete"));

    // Enter commits: held on, its repeats are the application's (new lines).
    type("ab");
    const commands::Output committed =
        send(commands::Input::SEND_KEY, key_of("Enter", false));
    EXPECT_TRUE(committed.has_result());
    EXPECT_FALSE(consumed("Enter"));
  }
}

// Mozc Zen: under live conversion, an input whose reading is no longer than
// zen_config.short_kana_chars is shown in kana, and Enter commits that.
TEST_F(SessionHandlerTest, AShortInputIsShownInKana) {
  SessionHandler handler(CreateMockDataEngine());
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));
  {
    commands::Command command;
    command.mutable_input()->set_id(id);
    command.mutable_input()->set_type(commands::Input::SET_REQUEST);
    command.mutable_input()->mutable_request()->set_enable_live_conversion(
        true);
    ASSERT_TRUE(handler.EvalCommand(&command));
  }
  auto set_chars = [&](const int32_t chars) {
    config::Config config = config::ConfigHandler::GetCopiedConfig();
    config.set_session_keymap(config::Config::MOZC_ZEN);
    config.mutable_zen_config()->set_short_kana_chars(chars);
    commands::Command command;
    command.mutable_input()->set_type(commands::Input::SET_CONFIG);
    *command.mutable_input()->mutable_config() = config;
    ASSERT_TRUE(handler.EvalCommand(&command));
  };
  auto send = [&](const commands::KeyEvent& key) {
    commands::Command command;
    command.mutable_input()->set_id(id);
    command.mutable_input()->set_type(commands::Input::SEND_KEY);
    *command.mutable_input()->mutable_key() = key;
    EXPECT_TRUE(handler.EvalCommand(&command));
    return command.output();
  };
  auto type = [&](const std::string& text) {
    commands::Output output;
    for (const char c : text) {
      commands::KeyEvent key;
      key.set_key_code(c);
      output = send(key);
    }
    return output;
  };
  auto shown = [](const commands::Output& output) {
    std::string out;
    for (const auto& segment : output.preedit().segment()) {
      out += segment.value();
    }
    return out;
  };
  auto enter = [&] {
    commands::KeyEvent key;
    key.set_special_key(commands::KeyEvent::ENTER);
    return send(key);
  };
  {
    commands::KeyEvent on;
    on.set_special_key(commands::KeyEvent::ON);
    send(on);
  }
  EXPECT_EQ(config::ConfigHandler::DefaultConfig().zen_config()
                .short_kana_chars(),
            2);

  // Converted when longer.
  set_chars(0);
  const std::string converted = shown(type("watashi"));
  EXPECT_NE(converted, "わたし");
  EXPECT_EQ(enter().result().value(), converted);
  set_chars(2);
  EXPECT_EQ(shown(type("watashi")), converted);
  enter();

  // As long as the setting or shorter: in kana, committed as shown.
  set_chars(3);
  EXPECT_EQ(shown(type("wa")), "わ");
  EXPECT_EQ(shown(type("tashi")), "わたし");
  EXPECT_EQ(enter().result().value(), "わたし");
  // The romaji still being typed does not count.
  EXPECT_EQ(shown(type("watashin")), "わたしｎ");
  EXPECT_EQ(shown(type("o")), converted + "の");
  enter();
  // The list while typing and Space's list start with the kana; Space goes
  // on to the conversion.
  {
    const commands::Output output = type("watashi");
    EXPECT_EQ(shown(output), "わたし");
    ASSERT_GT(output.candidate_window().candidate_size(), 0);
    EXPECT_EQ(output.candidate_window().candidate(0).value(), "わたし");
  }
  {
    commands::KeyEvent key;
    key.set_special_key(commands::KeyEvent::SPACE);
    EXPECT_EQ(shown(send(key)), converted);
  }
  {
    commands::KeyEvent key;
    key.set_special_key(commands::KeyEvent::SPACE);
    key.add_modifier_keys(commands::KeyEvent::SHIFT);
    EXPECT_EQ(shown(send(key)), "わたし");
  }
  EXPECT_EQ(enter().result().value(), "わたし");
  set_chars(2);
}

TEST_F(SessionHandlerTest, AResizedBlockIsInKanaUntilTheKeysPause) {
  ScopedClockMock clock(absl::FromUnixSeconds(1000));
  SessionHandler handler(CreateMockDataEngine());
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));

  commands::Command request;
  request.mutable_input()->set_id(id);
  request.mutable_input()->set_type(commands::Input::SET_REQUEST);
  request.mutable_input()->mutable_request()->set_enable_live_conversion(true);
  ASSERT_TRUE(handler.EvalCommand(&request));
  {
    config::Config config = config::ConfigHandler::GetCopiedConfig();
    config.set_session_keymap(config::Config::CUSTOM);
    config.set_custom_keymap_table(
        "status\tkey\tcommand\n"
        "DirectInput\tON\tIMEOn\n"
        "Precomposition\tASCII\tInsertCharacter\n"
        "Composition\tASCII\tInsertCharacter\n"
        "Conversion\tASCII\tInsertCharacter\n"
        "Conversion\tRight\tSegmentFocusRight\n"
        "Conversion\tShift Left\tSegmentWidthShrink\n");
    commands::Command command;
    command.mutable_input()->set_type(commands::Input::SET_CONFIG);
    *command.mutable_input()->mutable_config() = config;
    ASSERT_TRUE(handler.EvalCommand(&command));
  }

  auto send_key = [&](const commands::KeyEvent& key) {
    commands::Command command;
    command.mutable_input()->set_id(id);
    command.mutable_input()->set_type(commands::Input::SEND_KEY);
    *command.mutable_input()->mutable_key() = key;
    EXPECT_TRUE(handler.EvalCommand(&command));
    return command.output();
  };
  auto special = [&](const commands::KeyEvent::SpecialKey special_key,
                     const bool shift = false) {
    commands::KeyEvent key;
    key.set_special_key(special_key);
    if (shift) key.add_modifier_keys(commands::KeyEvent::SHIFT);
    return send_key(key);
  };
  auto type = [&](const std::string& text) {
    for (const char c : text) {
      commands::KeyEvent key;
      key.set_key_code(c);
      send_key(key);
    }
  };
  auto refresh = [&] {
    commands::Command command;
    command.mutable_input()->set_id(id);
    command.mutable_input()->set_type(commands::Input::SEND_COMMAND);
    command.mutable_input()->mutable_command()->set_type(
        commands::SessionCommand::REFRESH_SUGGESTION);
    EXPECT_TRUE(handler.EvalCommand(&command));
    return command.output();
  };
  // Each segment shown, "=" where it is its reading.
  auto shown = [](const commands::Output& output) {
    std::string out;
    for (const commands::Preedit::Segment& segment :
         output.preedit().segment()) {
      if (!out.empty()) out += "|";
      out += segment.value() == segment.key() ? "=" : segment.value();
    }
    return out;
  };
  special(commands::KeyEvent::ON);
  type("watashinonamaeha");
  // All of it as one block, the last character after it.
  commands::Output output = special(commands::KeyEvent::LEFT, true);
  ASSERT_EQ(output.preedit().segment_size(), 2);
  EXPECT_EQ(shown(output), "=|=");
  EXPECT_EQ(output.redraw_after_ms(), 350);
  // Not yet: as it is.
  clock->Advance(absl::Milliseconds(150));
  output = refresh();
  EXPECT_EQ(shown(output), "=|=");
  EXPECT_EQ(output.redraw_after_ms(), 200);
  // Another resize: from it again.
  output = special(commands::KeyEvent::LEFT, true);
  EXPECT_EQ(shown(output), "=|=");
  EXPECT_EQ(output.redraw_after_ms(), 350);
  clock->Advance(absl::Milliseconds(350));
  output = refresh();
  EXPECT_FALSE(output.has_redraw_after_ms());
  const std::string converted = shown(output);
  EXPECT_NE(converted, "=|=");
  // Any other key: converted at once.
  special(commands::KeyEvent::LEFT, true);
  output = special(commands::KeyEvent::RIGHT);
  EXPECT_FALSE(output.has_redraw_after_ms());
  EXPECT_NE(shown(output).find_first_not_of("=|"), std::string::npos);

  // The time is the user's (zen_config.resize_kana_ms), read at each resize.
  auto set_kana_ms = [&](const int32_t ms) {
    config::Config config = config::ConfigHandler::GetCopiedConfig();
    config.mutable_zen_config()->set_resize_kana_ms(ms);
    commands::Command command;
    command.mutable_input()->set_type(commands::Input::SET_CONFIG);
    *command.mutable_input()->mutable_config() = config;
    ASSERT_TRUE(handler.EvalCommand(&command));
  };
  // (The focus is on the last but one of three blocks: it and the last are
  // in kana.)
  set_kana_ms(1000);
  output = special(commands::KeyEvent::LEFT, true);
  EXPECT_TRUE(shown(output).ends_with("|=|=")) << shown(output);
  EXPECT_EQ(output.redraw_after_ms(), 1000);
  clock->Advance(absl::Milliseconds(400));
  output = refresh();
  EXPECT_TRUE(shown(output).ends_with("|=|=")) << shown(output);
  EXPECT_EQ(output.redraw_after_ms(), 600);
  clock->Advance(absl::Milliseconds(600));
  output = refresh();
  EXPECT_FALSE(output.has_redraw_after_ms());
  EXPECT_FALSE(shown(output).ends_with("|=|=")) << shown(output);
  // 0: never in kana.
  set_kana_ms(0);
  output = special(commands::KeyEvent::LEFT, true);
  EXPECT_FALSE(output.has_redraw_after_ms());
  EXPECT_NE(shown(output).find_first_not_of("=|"), std::string::npos);
  set_kana_ms(350);

  config::Config config = config::ConfigHandler::GetCopiedConfig();
  config.set_session_keymap(config::Config::MSIME);
  config.clear_custom_keymap_table();
  commands::Command command;
  command.mutable_input()->set_type(commands::Input::SET_CONFIG);
  *command.mutable_input()->mutable_config() = config;
  EXPECT_TRUE(handler.EvalCommand(&command));
}

// Mozc Zen (docs/design_doc/voice_segments.md §9 5): a voice result comes in
// blocks, shown as recognized but where a user dictionary word is put on
// it; moving to the word's block, one Space gives the text as recognized.
// (No supplemental model here: Mozc's conversion keeps the spoken text too.)
TEST_F(SessionHandlerTest, OneSpaceOnAVoiceWordGivesWhatWasRecognized) {
  std::unique_ptr<Engine> engine = CreateMockDataEngine();
  {
    user_dictionary::UserDictionaryStorage storage;
    auto* entry = storage.add_dictionaries()->add_entries();
    entry->set_key("なまえ");
    entry->set_value("ナマエ");
    entry->set_pos(user_dictionary::UserDictionary::NOUN);
    engine->GetModulesForTesting().GetUserDictionary().Load(storage);
  }
  SessionHandler handler(std::move(engine));
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));
  {
    commands::Command command;
    command.mutable_input()->set_type(commands::Input::SET_CONFIG);
    config::Config config;
    config::ConfigHandler::GetDefaultConfig(&config);
    config.set_session_keymap(config::Config::MSIME);
    // Enter commits up to the block.
    config.mutable_zen_config()->set_enter_commits_to_block(true);
    *command.mutable_input()->mutable_config() = config;
    ASSERT_TRUE(handler.EvalCommand(&command));
  }
  {
    commands::Command command;
    command.mutable_input()->set_id(id);
    command.mutable_input()->set_type(commands::Input::SET_REQUEST);
    command.mutable_input()->mutable_request()->set_enable_live_conversion(
        true);
    ASSERT_TRUE(handler.EvalCommand(&command));
  }
  auto send_key = [&](const commands::KeyEvent& key) {
    commands::Command command;
    command.mutable_input()->set_id(id);
    command.mutable_input()->set_type(commands::Input::SEND_KEY);
    *command.mutable_input()->mutable_key() = key;
    EXPECT_TRUE(handler.EvalCommand(&command));
    return command.output();
  };
  auto special = [&](commands::KeyEvent::SpecialKey key) {
    commands::KeyEvent event;
    event.set_special_key(key);
    return send_key(event);
  };
  auto shown = [](const commands::Output& output) {
    std::string out;
    for (const auto& segment : output.preedit().segment()) {
      if (!out.empty()) out += "|";
      out += segment.value();
    }
    return out;
  };
  special(commands::KeyEvent::ON);
  commands::Command spoken;
  spoken.mutable_input()->set_id(id);
  spoken.mutable_input()->set_type(commands::Input::SEND_COMMAND);
  spoken.mutable_input()->mutable_command()->set_type(
      commands::SessionCommand::INSERT_SPOKEN_TEXT);
  spoken.mutable_input()->mutable_command()->set_text("私の名前は");
  ASSERT_TRUE(handler.EvalCommand(&spoken));
  // As recognized, but the word.
  std::string all;
  for (const auto& segment : spoken.output().preedit().segment()) {
    all += segment.value();
  }
  EXPECT_EQ(all, "私のナマエは");
  // Left: moving between the blocks, from the last.
  EXPECT_EQ(shown(special(commands::KeyEvent::LEFT)), "私の|ナマエ|は");
  special(commands::KeyEvent::LEFT);
  // One Space: what was recognized.
  EXPECT_EQ(shown(special(commands::KeyEvent::SPACE)), "私の|名前|は");
  // Enter commits up to the block, as shown.
  const commands::Output committed = special(commands::KeyEvent::ENTER);
  EXPECT_EQ(committed.result().value(), "私の名前");
  EXPECT_EQ(special(commands::KeyEvent::ENTER).result().value(), "は");
}


// Mozc Zen: after Enter commits up to a block (enter_commits_to_block), the
// rest stays shown whatever the frontend does next. The Windows TIP sends
// TEST_SEND_KEY before every SEND_KEY and a REFRESH_SUGGESTION on a timer. (The partial commit left the
// converter in the suggestion state with no segments, so TEST_SEND_KEY of
// the next key crashed the server: the rest vanished in the Windows editors
// that send it.)
TEST_F(SessionHandlerTest, TheRestStaysAfterEnterOnABlockWhateverFollows) {
  struct Next {
    const char* name;
    commands::KeyEvent::SpecialKey special;
    bool refresh_first;
  };
  const Next kNexts[] = {
      {"left", commands::KeyEvent::LEFT, false},
      {"left after refresh", commands::KeyEvent::LEFT, true},
      {"right after refresh", commands::KeyEvent::RIGHT, true},
      {"backspace after refresh", commands::KeyEvent::BACKSPACE, true},
  };
  for (const Next& next : kNexts) {
    SCOPED_TRACE(next.name);
    SessionHandler handler(CreateMockDataEngine());
    uint64_t id = 0;
    ASSERT_TRUE(CreateSession(handler, &id));
    {
      commands::Command command;
      command.mutable_input()->set_type(commands::Input::SET_CONFIG);
      config::Config config;
      config::ConfigHandler::GetDefaultConfig(&config);
      config.set_session_keymap(config::Config::MSIME);
      config.mutable_zen_config()->set_enter_commits_to_block(true);
      *command.mutable_input()->mutable_config() = config;
      ASSERT_TRUE(handler.EvalCommand(&command));
    }
    {
      commands::Command command;
      command.mutable_input()->set_id(id);
      command.mutable_input()->set_type(commands::Input::SET_REQUEST);
      command.mutable_input()->mutable_request()->set_enable_live_conversion(
          true);
      ASSERT_TRUE(handler.EvalCommand(&command));
    }
    auto eval = [&](commands::Input::CommandType type) {
      commands::Command command;
      command.mutable_input()->set_id(id);
      command.mutable_input()->set_type(type);
      return command;
    };
    // Like the Windows TIP: TEST_SEND_KEY, then SEND_KEY.
    auto key = [&](commands::KeyEvent::SpecialKey special) {
      commands::Command test = eval(commands::Input::TEST_SEND_KEY);
      test.mutable_input()->mutable_key()->set_special_key(special);
      EXPECT_TRUE(handler.EvalCommand(&test));
      commands::Command command = eval(commands::Input::SEND_KEY);
      command.mutable_input()->mutable_key()->set_special_key(special);
      EXPECT_TRUE(handler.EvalCommand(&command));
      return command.output();
    };
    auto shown = [](const commands::Output& output) {
      std::string out;
      for (const auto& segment : output.preedit().segment()) {
        out += segment.value();
      }
      return out;
    };
    key(commands::KeyEvent::ON);
    commands::Command spoken = eval(commands::Input::SEND_COMMAND);
    spoken.mutable_input()->mutable_command()->set_type(
        commands::SessionCommand::INSERT_SPOKEN_TEXT);
    spoken.mutable_input()->mutable_command()->set_text("私の名前は");
    ASSERT_TRUE(handler.EvalCommand(&spoken));
    key(commands::KeyEvent::LEFT);
    key(commands::KeyEvent::LEFT);
    const commands::Output committed = key(commands::KeyEvent::ENTER);
    EXPECT_EQ(committed.result().value(), "私の");
    EXPECT_EQ(shown(committed), "名前は");
    if (next.refresh_first) {
      commands::Command refresh = eval(commands::Input::SEND_COMMAND);
      refresh.mutable_input()->mutable_command()->set_type(
          commands::SessionCommand::REFRESH_SUGGESTION);
      ASSERT_TRUE(handler.EvalCommand(&refresh));
      EXPECT_FALSE(refresh.output().has_result());
      EXPECT_EQ(shown(refresh.output()), "名前は");
    }
    const commands::Output after = key(next.special);
    EXPECT_FALSE(after.has_result());
    EXPECT_TRUE(after.consumed());
    if (next.special != commands::KeyEvent::BACKSPACE) {
      EXPECT_EQ(shown(after), "名前は");
    } else {
      EXPECT_EQ(after.preedit().segment_size(), 1);
    }
  }
}

// Mozc Zen: a sentence committed in blocks comes back in them. The user
// history predicts the whole sentence first the next time; its candidate
// is shown as the live conversion, and its segments (the blocks committed)
// are where Left moves between, not one block for all.
TEST_F(SessionHandlerTest, ASentenceLearnedFromBlocksComesBackInThem) {
  SessionHandler handler(CreateMockDataEngine());
  uint64_t id = 0;
  ASSERT_TRUE(CreateSession(handler, &id));
  {
    commands::Command command;
    command.mutable_input()->set_type(commands::Input::SET_CONFIG);
    config::Config config;
    config::ConfigHandler::GetDefaultConfig(&config);
    config.set_session_keymap(config::Config::MSIME);
    *command.mutable_input()->mutable_config() = config;
    ASSERT_TRUE(handler.EvalCommand(&command));
  }
  {
    commands::Command command;
    command.mutable_input()->set_id(id);
    command.mutable_input()->set_type(commands::Input::SET_REQUEST);
    command.mutable_input()->mutable_request()->set_enable_live_conversion(
        true);
    ASSERT_TRUE(handler.EvalCommand(&command));
  }
  commands::Context context;
  auto send_key = [&](const commands::KeyEvent& key) {
    commands::Command command;
    command.mutable_input()->set_id(id);
    command.mutable_input()->set_type(commands::Input::SEND_KEY);
    *command.mutable_input()->mutable_key() = key;
    *command.mutable_input()->mutable_context() = context;
    EXPECT_TRUE(handler.EvalCommand(&command));
    if (command.output().has_result()) {
      context.set_preceding_text(context.preceding_text() +
                                 command.output().result().value());
    }
    return command.output();
  };
  auto special = [&](commands::KeyEvent::SpecialKey key) {
    commands::KeyEvent event;
    event.set_special_key(key);
    return send_key(event);
  };
  // The segments shown, and their readings, which must be all of it.
  auto shown = [](const commands::Output& output) {
    std::string out;
    std::string keys;
    for (const auto& segment : output.preedit().segment()) {
      if (!out.empty()) out += "|";
      out += segment.value();
      keys += segment.key();
    }
    EXPECT_EQ(keys, "わたしのなまえ") << out;
    return out;
  };
  auto type = [&] {
    commands::Output output;
    for (const char c : std::string("watashinonamae")) {
      commands::KeyEvent event;
      event.set_key_code(c);
      output = send_key(event);
    }
    return output;
  };
  special(commands::KeyEvent::ON);
  ASSERT_EQ(shown(type()), "私の名前");
  ASSERT_EQ(shown(special(commands::KeyEvent::LEFT)), "私の|名前");
  EXPECT_EQ(special(commands::KeyEvent::ENTER).result().value(), "私の名前");

  // Again: the same, though the user history's sentence is shown now.
  EXPECT_EQ(shown(type()), "私の名前");
  EXPECT_EQ(shown(special(commands::KeyEvent::LEFT)), "私の|名前");
  EXPECT_EQ(special(commands::KeyEvent::ENTER).result().value(), "私の名前");
  // And after a plain Enter on the live conversion (no blocks moved
  // between): what it learns keeps them.
  EXPECT_EQ(shown(type()), "私の名前");
  EXPECT_EQ(special(commands::KeyEvent::ENTER).result().value(), "私の名前");
  EXPECT_EQ(shown(type()), "私の名前");
  EXPECT_EQ(shown(special(commands::KeyEvent::LEFT)), "私の|名前");
}

}  // namespace mozc
