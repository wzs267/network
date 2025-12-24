#ifndef RTP_H
#define RTP_H

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600 // Vista or later for inet_pton
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#endif

#include <stdint.h>
#include <string.h>
#include <vector>
#include <map>
#include <queue>
#include <chrono>
#include <ctime>
#include <algorithm>

#ifndef _WIN32
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#endif

// ============ 常数定义 ============
#define MSS 1460                           // 修改点1：改为接近以太网 MTU 的大小
#define WINDOW_SIZE 15000                  // 修改点2：改为实验要求的 15000 字节
#define HEADER_SIZE 16                     // 基础协议头大小
#define MAX_SACK_RANGES 4                  // 最多SACK范围数
#define SACK_BLOCK_SIZE 8                  // 每个SACK块大小
#define MAX_PACKET_SIZE (MSS + HEADER_SIZE + MAX_SACK_RANGES * SACK_BLOCK_SIZE)

#define INITIAL_RTO 5000                   // 初始重传超时(ms) - 改为5s以适应外部网络延迟
#define MAX_RTO 60000                      // 最大重传超时(ms)
#define MIN_RTO 500                        // 最小重传超时(ms) - 改为500以避免过频繁重传

// ============ 拥塞控制初始值 ============
#define INITIAL_CWND 10*MSS                   // 保持 1 个 MSS
#define INITIAL_SSTHRESH 15000             // 修改点3：初始阈值直接设为窗口最大值

#define DUPLICATE_ACK_THRESHOLD 3          // 快速重传阈值
#define ALPHA_RTT 0.125                    // RTT平滑因子
#define BETA_RTTVAR 0.25                   // RTTVAR平滑因子

// ============ 标志位定义 ============
#define FLAG_SYN 0x01                      // 建立连接
#define FLAG_ACK 0x02                      // 确认
#define FLAG_FIN 0x04                      // 关闭连接
#define FLAG_RST 0x08                      // 重置
#define FLAG_DAT 0x10                      // 数据包
#define FLAG_SACK 0x20                     // 包含SACK

// ============ 连接状态 ============
enum ConnectionState {
    CLOSED = 0,
    SYN_SENT = 1,
    SYN_RECEIVED = 2,
    ESTABLISHED = 3,
    FIN_WAIT_1 = 4,
    FIN_WAIT_2 = 5,
    CLOSING = 6,
    TIME_WAIT = 7,
    CLOSE_WAIT = 8,
    LAST_ACK = 9
};

// ============ 拥塞控制状态 ============
enum CongestionState {
    SLOW_START = 0,
    CONGESTION_AVOIDANCE = 1,
    FAST_RECOVERY = 2
};

// ============ SACK块结构 ============
#pragma pack(push, 1)
struct SACKBlock {
    uint32_t start_seq;
    uint32_t end_seq;
};

// ============ RTP协议头 ============
struct RTPHeader {
    uint32_t seq;              // 序列号
    uint32_t ack;              // 确认号
    uint8_t flags;             // 标志位
    uint8_t reserved;          // 保留字段
    uint16_t window_size;      // 接收窗口大小
    uint16_t checksum;         // 校验和
    uint16_t data_length;      // 数据长度
    uint8_t num_sack_ranges;   // SACK块数
    uint8_t reserved2;         // 保留

    RTPHeader() : seq(0), ack(0), flags(0), reserved(0), 
                  window_size(0), checksum(0), data_length(0), 
                  num_sack_ranges(0), reserved2(0) {}
};
#pragma pack(pop)

// ============ 发送缓冲条目 ============
struct SendBufferEntry {
    uint32_t seq;
    std::vector<uint8_t> data;
    std::chrono::steady_clock::time_point send_time;
    int retransmit_count;
    bool acked;

    SendBufferEntry() : seq(0), retransmit_count(0), acked(false) {}
    SendBufferEntry(uint32_t s, const std::vector<uint8_t>& d) 
        : seq(s), data(d), retransmit_count(0), acked(false) {
        send_time = std::chrono::steady_clock::now();
    }
};

