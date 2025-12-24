// Minimal TCP chat server for Windows (Winsock2)
//
// 本文件实现了一个最小可运行的聊天服务器：使用 TCP, 长度前缀 + JSON 格式。
// 主要功能：接收客户端 LOGIN/MSG/LOGOUT/HEARTBEAT 请求，维护在线客户端列表，
// 并把消息广播或单独转发给目标客户端。
// 实现细节：
//  - 网络读写均使用 length-prefix（4 字节网络字节序 uint32_t）
//  - 使用安全 read_n/write_n 函数处理短读/短写
//  - 使用 std::thread 为每个连接创建处理线程；使用 mutex 保护 client 列表
//  - JSON 解析采用非常简单的字符串提取（实验用途），生产环境应使用完整 JSON 库
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#include <mutex>
#include <algorithm>
#include <map>

#pragma comment(lib, "Ws2_32.lib")

using namespace std;

// 把 UTF-8 字符串打印到 Windows 控制台（转换为宽字符串并用 wcout）
void print_utf8(const string& s) {
    if (s.empty()) { wcout << L"" << endl; return; }
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, NULL, 0);
    if (len <= 0) { cout << s << endl; return; }
    std::wstring w;
    w.resize(len);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], len);
    // 去掉末尾的 null
    if (!w.empty() && w.back() == L'\0') w.pop_back();
    std::wcout << w << std::endl;
}

struct ClientInfo {
    SOCKET sock;
    string name;
};

vector<ClientInfo> clients;
mutex clients_mutex;

map<string, vector<string>> groups; // group_name -> list of usernames
mutex groups_mutex;

bool recv_n(SOCKET s, char* buf, int len) {
    int received = 0;
    // 循环读取直到填满 buf。TCP 为流式，可能发生短读。
    // 返回 false 表示连接关闭或发生错误。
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
    // 循环写直到所有数据发出。send 也可能短写。
    while (sent < len) {
        int r = send(s, buf + sent, len - sent, 0);
        if (r == SOCKET_ERROR) return false;
        sent += r;
    }
    return true;
}

void broadcast(const string& msg_json) {
    uint32_t n = (uint32_t)msg_json.size();
    uint32_t nl = htonl(n);
    // 发送前先锁住 clients 列表，逐个 write
    lock_guard<mutex> lk(clients_mutex);
    for (auto it = clients.begin(); it != clients.end(); ++it) {
        send_n(it->sock, (char*)&nl, 4);
        send_n(it->sock, msg_json.c_str(), (int)n);
    }
}
void send_to(SOCKET sock, const string& msg_json) {
    uint32_t n = (uint32_t)msg_json.size();
    // 写入长度前缀（网络字节序）然后写入 payload
    uint32_t nl = htonl(n);
    send_n(sock, (char*)&nl, 4);
    send_n(sock, msg_json.c_str(), (int)n);}
void send_to_group(const string& group_name, const string& msg_json) {
    lock_guard<mutex> lk(groups_mutex);
    if (groups.find(group_name) == groups.end()) return;
    auto& members = groups[group_name];
    lock_guard<mutex> lk2(clients_mutex);
    for (auto& uname : members) {
        for (auto& c : clients) {
            if (c.name == uname) {
                send_to(c.sock, msg_json);
                break;
            }
        }
    }
}

bool is_user_in_group(const string& uname, const string& group_name) {
    lock_guard<mutex> lk(groups_mutex);
    if (groups.find(group_name) == groups.end()) return false;
    auto& members = groups[group_name];
    return find(members.begin(), members.end(), uname) != members.end();
}

void add_user_to_group(const string& uname, const string& group_name) {
    lock_guard<mutex> lk(groups_mutex);
    if (groups.find(group_name) == groups.end()) {
        groups[group_name] = vector<string>();
    }
    auto& members = groups[group_name];
    if (find(members.begin(), members.end(), uname) == members.end()) {
        members.push_back(uname);
    }
}

void remove_user_from_group(const string& uname, const string& group_name) {
    lock_guard<mutex> lk(groups_mutex);
    if (groups.find(group_name) != groups.end()) {
        auto& members = groups[group_name];
        members.erase(remove(members.begin(), members.end(), uname), members.end());
        if (members.empty()) {
            groups.erase(group_name);
        }
    }
}

string make_server_notice(const string& text) {
    // 服务器通知包：用于把信息广播给所有在线用户（例如用户加入/离开/错误说明）
    // 表示格式：{"type":"SERVER_NOTICE","body":"..."}
    return string("{\"type\":\"SERVER_NOTICE\",\"body\":\"") + text + "\"}";
}

