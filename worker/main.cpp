#include <iostream>
#include <cmath>
#include <vector>
#include <thread>
#include <chrono>
#include <atomic>
#include <sstream>
#include <cstring>
#include <cstdlib>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <netdb.h>
#include <cerrno>
#include <cstdio>
#include "../common/protocol.h"

std::atomic<uint64_t> tasks_processed{0};
std::atomic<uint64_t> compute_ms_total{0};

static uint32_t julia_iter(double zr, double zi, double cr, double ci, uint32_t max_iter) {
    uint32_t iter = 0;
    while (iter < max_iter && zr * zr + zi * zi <= 4.0) {
        double tr = zr * zr - zi * zi + cr;
        zi = 2.0 * zr * zi + ci;
        zr = tr;
        iter++;
    }
    return iter;
}

static void iter_to_rgb(uint32_t iter, uint32_t max_iter, uint8_t& r, uint8_t& g, uint8_t& b) {
    if (iter == max_iter) { r = 255; g = 255; b = 255; return; }
    double angle = (double)(iter % 64) / 64.0 * 6.28318;
    r = static_cast<uint8_t>((0.5 + 0.5 * std::sin(angle + 0.0)) * 200 + 55);
    g = static_cast<uint8_t>((0.5 + 0.5 * std::sin(angle + 2.094)) * 200 + 55);
    b = static_cast<uint8_t>((0.5 + 0.5 * std::sin(angle + 4.189)) * 200 + 55);
}

static std::vector<uint8_t> render_tile(const Task& t) {
    std::vector<uint8_t> pixels(t.tile_width * t.tile_height * 3);
    double dx = (t.x_max - t.x_min) / t.tile_width;
    double dy = (t.y_max - t.y_min) / t.tile_height;
    for (uint32_t py = 0; py < t.tile_height; py++) {
        for (uint32_t px = 0; px < t.tile_width; px++) {
            double zr = t.x_min + px * dx;
            double zi = t.y_min + py * dy;
            uint32_t iter = julia_iter(zr, zi, t.c_real, t.c_imag, t.max_iter);
            uint8_t r, g, b;
            iter_to_rgb(iter, t.max_iter, r, g, b);
            size_t idx = (py * t.tile_width + px) * 3;
            pixels[idx + 0] = r;
            pixels[idx + 1] = g;
            pixels[idx + 2] = b;
        }
    }
    return pixels;
}

