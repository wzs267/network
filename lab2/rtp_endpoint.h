#ifndef RTP_ENDPOINT_H
#define RTP_ENDPOINT_H

#include "rtp.h"
#include <algorithm>
#include <iostream>
#include <errno.h>

#ifdef _WIN32
typedef int socklen_t;
#define INVALID_SOCKET_VAL INVALID_SOCKET
#else
#define SOCKET int
#define closesocket close
#define INVALID_SOCKET_VAL -1
#endif

// ============ RTP端点基类 ============
class RTPEndpoint {
protected:
    SOCKET sock;
    struct sockaddr_in peer_addr;
    socklen_t peer_addr_len;
    
    ConnectionState conn_state;
    uint32_t send_seq;      // 已发送的最大序列号
    uint32_t send_base;     // 发送窗口起始
    uint32_t rcv_base;      // 接收窗口起始
    
    uint32_t cwnd;          // 拥塞窗口
    uint32_t ssthresh;      // 慢启动阈值
    CongestionState cong_state;
    
    uint32_t dup_ack_count; // 重复ACK计数
    uint32_t last_ack;      // 上一个ACK号
    uint32_t peer_rcv_base; // 对端宣告的接收窗口起始（用于流控）
    
    // RTT估计
    double srtt;            // 平滑RTT(ms)
    double rttvar;          // RTT变化(ms)
    uint32_t rto;           // 重传超时
    
    // 缓冲
    std::map<uint32_t, SendBufferEntry> send_buffer;
    std::map<uint32_t, RecvBufferEntry> recv_buffer;
    std::vector<uint8_t> recv_data_buffer;
    
    // 统计
    Statistics stats;
    
    // 参数
    uint32_t window_size;
    double loss_rate;
    bool enable_print;

    // 自动初始化 Windows Socket
    static void initNetworking() {
#ifdef _WIN32
        static bool initialized = false;
        if (!initialized) {
            WSADATA wsaData;
            WSAStartup(MAKEWORD(2, 2), &wsaData);
            initialized = true;
        }
#endif
    }

public:
    RTPEndpoint(uint32_t window_size = WINDOW_SIZE, double loss_rate = 0.0)
        : sock(INVALID_SOCKET_VAL), peer_addr_len(sizeof(struct sockaddr_in)),
          conn_state(CLOSED), send_seq(0), send_base(0), rcv_base(0),
          cwnd(INITIAL_CWND), ssthresh(INITIAL_SSTHRESH), 
          cong_state(SLOW_START), dup_ack_count(0), last_ack(0), peer_rcv_base(0),
          srtt(-1), rttvar(0), rto(INITIAL_RTO),
          window_size(window_size), loss_rate(loss_rate), 
          enable_print(false) {
        initNetworking();
        memset(&peer_addr, 0, sizeof(peer_addr));
    }

    virtual ~RTPEndpoint() {
        if (sock != INVALID_SOCKET_VAL) {
            closesocket(sock);
        }
    }

    // 创建UDP套接字
    bool createSocket() {
        sock = socket(AF_INET, SOCK_DGRAM, 0);
        if (sock == INVALID_SOCKET_VAL) {
            perror("socket");
            return false;
        }
        
        // 设置接收缓冲区大小
        int rcvbufsize = 512 * 1024;
        if (setsockopt(sock, SOL_SOCKET, SO_RCVBUF, (const char*)&rcvbufsize, 
                       sizeof(rcvbufsize)) < 0) {
            perror("setsockopt SO_RCVBUF");
        }
        
        return true;
    }

    // 关闭套接字
    void closeSocket() {
        if (sock != INVALID_SOCKET_VAL) {
            closesocket(sock);
            sock = INVALID_SOCKET_VAL;
        }
    }

    // 设置接收超时 (毫秒)
    bool setReceiveTimeout(int ms) {
#ifdef _WIN32
        DWORD timeout = ms;
        if (setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout)) < 0) {
            perror("setsockopt SO_RCVTIMEO");
            return false;
        }
#else
        struct timeval tv;
        tv.tv_sec = ms / 1000;
        tv.tv_usec = (ms % 1000) * 1000;
        if (setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv)) < 0) {
            perror("setsockopt SO_RCVTIMEO");
            return false;
        }
