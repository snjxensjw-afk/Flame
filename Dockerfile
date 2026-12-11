FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ cmake make libboost-system-dev libssl-dev libcurl4-openssl-dev \
    libpqxx-dev libpq-dev nlohmann-json3-dev pkg-config ca-certificates \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY CMakeLists.txt ./
COPY src-cpp ./src-cpp
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j2

FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    libboost-system1.74.0 libssl3 libcurl4 libpqxx-6.4 libpq5 ca-certificates \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY --from=build /app/build/flame-api /usr/local/bin/flame-api
COPY migrations ./migrations
ENV PORT=3000
EXPOSE 3000
CMD ["flame-api"]
