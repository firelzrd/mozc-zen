#ifndef UNIX_FCITX5_MOZC_CLIENT_INTERFACE_H_
#define UNIX_FCITX5_MOZC_CLIENT_INTERFACE_H_

#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"

namespace fcitx {

// This is a simplified version of mozc::ClientInterface, with only functions
// Needed by Fcitx.
class MozcClientInterface {
 public:
  virtual ~MozcClientInterface() = default;
  virtual bool EnsureConnection() = 0;
  bool SendCommand(const mozc::commands::SessionCommand& command,
                   mozc::commands::Output* output) {
    return SendCommandWithContext(
        command, mozc::commands::Context::default_instance(), output);
  }
  virtual bool SendKeyWithContext(const mozc::commands::KeyEvent& key,
                                  const mozc::commands::Context& context,
                                  mozc::commands::Output* output) = 0;
  virtual bool SendCommandWithContext(
      const mozc::commands::SessionCommand& command,
      const mozc::commands::Context& context,
      mozc::commands::Output* output) = 0;
  virtual bool IsDirectModeCommand(
      const mozc::commands::KeyEvent& key) const = 0;
  virtual bool GetConfig(mozc::config::Config* config) = 0;
  virtual void set_client_capability(
      const mozc::commands::Capability& capability) = 0;
  virtual bool SyncData() = 0;
  virtual bool LaunchTool(const std::string& mode, std::string_view arg) = 0;
  virtual bool LaunchToolWithProtoBuf(const mozc::commands::Output& output) = 0;
};

std::unique_ptr<MozcClientInterface> createClient();

// Registers a function called (on any thread) when a model running in the
// background has a newer result for the composition; the frontend should
// then send REFRESH_SUGGESTION. A no-op for clients without such a model.
void SetBackgroundUpdateCallback(std::function<void()> callback);

// Loads the user dictionary and the config (config1.db) again if their files
// changed (the dictionary tool and the settings dialog edit them, with no
// server to tell), and clears the learning history if the settings dialog
// asked for it (zen::ClearHistoryIfRequested); the checks are stats. Only
// those: a full RELOAD would also reload the learning history from disk. A
// no-op for the IPC client (the tools tell the server).
void ReloadUserDictionary();

// Loads the config (config1.db) again if the file changed (a stat): what
// ReloadUserDictionary() does for the config, when the settings dialog has
// just saved it. The engine follows the new config (zen_engine.h). A no-op
// for the IPC client (the dialog tells the server).
void ReloadConfigFile();

// Asks for a predicted continuation of the input (see
// ZenzSupplementalModel::RequestCompletion); `done` gets its reading and
// text on any thread, both empty when there is none. A no-op for clients
// without the model (`done` is not called).
void RequestCompletion(
    std::string left_context, std::string reading, std::string display,
    std::function<void(std::string reading, std::string value)> done);

}  // namespace fcitx
#endif
