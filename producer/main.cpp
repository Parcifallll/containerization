#include <iostream>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <vector>
#include <thread>
#include <chrono>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <cerrno>
#include <netdb.h>
#include "../common/protocol.h"

static int IMAGE_WIDTH  = 1920;
static int IMAGE_HEIGHT = 1080;
static int TILE_COLS    = 8;
static int TILE_ROWS    = 4;
static int MAX_ITER     = 1000;

int connect_to_broker(const char* host, int port) {
    for (int attempt = 0; attempt < 60; attempt++) {
        struct addrinfo hints{}, *res;
        hints.ai_family   = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        std::string port_str = std::to_string(port);
        if (getaddrinfo(host, port_str.c_str(), &hints, &res) != 0) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (connect(fd, res->ai_addr, res->ai_addrlen) == 0) {
            freeaddrinfo(res);
            return fd;
        }
        freeaddrinfo(res);
        close(fd);
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    return -1;
}

int main() {
    if (const char* v = getenv("IMAGE_WIDTH"))  IMAGE_WIDTH  = atoi(v);
    if (const char* v = getenv("IMAGE_HEIGHT")) IMAGE_HEIGHT = atoi(v);
    if (const char* v = getenv("TILE_COLS"))    TILE_COLS    = atoi(v);
    if (const char* v = getenv("TILE_ROWS"))    TILE_ROWS    = atoi(v);
    if (const char* v = getenv("MAX_ITER"))     MAX_ITER     = atoi(v);

    const char* broker_host = getenv("BROKER_HOST") ? getenv("BROKER_HOST") : "broker";
    int broker_port = 5672;
    if (const char* v = getenv("BROKER_PORT")) broker_port = atoi(v);

    double c_real = -0.7269;
    double c_imag = 0.1889;
    if (const char* v = getenv("C_REAL")) c_real = atof(v);
    if (const char* v = getenv("C_IMAG")) c_imag = atof(v);
    std::cout << "[producer] image " << IMAGE_WIDTH << "x" << IMAGE_HEIGHT
              << ", tiles " << TILE_COLS << "x" << TILE_ROWS << "\n";

    int fd = connect_to_broker(broker_host, broker_port);
    if (fd < 0) { std::cerr << "[producer] failed to connect\n"; return 1; }

    int tile_w = IMAGE_WIDTH  / TILE_COLS;
    int tile_h = IMAGE_HEIGHT / TILE_ROWS;

    double plane_xmin = -1.8, plane_xmax = 1.8;
    double plane_ymin = -1.0, plane_ymax = 1.0;
    double plane_w = plane_xmax - plane_xmin;
    double plane_h = plane_ymax - plane_ymin;

    uint32_t task_id = 0;
    for (int row = 0; row < TILE_ROWS; row++) {
        for (int col = 0; col < TILE_COLS; col++) {
            Task t;
            t.task_id     = task_id++;
            t.c_real      = c_real;
            t.c_imag      = c_imag;
            t.tile_x      = col;
            t.tile_y      = row;
            t.tile_width  = tile_w;
            t.tile_height = tile_h;
            t.max_iter    = MAX_ITER;
            t.x_min = plane_xmin + col       * plane_w / TILE_COLS;
            t.x_max = plane_xmin + (col + 1) * plane_w / TILE_COLS;
            t.y_min = plane_ymin + row        * plane_h / TILE_ROWS;
            t.y_max = plane_ymin + (row + 1)  * plane_h / TILE_ROWS;

            uint8_t buf[TASK_SIZE];
            serialize_task(buf, t);
            send_frame(fd, PUBLISH_TASK, buf, TASK_SIZE);

            FrameType resp_type; uint32_t resp_len;
            recv_frame_header(fd, resp_type, resp_len);
            if (resp_len > 0) { std::vector<uint8_t> tmp(resp_len); recv_all(fd, tmp.data(), resp_len); }

            std::cout << "[producer] published task " << t.task_id
                      << " tile(" << col << "," << row << ")\n";
        }
    }
    close(fd);
    return 0;
}