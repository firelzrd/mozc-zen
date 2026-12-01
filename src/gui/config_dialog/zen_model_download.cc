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



#include "gui/config_dialog/zen_model_download.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QNetworkRequest>
#include <QProcess>
#include <QStandardPaths>
#include <QTimer>
#include <QWindow>
#include <memory>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>

#include <string>

#pragma comment(lib, "shell32.lib")
#endif  // _WIN32

namespace mozc {
namespace gui {

ZenModelDownload::ZenModelDownload(const zen::ZenModelFile& model,
                                   QObject* parent)
    : QObject(parent), model_(model) {}

ZenModelDownload::~ZenModelDownload() {
  if (reply_) {
    reply_->disconnect(this);
    reply_->abort();
  }
  // file_ (a QTemporaryFile) removes the file.
}

QUrl ZenModelDownload::Url(const zen::ZenModelFile& model) {
  const QString url = qEnvironmentVariable("MOZC_ZEN_MODEL_URL");
  return QUrl(url.isEmpty() ? QString::fromUtf8(model.url) : url);
}

void ZenModelDownload::Start(const QUrl& url, const QString& dir) {
  QDir().mkpath(dir);
  // Leftovers of downloads that did not end (the program was killed).
  const QString pattern = QString::fromUtf8(model_.name) + ".*.part";
  for (const QFileInfo& old :
       QDir(dir).entryInfoList({pattern}, QDir::Files | QDir::Hidden)) {
    if (old.lastModified().secsTo(QDateTime::currentDateTime()) > 3600) {
      QFile::remove(old.filePath());
    }
  }
  file_ = std::make_unique<QTemporaryFile>(
      dir + "/" + QString::fromUtf8(model_.name) + ".XXXXXX.part");
  if (!file_->open()) {
    Finish(kFileError, file_->errorString());
    return;
  }
  QNetworkRequest request(url);
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::NoLessSafeRedirectPolicy);
  request.setHeader(QNetworkRequest::UserAgentHeader, "Mozc Zen");
  // Gives up after a minute without data.
  request.setTransferTimeout(60000);
  reply_ = manager_.get(request);
  connect(reply_, &QNetworkReply::readyRead, this,
          &ZenModelDownload::OnReadyRead);
  connect(reply_, &QNetworkReply::finished, this,
          &ZenModelDownload::OnFinished);
}

void ZenModelDownload::Cancel() {
  if (done_) return;
  cancelled_ = true;
  if (reply_) {
    reply_->abort();  // finished: OnFinished
  } else {
    Finish(kCancelled, QString());
  }
}

QString ZenModelDownload::path() const {
  return done_ && file_ ? file_->fileName() : QString();
}

void ZenModelDownload::OnReadyRead() {
  const QByteArray data = reply_->readAll();
  if (done_ || cancelled_ || too_large_ || !error_.isEmpty()) return;
  received_ += data.size();
  if (static_cast<quint64>(received_) > model_.size) {
    too_large_ = true;
    reply_->abort();
    return;
  }
  sha_.addData(data);
  if (file_->write(data) != data.size()) {
    error_ = file_->errorString();
    reply_->abort();
    return;
  }
  emit progress(received_, static_cast<qint64>(model_.size));
}

void ZenModelDownload::OnFinished() {
  if (done_) return;
  QNetworkReply* reply = reply_;
  reply->deleteLater();
  const int status =
      reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  if (cancelled_) {
    Finish(kCancelled, QString());
  } else if (!error_.isEmpty()) {
    Finish(kFileError, error_);
  } else if (too_large_) {
    Finish(kVerificationFailed, QString());
  } else if (reply->error() != QNetworkReply::NoError) {
    Finish(kNetworkError, reply->errorString());
  } else if (status != 200) {
    Finish(kNetworkError, QStringLiteral("HTTP %1").arg(status));
  } else if (static_cast<quint64>(received_) != model_.size ||
             sha_.result().toHex() != QByteArray(model_.sha256)) {
    Finish(kVerificationFailed, QString());
  } else if (!file_->flush()) {
    Finish(kFileError, file_->errorString());
  } else {
    file_->close();
    Finish(kOk, QString());
  }
}

void ZenModelDownload::Finish(Result result, const QString& error) {
  done_ = true;
  error_ = error;
  if (result != kOk && file_) {
    file_->close();
    file_->remove();
    file_.reset();
  }
  // Never from within Start or Cancel: the caller may wait for it.
  QTimer::singleShot(0, this, [this, result] { emit finished(result); });
}

QString ZenModelDownloadDir() {
  return QStandardPaths::writableLocation(
             QStandardPaths::GenericCacheLocation) +
         "/mozc-zen";
}

namespace {

#ifdef _WIN32
// Through UAC ("runas"); the event loop runs while it waits.
int RunElevated(const QString& helper, const QStringList& args) {
  QString parameters;
  for (const QString& arg : args) {
    if (!parameters.isEmpty()) parameters += ' ';
    parameters += '"' + arg + '"';
  }
  const std::wstring file = QDir::toNativeSeparators(helper).toStdWString();
  const std::wstring params = parameters.toStdWString();
  SHELLEXECUTEINFOW info = {};
  info.cbSize = sizeof(info);
  info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
  if (QWindow* window = QGuiApplication::focusWindow()) {
    info.hwnd = reinterpret_cast<HWND>(window->winId());
  }
  info.lpVerb = L"runas";
  info.lpFile = file.c_str();
  info.lpParameters = params.c_str();
  info.nShow = SW_HIDE;
  if (!::ShellExecuteExW(&info)) {
    return ::GetLastError() == ERROR_CANCELLED ? kZenModelHelperRefused
                                               : kZenModelHelperNotRun;
  }
  if (info.hProcess == nullptr) return kZenModelHelperNotRun;
  while (::WaitForSingleObject(info.hProcess, 50) == WAIT_TIMEOUT) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }
  DWORD code = static_cast<DWORD>(kZenModelHelperNotRun);
  ::GetExitCodeProcess(info.hProcess, &code);
  ::CloseHandle(info.hProcess);
  return static_cast<int>(code);
}
#endif  // _WIN32

}  // namespace