int connect_to_broker(const char* host, int port) {
    for (int attempt = 0; attempt < 60; attempt++) {
        struct addrinfo hints{}, *res;
        hints.ai_family   = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        std::string port_str = std::to_string(port);
        int gai = getaddrinfo(host, port_str.c_str(), &hints, &res);
        if (gai != 0) {
            std::cerr << "[worker] getaddrinfo failed: " << gai_strerror(gai)
                      << " retry " << attempt+1 << "/60\n";
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (connect(fd, res->ai_addr, res->ai_addrlen) == 0) {
            freeaddrinfo(res);
            return fd;
        }
        std::cerr << "[worker] connect failed: " << strerror(errno)
                  << " retry " << attempt+1 << "/60\n";
        freeaddrinfo(res);
        close(fd);
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    return -1;
}

void metrics_server(int port) {
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(port);
    bind(srv, (sockaddr*)&addr, sizeof(addr));
    listen(srv, 8);
    while (true) {
        int cli = accept(srv, nullptr, nullptr);
        if (cli < 0) continue;
        char buf[512]; recv(cli, buf, sizeof(buf), 0);
        std::ostringstream body;
        body << "# TYPE worker_tasks_processed_total counter\n"
             << "worker_tasks_processed_total " << tasks_processed.load() << "\n"
             << "# TYPE worker_compute_ms_total counter\n"
             << "worker_compute_ms_total " << compute_ms_total.load() << "\n";
        std::string b = body.str();
        std::ostringstream resp;
        resp << "HTTP/1.1 200 OK\r\nContent-Type: text/plain; version=0.0.4\r\n"
             << "Content-Length: " << b.size() << "\r\n\r\n" << b;
        std::string r = resp.str();
        send(cli, r.c_str(), r.size(), MSG_NOSIGNAL);
        close(cli);
    }
}

int main() {
    int metrics_port = 9101;
    if (const char* v = getenv("WORKER_METRICS_PORT")) metrics_port = atoi(v);
    const char* broker_host = getenv("BROKER_HOST") ? getenv("BROKER_HOST") : "broker";
    int broker_port = 5672;
    if (const char* v = getenv("BROKER_PORT")) broker_port = atoi(v);

    std::thread(metrics_server, metrics_port).detach();

    int fd = connect_to_broker(broker_host, broker_port);
    if (fd < 0) { std::cerr << "[worker] failed to connect\n"; return 1; }


    char short_id[64];
    gethostname(short_id, sizeof(short_id));
    std::string wid = "worker-unknown";
    std::string cmd = std::string("curl -s --unix-socket /var/run/docker.sock http:/v1.41/containers/") + short_id + "/json | jq -r .Name | sed 's/^\\///'";
    FILE* pipe = popen(cmd.c_str(), "r");
    if (pipe) {
        char buffer[128];
        std::string result;
        while (fgets(buffer, sizeof(buffer), pipe) != nullptr) {
            result += buffer;
        }
        pclose(pipe);

        if (!result.empty() && result.back() == '\n') result.pop_back();
        if (!result.empty()) wid = result;
    }

    int idle_count = 0;

    while (true) {
        send_frame(fd, GET_TASK, nullptr, 0);

        FrameType type; uint32_t length;
        if (!recv_frame_header(fd, type, length)) { std::cerr << "[worker] connection lost\n"; break; }

        if (type == NO_TASK) {
            if (tasks_processed > 0 && ++idle_count > 300) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }
        idle_count = 0;

        if (type != DELIVER_TASK || length < TASK_SIZE) {
            if (length > 0) { std::vector<uint8_t> tmp(length); recv_all(fd, tmp.data(), length); }
            continue;
        }

        uint8_t buf[TASK_SIZE];
        if (!recv_all(fd, buf, TASK_SIZE)) break;
        Task t = deserialize_task(buf);

        auto t0 = std::chrono::high_resolution_clock::now();
        std::vector<uint8_t> pixels = render_tile(t);
        auto t1 = std::chrono::high_resolution_clock::now();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        compute_ms_total += ms;
        tasks_processed++;
        // push metrics to pushgateway after each tile
        {
            const char* pgw = getenv("PUSHGATEWAY_HOST") ? getenv("PUSHGATEWAY_HOST") : "pushgateway";
            int pgw_port = 9091;
            struct addrinfo hints2{}, *res2;
            hints2.ai_family = AF_INET;
            hints2.ai_socktype = SOCK_STREAM;
            if (getaddrinfo(pgw, "9091", &hints2, &res2) == 0) {
                int pfd = socket(res2->ai_family, res2->ai_socktype, res2->ai_protocol);
                if (connect(pfd, res2->ai_addr, res2->ai_addrlen) == 0) {
                    std::string body =
                        "# TYPE worker_tasks_processed_total counter\n"
                        "worker_tasks_processed_total{worker=\"" + wid + "\"} " +
                        std::to_string(tasks_processed.load()) + "\n" +
                        "# TYPE worker_compute_ms_total counter\n"
                        "worker_compute_ms_total{worker=\"" + wid + "\"} " +
                        std::to_string(compute_ms_total.load()) + "\n";
                    std::string req =
                        "POST /metrics/job/worker/instance/" + wid + " HTTP/1.1\r\n"
                        "Host: " + std::string(pgw) + "\r\n"
                        "Content-Type: text/plain\r\n"
                        "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
                    send(pfd, req.c_str(), req.size(), MSG_NOSIGNAL);
                    close(pfd);
                }
                freeaddrinfo(res2);
            }
        }

        ResultHeader rh;
        rh.task_id = t.task_id; rh.tile_x = t.tile_x; rh.tile_y = t.tile_y;
        rh.tile_width = t.tile_width; rh.tile_height = t.tile_height;

        size_t total = RESULT_HEADER_SIZE + pixels.size();
        std::vector<uint8_t> result_buf(total);
        serialize_result_header(result_buf.data(), rh);
        memcpy(result_buf.data() + RESULT_HEADER_SIZE, pixels.data(), pixels.size());
        send_frame(fd, SUBMIT_RESULT, result_buf.data(), total);

        FrameType ack_type; uint32_t ack_len;
        if (!recv_frame_header(fd, ack_type, ack_len)) break;
        if (ack_len > 0) { std::vector<uint8_t> tmp(ack_len); recv_all(fd, tmp.data(), ack_len); }
    }

    close(fd);
    return 0;
}