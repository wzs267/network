// Minimal TCP chat client for Windows (Winsock2)
//
// 本文件为最小可运行的聊天客户端：支持登录、发送消息（公聊/私聊）、接收并显示来自
// 服务器的 JSON 消息。客户端使用长度前缀 + JSON 的协议（与 server 相配套）。
// 使用 `recv_n` / `send_n` 保证短读/短写情况，使用接收线程不断打印服务器推送的消息。
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iostream>
#include <string>
#include <thread>
#include <atomic>

#pragma comment(lib, "Ws2_32.lib")

using namespace std;

string extract_json_field(const string& json, const string& key) {
    // 极简 JSON 提取，仅用于实验；查找形如 "key":"value" 的简单字段
    string pat = "\"" + key + "\":\"";
    size_t p = json.find(pat);
    if (p == string::npos) return string();
    p += pat.size();
    size_t q = json.find('"', p);
    if (q == string::npos) return string();
    return json.substr(p, q - p);
}

bool recv_n(SOCKET s, char* buf, int len) {
    int received = 0;
    while (received < len) {
        int r = recv(s, buf + received, len - received, 0);
        if (r == 0) return false; // closed
        if (r == SOCKET_ERROR) return false;
        received += r;
    }
    return true;
}

bool send_n(SOCKET s, const char* buf, int len) {
    int sent = 0;
    while (sent < len) {
        int r = send(s, buf + sent, len - sent, 0);
        if (r == SOCKET_ERROR) return false;
        sent += r;
    }
    return true;
}

void recv_loop(SOCKET sock, atomic<bool>& running, const string& client_name) {
    while (running) {
        uint32_t nl;
        if (!recv_n(sock, (char*)&nl, 4)) break;
        uint32_t len = ntohl(nl);
        if (len == 0 || len > 10*1024*1024) break;
        string payload;
        payload.resize(len);
        if (!recv_n(sock, &payload[0], (int)len)) break;
        // 解析消息类型并友好显示
        string typ = extract_json_field(payload, "type");
        if (typ == "MSG") {
            string from = extract_json_field(payload, "from");
            string to = extract_json_field(payload, "to");
            string body = extract_json_field(payload, "body");
            if (to == "ALL") {
                cout << "[广播] " << from << ": " << body << endl;
            } else {
                // 假设其他情况为群组消息，显示[群组名]
                cout << "[" << to << "] " << from << ": " << body << endl;
            }
        } else if (typ == "SERVER_NOTICE") {
            string body = extract_json_field(payload, "body");
            cout << body << endl;
        } else if (typ == "USERS_LIST") {
            string body = extract_json_field(payload, "body");
            cout << "在线用户: " << body << endl;
        } else if (typ == "GROUPS_LIST") {
            string body = extract_json_field(payload, "body");
            cout << "所在群聊:" << endl;
            // 解析 body: "group1:user1,user2;group2:user3"
            size_t pos = 0;
            while ((pos = body.find(';')) != string::npos) {
                string group_info = body.substr(0, pos);
                size_t colon = group_info.find(':');
                if (colon != string::npos) {
                    string group = group_info.substr(0, colon);
                    string members = group_info.substr(colon + 1);
                    cout << "  " << group << ": " << members << endl;
                }
                body.erase(0, pos + 1);
            }
            // 最后一个
            size_t colon = body.find(':');
            if (colon != string::npos) {
                string group = body.substr(0, colon);
                string members = body.substr(colon + 1);
                cout << "  " << group << ": " << members << endl;
            }
        } else {
            // 其他消息类型直接打印JSON
            cout << payload << endl;
        }
    }
    running = false;
}

