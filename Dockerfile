FROM ubuntu:24.04 AS cpp-builder

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    ninja-build \
    git \
    ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY CMakeLists.txt .
COPY include ./include
COPY src ./src
COPY tests ./tests
COPY benchmarks ./benchmarks

RUN cmake -S . -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    && cmake --build /build --target order_book_tests lob_server \
    && ctest --test-dir /build --output-on-failure

FROM node:22-alpine AS ui-builder
WORKDIR /app/dashboard
COPY dashboard/package*.json ./
RUN npm ci
COPY dashboard .
RUN npm run build

FROM ubuntu:24.04 AS runtime
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    libstdc++6 \
    ca-certificates \
    python3 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY --from=cpp-builder /build/lob_server /usr/local/bin/lob_server
COPY --from=ui-builder /app/dashboard/dist /app/dashboard-dist
COPY bots ./bots

EXPOSE 8080
CMD ["lob_server", "--port", "8080", "--wal", "/tmp/lob_exchange.wal"]
