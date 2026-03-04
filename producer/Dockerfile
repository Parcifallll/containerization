FROM gcc:12 AS builder
WORKDIR /app
COPY common/ common/
COPY producer/ producer/
RUN g++ -O2 -std=c++17 -pthread -o app producer/main.cpp

FROM debian:bookworm-slim
WORKDIR /app
COPY --from=builder /app/app ./app
CMD ["./app"]