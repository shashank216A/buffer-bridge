FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    python3 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

COPY . .

RUN make build && make test

CMD ["./bin/buffer-bridge", "--producers", "4", "--consumers", "4", "--capacity", "16", "--items", "10000"]