string extract_json_field(const string& json, const string& key) {
    // 极简 JSON 提取，仅用于实验；查找形如 "key":"value" 的简单字段
    // 注意：不支持转义字符或复杂 JSON 结构。
    string pat = "\"" + key + "\":\"";
    size_t p = json.find(pat);
    if (p == string::npos) return string();
    p += pat.size();
    size_t q = json.find('"', p);
    if (q == string::npos) return string();
    return json.substr(p, q - p);
}
// 注意：extract_json_field 只是一个极其简单的示例函数，主要用于实验教学场景。
// - 它不处理嵌套 JSON、转义字符、数字/布尔字段或数组。
// - 对于生产环境或更复杂的协议，请使用 cJSON、RapidJSON 或 nlohmann::json 等成熟库。
// - 另外，如果消息长度非常大或恶意构造的 JSON，建议做额外的长度和格式校验。

void remove_client(SOCKET s) {
        // remove_client 仅负责从内存在线列表删除 socket；不会关闭 socket、也不通知其他用户。
        // 在使用 remove_client 时通常要在上层调用 closesocket()，并广播通知（若需要）。
    lock_guard<mutex> lk(clients_mutex);
    auto it = find_if(clients.begin(), clients.end(), [&](const ClientInfo& c){ return c.sock == s; });
    if (it != clients.end()) clients.erase(it);
}

