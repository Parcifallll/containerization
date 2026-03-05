#include <iostream>
#include <vector>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <cstdio>
#include <thread>
#include <chrono>
#include <atomic>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <netdb.h>
#include <cerrno>
#include <png.h>
#include <fstream>
#include <map>
#include "../common/protocol.h"

static int IMAGE_WIDTH  = 1920;
static int IMAGE_HEIGHT = 1080;
static int TILE_COLS    = 8;
static int TILE_ROWS    = 4;

std::atomic<uint64_t> tiles_collected{0};

int connect_to_broker(const char* host, int port) {
    for (int attempt = 0; attempt < 60; attempt++) {
        struct addrinfo hints{}, *res;
        hints.ai_family   = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        std::string port_str = std::to_string(port);
        int gai = getaddrinfo(host, port_str.c_str(), &hints, &res);
        if (gai != 0) {
            std::cerr << "[collector] getaddrinfo failed: " << gai_strerror(gai)
                      << " retry " << attempt+1 << "/60\n";
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (connect(fd, res->ai_addr, res->ai_addrlen) == 0) {
            freeaddrinfo(res);
            return fd;
        }
        std::cerr << "[collector] connect failed: " << strerror(errno)
                  << " retry " << attempt+1 << "/60\n";
        freeaddrinfo(res);
        close(fd);
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    return -1;
}

bool save_png(const char* path, const std::vector<uint8_t>& pixels, int width, int height) {
    FILE* fp = fopen(path, "wb");
    if (!fp) { perror("fopen"); return false; }
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop   info = png_create_info_struct(png);
    if (setjmp(png_jmpbuf(png))) { fclose(fp); return false; }
    png_init_io(png, fp);
    png_set_IHDR(png, info, width, height, 8, PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    for (int y = 0; y < height; y++) {
        const uint8_t* row = pixels.data() + y * width * 3;
        png_write_row(png, const_cast<uint8_t*>(row));
    }
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);
    fclose(fp);
    return true;
}

void metrics_server(int port, int total_tiles) {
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
        char buf[1024]; recv(cli, buf, sizeof(buf), 0);

        std::ostringstream body;
        body << "# HELP collector_tiles_collected_total Tiles collected\n";
        body << "# TYPE collector_tiles_collected_total gauge\n";
        body << "collector_tiles_collected_total " << tiles_collected.load() << "\n";
        body << "# HELP collector_tiles_total Total tiles expected\n";
        body << "# TYPE collector_tiles_total gauge\n";
        body << "collector_tiles_total " << total_tiles << "\n";

        std::string b = body.str();
        std::ostringstream resp;
        resp << "HTTP/1.1 200 OK\r\nContent-Type: text/plain; version=0.0.4\r\n";
        resp << "Content-Length: " << b.size() << "\r\n\r\n" << b;
        std::string r = resp.str();
        send(cli, r.c_str(), r.size(), MSG_NOSIGNAL);
        close(cli);
    }
}

int get_worker_count_from_docker() {
    FILE* pipe = popen("curl --unix-socket /var/run/docker.sock http://localhost/containers/json | jq '[.[] | select(.Names[0] | contains(\"fractal-worker\"))] | length'", "r");
    if (!pipe) {
        std::cerr << "[collector] Failed to run Docker count command\n";
        return 1;
    }

    char buffer[128];
    std::string result;
    while (fgets(buffer, sizeof(buffer), pipe) != nullptr) {
        result += buffer;
    }
    pclose(pipe);

    int count = 1;
    try {
        count = std::stoi(result);
        if (count < 1) count = 1;
    } catch (...) {
        std::cerr << "[collector] Failed to parse worker count: " << result << "\n";
    }
    std::cout << "[collector] Detected " << count << " worker containers via Docker API\n";
    return count;
}

void push_all_render_times(const std::map<int, double>& history) {
    const char* pgw = getenv("PUSHGATEWAY_HOST") ? getenv("PUSHGATEWAY_HOST") : "pushgateway";
    int pgw_port = 9091;
    struct addrinfo hints{}, *res;
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(pgw, "9091", &hints, &res) != 0) return;
    int pfd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (connect(pfd, res->ai_addr, res->ai_addrlen) != 0) { freeaddrinfo(res); return; }
    std::ostringstream body;
    body << "# TYPE fractal_render_duration_seconds gauge\n";
    for (const auto& entry : history) {
        body << "fractal_render_duration_seconds{workers=\"" << entry.first << "\"} " << entry.second << "\n";
    }
    std::string req =
        "POST /metrics/job/fractal_render HTTP/1.1\r\n"
        "Host: " + std::string(pgw) + "\r\n"
        "Content-Type: text/plain\r\n"
        "Content-Length: " + std::to_string(body.str().size()) + "\r\n\r\n" + body.str();
    send(pfd, req.c_str(), req.size(), MSG_NOSIGNAL);
    close(pfd);
    freeaddrinfo(res);
}

