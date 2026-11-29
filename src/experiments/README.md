# Experiments for Mozc Zen

Throwaway experiments behind the design of Mozc Zen (live segmented
conversion, neural re-ranking with zenz, confidence gating, push-to-talk voice
input). Not part of the product build.

Large files are kept outside the repository in `$MOZC_LIVE_EXP`
(default `~/.cache/mozc-live-exp`): models, data, a patched llama.cpp, the
built zenz tools and results.

## Setup

```sh
cd src
# Mozc-side tools (visibility is relaxed only for these experiments).
bazelisk build --config oss_linux -c opt --check_visibility=false \
  //experiments/live:live_exp_main //experiments/live:mozc_eval_main \
  //data_manager/oss:mozc.data
experiments/zenz/setup.sh     # patched llama.cpp, zenz tools, zenz models
experiments/eval/fetch_data.sh  # AJIMEE-Bench (CC-BY-SA 3.0)
experiments/asr/setup.sh      # ReazonSpeech k2 + JSUT shard (optional)
```

If ccache or icecc is on `PATH`, add
`--repo_env=CC=/usr/bin/gcc --repo_env=CXX=/usr/bin/g++` to the bazel command.

## Contents

| Path | What |
|---|---|
| `live/live_exp_main.cc` | Mozc ImmutableConverter: per-keystroke latency (`--mode=a`), fixed-segment reconversion (`b`, `r`), whole-sentence N-best (`n`), candidates as TSV (`tsv`), bunsetsu spans (`seg`) |
| `live/mozc_eval_main.cc` | Full Mozc engine (with rewriters), left context via ReconstructHistory |
| `live/short_inputs.tsv` | Short-input expectation set (kana / kanji / either) |
| `zenz/zenz_exp.cc` | zenz greedy generation and N-candidate rescoring |
| `zenz/zenz_beam.cc` | zenz beam search with left / right context (`ZENZ_V2=1` for v2.5 prompts) |
| `zenz/llama_zenz.patch` | Lets llama.cpp load zenz (pre-tokenizer `gpt2-small-japanese-char`) |
| `zenz/inputs/` | Hand-made query sets used in the design discussion |
| `eval/run_eval.py` | AJIMEE-Bench: acc@1, top-5, MinCER for Mozc and zenz models |
| `eval/short_eval.py` | Confidence gating on short inputs (θ sweep; `MODE=top1|mass`) |
| `eval/span_gate.py` | Per-span gating (`demo`, `ajimee`) |
| `asr/` | ReazonSpeech latency/CER, pseudo-streaming cost, pause splitting, padding |
| `ptt/keytrace.sh` | Records the key events fcitx5 delivers (Space press/release/repeat) |

## Prompt formats (zenz)

- v3 / v3.2: `<left>` `<right>` `<katakana><output></s>`
  (empty parts omitted; v3.2 only for right context).
- v2.5: `<katakana><left><output></s>`.
