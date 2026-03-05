FROM gcc:12 AS builder
WORKDIR /app
RUN apt-get update && apt-get install -y libpng-dev
COPY common/ common/
COPY collector/ collector/
RUN g++ -O2 -std=c++17 -pthread -o app collector/main.cpp -lpng

FROM debian:bookworm-slim
WORKDIR /app
RUN apt-get update && apt-get install -y libpng16-16 curl jq && rm -rf /var/lib/apt/lists/*
COPY --from=builder /app/app ./app
EXPOSE 9102
CMD ["./app"]