int main(int argc, char* argv[]) {
    // 设置控制台输入和输出为UTF-8以正确显示中文
    SetConsoleCP(CP_UTF8);
    SetConsoleOutputCP(CP_UTF8);

    // 支持命令行指定 server_ip 和 port：
    // 用法: client.exe [server_ip] [port]
    string server_ip = "127.0.0.1";
    int port = 54000;
    if (argc >= 2) server_ip = string(argv[1]);
    if (argc >= 3) port = atoi(argv[2]);

    // 如果没有通过命令行传入，则交互式询问（可回车使用默认）
    if (argc < 2) {
        cout << "Server IP (default 127.0.0.1): ";
        string s; getline(cin, s);
        if (!s.empty()) server_ip = s;
    }
    if (argc < 3) {
        cout << "Server port (default 54000): ";
        string p; getline(cin, p);
        if (!p.empty()) {
            try { port = stoi(p); } catch (...) { port = 54000; }
        }
    }

    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2,2), &wsaData) != 0) {
        cerr << "WSAStartup failed\n";
        return 1;
    }

    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) {
        cerr << "socket failed\n";
        WSACleanup();
        return 1;
    }
    sockaddr_in srv;
    srv.sin_family = AF_INET;
    srv.sin_port = htons(port);
    // inet_pton may not be available in some MinGW; use inet_addr for simplicity
    srv.sin_addr.s_addr = inet_addr(server_ip.c_str());

    if (connect(sock, (sockaddr*)&srv, sizeof(srv)) == SOCKET_ERROR) {
        cerr << "connect failed\n";
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    cout << "Connected to server. Enter username: ";
    string name;
    getline(cin, name);
    // 发送 LOGIN 请求
    string login = string("{\"type\":\"LOGIN\",\"body\":\"") + name + "\"}";
    uint32_t n = (uint32_t)login.size();
    uint32_t nl = htonl(n);
    send_n(sock, (char*)&nl, 4);
    send_n(sock, login.c_str(), (int)n);

    // 等待服务器返回 LOGIN_ACK
    uint32_t anl;
    if (!recv_n(sock, (char*)&anl, 4)) {
        cerr << "no ack\n";
        closesocket(sock);
        WSACleanup();
        return 1;
    }
    uint32_t alen = ntohl(anl);
    string apayload; apayload.resize(alen);
    if (!recv_n(sock, &apayload[0], (int)alen)) {
        cerr << "no ack payload\n";
        closesocket(sock);
        WSACleanup();
        return 1;
    }
    // 输出服务器应答 JSON（供调试/测试），并检查是否失败
    cout << apayload << endl;
    if (apayload.find("FAIL") != string::npos) {
        cerr << "login failed\n";
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    atomic<bool> running(true);
    // 启动接收线程，持续接收并打印服务器发来的消息
    thread rthread(recv_loop, sock, ref(running), name);

    cout << "You can type messages. /quit to exit. Use /msg <user> <text> for private. /create_group <group> <user1,user2> to create group. /leave_group <group> to leave. /show_users to show online users. /show_inGroup to show your groups." << endl;
    while (running) {
        string line;
        if (!getline(cin, line)) break;
        // 退出命令：发送 LOGOUT 给服务器并退出
        if (line == "/quit") {
            string out = string("{\"type\":\"LOGOUT\"}");
            uint32_t m = (uint32_t)out.size();
            uint32_t ml = htonl(m);
            send_n(sock, (char*)&ml, 4);
            send_n(sock, out.c_str(), (int)m);
            break;
        }
        // 私聊命令：/msg <user> <text>
        if (line.rfind("/msg ", 0) == 0) {
            // format: /msg user message
            size_t p = line.find(' ', 5);
            if (p == string::npos) { cout << "invalid /msg" << endl; continue; }
            string user = line.substr(5, p - 5);
            string body = line.substr(p + 1);
            string msg = string("{\"type\":\"MSG\",\"to\":\"") + user + "\",\"body\":\"" + body + "\"}";
            uint32_t m = (uint32_t)msg.size();
            uint32_t ml = htonl(m);
            send_n(sock, (char*)&ml, 4);
            send_n(sock, msg.c_str(), (int)m);
        } else if (line.rfind("/create_group ", 0) == 0) {
            // /create_group group_name user1,user2,user3
            size_t p = line.find(' ', 14);
            if (p == string::npos) { cout << "invalid /create_group" << endl; continue; }
            string group = line.substr(14, p - 14);
            string members = line.substr(p + 1);
            string msg = string("{\"type\":\"CREATE_GROUP\",\"group\":\"") + group + "\",\"members\":\"" + members + "\"}";
            uint32_t m = (uint32_t)msg.size();
            uint32_t ml = htonl(m);
            send_n(sock, (char*)&ml, 4);
            send_n(sock, msg.c_str(), (int)m);
        } else if (line.rfind("/leave_group ", 0) == 0) {
            // /leave_group group_name
            string group = line.substr(13);
            string msg = string("{\"type\":\"LEAVE_GROUP\",\"group\":\"") + group + "\"}";
            uint32_t m = (uint32_t)msg.size();
            uint32_t ml = htonl(m);
            send_n(sock, (char*)&ml, 4);
            send_n(sock, msg.c_str(), (int)m);
        } else if (line == "/show_users") {
            // 显示所有在线用户
            string msg = "{\"type\":\"SHOW_USERS\"}";
            uint32_t m = (uint32_t)msg.size();
            uint32_t ml = htonl(m);
            send_n(sock, (char*)&ml, 4);
            send_n(sock, msg.c_str(), (int)m);
        } else if (line == "/show_inGroup") {
            // 显示自己所在的所有群聊和成员
            string msg = "{\"type\":\"SHOW_GROUPS\"}";
            uint32_t m = (uint32_t)msg.size();
            uint32_t ml = htonl(m);
            send_n(sock, (char*)&ml, 4);
            send_n(sock, msg.c_str(), (int)m);
        } else {
            string msg = string("{\"type\":\"MSG\",\"to\":\"ALL\",\"body\":\"") + line + "\"}";
            uint32_t m = (uint32_t)msg.size();
            uint32_t ml = htonl(m);
            send_n(sock, (char*)&ml, 4);
            send_n(sock, msg.c_str(), (int)m);
        }
    }

    // 正常退出前关闭 socket 并等待接收线程结束
    running = false;
    closesocket(sock);
    if (rthread.joinable()) rthread.join();
    WSACleanup();
    return 0;
}