int main() {
    std::cout << std::unitbuf;

    const char* broker_host = getenv("BROKER_HOST") ? getenv("BROKER_HOST") : "broker";
    int broker_port = 5672;
    if (const char* v = getenv("BROKER_PORT")) broker_port = atoi(v);
    if (const char* v = getenv("IMAGE_WIDTH"))  IMAGE_WIDTH  = atoi(v);
    if (const char* v = getenv("IMAGE_HEIGHT")) IMAGE_HEIGHT = atoi(v);
    if (const char* v = getenv("TILE_COLS"))    TILE_COLS    = atoi(v);
    if (const char* v = getenv("TILE_ROWS"))    TILE_ROWS    = atoi(v);
    const char* output_path = getenv("OUTPUT_PATH") ? getenv("OUTPUT_PATH") : "/output/fractal.png";
    int metrics_port = 9102;
    if (const char* v = getenv("COLLECTOR_METRICS_PORT")) metrics_port = atoi(v);

    int total_tiles = TILE_COLS * TILE_ROWS;
    int tile_w = IMAGE_WIDTH  / TILE_COLS;
    int tile_h = IMAGE_HEIGHT / TILE_ROWS;

    std::vector<uint8_t> image(IMAGE_WIDTH * IMAGE_HEIGHT * 3, 0);

    std::thread(metrics_server, metrics_port, total_tiles).detach();

    int fd = connect_to_broker(broker_host, broker_port);
    if (fd < 0) { std::cerr << "[collector] failed to connect\n"; return 1; }

    auto start = std::chrono::steady_clock::now();
    int collected = 0;
    int idle_count = 0;
    while (collected < total_tiles) {
        send_frame(fd, GET_RESULT, nullptr, 0);

        FrameType type; uint32_t length;
        if (!recv_frame_header(fd, type, length)) { std::cerr << "[collector] recv failed\n"; break; }
        if (type == NO_RESULT) {
            if (++idle_count > 600) { std::cerr << "[collector] timeout\n"; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        idle_count = 0;
        if (type != DELIVER_RESULT || length < RESULT_HEADER_SIZE) {
            if (length > 0) { std::vector<uint8_t> tmp(length); recv_all(fd, tmp.data(), length); }
            continue;
        }
        std::vector<uint8_t> payload(length);
        if (!recv_all(fd, payload.data(), length)) break;
        ResultHeader rh = deserialize_result_header(payload.data());
        const uint8_t* pixels = payload.data() + RESULT_HEADER_SIZE;
        for (uint32_t py = 0; py < rh.tile_height; py++) {
            int global_y = rh.tile_y * tile_h + py;
            int global_x = rh.tile_x * tile_w;
            size_t dst_off = (global_y * IMAGE_WIDTH + global_x) * 3;
            size_t src_off = py * rh.tile_width * 3;
            memcpy(image.data() + dst_off, pixels + src_off, rh.tile_width * 3);
        }
        collected++;
        tiles_collected++;
        double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::cout << "[collector] tile(" << rh.tile_x << "," << rh.tile_y << ")"
                  << " [" << collected << "/" << total_tiles << "] elapsed=" << elapsed << "s\n";
    }
    close(fd);
    double total_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    int worker_count = get_worker_count_from_docker();


    std::map<int, double> history;
    std::ifstream history_file("/output/render_history.csv");
    std::string line;
    if (history_file.is_open()) {
        if (std::getline(history_file, line)) {  // Пропустить header
            std::cout << "[collector] Skipped header: " << line << std::endl;
        }
        while (std::getline(history_file, line)) {
            std::istringstream iss(line);
            std::string w_str, t_str;
            if (std::getline(iss, w_str, ',') && std::getline(iss, t_str)) {
                int w = std::stoi(w_str);
                double t = std::stod(t_str);
                history[w] = t;  // Обновляем последний для этого w
            }
        }
        history_file.close();
    } else {
        std::cout << "[collector] No history file found, starting new." << std::endl;
    }


    history[worker_count] = total_s;


    std::ofstream out_file("/output/render_history.csv");
    if (out_file.is_open()) {
        out_file << "workers,time\n";
        for (const auto& entry : history) {
            out_file << entry.first << "," << entry.second << "\n";
        }
        out_file.close();
    } else {
        std::cerr << "[collector] Failed to write history file\n";
    }


    push_all_render_times(history);

    save_png(output_path, image, IMAGE_WIDTH, IMAGE_HEIGHT);
    return 0;
}