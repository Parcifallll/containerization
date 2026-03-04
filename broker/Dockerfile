FROM gcc:12 AS builder
WORKDIR /app
COPY common/ common/
COPY broker/ broker/
RUN g++ -O2 -std=c++17 -pthread -o app broker/main.cpp

FROM debian:bookworm-slim
WORKDIR /app
RUN apt-get update && apt-get install -y netcat-openbsd && rm -rf /var/lib/apt/lists/*
COPY --from=builder /app/app ./app
EXPOSE 5672 9100
CMD ["./app"]