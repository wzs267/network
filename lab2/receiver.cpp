#include "rtp_receiver.h"
#include <iostream>
#include <fstream>       // 文件流
#include <iomanip>       // 输出格式控制
#include <string>
#include <cstring>

#ifdef _WIN32
#include <winsock2.h>
#pragma comment(lib, "ws2_32.lib")
#endif

void printUsage(const char* program_name) {
    std::cout << "Usage: " << program_name << " [listen_ip] <listen_port> <output_file> [window_size] [loss_rate]" << std::endl;
    std::cout << "  listen_ip:    Optional local IP to bind (default: 0.0.0.0). If omitted, bind to all interfaces." << std::endl;
    std::cout << "  listen_port:  Port to listen on (e.g., 8080)" << std::endl;
    std::cout << "  output_file:  Path to save the received file" << std::endl;
    std::cout << "  window_size:  Send/receive window size in bytes (default: 10240)" << std::endl;
    std::cout << "  loss_rate:    Packet loss rate (0.0-1.0, default: 0.0)" << std::endl;
}

int main(int argc, char* argv[]) {
    // 打开日志文件，重定向 stdout 和 stderr
    std::ofstream log_file("receiver.log", std::ios::app);
    if (!log_file.is_open()) {
        std::cerr << "Failed to open receiver.log" << std::endl;
        return 1;
    }
    std::streambuf* old_cout = std::cout.rdbuf(log_file.rdbuf());
    std::streambuf* old_cerr = std::cerr.rdbuf(log_file.rdbuf());

#ifdef _WIN32
    // 初始化Winsock
    WSADATA wsa_data;
    if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
        std::cerr << "WSAStartup failed" << std::endl;
        std::cout.rdbuf(old_cout);
        std::cerr.rdbuf(old_cerr);
        return 1;
    }
#endif

    if (argc < 3) {
        printUsage(argv[0]);
        std::cout.rdbuf(old_cout);
        std::cerr.rdbuf(old_cerr);
        return 1;
    }

    // 支持两种用法：
    // 1) receiver <listen_port> <output_file> [window_size] [loss_rate]
    // 2) receiver <listen_ip> <listen_port> <output_file> [window_size] [loss_rate]
    std::string listen_ip = ""; // 空字符串表示 INADDR_ANY
    uint16_t listen_port = 0;
    std::string output_file;
    uint32_t window_size = WINDOW_SIZE;
    double loss_rate = 0.0;

    if (argc >= 4) {
        // 如果提供至少 3 个参数，判断第一个参数是否为 IP（含 '.' 或 ':'），否则按旧用法解析
        bool firstLooksLikeIP = (strchr(argv[1], '.') != nullptr) || (strchr(argv[1], ':') != nullptr);
        if (firstLooksLikeIP) {
            listen_ip = argv[1];
            listen_port = (uint16_t)atoi(argv[2]);
            output_file = argv[3];
            if (argc > 4) window_size = (uint32_t)atoi(argv[4]);
            if (argc > 5) loss_rate = atof(argv[5]);
        } else {
            // 旧用法：argv[1]=port, argv[2]=output
            listen_ip = "";
            listen_port = (uint16_t)atoi(argv[1]);
            output_file = argv[2];
            if (argc > 3) window_size = (uint32_t)atoi(argv[3]);
            if (argc > 4) loss_rate = atof(argv[4]);
        }
    } else {
        // argc == 3
        listen_ip = "";
        listen_port = (uint16_t)atoi(argv[1]);
        output_file = argv[2];
    }

    std::cout << "=== RTP Receiver ===" << std::endl;
    std::cout << "Listen Port: " << listen_port << std::endl;
    std::cout << "Output File: " << output_file << std::endl;
    std::cout << "Window Size: " << window_size << " bytes" << std::endl;
    std::cout << "Loss Rate: " << (loss_rate * 100.0) << "%" << std::endl;
    std::cout << std::endl;

    // 创建接收端
    RTPReceiver receiver(window_size, loss_rate);
    receiver.enableDebugPrint(true);

    // 创建监听套接字（可选绑定IP）
    if (!receiver.listen(listen_ip.empty() ? nullptr : listen_ip.c_str(), listen_port)) {
        std::cerr << "Failed to listen on " << (listen_ip.empty() ? std::string("0.0.0.0") : listen_ip) << ":" << listen_port << std::endl;
        return 1;
    }

    std::cout << "Waiting for connection..." << std::endl;
    if (!receiver.waitForConnection()) {
        std::cerr << "Failed to establish connection" << std::endl;
        return 1;
    }
    std::cout << "Connection established" << std::endl << std::endl;

    // 接收文件（未知大小，等待连接关闭）
    std::cout << "Receiving file..." << std::endl;
    if (!receiver.receiveFile(output_file, 0)) {
        std::cerr << "Failed to receive file" << std::endl;
        std::cout.rdbuf(old_cout);
        std::cerr.rdbuf(old_cerr);
        return 1;
    }

    // 输出统计信息
    std::cout << std::endl << "=== Statistics ===" << std::endl;
    const Statistics& stats = receiver.getStats();
    std::cout << "Total sent bytes: " << stats.total_sent_bytes << std::endl;
    std::cout << "Total received bytes: " << stats.total_recv_bytes << std::endl;
    std::cout << "Total sent packets: " << stats.total_sent_packets << std::endl;
    std::cout << "Total received packets: " << stats.total_recv_packets << std::endl;
    std::cout << "Total retransmitted packets: " << stats.total_retrans_packets << std::endl;
    std::cout << "Total lost packets: " << stats.total_lost_packets << std::endl;
    
    // 计算并输出丢包率
    double packet_loss_rate = 0.0;
    if (stats.total_recv_packets > 0) {
        packet_loss_rate = (double)(stats.total_sent_packets - stats.total_recv_packets) / stats.total_recv_packets;
    }
    std::cout << "Packet Loss Rate: " << std::fixed << std::setprecision(4) << (packet_loss_rate * 100.0) << "%" << std::endl;
    
    // 输出RTT和RTO相关统计
    std::cout << std::endl << "=== Transmission Delay (RTT) ===" << std::endl;
    if (stats.rtt_samples > 0) {
        std::cout << "RTT Samples: " << stats.rtt_samples << std::endl;
        std::cout << "Min RTT: " << std::fixed << std::setprecision(2) << stats.min_rtt << " ms" << std::endl;
        std::cout << "Max RTT: " << std::fixed << std::setprecision(2) << stats.max_rtt << " ms" << std::endl;
        std::cout << "Average RTT: " << std::fixed << std::setprecision(2) << stats.avg_rtt << " ms" << std::endl;
        std::cout << "Final RTO: " << std::fixed << std::setprecision(0) << stats.current_rto << " ms" << std::endl;
    } else {
        std::cout << "No RTT samples collected" << std::endl;
    }
    
    std::cout << std::endl << "=== Performance ===" << std::endl;
    std::cout << "Elapsed time: " << std::fixed << stats.getElapsedTime() << " seconds" << std::endl;
    std::cout << "Throughput: " << std::fixed << stats.getThroughput() << " Mbps" << std::endl;

#ifdef _WIN32
    WSACleanup();
#endif

    // 恢复原始的输出流
    std::cout.rdbuf(old_cout);
    std::cerr.rdbuf(old_cerr);
    log_file.close();

    return 0;
}
