#ifndef RTP_SENDER_H
#define RTP_SENDER_H

#include "rtp_endpoint.h"
#include <thread>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <fstream>

// ============ RTP发送端 ============
class RTPSender : public RTPEndpoint {
private:
    std::atomic<bool> is_running;
    std::thread timeout_thread;
    std::mutex buffer_mutex;
    std::condition_variable cv;
    
    std::vector<uint8_t> send_file_data;
    uint32_t total_data_to_send;
    uint32_t data_sent;
    
    uint32_t last_ack_seq;

public:
    RTPSender(uint32_t window_size = WINDOW_SIZE, double loss_rate = 0.0)
        : RTPEndpoint(window_size, loss_rate), is_running(false),
          total_data_to_send(0), data_sent(0), last_ack_seq(0) {}

    ~RTPSender() {
        if (is_running) {
            stopTimeoutThread();
        }
    }

    // 初始化并连接到接收端
    bool connect(const char* server_ip, uint16_t server_port) {
        if (!createSocket()) {
            return false;
        }

        // 设置服务器地址
        peer_addr.sin_family = AF_INET;
        peer_addr.sin_port = htons(server_port);
        if (inet_pton(AF_INET, server_ip, &peer_addr.sin_addr) <= 0) {
            perror("inet_pton");
            return false;
        }

        // 三路握手建立连接
        conn_state = SYN_SENT;
        send_seq = rand() & 0x7FFFFFFF;  // 随机初始序列号
        
        RTPHeader syn_hdr;
        syn_hdr.seq = send_seq;
        syn_hdr.ack = 0;
        syn_hdr.flags = FLAG_SYN;
        
        if (!sendPacket(syn_hdr, nullptr, 0)) {
            return false;
        }

        if (enable_print) {
            std::cout << "[CONNECT] Sending SYN: seq=" << send_seq << std::endl;
        }

        // 等待SYN+ACK
        RTPHeader recv_hdr;
        std::vector<uint8_t> recv_data;
        std::vector<SACKBlock> sack_blocks;

        // 设置接收超时
        setReceiveTimeout(5000);

        if (!recvPacket(recv_hdr, recv_data, sack_blocks) || 
            !(recv_hdr.flags & FLAG_SYN) || !(recv_hdr.flags & FLAG_ACK)) {
            std::cerr << "Failed to receive SYN+ACK" << std::endl;
            return false;
        }

        if (enable_print) {
            std::cout << "[CONNECT] Received SYN+ACK: seq=" << recv_hdr.seq 
                      << " ack=" << recv_hdr.ack << std::endl;
        }

        rcv_base = recv_hdr.seq + 1;
        send_base = recv_hdr.ack;
        last_ack_seq = recv_hdr.ack;
        peer_rcv_base = recv_hdr.ack;  // 初始化对端rcv_base（握手时对端的序列号起始）

        // 发送ACK
        send_seq++;
        RTPHeader ack_hdr;
        ack_hdr.seq = send_seq;
        ack_hdr.ack = recv_hdr.seq + 1;
        ack_hdr.flags = FLAG_ACK;

        if (!sendPacket(ack_hdr, nullptr, 0)) {
            return false;
        }

        if (enable_print) {
            std::cout << "[CONNECT] Sending ACK: seq=" << send_seq 
                      << " ack=" << ack_hdr.ack << std::endl;
        }

        conn_state = ESTABLISHED;
        stats.start_time = std::chrono::steady_clock::now();

        return true;
    }

