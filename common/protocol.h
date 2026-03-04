#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <arpa/inet.h>

// ─── Frame types (AMQP-inspired binary protocol) ────────────────────────────
// Frame layout: [type:1][length:4][payload:N]
// All multi-byte integers are big-endian (network byte order)

enum FrameType : uint8_t {
    PUBLISH_TASK    = 0x01,  // producer  → broker
    GET_TASK        = 0x02,  // worker    → broker
    DELIVER_TASK    = 0x03,  // broker    → worker
    SUBMIT_RESULT   = 0x04,  // worker    → broker
    GET_RESULT      = 0x05,  // collector → broker
    DELIVER_RESULT  = 0x06,  // broker    → collector
    ACK             = 0x07,  // broker    → sender (on publish/submit)
    NO_TASK         = 0x08,  // broker    → worker  (queue empty)
    NO_RESULT       = 0x09,  // broker    → collector (queue empty)
};

// ─── Task: one tile to render ────────────────────────────────────────────────
struct Task {
    uint32_t task_id;
    double   c_real;       // Julia set parameter
    double   c_imag;
    uint32_t tile_x;       // tile column index
    uint32_t tile_y;       // tile row index
    double   x_min;        // complex plane bounds for this tile
    double   x_max;
    double   y_min;
    double   y_max;
    uint32_t tile_width;   // pixels
    uint32_t tile_height;
    uint32_t max_iter;
};

// ─── Result: rendered tile pixel data ───────────────────────────────────────
struct ResultHeader {
    uint32_t task_id;
    uint32_t tile_x;
    uint32_t tile_y;
    uint32_t tile_width;
    uint32_t tile_height;
    // followed by tile_width * tile_height * 3 bytes of RGB pixel data
};

// ─── Serialization helpers (big-endian) ─────────────────────────────────────

inline void write_u32(uint8_t* buf, uint32_t v) {
    uint32_t n = htonl(v);
    memcpy(buf, &n, 4);
}

inline uint32_t read_u32(const uint8_t* buf) {
    uint32_t n;
    memcpy(&n, buf, 4);
    return ntohl(n);
}

inline void write_f64(uint8_t* buf, double v) {
    // doubles transferred as raw bytes (both sides same arch in docker)
    memcpy(buf, &v, 8);
}

inline double read_f64(const uint8_t* buf) {
    double v;
    memcpy(&v, buf, 8);
    return v;
}

// Task serialized size: 4 + 8+8 + 4+4 + 8+8+8+8 + 4+4+4 = 72 bytes
static constexpr size_t TASK_SIZE = 72;

inline void serialize_task(uint8_t* buf, const Task& t) {
    size_t off = 0;
    write_u32(buf + off, t.task_id);    off += 4;
    write_f64(buf + off, t.c_real);     off += 8;
    write_f64(buf + off, t.c_imag);     off += 8;
    write_u32(buf + off, t.tile_x);     off += 4;
    write_u32(buf + off, t.tile_y);     off += 4;
    write_f64(buf + off, t.x_min);      off += 8;
    write_f64(buf + off, t.x_max);      off += 8;
    write_f64(buf + off, t.y_min);      off += 8;
    write_f64(buf + off, t.y_max);      off += 8;
    write_u32(buf + off, t.tile_width); off += 4;
    write_u32(buf + off, t.tile_height);off += 4;
    write_u32(buf + off, t.max_iter);
}

inline Task deserialize_task(const uint8_t* buf) {
    Task t;
    size_t off = 0;
    t.task_id     = read_u32(buf + off); off += 4;
    t.c_real      = read_f64(buf + off); off += 8;
    t.c_imag      = read_f64(buf + off); off += 8;
    t.tile_x      = read_u32(buf + off); off += 4;
    t.tile_y      = read_u32(buf + off); off += 4;
    t.x_min       = read_f64(buf + off); off += 8;
    t.x_max       = read_f64(buf + off); off += 8;
    t.y_min       = read_f64(buf + off); off += 8;
    t.y_max       = read_f64(buf + off); off += 8;
    t.tile_width  = read_u32(buf + off); off += 4;
    t.tile_height = read_u32(buf + off); off += 4;
    t.max_iter    = read_u32(buf + off);
    return t;
}

// ResultHeader serialized size: 5 * 4 = 20 bytes
static constexpr size_t RESULT_HEADER_SIZE = 20;

inline void serialize_result_header(uint8_t* buf, const ResultHeader& r) {
    size_t off = 0;
    write_u32(buf + off, r.task_id);     off += 4;
    write_u32(buf + off, r.tile_x);      off += 4;
    write_u32(buf + off, r.tile_y);      off += 4;
    write_u32(buf + off, r.tile_width);  off += 4;
    write_u32(buf + off, r.tile_height);
}

inline ResultHeader deserialize_result_header(const uint8_t* buf) {
    ResultHeader r;
    size_t off = 0;
    r.task_id     = read_u32(buf + off); off += 4;
    r.tile_x      = read_u32(buf + off); off += 4;
    r.tile_y      = read_u32(buf + off); off += 4;
    r.tile_width  = read_u32(buf + off); off += 4;
    r.tile_height = read_u32(buf + off);
    return r;
}

// ─── Socket I/O helpers ──────────────────────────────────────────────────────

inline bool send_all(int fd, const uint8_t* buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}

inline bool recv_all(int fd, uint8_t* buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = recv(fd, buf + got, len - got, 0);
        if (n <= 0) return false;
        got += n;
    }
    return true;
}

// Send a frame: [type:1][length:4][payload:N]
inline bool send_frame(int fd, FrameType type, const uint8_t* payload, uint32_t length) {
    uint8_t header[5];
    header[0] = static_cast<uint8_t>(type);
    write_u32(header + 1, length);
    if (!send_all(fd, header, 5)) return false;
    if (length > 0 && payload != nullptr)
        return send_all(fd, payload, length);
    return true;
}

// Read frame header, returns type and payload length
inline bool recv_frame_header(int fd, FrameType& type, uint32_t& length) {
    uint8_t header[5];
    if (!recv_all(fd, header, 5)) return false;
    type   = static_cast<FrameType>(header[0]);
    length = read_u32(header + 1);
    return true;
}