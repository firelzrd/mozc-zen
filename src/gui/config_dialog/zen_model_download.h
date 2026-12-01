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
//     * Neither the name of the copyright holder nor the names of its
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


// Downloading a model file for Mozc Zen (the settings tool only, when the
// user asks), and running the model helper, which installs or removes it in
// the download directory with administrator rights.

#ifndef MOZC_GUI_CONFIG_DIALOG_ZEN_MODEL_DOWNLOAD_H_
#define MOZC_GUI_CONFIG_DIALOG_ZEN_MODEL_DOWNLOAD_H_

#include <QCryptographicHash>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTemporaryFile>
#include <QUrl>
#include <memory>

#include "zen/zen_model_install.h"

namespace mozc {
namespace gui {

// Downloads a model into a temporary file, checking its size and SHA-256 on
// the way. The file is removed on failure or cancellation, and with this
// object.
class ZenModelDownload : public QObject {
  Q_OBJECT

 public:
  enum Result {
    kOk,
    kCancelled,
    kNetworkError,
    // Not the expected file (size or SHA-256).
    kVerificationFailed,
    kFileError,
  };

  explicit ZenModelDownload(const zen::ZenModelFile& model,
                            QObject* parent = nullptr);
  ~ZenModelDownload() override;

  // The model's URL, or $MOZC_ZEN_MODEL_URL (tests; the file is checked
  // against the model all the same).
  static QUrl Url(const zen::ZenModelFile& model);

  // Starts downloading `url` into a new file in `dir` (created if needed).
  void Start(const QUrl& url, const QString& dir);
  void Cancel();

  // After finished(kOk): the downloaded file.
  QString path() const;
  // After a failure: what went wrong, for the message.
  QString error() const { return error_; }

 signals:
  // Bytes received so far, of the model's size.
  void progress(qint64 received, qint64 total);
  void finished(int result);

 private:
  void OnReadyRead();
  void OnFinished();
  void Finish(Result result, const QString& error);

  const zen::ZenModelFile model_;
  QNetworkAccessManager manager_;
  QPointer<QNetworkReply> reply_;
  std::unique_ptr<QTemporaryFile> file_;
  QCryptographicHash sha_{QCryptographicHash::Sha256};
  qint64 received_ = 0;
  bool done_ = false;
  bool cancelled_ = false;
  bool too_large_ = false;
  QString error_;
};

// A temporary directory for downloads: <the user's cache>/mozc-zen.
QString ZenModelDownloadDir();

// The model helper's outcomes besides its own exit codes
// (zen::ModelHelperResult).
inline constexpr int kZenModelHelperRefused = -1;  // authorization refused
inline constexpr int kZenModelHelperNotRun = -2;   // could not start

// Runs mozc_zen_model_helper (next to this program) with `args` and
// administrator rights: on Linux through pkexec, on Windows through UAC.
// Keeps the event loop running while it waits. With
// $MOZC_ZEN_MODEL_HELPER_NO_ELEVATION=1 (tests) it runs the helper
// ($MOZC_ZEN_MODEL_HELPER, if set) as this user instead. Returns the
// helper's exit code or one of the above.
int RunZenModelHelper(const QStringList& args);

}  // namespace gui
}  // namespace mozc

#endif  // MOZC_GUI_CONFIG_DIALOG_ZEN_MODEL_DOWNLOAD_H_