    // 关闭连接 - RFC 793标准四次挥手
    bool disconnect() {
        if (conn_state != ESTABLISHED) {
            return false;
        }

        conn_state = FIN_WAIT_1;
        
        // 第一步：发送FIN
        RTPHeader fin_hdr;
        fin_hdr.seq = send_seq;
        fin_hdr.ack = rcv_base;
        fin_hdr.flags = FLAG_FIN;  // 仅FIN，不带ACK

        if (!sendPacket(fin_hdr, nullptr, 0)) {
            return false;
        }

        send_seq++;  // FIN消耗一个序列号

        if (enable_print) {
            std::cout << "[DISCONNECT-STEP1] Sending FIN: seq=" << fin_hdr.seq << std::endl;
        }

        // 第二步：等待接收ACK
        RTPHeader recv_hdr;
        std::vector<uint8_t> recv_data;
        std::vector<SACKBlock> sack_blocks;

        setReceiveTimeout(5000);
        int attempts = 0;
        
        while (attempts < 10) {
            if (recvPacket(recv_hdr, recv_data, sack_blocks)) {
                if (recv_hdr.flags & FLAG_ACK) {
                    // 收到对ACK的响应
                    if (enable_print) {
                        std::cout << "[DISCONNECT-STEP2] Received ACK: seq=" << recv_hdr.seq 
                                  << " ack=" << recv_hdr.ack << std::endl;
                    }
                    
                    // 检查是否同时收到FIN（快速关闭）
                    if (recv_hdr.flags & FLAG_FIN) {
                        // 同时收到FIN，跳到第四步
                        conn_state = TIME_WAIT;
                        rcv_base = recv_hdr.seq + 1;
                        
                        // 发送最后的ACK
                        send_seq++;
                        RTPHeader last_ack_hdr;
                        last_ack_hdr.seq = send_seq;
                        last_ack_hdr.ack = recv_hdr.seq + 1;
                        last_ack_hdr.flags = FLAG_ACK;
                        
                        sendPacket(last_ack_hdr, nullptr, 0);
                        
                        if (enable_print) {
                            std::cout << "[DISCONNECT-STEP4] Sending ACK for FIN: seq=" 
                                      << last_ack_hdr.seq << " ack=" << last_ack_hdr.ack << std::endl;
                        }
                        
                        conn_state = CLOSED;
                        stats.end_time = std::chrono::steady_clock::now();
                        return true;
                    } else {
                        // 仅收到ACK，进入FIN_WAIT_2
                        conn_state = FIN_WAIT_2;
                        break;
                    }
                }
            }
            attempts++;
        }

        // 第三步：等待接收FIN
        if (conn_state == FIN_WAIT_2) {
            attempts = 0;
            while (attempts < 10) {
                if (recvPacket(recv_hdr, recv_data, sack_blocks)) {
                    if (recv_hdr.flags & FLAG_FIN) {
                        // 收到对端发送的FIN
                        rcv_base = recv_hdr.seq + 1;
                        
                        if (enable_print) {
                            std::cout << "[DISCONNECT-STEP3] Received FIN: seq=" << recv_hdr.seq << std::endl;
                        }
                        
                        conn_state = TIME_WAIT;
                        break;
                    }
                }
                attempts++;
            }
        }

        // 第四步：发送最后的ACK
        if (conn_state == TIME_WAIT) {
            send_seq++;
            RTPHeader last_ack_hdr;
            last_ack_hdr.seq = send_seq;
            last_ack_hdr.ack = rcv_base;
            last_ack_hdr.flags = FLAG_ACK;
            
            if (!sendPacket(last_ack_hdr, nullptr, 0)) {
                return false;
            }
            
            if (enable_print) {
                std::cout << "[DISCONNECT-STEP4] Sending final ACK: seq=" << last_ack_hdr.seq 
                          << " ack=" << last_ack_hdr.ack << std::endl;
            }
        }

        conn_state = CLOSED;
        stats.end_time = std::chrono::steady_clock::now();
        return true;
    }

    // 加载文件数据
    bool loadFile(const std::string& filename) {
        std::ifstream file(filename, std::ios::binary);
        if (!file.is_open()) {
            std::cerr << "Cannot open file: " << filename << std::endl;
            return false;
        }

        file.seekg(0, std::ios::end);
        size_t file_size = file.tellg();
        file.seekg(0, std::ios::beg);

        send_file_data.resize(file_size);
        file.read((char*)send_file_data.data(), file_size);
        file.close();

        total_data_to_send = file_size;
        data_sent = 0;

        if (enable_print) {
            std::cout << "[FILE] Loaded " << file_size << " bytes" << std::endl;
        }

        return true;
    }

