# The image regenerate.sh rebuilds XRT's driver shim in: the Mozc Zen
# builder (Ubuntu 22.04, its g++ 11) with the Boost and libdrm headers (pinned).
FROM mozc-zen-builder:ubuntu22.04
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends libboost-dev=1.74.0.3ubuntu7 libdrm-dev=2.4.113-2~ubuntu0.22.04.1 && rm -rf /var/lib/apt/lists/*