// ============ 接收缓冲条目 ============
struct RecvBufferEntry {
    uint32_t seq;
    std::vector<uint8_t> data;
    bool received;

    RecvBufferEntry() : seq(0), received(false) {}
    RecvBufferEntry(uint32_t s, const std::vector<uint8_t>& d) 
        : seq(s), data(d), received(true) {}
};

// ============ 统计信息结构 ============
struct Statistics {
    uint64_t total_sent_bytes;
    uint64_t total_recv_bytes;
    uint32_t total_sent_packets;
    uint32_t total_recv_packets;
    uint32_t total_retrans_packets;
    uint32_t total_lost_packets;
    uint32_t duplicate_acks;
    
    // RTT和延迟统计
    double min_rtt;
    double max_rtt;
    double avg_rtt;
    uint32_t rtt_samples;
    uint32_t current_rto;
    
    std::chrono::steady_clock::time_point start_time;
    std::chrono::steady_clock::time_point end_time;

    Statistics() : total_sent_bytes(0), total_recv_bytes(0), 
                   total_sent_packets(0), total_recv_packets(0),
                   total_retrans_packets(0), total_lost_packets(0),
                   duplicate_acks(0), min_rtt(999999.0), max_rtt(0.0),
                   avg_rtt(0.0), rtt_samples(0), current_rto(0) {}

    double getElapsedTime() const {
        auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
            end_time - start_time
        );
        return duration.count() / 1000.0;  // 返回秒数
    }

    double getThroughput() const {
        double time_sec = getElapsedTime();
        if (time_sec < 0.001) return 0;
        return (total_recv_bytes * 8.0) / (time_sec * 1e6);  // Mbps
    }
};

// ============ 工具函数 ============

// 计算16-bit校验和 (简单字节和)
inline uint16_t calculateChecksum(const uint8_t* data, size_t len) {
    uint32_t sum = 0;
    size_t i = 0;
    
    // 处理偶数对
    while (i + 1 < len) {
        uint16_t word = ((uint16_t)data[i] << 8) | (uint16_t)data[i + 1];
        sum += word;
        i += 2;
    }
    
    // 处理奇数字节
    if (i < len) {
        sum += ((uint16_t)data[i] << 8);
    }
    
    // 进位相加
    while (sum >> 16) {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    
    return (~sum) & 0xFFFF;
}

// 网络字节序转换
inline void htonHeader(RTPHeader& hdr) {
    hdr.seq = htonl(hdr.seq);
    hdr.ack = htonl(hdr.ack);
    hdr.window_size = htons(hdr.window_size);
    hdr.checksum = htons(hdr.checksum);
    hdr.data_length = htons(hdr.data_length);
}

inline void ntohhHeader(RTPHeader& hdr) {
    hdr.seq = ntohl(hdr.seq);
    hdr.ack = ntohl(hdr.ack);
    hdr.window_size = ntohs(hdr.window_size);
    hdr.checksum = ntohs(hdr.checksum);
    hdr.data_length = ntohs(hdr.data_length);
}

inline void htonSACKBlock(SACKBlock& block) {
    block.start_seq = htonl(block.start_seq);
    block.end_seq = htonl(block.end_seq);
}

inline void ntohSACKBlock(SACKBlock& block) {
    block.start_seq = ntohl(block.start_seq);
    block.end_seq = ntohl(block.end_seq);
}

// 检查序列号顺序(处理循环)
inline bool isSeqLess(uint32_t a, uint32_t b) {
    return ((a < b) && (b - a < 0x80000000)) || 
           ((a > b) && (a - b > 0x80000000));
}

inline bool isSeqLessOrEqual(uint32_t a, uint32_t b) {
    return (a == b) || isSeqLess(a, b);
}

inline bool isSeqGreater(uint32_t a, uint32_t b) {
    return isSeqLess(b, a);
}

#endif // RTP_H