    // 启动发送线程
    bool startSending() {
        if (conn_state != ESTABLISHED) {
            std::cerr << "Connection not established" << std::endl;
            return false;
        }

        is_running = true;
        timeout_thread = std::thread(&RTPSender::timeoutThread, this);
        return true;
    }

    // 停止发送
    void stopSending() {
        is_running = false;
        if (timeout_thread.joinable()) {
            timeout_thread.join();
        }
    }

    // 发送所有数据
    bool sendAllData() {
        if (!startSending()) {
            return false;
        }

        uint32_t offset = 0;
        auto last_send_time = std::chrono::steady_clock::now();

        while (offset < total_data_to_send || !send_buffer.empty()) {
            // 检查接收缓冲中的确认
            RTPHeader recv_hdr;
            std::vector<uint8_t> recv_data;
            std::vector<SACKBlock> sack_blocks;

            int recv_timeout = std::max(100, (int)(rto / 10));
            setReceiveTimeout(recv_timeout);

            if (recvPacket(recv_hdr, recv_data, sack_blocks)) {
                processACK(recv_hdr, sack_blocks);
            }

            // 发送窗口内的数据，根据拥塞窗口和接受窗口剩余空间的最小值限制
            uint32_t available = getAvailableSendWindow();
            while (available > 0 && offset < total_data_to_send) {
                uint32_t chunk_size = std::min((uint32_t)MSS, available);
                chunk_size = std::min(chunk_size, total_data_to_send - offset);

                std::vector<uint8_t> chunk(send_file_data.begin() + offset, 
                                           send_file_data.begin() + offset + chunk_size);

                RTPHeader data_hdr;
                data_hdr.seq = send_seq;
                data_hdr.ack = rcv_base;
                data_hdr.flags = FLAG_DAT | FLAG_ACK;

                SendBufferEntry entry(send_seq, chunk);
                {
                    std::lock_guard<std::mutex> lock(buffer_mutex);
                    send_buffer[send_seq] = entry;
                }

                if (!sendPacket(data_hdr, chunk.data(), chunk_size)) {
                    std::cerr << "Send failed" << std::endl;
                    break;
                }

                send_seq += chunk_size;
                offset += chunk_size;
                available -= chunk_size;
            }

            // 检查超时
            auto now = std::chrono::steady_clock::now();
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - last_send_time
            );

            if (elapsed.count() > 100) {
                // 定期打印状态
                if (enable_print) {
                    double progress = (total_data_to_send > 0) ? 
                        (100.0 * offset / total_data_to_send) : 0;
                    std::cout << "[PROGRESS] " << offset << "/" << total_data_to_send 
                              << " (" << progress << "%) cwnd=" << cwnd << " inflight=" 
                              << (send_seq - send_base) << std::endl;
                }
                last_send_time = now;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        stopSending();
        return true;
    }

private:
    // 超时重传线程
    void timeoutThread() {
        while (is_running) {
            {
                std::lock_guard<std::mutex> lock(buffer_mutex);
                
                auto now = std::chrono::steady_clock::now();
                for (auto& [seq, entry] : send_buffer) {
                    if (!entry.acked) {
                        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                            now - entry.send_time
                        );
                        
                        if (elapsed.count() > (int)rto) {
                            // 超时重传
                            entry.retransmit_count++;
                            // 将基于传输的丢包统计（第一次重传视为一次检测到的丢包）
                            if (entry.retransmit_count == 1) {
                                stats.total_lost_packets++;
                            }
                            entry.send_time = now;
                            stats.total_retrans_packets++;

                            RTPHeader retrans_hdr;
                            retrans_hdr.seq = entry.seq;
                            retrans_hdr.ack = rcv_base;
                            retrans_hdr.flags = FLAG_DAT | FLAG_ACK;

                            if (enable_print) {
                                std::cout << "[RETRANS] seq=" << seq << " attempt=" 
                                          << entry.retransmit_count << std::endl;
                            }

                            sendPacket(retrans_hdr, entry.data.data(), entry.data.size());
                            handleCongestionEvent(true);  // 超时拥塞事件
                        }
                    }
                }
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    // 处理ACK
    void processACK(const RTPHeader& ack_hdr, const std::vector<SACKBlock>& sack_blocks) {
        // 更新对端的接收窗口信息（用于流控）
        // 注意：这里假设接收端在ACK中的ack字段代表其rcv_base
        // 实际上在握手时应该交换初始rcv_base
        peer_rcv_base = std::max(peer_rcv_base, ack_hdr.ack);
        
        {
            std::lock_guard<std::mutex> lock(buffer_mutex);

            // 处理累积ACK
            if (ack_hdr.ack > send_base) {
                // 在擦除之前尝试采样 RTT：选最早被确认的尚未确认包
                auto now = std::chrono::steady_clock::now();
                bool sampled = false;
                for (auto it = send_buffer.begin(); it != send_buffer.end(); ++it) {
                    if (isSeqLess(it->first, ack_hdr.ack)) {
                        // 仅在未发生重传时采样（Karn 原则）
                        if (it->second.retransmit_count == 0) {
                            auto sample_ms = (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(
                                now - it->second.send_time
                            ).count();
                            updateRTT(sample_ms);
                            sampled = true;
                        }
                        break;
                    }
                }

                // 标记并删除所有被确认的包
                for (auto it = send_buffer.begin(); it != send_buffer.end(); ) {
                    if (isSeqLess(it->first, ack_hdr.ack)) {
                        it->second.acked = true;
                        it = send_buffer.erase(it);
                    } else {
                        ++it;
                    }
                }

                send_base = ack_hdr.ack;

                // 处理新的ACK或重复ACK
                if (ack_hdr.ack > last_ack_seq) {
                    handleNewAck();
                    last_ack_seq = ack_hdr.ack;
                    stats.duplicate_acks = 0;
                } else if (ack_hdr.ack == last_ack_seq) {
                    // 重复ACK
                    stats.duplicate_acks++;
                    handleDuplicateAck();

                    // 快速重传：在达到阈值时立即重传最早未确认的数据包
                    if (stats.duplicate_acks >= DUPLICATE_ACK_THRESHOLD) {
                        // 找到最早未确认且未被标记为 acked 的包
                        for (auto it = send_buffer.begin(); it != send_buffer.end(); ++it) {
                            if (!it->second.acked) {
                                // 立即重传该包
                                it->second.retransmit_count++;
                                if (it->second.retransmit_count == 1) {
                                    stats.total_lost_packets++;
                                }
                                stats.total_retrans_packets++;
                                it->second.send_time = std::chrono::steady_clock::now();

                                RTPHeader retrans_hdr;
                                retrans_hdr.seq = it->first;
                                retrans_hdr.ack = rcv_base;
                                retrans_hdr.flags = FLAG_DAT | FLAG_ACK;

                                if (enable_print) {
                                    std::cout << "[FAST-RETRANS] seq=" << it->first << std::endl;
                                }

                                sendPacket(retrans_hdr, it->second.data.data(), it->second.data.size());
                                handleCongestionEvent(false);
                                break;
                            }
                        }
                    }
                }
            }

            // 处理SACK块，把buffer中对应的数据标记为已确认
            for (const auto& block : sack_blocks) {
                for (auto it = send_buffer.begin(); it != send_buffer.end(); ++it) {
                    uint32_t seq = it->first;
                    uint32_t end_seq = seq + it->second.data.size();
                    
                    if (seq >= block.start_seq && end_seq <= block.end_seq) {
                        it->second.acked = true;
                    }
                }
            }
        }

        rcv_base = ack_hdr.seq + 1;

        // 当收到新ACK时，对**最早未确认的包**进行RTT采样
        if (send_buffer.count(send_base) && send_buffer[send_base].acked) {
            auto now = std::chrono::steady_clock::now();
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - send_buffer[send_base].send_time
            );
            // 只对未重传的包采样（Karn算法）
            if (send_buffer[send_base].retransmit_count == 0) {
                updateRTT(elapsed.count());
            }
        }
    }

    // 启动超时线程
    void startTimeoutThread() {
        // 由startSending()调用
    }

    // 停止超时线程
    void stopTimeoutThread() {
        is_running = false;
        if (timeout_thread.joinable()) {
            timeout_thread.join();
        }
    }
};

#endif // RTP_SENDER_H
