Mozc Zen
========

**考えるのを邪魔しない日本語入力。**

https://github.com/user-attachments/assets/889da6c2-9dd8-495a-8f04-eb89a54e8e81

Mozc Zen は、Windows と Linux（fcitx5）向けの日本語入力システムです。
[Mozc](https://github.com/google/mozc) をもとに、ニューラルかな漢字変換と音声入力を組み合わせています。

打つそばから変換された文が表示され、Enter を押せば確定します。
言いやすいところは話し、難しい言葉は打ち、それを同じ一つの入力の中で混ぜられます。
長くなれば書き終えた文から自動で確定していきます。
「変換する」「確定する」という操作を意識せず、書くことだけに集中できる入力を目指しています。

Mozc Zen は非公式のフォークで、Google とは関係がありません。
もとの Mozc の README は [README.mozc.md](README.mozc.md) にあります。

特長
----

### 1. Space を押さない入力：ライブ変換

- かなを打つと、その場で漢字かな交じりの文に変換されて表示されます。
  Enter を押せば、表示されているとおりに確定します。
- **確信の持てないところは、かなのまま残します。**
  変換モデルが迷う箇所（「からだ」が「体」なのか「から だ」なのか、など）を無理に漢字にせず、どちらの意味でも誤りにならないかなで見せます。
  打ったそばから勝手な漢字に化けるという、ライブ変換によくある不満を抑えます。
- Space は「別の候補を見る」ためのキーになり、普段は押す必要がありません。

### 2. 文脈を読む、精度の高い変換

- 変換には、日本語の変換のために学習された言語モデル [zenz](https://huggingface.co/Miwa-Keita)（zenz-v3.2、GPT-2 系）を使います。
  [llama.cpp](https://github.com/ggml-org/llama.cpp) により、CPU だけで動きます。
- GPU や NPU でも変換できます（設定ツールの「AI」タブ）。
  - **GPU**（Vulkan、内蔵 GPU を含む。初期設定はオフ）：変換が速くなります（Ryzen 7 7840HS の Radeon 780M で、CPU の約 1.6 倍）。GPU が何枚かあれば、使う GPU を選べます。
  - **NPU**（Linux、AMD Ryzen の XDNA1／XDNA2。実験的、初期設定はオン）：変換を NPU に任せて CPU を空けます。ほかの処理で CPU が混んでいても、変換の速さが落ちません。
  - 使えないときは、自動で CPU で変換します。
- 入力中の文の前にある文章（アプリ側の文章や、直前に確定した文）を文脈として読むので、「高い精度／高い制度」「完了する／官僚する」のような取り違えに強くなっています。
- 公開の評価データ [AJIMEE-Bench](https://github.com/azooKey/AJIMEE-Bench)（200 問）では、文全体が一度で正しく変換された割合が、Mozc 単体の 52.5% に対して **85.5%** でした。
  評価データと学習データが一部重なっている可能性があり、実際の文章では差が縮まることもあります。
- Mozc の辞書とユーザー辞書は生かしたままです。
  登録した単語は、文脈に合う同じ読みの別の語があるとき（「はし」に「橋」を登録していても「箸でご飯を食べる」など）を除いて、変換に残ります。
- 打鍵ごとの変換はバックグラウンドで行い、長い文章でも書いている文だけを変換し直すので、入力が重くなりません。

### 3. 直しやすい：区切りとブロック

- Shift + ← → で区切りを動かすと、区切りの前のブロックがかなに戻り、普通の入力と同じように直せます。
  Backspace／Delete で消し、文字を打てば差し込み、Space で変換して候補を選べます。
  候補の一覧を出している間は、数字で候補を選べます。ほかの文字を打つと、見えている文をすべて確定して、その文字から次の入力が始まります。
- 区切りはブロックの先頭（長さ 0）にも置けるので、最初の一文字から打ち直せます。
- ← → で文節（ブロック）を移り、Enter で**今いるブロックまでだけを確定**します。残りは入力中のまま続けられます。
  入力した直後でも、← → で見ていた文節のまま移って、そこだけ候補を選び直せます。
  先頭で ← を押すと最後の文節へ、最後で → を押すと先頭の文節へ回ります（キーを押し続けているときは端で止まります）。
  ブロックに分けて確定した文は、もう一度打つと同じ文節に分かれます。
- キーは Mozc のキー設定のスタイルに従います（ATOK 風なら ← → で区切りを動かし、Shift + ← → で文節を移ります）。
- 右 Shift を押している間は読みを表示し、そのまま Enter でかなのまま確定できます。

### 4. 話して、打って、混ぜる：音声入力

- **Space を長押ししている間だけ**マイクが開き、話した言葉が入力の途中に入ります。
  打った部分と話した部分を、一つの文の中で自由に混ぜられます。
- 音声認識には [ReazonSpeech](https://huggingface.co/reazon-research/reazonspeech-k2-v2)（[sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx)）を使います。
  話した部分は認識したとおりに残し、打った部分だけを変換します。
- 息継ぎで区切って認識するので、長く話しても文の頭が抜けません。
  話している間も、聞き取れたところまでが表示されます。
- **クラウドを使わず、すべて手元で処理します。** 音声も文章も外へ送られることはなく、ネットワークがなくても使えます。

### 5. 書き続けられる：自動確定と続きの補完

- 入力が長くなると（初期設定では 40 文字を超えると）、書き終えた文から順に自動で確定し、確定した文は次の変換の文脈になります。
  Enter を押さずに、何段落でも書き続けられます。
  句読点のないまま長く続いたときも、入力の上限に達する前に文節の切れ目で確定します。
- 書いている文の続きを予測して表示し（「お世話になって」→「おります。」）、Tab を長押しすれば入ります。

### 6. その他

- ディストリビューションの Mozc と並べて入れられ、初めて起動したときに設定とユーザー辞書を写して引き継ぎます。
  それ以降は Mozc とは別々で、もとの Mozc の設定やユーザー辞書は書き換えません。
- Mozc Zen 固有の設定は、Mozc の設定ツールの二つのタブにあります。
  「Mozc Zen」タブには入力メソッドがすること（変換、編集と確定、キー、音声入力）を、「AI」タブには変換と音声認識のエンジンをどう動かすか（モデル、スレッド数、GPU、NPU）をまとめました。
  「AI」タブには、使っている変換モデル（zenz v3.2 Small／XSmall）と音声認識・息継ぎ検出のモデルの名前が出ます。使える GPU や対応する NPU が見つからないときは、その設定はオフの表示になって選べません（保存してある設定は変わらないので、GPU を付け直せばそのまま使えます）。
  どちらも再起動せずに反映されます。「AI」タブの変更は、［OK］または［適用］でエンジンを裏で読み込み直し、その間も入力を続けられます。
- 変換や音声認識のエンジンは、使う設定になっているときだけ読み込みます。「ニューラル変換を利用」や「音声認識を利用」をオフにすると、そのエンジンは閉じてメモリーを空けます。

パッケージ
----------

[Releases](https://github.com/firelzrd/mozc-zen/releases) に、Windows 用のインストーラーと Linux 用のパッケージがあります。

### Windows

`mozc-zen-X.Y.Z-x64.msi` 一つに、本体、変換モデル、音声認識のモデルがすべて入っています（約 250 MB）。

実行してインストールしたら、サインインし直してください（以前の版を入れていたときは、再起動を求められることがあります）。
入力方式の一覧に「Mozc Zen」が加わります。

動作環境：Windows 10 1809 以降または Windows 11 の x64 版、AVX2 対応の CPU。
GPU アクセラレーションには、Vulkan に対応した GPU とドライバーが要ります（NVIDIA、AMD、Intel の新しいもの）。NPU アクセラレーションは Windows では使えません。
インストーラーには署名がないので、初回は Windows SmartScreen の警告が出ることがあります。

### Linux

次のディストリビューション向けのパッケージがあります。

| ディストリビューション | 形式 |
|---|---|
| Ubuntu 22.04 / 24.04、Debian 12（と、Linux Mint や Zorin OS などその派生） | .deb |
| Fedora | .rpm |
| Arch Linux | .pkg.tar.zst と PKGBUILD |

パッケージは三つに分かれています。

| パッケージ | 内容 | 大きさ |
|---|---|---|
| `fcitx5-mozc-zen` | 本体。これだけでも、Mozc の変換でライブ変換などが使えます。GPU と NPU で変換するための部品も入っています。 | 約 33 MB |
| `mozc-zen-lm` | 変換モデル（zenz）。入れると変換の精度が大きく上がり、続きの補完が使えます。 | 約 86 MB |
| `mozc-zen-voice` | 音声認識のモデル。入れると音声入力が使えます。 | 約 119 MB |

`mozc-zen-lm` と `mozc-zen-voice` は推奨パッケージで、普通に入れれば一緒に入ります。
モデルのパッケージは中身が変わったときだけ更新されるので、本体の更新のたびにダウンロードし直す必要はありません。

入れたら fcitx5 を再起動し（ログインし直すか、デスクトップのセッションの端末で `fcitx5 -r -d`。ssh などの、セッションの外から起動すると、画面の情報がなく、設定ツールと辞書ツールが起動しません）、fcitx5-configtool で「Mozc Zen」を追加してください。

動作環境：x86-64（AVX2 対応の CPU）、fcitx5。
古い CPU や低電力の CPU では、設定ツールで変換モデルを軽い方（XSmall）にしてください。
GPU アクセラレーションには、Vulkan のローダー（Debian / Ubuntu では libvulkan1、Fedora では vulkan-loader、Arch Linux では vulkan-icd-loader）と GPU の Vulkan ドライバー（Mesa など）が必要です。
NPU アクセラレーションには、Linux 6.14 以降のカーネル（amdxdna ドライバー）と NPU のファームウェアが必要です。パッケージは、ログインしているユーザーが NPU を使えるように udev のルールを入れます。
どちらも、使えないときは自動で CPU で変換します。

使い方の詳細（キー操作、設定、ユーザーデータの場所など）は [packaging/README](packaging/README) にあります。
Windows でもキー操作と設定は同じで、設定ツールは入力モードの表示（タスクバーの「あ」など）を右クリックしたメニューから開けます。

ビルド
------

`packaging/build.sh deb|rpm|arch OUT_DIR` で、実行したシステム向けのパッケージを作れます。
対応ディストリビューションの新しいコンテナでは、`packaging/install_deps.sh` が必要なものを入れます。
ダウンロードするものは、`packaging/fetch.sh` で版とチェックサムを固定しています。

Windows 用のインストーラーは、`.github/workflows/windows.yml`（GitHub Actions）でビルドします。

`vX.Y.Z` のタグを push すると、`.github/workflows/release.yml` が Windows とすべてのディストリビューション向けにビルドし、リリースの下書きを作ります。
`scripts/release patch|minor|major|X.Y.Z` は、版の更新からリリースの公開までを一度に行います（`--dry-run` で内容だけ確認できます）。

ライセンス
----------

- Mozc Zen 自身の変更は、Mozc と同じ BSD-3-Clause です。
- fcitx5 のフロントエンド（`src/unix/fcitx5`）は LGPL-2.1-or-later です。
- Mozc の辞書データのライセンスは `src/data/dictionary_oss/README.txt` にあります。
- パッケージには、llama.cpp（MIT）、sherpa-onnx（Apache-2.0）と ONNX Runtime（MIT）およびその依存物を含みます。
- モデルのライセンスは、zenz-v3.2 が CC-BY-SA 4.0、ReazonSpeech k2 v2 が Apache-2.0、Silero VAD が MIT です。

詳しくは各パッケージの copyright ファイル（Windows 版はインストール先の licenses フォルダー）を見てください。

謝辞
----

Mozc Zen は、次のものの上に成り立っています。

- [Mozc](https://github.com/google/mozc)（Google）と、その fcitx5 フロントエンド（[fcitx/mozc](https://github.com/fcitx/mozc)）
- 変換モデル [zenz](https://huggingface.co/Miwa-Keita)（Miwa Keita さん、[azooKey](https://github.com/azooKey/azooKey) プロジェクト）
- 音声認識モデル [ReazonSpeech](https://huggingface.co/reazon-research/reazonspeech-k2-v2)（株式会社レアゾン・ホールディングス）
- [llama.cpp](https://github.com/ggml-org/llama.cpp)、[sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx)、[Silero VAD](https://github.com/snakers4/silero-vad)

「Google 日本語入力」は Google LLC の商標です。
