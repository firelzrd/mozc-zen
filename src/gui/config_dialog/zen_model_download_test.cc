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

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>

#include "base/file/temp_dir.h"
#include "base/file_util.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "zen/zen_model_install.h"
#include "zen/zen_settings.h"

namespace mozc {
namespace gui {
namespace {

QCoreApplication* App() {
  static int argc = 1;
  static char name[] = "zen_model_download_test";
  static char* argv[] = {name, nullptr};
  static QCoreApplication* app = new QCoreApplication(argc, argv);
  return app;
}

// An HTTP server on the loopback serving `body` to every request (with
// `status`), or only its first half, then nothing (`stall`).
class TestServer {
 public:
  explicit TestServer(QByteArray body, int status = 200, bool stall = false)
      : body_(std::move(body)), status_(status), stall_(stall) {
    App();
    EXPECT_TRUE(server_.listen(QHostAddress::LocalHost));
    QObject::connect(&server_, &QTcpServer::newConnection, [this] {
      while (QTcpSocket* socket = server_.nextPendingConnection()) {
        QObject::connect(socket, &QTcpSocket::readyRead, socket,
                         [this, socket] { Respond(socket); });
      }
    });
  }
  QUrl url() const {
    return QUrl(QStringLiteral("http://127.0.0.1:%1/model.gguf")
                    .arg(server_.serverPort()));
  }

 private:
  void Respond(QTcpSocket* socket) {
    request_ += socket->readAll();
    if (!request_.contains("\r\n\r\n")) return;
    request_.clear();
    socket->write(QStringLiteral("HTTP/1.1 %1 X\r\nContent-Length: %2\r\n"
                                 "Connection: close\r\n\r\n")
                      .arg(status_)
                      .arg(body_.size())
                      .toUtf8());
    if (stall_) {
      socket->write(body_.left(body_.size() / 2));
      return;
    }
    socket->write(body_);
    socket->disconnectFromHost();
  }

  QTcpServer server_;
  QByteArray request_;
  const QByteArray body_;
  const int status_;
  const bool stall_;
};

// Runs the download to its end (or `timeout_ms`); `on_progress` is called
// on each progress.
int Download(ZenModelDownload& download, const QUrl& url, const QString& dir,
             std::function<void()> on_progress = nullptr,
             int timeout_ms = 30000) {
  int result = -1;
  QEventLoop loop;
  QObject::connect(&download, &ZenModelDownload::finished,
                   [&](int r) {
                     result = r;
                     loop.quit();
                   });
  if (on_progress) {
    QObject::connect(&download, &ZenModelDownload::progress,
                     [&](qint64 received, qint64) {
                       if (received > 0) on_progress();
                     });
  }
  QTimer::singleShot(timeout_ms, &loop, &QEventLoop::quit);
  download.Start(url, dir);
  loop.exec();
  return result;
}

class ZenModelDownloadTest : public ::testing::Test {
 protected:
  ZenModelDownloadTest()
      : body_(3000 * 7, 'm'),
        sha_(QCryptographicHash::hash(body_, QCryptographicHash::Sha256)
                 .toHex()
                 .toStdString()),
        model_{"zenz-test.gguf", "", static_cast<uint64_t>(body_.size()),
               sha_.c_str()},
        dir_(QString::fromStdString(temp_.path()) + "/cache") {
    App();
  }
  // The files in the download's temporary directory.
  QStringList Files() const {
    return QDir(dir_).entryList(QDir::Files | QDir::Hidden);
  }