int RunZenModelHelper(const QStringList& args) {
  const bool elevate =
      qEnvironmentVariable("MOZC_ZEN_MODEL_HELPER_NO_ELEVATION") != "1";
  QString helper =
      QCoreApplication::applicationDirPath() + "/mozc_zen_model_helper";
#ifdef _WIN32
  helper += ".exe";
#endif  // _WIN32
  if (!elevate && qEnvironmentVariableIsSet("MOZC_ZEN_MODEL_HELPER")) {
    helper = qEnvironmentVariable("MOZC_ZEN_MODEL_HELPER");
  }
  if (!QFileInfo(helper).isFile()) return kZenModelHelperNotRun;
#ifdef _WIN32
  if (elevate) return RunElevated(helper, args);
#endif  // _WIN32
  QString program = helper;
  QStringList arguments = args;
#ifndef _WIN32
  if (elevate) {
    // pkexec asks for an administrator's password (polkit) and runs the
    // helper as root with a clean environment.
    program = QFileInfo::exists("/usr/bin/pkexec") ? "/usr/bin/pkexec"
                                                   : "pkexec";
    arguments.prepend(helper);
  }
#endif  // _WIN32
  QProcess process;
  process.setProcessChannelMode(QProcess::ForwardedChannels);
  QEventLoop loop;
  QObject::connect(&process, &QProcess::finished, &loop, &QEventLoop::quit);
  QObject::connect(&process, &QProcess::errorOccurred, &loop,
                   [&](QProcess::ProcessError error) {
                     if (error == QProcess::FailedToStart) loop.quit();
                   });
  process.start(program, arguments);
  if (process.state() != QProcess::NotRunning) loop.exec();
  if (process.error() == QProcess::FailedToStart ||
      process.exitStatus() != QProcess::NormalExit) {
    return kZenModelHelperNotRun;
  }
  const int code = process.exitCode();
#ifndef _WIN32
  // pkexec: not authorized or dismissed (126), or could not authorize (127).
  if (elevate && (code == 126 || code == 127)) return kZenModelHelperRefused;
#endif  // _WIN32
  return code;
}

}  // namespace gui
}  // namespace mozc