void handle_client(SOCKET client_sock) {
    // 初始阶段：等待客户端发送 LOGIN
    // 说明：这里采用阻塞式 recv 读取消息头和 payload，如果需要更复杂的连接管理
    // 可以在服务器主线程中使用 select/poll/epoll 或把 socket 设置为非阻塞并使用事件驱动模型。
    string client_name;
    while (true) {
        // 读取 4 字节长度前缀
        uint32_t nl;
        if (!recv_n(client_sock, (char*)&nl, 4)) break;
        uint32_t len = ntohl(nl);
        // 保护性检查：避免零长度或超大长度造成内存问题
        if (len == 0 || len > 10*1024*1024) break;
        string payload;
        payload.resize(len);
        if (!recv_n(client_sock, &payload[0], (int)len)) break;

        // 解析简单 JSON 字段 type
        string typ = extract_json_field(payload, "type");
        if (typ == "LOGIN") {
            string uname = extract_json_field(payload, "body");
            // 检查用户名是否被占用
            bool taken = false;
            {
                lock_guard<mutex> lk(clients_mutex);
                for (auto &c: clients) if (c.name == uname) { taken = true; break; }
            }
            if (taken || uname.empty()) {
                string ack = string("{\"type\":\"LOGIN_ACK\",\"body\":\"FAIL\",\"extra\":{\"reason\":\"name taken\"}}");
                send_to(client_sock, ack);
                // close
                break;
            } else {
                // 登录成功：把客户端加入在线列表并回复 ACK
                client_name = uname;
                {
                    lock_guard<mutex> lk(clients_mutex);
                    clients.push_back({client_sock, client_name});
                }
                string ack = string("{\"type\":\"LOGIN_ACK\",\"body\":\"OK\"}");
                send_to(client_sock, ack);
                // 广播服务器通知，提示有新用户加入
                string notice = make_server_notice(client_name + " joined");
                broadcast(notice);
                break; // go to main loop
            }
        } else {
            // unexpected before login
            break;
        }
    }

    // 如果没有在登录阶段设置用户名，则直接关闭连接并清理
    if (client_name.empty()) {
        closesocket(client_sock);
        remove_client(client_sock);
        return;
    }

    // main loop
    while (true) {
        // 开始主循环：不断读取客户端消息（MSG/LOGOUT/HEARTBEAT等）
        uint32_t nl;
        if (!recv_n(client_sock, (char*)&nl, 4)) break;  // 读取4字节长度前缀，如果失败则退出循环
        uint32_t len = ntohl(nl);  // 将网络字节序转换为主机字节序
        if (len == 0 || len > 10*1024*1024) break;  // 检查消息长度有效性，避免恶意或错误数据
        string payload;
        payload.resize(len);  // 为payload分配内存空间
        if (!recv_n(client_sock, &payload[0], (int)len)) break;  // 读取完整的消息payload
        // 日志打印接收到的原始 JSON payload（以UTF-8显示）
        //print_utf8(payload);
        string typ = extract_json_field(payload, "type");  // 从JSON中提取消息类型
        if (typ == "MSG") {
            // 处理消息发送请求
            string body = extract_json_field(payload, "body");  // 提取消息内容
            string to = extract_json_field(payload, "to");  // 提取目标（用户或群组）
            // 根据目标决定发送方式
            if (to.empty() || to == "ALL") {
                // 目标为空或为"ALL"，广播到所有在线用户
                string msg = string("{\"type\":\"MSG\",\"from\":\"") + client_name + "\",\"to\":\"ALL\",\"body\":\"" + body + "\"}";  // 构造广播消息JSON
                broadcast(msg);  // 调用广播函数
            } else if (is_user_in_group(client_name, to)) {
                // 如果目标是群组且发送者是成员，则发送到群组
                string msg = string("{\"type\":\"MSG\",\"from\":\"") + client_name + "\",\"to\":\"" + to + "\",\"body\":\"" + body + "\"}";  // 构造群组消息JSON
                send_to_group(to, msg);  // 调用群组发送函数
            } else {
                // 否则，尝试作为私聊发送给指定用户
                SOCKET dest = INVALID_SOCKET;  // 初始化目标socket为无效
                {
                    lock_guard<mutex> lk(clients_mutex);  // 锁定clients列表以线程安全访问
                    for (auto &c: clients) if (c.name == to) { dest = c.sock; break; }  // 查找目标用户的socket
                }
                if (dest != INVALID_SOCKET) {
                    // 找到目标用户，发送私聊消息
                    string msg = string("{\"type\":\"MSG\",\"from\":\"") + client_name + "\",\"to\":\"" + to + "\",\"body\":\"" + body + "\"}";  // 构造私聊消息JSON
                    send_to(dest, msg);  // 发送到目标socket
                } else {
                    // 目标用户不在线，发送通知给发送者
                    string notice = make_server_notice(string("user ") + to + " not online");  // 构造服务器通知
                    send_to(client_sock, notice);  // 发送通知
                }
            }
        } else if (typ == "CREATE_GROUP") {
            // 处理创建群组请求
            string group_name = extract_json_field(payload, "group");  // 提取群组名
            string members_str = extract_json_field(payload, "members");  // 提取成员列表字符串
            if (group_name.empty() || members_str.empty()) {
                // 群组名或成员列表为空，发送无效创建通知
                string notice = make_server_notice("Invalid group creation");
                send_to(client_sock, notice);
                continue;  // 跳过后续处理，继续循环
            }
            // 解析成员列表：假设以逗号分隔
            vector<string> members;
            size_t pos = 0;
            while ((pos = members_str.find(',')) != string::npos) {
                members.push_back(members_str.substr(0, pos));  // 添加成员名
                members_str.erase(0, pos + 1);  // 移除已处理的成员
            }
            members.push_back(members_str);  // 添加最后一个成员
            // 检查所有成员是否在线
            bool all_online = true;
            {
                lock_guard<mutex> lk(clients_mutex);  // 锁定clients列表
                for (auto& m : members) {
                    bool found = false;
                    for (auto& c : clients) {
                        if (c.name == m) { found = true; break; }  // 检查成员是否在线
                    }
                    if (!found) { all_online = false; break; }
                }
            }
            if (!all_online) {
                // 不是所有成员都在线，发送通知
                string notice = make_server_notice("Some members not online");
                send_to(client_sock, notice);
                continue;
            }
            // 创建群组
            {
                lock_guard<mutex> lk(groups_mutex);  // 锁定groups映射
                if (groups.find(group_name) != groups.end()) {
                    // 群组已存在，发送通知
                    string notice = make_server_notice("Group already exists");
                    send_to(client_sock, notice);
                    continue;
                }
                groups[group_name] = members;  // 添加新群组
            }
            // 通知所有群组成员群组已创建
            string notice = make_server_notice(string("Group ") + group_name + " created by " + client_name);
            send_to_group(group_name, notice);
        } else if (typ == "LEAVE_GROUP") {
            // 处理离开群组请求
            string group_name = extract_json_field(payload, "group");  // 提取群组名
            if (!is_user_in_group(client_name, group_name)) {
                // 用户不在该群组中，发送通知
                string notice = make_server_notice("You are not in this group");
                send_to(client_sock, notice);
                continue;
            }
            remove_user_from_group(client_name, group_name);  // 从群组中移除用户
            string notice = make_server_notice(client_name + " left group " + group_name);  // 构造离开通知
            send_to_group(group_name, notice);  // 通知群组成员
        } else if (typ == "LOGOUT") {
            // 处理用户登出请求
            string notice = make_server_notice(client_name + " left");  // 构造离开通知
            remove_client(client_sock);  // 从clients列表中移除
            broadcast(notice);  // 广播离开通知
            break;  // 退出主循环
        } else if (typ == "HEARTBEAT") {
            // 处理心跳包，当前忽略
            // TODO: 可在此记录时间戳，用于检测超时离线
        } else if (typ == "SHOW_USERS") {
            // 显示所有在线用户
            string users_list;
            {
                lock_guard<mutex> lk(clients_mutex);
                for (size_t i = 0; i < clients.size(); ++i) {
                    if (i > 0) users_list += ",";
                    users_list += clients[i].name;
                }
            }
            string response = string("{\"type\":\"USERS_LIST\",\"body\":\"") + users_list + "\"}";
            send_to(client_sock, response);
        } else if (typ == "SHOW_GROUPS") {
            // 显示用户所在群聊和成员
            string groups_list;
            {
                lock_guard<mutex> lk(groups_mutex);
                for (auto& g : groups) {
                    if (find(g.second.begin(), g.second.end(), client_name) != g.second.end()) {
                        if (!groups_list.empty()) groups_list += ";";
                        groups_list += g.first + ":";
                        for (size_t i = 0; i < g.second.size(); ++i) {
                            if (i > 0) groups_list += ",";
                            groups_list += g.second[i];
                        }
                    }
                }
            }
            string response = string("{\"type\":\"GROUPS_LIST\",\"body\":\"") + groups_list + "\"}";
            send_to(client_sock, response);
        } else {
            // 未知消息类型，忽略或记录
            // 建议返回服务器通知或记录日志
        }
    }

    // 关闭 socket 并从在线列表中移除
    closesocket(client_sock);
    remove_client(client_sock);
}

