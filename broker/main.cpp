#include <iostream>
#include <queue>
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>
#include <sstream>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <cstring>
#include "../common/protocol.h"

static int BROKER_PORT  = 5672;
static int METRICS_PORT = 9100;

struct StoredResult {
    ResultHeader header;
    std::vector<uint8_t> pixels;
};

std::queue<Task>         task_queue;
std::queue<StoredResult> result_queue;
std::mutex               task_mtx;
std::mutex               result_mtx;

std::atomic<uint64_t> tasks_received{0};
std::atomic<uint64_t> tasks_delivered{0};
std::atomic<uint64_t> results_received{0};
std::atomic<uint64_t> results_delivered{0};

void handle_client(int client_fd) {
    while (true) {
        FrameType type;
        uint32_t  length;
        if (!recv_frame_header(client_fd, type, length)) break;

        std::vector<uint8_t> payload(length);
        if (length > 0 && !recv_all(client_fd, payload.data(), length)) break;

        switch (type) {

        case PUBLISH_TASK: {
            if (length < TASK_SIZE) break;
            Task t = deserialize_task(payload.data());
            {
                std::lock_guard<std::mutex> lk(task_mtx);
                task_queue.push(t);
            }
            tasks_received++;
            uint8_t ack[4];
            write_u32(ack, t.task_id);
            send_frame(client_fd, ACK, ack, 4);
            std::cout << "[broker] producer → task #" << t.task_id
                      << " tile(" << t.tile_x << "," << t.tile_y << ")"
                      << " | queue=" << task_queue.size() << "\n";
            break;
        }

        case GET_TASK: {
            std::lock_guard<std::mutex> lk(task_mtx);
            if (task_queue.empty()) {
                send_frame(client_fd, NO_TASK, nullptr, 0);
            } else {
                Task t = task_queue.front();
                task_queue.pop();
                tasks_delivered++;
                uint8_t buf[TASK_SIZE];
                serialize_task(buf, t);
                send_frame(client_fd, DELIVER_TASK, buf, TASK_SIZE);
            }
            break;
        }

        case SUBMIT_RESULT: {
            if (length < RESULT_HEADER_SIZE) break;
            ResultHeader rh = deserialize_result_header(payload.data());
            size_t pixel_bytes = rh.tile_width * rh.tile_height * 3;
            StoredResult sr;
            sr.header = rh;
            sr.pixels.assign(payload.begin() + RESULT_HEADER_SIZE, payload.end());
            if (sr.pixels.size() != pixel_bytes) {
                std::cerr << "[broker] bad pixel size\n";
                break;
            }
            {
                std::lock_guard<std::mutex> lk(result_mtx);
                result_queue.push(std::move(sr));
            }
            results_received++;
            uint8_t ack[4];
            write_u32(ack, rh.task_id);
            send_frame(client_fd, ACK, ack, 4);
            std::cout << "[broker] worker  → result #" << rh.task_id
                      << " tile(" << rh.tile_x << "," << rh.tile_y << ")"
                      << " | results=" << result_queue.size()
                      << " tasks_left=" << task_queue.size() << "\n";
            break;
        }

        case GET_RESULT: {
            std::lock_guard<std::mutex> lk(result_mtx);
            if (result_queue.empty()) {
                send_frame(client_fd, NO_RESULT, nullptr, 0);
            } else {
                StoredResult sr = std::move(result_queue.front());
                result_queue.pop();
                results_delivered++;
                size_t total = RESULT_HEADER_SIZE + sr.pixels.size();
                std::vector<uint8_t> buf(total);
                serialize_result_header(buf.data(), sr.header);
                memcpy(buf.data() + RESULT_HEADER_SIZE, sr.pixels.data(), sr.pixels.size());
                send_frame(client_fd, DELIVER_RESULT, buf.data(), total);
            }
            break;
        }

        default:
            std::cerr << "[broker] unknown frame type " << (int)type << "\n";
            break;
        }
    }
    close(client_fd);
}

void metrics_server() {
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(METRICS_PORT);
    bind(srv, (sockaddr*)&addr, sizeof(addr));
    listen(srv, 16);

    while (true) {
        int cli = accept(srv, nullptr, nullptr);
        if (cli < 0) continue;
        char buf[1024]; recv(cli, buf, sizeof(buf), 0);

        std::ostringstream body;
        body << "# HELP broker_tasks_in_queue Current tasks waiting in queue\n";
        body << "# TYPE broker_tasks_in_queue gauge\n";
        { std::lock_guard<std::mutex> lk(task_mtx); body << "broker_tasks_in_queue " << task_queue.size() << "\n"; }
        body << "# HELP broker_results_in_queue Current results waiting in queue\n";
        body << "# TYPE broker_results_in_queue gauge\n";
        { std::lock_guard<std::mutex> lk(result_mtx); body << "broker_results_in_queue " << result_queue.size() << "\n"; }
        body << "# HELP broker_tasks_received_total Total tasks received\n";
        body << "# TYPE broker_tasks_received_total counter\n";
        body << "broker_tasks_received_total " << tasks_received.load() << "\n";
        body << "# HELP broker_tasks_delivered_total Total tasks delivered\n";
        body << "# TYPE broker_tasks_delivered_total counter\n";
        body << "broker_tasks_delivered_total " << tasks_delivered.load() << "\n";
        body << "# HELP broker_results_received_total Total results received\n";
        body << "# TYPE broker_results_received_total counter\n";
        body << "broker_results_received_total " << results_received.load() << "\n";
        body << "# HELP broker_results_delivered_total Total results delivered\n";
        body << "# TYPE broker_results_delivered_total counter\n";
        body << "broker_results_delivered_total " << results_delivered.load() << "\n";

        std::string b = body.str();
        std::ostringstream resp;
        resp << "HTTP/1.1 200 OK\r\nContent-Type: text/plain; version=0.0.4\r\n";
        resp << "Content-Length: " << b.size() << "\r\n\r\n" << b;
        std::string r = resp.str();
        send(cli, r.c_str(), r.size(), MSG_NOSIGNAL);
        close(cli);
    }
}

int main() {
    std::cout << std::unitbuf;
    if (const char* v = getenv("BROKER_PORT"))         BROKER_PORT  = atoi(v);
    if (const char* v = getenv("BROKER_METRICS_PORT")) METRICS_PORT = atoi(v);

    std::cout << "[broker] starting on port " << BROKER_PORT << "\n";
    std::thread(metrics_server).detach();

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(BROKER_PORT);

    if (bind(srv, (sockaddr*)&addr, sizeof(addr)) < 0) { perror("bind"); return 1; }
    listen(srv, 128);
    std::cout << "[broker] listening...\n";

    while (true) {
        int cli = accept(srv, nullptr, nullptr);
        if (cli < 0) continue;
        std::thread(handle_client, cli).detach();
    }
}