#endif
        return true;
    }

    // 获取连接状态
    ConnectionState getConnectionState() const {
        return conn_state;
    }

    // 设置对端地址
    void setPeerAddr(const struct sockaddr_in& addr) {
        memcpy(&peer_addr, &addr, sizeof(addr));
    }

    // 获取统计信息
    const Statistics& getStats() const {
        return stats;
    }

    // 启用/禁用调试输出
    void enableDebugPrint(bool enable) {
        enable_print = enable;
    }

    // 发送原始RTP包
    bool sendPacket(const RTPHeader& header, const uint8_t* data, 
                    size_t data_len, const std::vector<SACKBlock>& sack_blocks = {}) {
        // 模拟包丢失（不再直接计入统计的丢包计数——统计由传输事件驱动）
        if (shouldDropPacket()) {
            if (enable_print) {
                std::cout << "[LOSS] (simulated) Packet dropped (loss_rate=" << loss_rate << ")" << std::endl;
            }
            return true;
        }
// 计算总包大小 = 头部 + 数据 + SACK块
        size_t packet_size = HEADER_SIZE + data_len + sack_blocks.size() * SACK_BLOCK_SIZE;
        if (packet_size > MAX_PACKET_SIZE) {
            std::cerr << "Packet size too large: " << packet_size << std::endl;
            return false;
        }

        uint8_t* packet = new uint8_t[packet_size];
        RTPHeader hdr = header;
        hdr.data_length = data_len;
        hdr.num_sack_ranges = sack_blocks.size();
        hdr.window_size = window_size;
        hdr.checksum = 0;  // 校验和先置0

        size_t offset = 0;
        
        // 在主机字节序下组装包
        memcpy(packet, &hdr, HEADER_SIZE);
        offset += HEADER_SIZE;

        // 复制SACK块（保持主机字节序）
        for (const auto& block : sack_blocks) {
            SACKBlock sb = block;
            memcpy(packet + offset, &sb, SACK_BLOCK_SIZE);
            offset += SACK_BLOCK_SIZE;
        }

        // 复制数据
        if (data && data_len > 0) {
            memcpy(packet + offset, data, data_len);
            offset += data_len;
        }

        // 计算校验和（在主机字节序下）
        uint16_t checksum = calculateChecksum(packet, offset);
        
        // 填入校验和
        RTPHeader* phdr = (RTPHeader*)packet;
        phdr->checksum = checksum;

        // 现在转换为网络字节序
        htonHeader(*phdr);
        for (size_t i = 0; i < sack_blocks.size(); i++) {
            SACKBlock* psack = (SACKBlock*)(packet + HEADER_SIZE + i * SACK_BLOCK_SIZE);
            htonSACKBlock(*psack);
        }

        // 发送
        if (sendto(sock, (const char*)packet, offset, 0, 
                   (struct sockaddr*)&peer_addr, peer_addr_len) < 0) {
            perror("sendto");
            delete[] packet;
            return false;
        }

        stats.total_sent_packets++;
        stats.total_sent_bytes += offset;

        // if (enable_print) {
        //     std::cout << "[SEND] seq=" << header.seq << " ack=" << header.ack 
        //               << " flags=0x" << std::hex << (int)header.flags << std::dec
        //               << " data_len=" << data_len << " sack=" << (int)sack_blocks.size() << std::endl;
        // }

        delete[] packet;
        return true;
    }

    // 接收RTP包
    bool recvPacket(RTPHeader& header, std::vector<uint8_t>& data, 
                    std::vector<SACKBlock>& sack_blocks) {
        uint8_t buffer[MAX_PACKET_SIZE];
        int n = recvfrom(sock, (char*)buffer, MAX_PACKET_SIZE, 0, 
                         (struct sockaddr*)&peer_addr, &peer_addr_len);
        
        if (n < (int)HEADER_SIZE) {
            if (n < 0) {
#ifdef _WIN32
                int err = WSAGetLastError();
                if (err != WSAETIMEDOUT) {
                    perror("recvfrom");
                }
#else
                if (errno != EAGAIN && errno != EWOULDBLOCK) {
                    perror("recvfrom");
                }
#endif
            }
            return false;
        }

        // 拷贝头部并转换为主机字节序
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wclass-memaccess"
        memcpy(&header, buffer, HEADER_SIZE);//提取rtp头
#pragma GCC diagnostic pop
        ntohhHeader(header);

        // TODO: 校验和验证（暂时跳过，先实现基本功能）
        // 如需启用，需要在网络字节序缓冲区上进行

        // 提取SACK块
        size_t offset = HEADER_SIZE;
        sack_blocks.clear();
        for (int i = 0; i < header.num_sack_ranges; i++) {
            if (offset + SACK_BLOCK_SIZE > (size_t)n) break;
            SACKBlock block;
            memcpy(&block, buffer + offset, SACK_BLOCK_SIZE);
            ntohSACKBlock(block);
            sack_blocks.push_back(block);
            offset += SACK_BLOCK_SIZE;
        }

        // 提取数据
        data.clear();
        if (header.data_length > 0) {
            if (offset + header.data_length > (size_t)n) {
                std::cerr << "Invalid data length" << std::endl;
                return false;
            }
            data.insert(data.end(), buffer + offset, buffer + offset + header.data_length);
        }

        stats.total_recv_packets++;
        stats.total_recv_bytes += n;

        // if (enable_print) {
        //     std::cout << "[RECV] seq=" << header.seq << " ack=" << header.ack 
        //               << " flags=0x" << std::hex << (int)header.flags << std::dec
        //               << " data_len=" << header.data_length << " sack=" << sack_blocks.size() << std::endl;
        // }

        return true;
    }

    // 更新RTT估计
    void updateRTT(uint32_t sample_rtt_ms) {
        if (srtt < 0) {
            // 初始化
            srtt = sample_rtt_ms;
            rttvar = sample_rtt_ms / 2.0;
        } else {
            // Karn算法的简化版本
            double delta = abs((double)sample_rtt_ms - srtt);
            rttvar = (1 - BETA_RTTVAR) * rttvar + BETA_RTTVAR * delta;
            srtt = (1 - ALPHA_RTT) * srtt + ALPHA_RTT * sample_rtt_ms;
        }
        
        // 计算RTO
        rto = (uint32_t)(srtt + 4 * rttvar);
        rto = std::max(rto, (uint32_t)MIN_RTO);
        rto = std::min(rto, (uint32_t)MAX_RTO);
        
        // 更新统计信息中的RTT和RTO数据
        stats.min_rtt = std::min(stats.min_rtt, (double)sample_rtt_ms);
        stats.max_rtt = std::max(stats.max_rtt, (double)sample_rtt_ms);
        stats.rtt_samples++;
        stats.avg_rtt = (stats.avg_rtt * (stats.rtt_samples - 1) + sample_rtt_ms) / stats.rtt_samples;
        stats.current_rto = rto;
    }

    // 获取当前RTO
    uint32_t getRTO() const {
        return rto;
    }

    // 处理拥塞事件，包括超时和重复ACK
    void handleCongestionEvent(bool is_timeout) {
        if (is_timeout) {
            // 超时：进入慢启动
            ssthresh = std::max(cwnd / 2, (uint32_t)(2 * MSS));
            cwnd = 7*MSS;
            cong_state = SLOW_START;
            dup_ack_count = 0;
            if (enable_print) {
                std::cout << "[CONGESTION] Timeout: cwnd=" << cwnd << " ssthresh=" 
                          << ssthresh << std::endl;
            }
        } else {
            // 接收到3个重复ACK：进入快速重传和快速恢复
            if (dup_ack_count >= DUPLICATE_ACK_THRESHOLD) {
                ssthresh = std::max(cwnd / 2, (uint32_t)(2 * MSS));
                cwnd = ssthresh + 3 * MSS;
                cong_state = FAST_RECOVERY;
                if (enable_print) {
                    std::cout << "[CONGESTION] 3DupACK: cwnd=" << cwnd << " ssthresh=" 
                              << ssthresh << std::endl;
                }
            }
        }
    }

    // 处理新的ACK
    void handleNewAck() {
        dup_ack_count = 0;
        
        if (cong_state == SLOW_START) {
            cwnd += MSS;
            if (cwnd >= ssthresh) {
                cong_state = CONGESTION_AVOIDANCE;
                if (enable_print) {
                    std::cout << "[CONGESTION] SLOW_START -> CONGESTION_AVOIDANCE at cwnd=" 
                              << cwnd << std::endl;
                }
            }
        } else if (cong_state == CONGESTION_AVOIDANCE) {
            cwnd += (MSS * MSS) / cwnd;
        } else if (cong_state == FAST_RECOVERY) {
            cwnd = ssthresh;
            cong_state = CONGESTION_AVOIDANCE;
            if (enable_print) {
                std::cout << "[CONGESTION] FAST_RECOVERY -> CONGESTION_AVOIDANCE at cwnd=" 
                          << cwnd << std::endl;
            }
        }
    }

    // 处理重复ACK(RENO快速恢复)
    void handleDuplicateAck() {
        dup_ack_count++;
        
        if (cong_state == FAST_RECOVERY && dup_ack_count <= DUPLICATE_ACK_THRESHOLD) {
            cwnd += MSS;
        }
        
        if (enable_print) {
            std::cout << "[CONGESTION] DupACK(" << dup_ack_count << "): cwnd=" << cwnd << std::endl;
        }
    }

    // 获取可发送字节数：同时受拥塞窗口(cwnd)和接收端宣告窗口的约束
    uint32_t getAvailableSendWindow() const {
        // 拥塞控制窗口大小
        uint32_t congestion_window = cwnd;
        
        // 接收端宣告窗口约束：不能发送超过 peer_rcv_base + peer_window_size 的数据
        // 但在初始连接阶段，peer_rcv_base可能为0，需要特殊处理
        uint32_t peer_window_end = peer_rcv_base + window_size;
        
        // 计算距离接收端窗口末尾还有多少空间
        uint32_t space_to_peer_window;
        if (isSeqGreater(send_seq, peer_window_end)) {
            // 已经超出接收端窗口，无法发送
            space_to_peer_window = 0;
        } else {
            space_to_peer_window = peer_window_end - send_seq;
        }
        
        // 实际可发送窗口 = min(拥塞窗口, 接收端窗口剩余空间)
        uint32_t effective_window = std::min(congestion_window, space_to_peer_window);
        
        return effective_window;
    }

protected:
    // 判断是否应该丢弃包
    bool shouldDropPacket() {
        if (loss_rate <= 0.0) return false;
        return (rand() / (double)RAND_MAX) < loss_rate;
    }
};

#endif // RTP_ENDPOINT_H