int main(int argc, char* argv[]) {
    // 设置控制台输入输出为 UTF-8，确保中文在服务器端输出正常显示
    SetConsoleCP(CP_UTF8);
    SetConsoleOutputCP(CP_UTF8);

    // Winsock 初始化需要一个 WSADATA 结构体来返回支持的版本信息
    WSADATA wsaData;
    // 启动 Winsock（Windows 专用），版本 2.2；失败则无法使用 socket API
    if (WSAStartup(MAKEWORD(2,2), &wsaData) != 0) {
        cerr << "WSAStartup failed\n";
        return 1;
    }

    // 支持通过命令行或交互式指定绑定IP和端口
    // 用法: server.exe [port] [bind_ip]
    int port = 54000;
    string bind_ip = "0.0.0.0"; // 默认绑定到所有地址
    if (argc >= 2) port = atoi(argv[1]);
    if (argc >= 3) bind_ip = string(argv[2]);
    if (argc < 2) {
        // 交互式询问（可回车使用默认）
        cout << "Bind port (default 54000): ";
        string p; getline(cin, p);
        if (!p.empty()) { try { port = stoi(p); } catch(...) { port = 54000; } }
        cout << "Bind IP (default 0.0.0.0): ";
        string ip; getline(cin, ip);
        if (!ip.empty()) bind_ip = ip;
    }

    // 创建一个 TCP socket，用于监听传入连接
    SOCKET listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    // 如果 socket 创建失败，打印错误并退出
    if (listen_sock == INVALID_SOCKET) {
        cerr << "socket failed\n";
        WSACleanup();
        return 1;
    }

    // 填充 sockaddr_in 结构：IPv4，绑定到指定 IP 与端口
    sockaddr_in srv;
    srv.sin_family = AF_INET;                 // IPv4
    srv.sin_addr.s_addr = inet_addr(bind_ip.c_str());
    srv.sin_port = htons(port);              // 服务器监听端口（主机字节序->网络字节序）

    // 可选：设置 SO_REUSEADDR，让 bind 在短时间重启时不会提示“地址已被占用”
    int opt = 1;
    setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));

    // 绑定 socket 到上面设置的地址与端口；失败通常表示端口被占用或权限不足
    if (bind(listen_sock, (sockaddr*)&srv, sizeof(srv)) == SOCKET_ERROR) {
        cerr << "bind failed\n";
        closesocket(listen_sock);
        WSACleanup();
        return 1;
    }

    // 把 socket 设为监听状态，SOMAXCONN 表示使用系统最大等待连接队列长度
    if (listen(listen_sock, SOMAXCONN) == SOCKET_ERROR) {
        cerr << "listen failed\n";
        closesocket(listen_sock);
        WSACleanup();
        return 1;
    }

    // 输出提示，服务器开始监听
    cout << "Server listening on " << bind_ip << ":" << port << endl;
    // 主循环：不断 accept 新的客户端连接
    while (true) {
        sockaddr_in cli;
        int cli_len = sizeof(cli);
        // accept 会阻塞直到有新连接进来，返回一个新的 socket 用于和该客户端通信
        SOCKET client = accept(listen_sock, (sockaddr*)&cli, &cli_len);
        if (client == INVALID_SOCKET) continue;
        // 为每个连接创建一个线程去处理该客户端的消息（read/parse/forward）
        // detach 表示让线程在后台运行，不在 main 中 join
        thread t(handle_client, client);
        t.detach();
    }

    // 清理：关闭监听 socket 并卸载 Winsock
    closesocket(listen_sock);
    WSACleanup();
    return 0;
}
