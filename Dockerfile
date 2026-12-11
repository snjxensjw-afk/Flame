FROM debian:trixie-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ cmake make libboost-dev libssl-dev libcurl4-openssl-dev \
    libpqxx-dev libpq-dev nlohmann-json3-dev pkg-config ca-certificates \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY CMakeLists.txt ./
COPY src-cpp ./src-cpp
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j2

FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    libboost-dev libpqxx-dev libssl-dev libcurl4-openssl-dev libpq-dev ca-certificates \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY --from=build /app/build/flame-api /usr/local/bin/flame-api
COPY migrations ./migrations\nCOPY web ./web
ENV PORT=3000
EXPOSE 3000
CMD ["flame-api"]
