#include "rtp_sender.h" // 引入发送端类头文件
#include <iostream>      // 标准输入输出
#include <fstream>       // 文件流
#include <iomanip>       // 输出格式控制
#include <string>        // std::string
#include <cstring>       // C 字符串处理

#ifdef _WIN32
#include <winsock2.h>    // Windows Sockets
#pragma comment(lib, "ws2_32.lib") // 链接 Winsock 库
#endif

// 打印程序使用说明
void printUsage(const char* program_name) {
    std::cout << "Usage: " << program_name << " <server_ip> <server_port> <file_path> "
              << "[window_size] [loss_rate]" << std::endl; // 显示参数格式
    std::cout << "  server_ip:    IP address of the receiver (e.g., 127.0.0.1)" << std::endl; // 说明server_ip
    std::cout << "  server_port:  Port number of the receiver (e.g., 8080)" << std::endl;    // 说明server_port
    std::cout << "  file_path:    Path to the file to send" << std::endl;                  // 说明file_path
    std::cout << "  window_size:  Send/receive window size in bytes (default: 10240)" << std::endl; // 说明window_size
    std::cout << "  loss_rate:    Packet loss rate (0.0-1.0, default: 0.0)" << std::endl;   // 说明loss_rate
}

int main(int argc, char* argv[]) {
    // 打开日志文件，重定向 stdout 和 stderr
    std::ofstream log_file("sender.log", std::ios::app);
    if (!log_file.is_open()) {
        std::cerr << "Failed to open sender.log" << std::endl;
        return 1;
    }
    std::streambuf* old_cout = std::cout.rdbuf(log_file.rdbuf());
    std::streambuf* old_cerr = std::cerr.rdbuf(log_file.rdbuf());

#ifdef _WIN32
    // 初始化 Winsock（仅 Windows）
    WSADATA wsa_data; // Winsock 初始化结构
    if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
        std::cerr << "WSAStartup failed" << std::endl; // 初始化失败
        std::cout.rdbuf(old_cout);
        std::cerr.rdbuf(old_cerr);
        return 1; // 退出
    }
#endif

    if (argc < 4) {
        printUsage(argv[0]); // 参数不足则打印用法
        std::cout.rdbuf(old_cout);
        std::cerr.rdbuf(old_cerr);
        return 1; // 退出
    }

    const char* server_ip = argv[1];                     // 接收端IP
    uint16_t server_port = (uint16_t)atoi(argv[2]);      // 接收端端口
    const std::string file_path = argv[3];               // 待发送文件路径

    uint32_t window_size = WINDOW_SIZE; // 默认窗口大小
    double loss_rate = 0.0;             // 默认丢包率

    if (argc > 4) {
        window_size = (uint32_t)atoi(argv[4]); // 可选窗口参数
    }
    if (argc > 5) {
        loss_rate = atof(argv[5]); // 可选丢包率参数
    }

    std::cout << "=== RTP Sender ===" << std::endl;                        // 标题
    std::cout << "Server: " << server_ip << ":" << server_port << std::endl; // 显示目标
    std::cout << "File: " << file_path << std::endl;                      // 显示文件
    std::cout << "Window Size: " << window_size << " bytes" << std::endl; // 显示窗口
    std::cout << "Loss Rate: " << (loss_rate * 100.0) << "%" << std::endl; // 显示丢包率
    std::cout << std::endl;

    // 创建发送端实例
    RTPSender sender(window_size, loss_rate); // 构造函数设置窗口/丢包率
    sender.enableDebugPrint(true);            // 打开调试打印

    // 连接到接收端（建立三次握手）
    std::cout << "Connecting to receiver..." << std::endl;
    if (!sender.connect(server_ip, server_port)) {
        std::cerr << "Failed to connect" << std::endl; // 连接失败
#ifdef _WIN32
        WSACleanup(); // 清理 Winsock
#endif
        return 1; // 退出
    }
    std::cout << "Connection established" << std::endl << std::endl; // 连接成功

    // 将文件加载到内存
    if (!sender.loadFile(file_path)) {
        std::cerr << "Failed to load file" << std::endl; // 文件加载失败
        sender.disconnect(); // 断开连接
#ifdef _WIN32
        WSACleanup();
#endif
        return 1; // 退出
    }

    // 开始发送文件
    std::cout << "Sending file..." << std::endl;
    if (!sender.sendAllData()) {
        std::cerr << "Failed to send file" << std::endl; // 发送失败
        sender.disconnect(); // 断开连接
#ifdef _WIN32
        WSACleanup();
#endif
        return 1; // 退出
    }

    std::cout << "Waiting for acknowledgements..." << std::endl;
    std::this_thread::sleep_for(std::chrono::seconds(2)); // 等待短暂时间以收齐ACK

    // 关闭连接（四次挥手）
    std::cout << "Closing connection..." << std::endl;
    sender.disconnect(); // 发起断开

    // 输出统计信息（传输完成后）
    std::cout << std::endl << "=== Statistics ===" << std::endl;
    const Statistics& stats = sender.getStats(); // 获取统计结构
    std::cout << "Total sent bytes: " << stats.total_sent_bytes << std::endl;           // 发送字节数
    std::cout << "Total received bytes: " << stats.total_recv_bytes << std::endl;       // 接收（对端）报文统计
    std::cout << "Total sent packets: " << stats.total_sent_packets << std::endl;       // 发送包数
    std::cout << "Total received packets: " << stats.total_recv_packets << std::endl;   // 接收包数
    std::cout << "Total retransmitted packets: " << stats.total_retrans_packets << std::endl; // 重传数
    std::cout << "Total lost packets: " << stats.total_lost_packets << std::endl;       // 丢包数（模拟）
    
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
    std::cout << "Elapsed time: " << std::fixed << stats.getElapsedTime() << " seconds" << std::endl; // 总时间
    std::cout << "Throughput: " << std::fixed << stats.getThroughput() << " Mbps" << std::endl;        // 吞吐率

#ifdef _WIN32
    WSACleanup(); // 清理 Winsock（Windows）
#endif
    // 恢复原始的输出流
    std::cout.rdbuf(old_cout);
    std::cerr.rdbuf(old_cerr);
    log_file.close();
    return 0; // 正常退出
}