  TempDirectory temp_ = testing::MakeTempDirectoryOrDie();
  const QByteArray body_;
  const std::string sha_;
  const zen::ZenModelFile model_;
  const QString dir_;
};

TEST_F(ZenModelDownloadTest, DownloadsAndVerifies) {
  TestServer server(body_);
  auto download = std::make_unique<ZenModelDownload>(model_);
  ASSERT_EQ(Download(*download, server.url(), dir_), ZenModelDownload::kOk)
      << download->error().toStdString();
  QFile file(download->path());
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  EXPECT_EQ(file.readAll(), body_);
  EXPECT_EQ(Files().size(), 1);
  // The temporary file goes with the download.
  download.reset();
  EXPECT_TRUE(Files().isEmpty());
}

TEST_F(ZenModelDownloadTest, RejectsAnotherFile) {
  QByteArray other = body_;
  other[100] = 'x';
  TestServer server(other);
  ZenModelDownload download(model_);
  EXPECT_EQ(Download(download, server.url(), dir_),
            ZenModelDownload::kVerificationFailed);
  EXPECT_TRUE(download.path().isEmpty());
  EXPECT_TRUE(Files().isEmpty());
}

TEST_F(ZenModelDownloadTest, RejectsALargerFile) {
  TestServer server(body_ + "more");
  ZenModelDownload download(model_);
  EXPECT_EQ(Download(download, server.url(), dir_),
            ZenModelDownload::kVerificationFailed);
  EXPECT_TRUE(Files().isEmpty());
}

TEST_F(ZenModelDownloadTest, HttpErrors) {
  TestServer server(body_, 404);
  ZenModelDownload download(model_);
  EXPECT_EQ(Download(download, server.url(), dir_),
            ZenModelDownload::kNetworkError);
  EXPECT_TRUE(Files().isEmpty());
}

TEST_F(ZenModelDownloadTest, CancelLeavesNothing) {
  TestServer server(body_, 200, /*stall=*/true);
  ZenModelDownload download(model_);
  bool cancelled = false;
  EXPECT_EQ(Download(download, server.url(), dir_,
                     [&] {
                       if (cancelled) return;
                       cancelled = true;
                       download.Cancel();
                     }),
            ZenModelDownload::kCancelled);
  EXPECT_TRUE(download.path().isEmpty());
  EXPECT_TRUE(Files().isEmpty());
}

void SetEnv(const char* name, const std::string& value) {
  if (value.empty()) {
    qunsetenv(name);
  } else {
    qputenv(name, QByteArray::fromStdString(value));
  }
}

// The model helper, unprivileged, on a temporary download directory.
class ZenModelHelperTest : public ::testing::Test {
 protected:
  void SetUp() override {
    App();
    SetEnv("MOZC_ZEN_MODEL_HELPER_NO_ELEVATION", "1");
    SetEnv("MOZC_ZEN_MODEL_HELPER", testing::GetSourcePath({
#ifdef _WIN32
                                        "zen", "mozc_zen_model_helper.exe"
#else   // _WIN32
                                        "zen", "mozc_zen_model_helper"
#endif  // _WIN32
                                    }));
    SetEnv("MOZC_ZEN_DOWNLOAD_DIR", downloads_);
  }
  void TearDown() override {
    SetEnv("MOZC_ZEN_MODEL_HELPER_NO_ELEVATION", "");
    SetEnv("MOZC_ZEN_MODEL_HELPER", "");
    SetEnv("MOZC_ZEN_DOWNLOAD_DIR", "");
  }

  TempDirectory temp_ = testing::MakeTempDirectoryOrDie();
  const std::string downloads_ = FileUtil::JoinPath(temp_.path(), "downloads");
  const std::string medium_ =
      FileUtil::JoinPath(downloads_, zen::kZenzMediumModel.name);
};

TEST_F(ZenModelHelperTest, RunsTheHelper) {
  if (zen::ModelHelperIsPrivileged()) {
    GTEST_SKIP() << "with administrator rights, the helper ignores "
                    "MOZC_ZEN_DOWNLOAD_DIR";
  }
  EXPECT_EQ(RunZenModelHelper({"nothing"}), zen::kModelHelperUsage);
  // Not the Medium model: rejected, nothing installed.
  const std::string fake = FileUtil::JoinPath(temp_.path(), "fake.gguf");
  ASSERT_TRUE(FileUtil::SetContents(fake, "not a model").ok());
  EXPECT_EQ(RunZenModelHelper({"install", QString::fromStdString(fake)}),
            zen::kModelHelperVerificationFailed);
  EXPECT_EQ(zen::FindZenDataFile(zen::kZenzMediumModel.name).find(downloads_),
            std::string::npos);
  // Removed (e.g. put there by hand).
  ASSERT_TRUE(FileUtil::SetContents(medium_, "model").ok());
  EXPECT_EQ(zen::FindZenDataFile(zen::kZenzMediumModel.name), medium_);
  EXPECT_EQ(RunZenModelHelper({"remove"}), zen::kModelHelperOk);
  EXPECT_FALSE(FileUtil::FileExists(medium_).ok());
  EXPECT_FALSE(FileUtil::DirectoryExists(downloads_).ok());
}

TEST_F(ZenModelHelperTest, WithoutTheHelper) {
  SetEnv("MOZC_ZEN_MODEL_HELPER", FileUtil::JoinPath(temp_.path(), "none"));
  EXPECT_EQ(RunZenModelHelper({"remove"}), kZenModelHelperNotRun);
}

// The whole download of the Medium model, from $MOZC_ZEN_TEST_MEDIUM_URL
// (e.g. a local copy served over HTTP; the test is skipped without it):
// downloaded, checked, installed by the helper, found, removed.
TEST_F(ZenModelHelperTest, DownloadsAndInstallsTheMediumModel) {
  const char* url = std::getenv("MOZC_ZEN_TEST_MEDIUM_URL");
  if (url == nullptr || zen::ModelHelperIsPrivileged()) {
    GTEST_SKIP() << "needs MOZC_ZEN_TEST_MEDIUM_URL, unprivileged";
  }
  ZenModelDownload download(zen::kZenzMediumModel);
  ASSERT_EQ(Download(download, QUrl(QString::fromUtf8(url)),
                     QString::fromStdString(temp_.path()) + "/cache",
                     nullptr, 600000),
            ZenModelDownload::kOk)
      << download.error().toStdString();
  EXPECT_EQ(RunZenModelHelper({"install", download.path()}),
            zen::kModelHelperOk);
  EXPECT_EQ(zen::FindZenDataFile(zen::kZenzMediumModel.name), medium_);
  EXPECT_EQ(RunZenModelHelper({"remove"}), zen::kModelHelperOk);
  EXPECT_NE(zen::FindZenDataFile(zen::kZenzMediumModel.name), medium_);
}

}  // namespace
}  // namespace gui
}  // namespace mozc
