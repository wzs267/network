#ifndef RTP_RECEIVER_H
#define RTP_RECEIVER_H

#include "rtp_endpoint.h"
#include <fstream>

// ============ RTP接收端 ============
class RTPReceiver : public RTPEndpoint {
private:
    std::vector<uint8_t> received_data;
    bool is_listening;

public:
    RTPReceiver(uint32_t window_size = WINDOW_SIZE, double loss_rate = 0.0)
        : RTPEndpoint(window_size, loss_rate), is_listening(false) {}

    // 初始化监听，支持可选绑定IP（local_ip==nullptr或空字符串表示INADDR_ANY）
    bool listen(const char* local_ip, uint16_t local_port) {
        if (!createSocket()) {
            return false;
        }

        // 绑定到本地端口
        struct sockaddr_in addr;
        addr.sin_family = AF_INET;
        if (local_ip == nullptr || local_ip[0] == '\0') {
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
        } else {
            if (inet_pton(AF_INET, local_ip, &addr.sin_addr) <= 0) {
                perror("inet_pton");
                closeSocket();
                return false;
            }
        }
        addr.sin_port = htons(local_port);

        if (bind(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
            perror("bind");
            return false;
        }

        is_listening = true;
        conn_state = CLOSED;
        rcv_base = 0;

        if (enable_print) {
            std::cout << "[LISTEN] Listening on port " << local_port << std::endl;
        }

        return true;
    }

    // 等待连接
    bool waitForConnection() {
        RTPHeader recv_hdr;
        std::vector<uint8_t> recv_data;
        std::vector<SACKBlock> sack_blocks;

        // 设置接收超时
        setReceiveTimeout(30000);

        if (!recvPacket(recv_hdr, recv_data, sack_blocks) || 
            !(recv_hdr.flags & FLAG_SYN)) {
            std::cerr << "Failed to receive SYN" << std::endl;
            return false;
        }

        if (enable_print) {
            std::cout << "[LISTEN] Received SYN: seq=" << recv_hdr.seq << std::endl;
        }

        conn_state = SYN_RECEIVED;
        rcv_base = recv_hdr.seq + 1;
        send_seq = rand() & 0x7FFFFFFF;
        send_base = 0;

        // 发送SYN+ACK
        RTPHeader syn_ack_hdr;
        syn_ack_hdr.seq = send_seq;
        syn_ack_hdr.ack = recv_hdr.seq + 1;
        syn_ack_hdr.flags = FLAG_SYN | FLAG_ACK;

        if (!sendPacket(syn_ack_hdr, nullptr, 0)) {
            return false;
        }

        if (enable_print) {
            std::cout << "[LISTEN] Sending SYN+ACK: seq=" << send_seq 
                      << " ack=" << syn_ack_hdr.ack << std::endl;
        }

        // 等待ACK
        if (!recvPacket(recv_hdr, recv_data, sack_blocks) || 
            !(recv_hdr.flags & FLAG_ACK)) {
            std::cerr << "Failed to receive ACK" << std::endl;
            return false;
        }

        if (enable_print) {
            std::cout << "[LISTEN] Received ACK: seq=" << recv_hdr.seq 
                      << " ack=" << recv_hdr.ack << std::endl;
        }

        send_base = recv_hdr.ack;
        conn_state = ESTABLISHED;
        stats.start_time = std::chrono::steady_clock::now();

        return true;
    }

    // 接收文件 - RFC 793标准四次挥手
    bool receiveFile(const std::string& output_file, uint64_t expected_size) {
        if (conn_state != ESTABLISHED) {
            std::cerr << "Connection not established" << std::endl;
            return false;
        }

        received_data.clear();

        // 设置接收超时为100ms，平衡响应速度和避免频繁超时
        setReceiveTimeout(100);

        bool fin_received = false;

        while (true) {
            RTPHeader recv_hdr;
            std::vector<uint8_t> recv_data;
            std::vector<SACKBlock> sack_blocks;

            if (!recvPacket(recv_hdr, recv_data, sack_blocks)) {
                // 超时
                if (received_data.size() >= expected_size && expected_size > 0) {
                    break;  // 接收完成
                }
                continue;
            }

            // 接收到数据
            if (recv_hdr.flags & FLAG_FIN) {
                // 第一步：对端发送FIN，进入CLOSE_WAIT状态
                fin_received = true;
                rcv_base = recv_hdr.seq + 1;
                
                if (enable_print) {
                    std::cout << "[RECV-STEP1] Received FIN: seq=" << recv_hdr.seq << std::endl;
                }
                
                // 第二步：立即发送ACK
                RTPHeader ack_hdr;
                ack_hdr.seq = send_seq++;
                ack_hdr.ack = rcv_base;
                ack_hdr.flags = FLAG_ACK;
                
                sendPacket(ack_hdr, nullptr, 0);
                
                if (enable_print) {
                    std::cout << "[RECV-STEP2] Sending ACK: seq=" << ack_hdr.seq 
                              << " ack=" << ack_hdr.ack << std::endl;
                }
                
                conn_state = CLOSE_WAIT;
                break;  // 停止接收数据
            }

            if (recv_hdr.flags & FLAG_DAT && recv_data.size() > 0) {
                // 接收数据
                processDataPacket(recv_hdr, recv_data, sack_blocks);
            }

            if (recv_hdr.flags & FLAG_ACK) {
                // 处理对端的ACK
                send_base = recv_hdr.ack;
            }

            // 定期检查是否接收完毕
            if (expected_size > 0 && received_data.size() >= expected_size) {
                if (enable_print) {
                    std::cout << "[RECV] Received all data (" << received_data.size() 
                              << " bytes)" << std::endl;
                }
                break;
            }

            // 定期打印进度
            if (enable_print && received_data.size() % 102400 == 0 && received_data.size() > 0) {
                std::cout << "[PROGRESS] Received " << received_data.size() << " bytes" << std::endl;
            }
        }

        // 第三步：发送FIN
        if (fin_received && conn_state == CLOSE_WAIT) {
            RTPHeader fin_hdr;
            fin_hdr.seq = send_seq;
            fin_hdr.ack = rcv_base;
            fin_hdr.flags = FLAG_FIN;  // 仅FIN，不带ACK
            
            sendPacket(fin_hdr, nullptr, 0);
            send_seq++;
            
            if (enable_print) {
                std::cout << "[RECV-STEP3] Sending FIN: seq=" << fin_hdr.seq << std::endl;
            }
            
            conn_state = LAST_ACK;
            
            // 第四步：等待接收对端的ACK
            setReceiveTimeout(5000);
            int attempts = 0;
            
            while (attempts < 10) {
                if (recvPacket(recv_hdr, recv_data, sack_blocks)) {
                    if (recv_hdr.flags & FLAG_ACK) {
                        if (enable_print) {
                            std::cout << "[RECV-STEP4] Received ACK for FIN: seq=" << recv_hdr.seq 
                                      << " ack=" << recv_hdr.ack << std::endl;
                        }
                        conn_state = CLOSED;
                        stats.end_time = std::chrono::steady_clock::now();
                        break;
                    }
                }
                attempts++;
            }
        }

        // 保存文件
        std::ofstream out_file(output_file, std::ios::binary);
        if (!out_file.is_open()) {
            std::cerr << "Cannot open output file: " << output_file << std::endl;
            return false;
        }

        out_file.write((const char*)received_data.data(), received_data.size());
        out_file.close();

        if (enable_print) {
            std::cout << "[RECV] File saved: " << output_file << " (" 
                      << received_data.size() << " bytes)" << std::endl;
        }

        return true;
    }

    // 关闭连接(由发送端发起)
    bool closeConnection() {
        if (conn_state == ESTABLISHED) {
            // 等待接收FIN
            return true;
        }
        return false;
    }

    // 获取接收的数据
    const std::vector<uint8_t>& getReceivedData() const {
        return received_data;
    }

private:
    // 处理数据包
    void processDataPacket(const RTPHeader& recv_hdr, const std::vector<uint8_t>& data,
                           const std::vector<SACKBlock>& sack_blocks) {
        uint32_t seq = recv_hdr.seq;
        uint32_t end_seq = seq + data.size();

        // 检查是否在接收窗口内
        uint32_t window_end = rcv_base + window_size;
        
        if (isSeqLess(end_seq, rcv_base) || isSeqGreater(seq, window_end)) {
            // 超出窗口范围，丢弃
            if (enable_print) {
                std::cout << "[RECV] Out of window: seq=" << seq << " rcv_base=" 
                          << rcv_base << std::endl;
            }
            sendACK(false);
            return;
        }

        // 存储数据
        if (seq == rcv_base) {
            // 按序数据
            received_data.insert(received_data.end(), data.begin(), data.end());
            rcv_base = end_seq;

            // 检查缓冲中的乱序数据
            while (recv_buffer.count(rcv_base)) {
                auto& entry = recv_buffer[rcv_base];
                received_data.insert(received_data.end(), entry.data.begin(), entry.data.end());
                rcv_base = rcv_base + entry.data.size();
                recv_buffer.erase(rcv_base - entry.data.size());
            }
        } else if (isSeqGreater(seq, rcv_base)) {
            // 乱序数据
            std::vector<uint8_t> adjusted_data;
            uint32_t start_offset = rcv_base - seq;
            if (isSeqGreater(start_offset, 0)) {
                adjusted_data.insert(adjusted_data.end(), 
                                   data.begin() + start_offset, data.end());
            } else {
                adjusted_data = data;
            }
            
            if (adjusted_data.size() > 0) {
                uint32_t adjusted_seq = std::max(seq, rcv_base);
                recv_buffer[adjusted_seq] = RecvBufferEntry(adjusted_seq, adjusted_data);
            }
        }
        // else: 重复数据，忽略

        // 发送ACK和SACK
        sendACK(true);
    }

    // 发送ACK和SACK
    void sendACK(bool include_sack) {
        RTPHeader ack_hdr;
        ack_hdr.seq = send_seq++;
        ack_hdr.ack = rcv_base;
        ack_hdr.flags = FLAG_ACK;
        if (include_sack) {
            ack_hdr.flags |= FLAG_SACK;
        }

        // 构建SACK块
        std::vector<SACKBlock> sack_blocks;
        if (include_sack && recv_buffer.size() > 0) {
            size_t block_count = 0;
            for (const auto& [seq, entry] : recv_buffer) {
                if (block_count >= MAX_SACK_RANGES) break;
                SACKBlock block;
                block.start_seq = seq;
                block.end_seq = seq + entry.data.size();
                sack_blocks.push_back(block);
                block_count++;
            }
        }

        sendPacket(ack_hdr, nullptr, 0, sack_blocks);

        if (enable_print) {
            std::cout << "[ACK] seq=" << ack_hdr.seq << " ack=" << ack_hdr.ack 
                      << " sack_blocks=" << sack_blocks.size() << std::endl;
        }
    }
};

#endif // RTP_RECEIVER_H
