FROM gcc:12 AS builder
WORKDIR /app
COPY common/ common/
COPY worker/ worker/
RUN g++ -O2 -std=c++17 -pthread -o app worker/main.cpp

FROM debian:bookworm-slim
WORKDIR /app
RUN apt-get update && apt-get install -y curl jq && rm -rf /var/lib/apt/lists/*
COPY --from=builder /app/app ./app
EXPOSE 9101
CMD ["./app"]