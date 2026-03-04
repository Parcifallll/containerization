FROM gcc:12 AS builder
WORKDIR /app
COPY common/ common/
COPY worker/ worker/
RUN g++ -O2 -std=c++17 -pthread -o app worker/main.cpp

FROM debian:bookworm-slim
WORKDIR /app
COPY --from=builder /app/app ./app
EXPOSE 9101
CMD ["./app"]