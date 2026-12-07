#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <esp_log.h>
#include <esp_timer.h>
#include "http_client.h"
#include "network_interface.h"

static const char *TAG = "HttpClient";

int HttpClient::RemainingTimeoutMs() const {
    if (!request_deadline_us_) return timeout_ms_;
    return int(std::max<int64_t>(0, std::min<int64_t>(timeout_ms_, (request_deadline_us_ - esp_timer_get_time()) / 1000)));
}

HttpClient::HttpClient(NetworkInterface* network, int connect_id) : network_(network), connect_id_(connect_id) {
    event_group_handle_ = xEventGroupCreate();
}

HttpClient::~HttpClient() {
    // 先唤醒可能堵在 OnTcpData 里的接收任务，再 join。tcp_ 最后析构是第二道防线。
    connected_ = false;
    eof_ = true;
    write_cv_.notify_all();
    cv_.notify_all();
    if (tcp_) {
        tcp_->Disconnect();
        tcp_.reset();
    }
    if (event_group_handle_ != nullptr) {
        vEventGroupDelete(event_group_handle_);
        event_group_handle_ = nullptr;
    }
}

void HttpClient::SetTimeout(int timeout_ms) {
    timeout_ms_ = timeout_ms;
}

void HttpClient::SetHeader(const std::string& key, const std::string& value) {
    // 转换key为小写用于存储和查找，但保留原始key用于输出
    std::string lower_key = key;
    std::transform(lower_key.begin(), lower_key.end(), lower_key.begin(), ::tolower);
    headers_[lower_key] = HeaderEntry(key, value);
}

void HttpClient::SetContent(std::string&& content) {
    content_ = std::move(content);
}

void HttpClient::SetKeepAlive(bool enable) {
    keep_alive_ = enable;
}

bool HttpClient::IsConnectionReusable(const std::string& host, int port) const {
    // 检查是否可以复用连接：
    // 1. 已连接
    // 2. host 和 port 相同
    // 3. 没有连接错误
    // 4. 上一次响应支持 Keep-Alive
    // 5. 上一次请求已完成（数据已接收完整）
    return connected_ && 
           host_ == host && 
           port_ == port && 
           !connection_error_ &&
           server_keep_alive_ &&
           IsDataComplete();
}

bool HttpClient::ParseUrl(const std::string& url) {
    // 解析 URL: protocol://host:port/path
    size_t protocol_end = url.find("://");
    if (protocol_end == std::string::npos) {
        return false;
    }

    protocol_ = url.substr(0, protocol_end);
    std::transform(protocol_.begin(), protocol_.end(), protocol_.begin(), ::tolower);

    size_t host_start = protocol_end + 3;
    size_t path_start = url.find_first_of("/?", host_start);
    size_t port_start = url.find(":", host_start);

    // 默认端口
    if (protocol_ == "https") {
        port_ = 443;
    } else {
        port_ = 80;
    }

    if (path_start == std::string::npos) {
        path_ = "/";
        if (port_start != std::string::npos) {
            host_ = url.substr(host_start, port_start - host_start);
            std::string port_str = url.substr(port_start + 1);
            char* endptr;
            long port = strtol(port_str.c_str(), &endptr, 10);
            if (endptr != port_str.c_str() && *endptr == '\0' && port > 0 && port <= 65535) {
                port_ = static_cast<int>(port);
            } else {
                ESP_LOGE(TAG, "Invalid port");
                return false;
            }
        } else {
            host_ = url.substr(host_start);
        }
    } else {
        path_ = url.substr(path_start);
        if (path_.front() == '?') {
            path_.insert(0, "/");
        }
        if (port_start != std::string::npos && port_start < path_start) {
            host_ = url.substr(host_start, port_start - host_start);
            std::string port_str = url.substr(port_start + 1, path_start - port_start - 1);
            char* endptr;
            long port = strtol(port_str.c_str(), &endptr, 10);
            if (endptr != port_str.c_str() && *endptr == '\0' && port > 0 && port <= 65535) {
                port_ = static_cast<int>(port);
            } else {
                ESP_LOGE(TAG, "Invalid port");
                return false;
            }
        } else {
            host_ = url.substr(host_start, path_start - host_start);
        }
    }

    return true;
}

std::string HttpClient::BuildHttpRequest() {
    std::string request;

    // 请求行
    request += method_ + " " + path_ + " HTTP/1.1\r\n";

    // Host 头
    request += "Host: " + host_;
    if ((protocol_ == "http" && port_ != 80) || (protocol_ == "https" && port_ != 443)) {
        request += ":" + std::to_string(port_);
    }
    request += "\r\n";

    // 用户自定义头部（使用原始key输出）
    for (const auto& [lower_key, header_entry] : headers_) {
        request += header_entry.original_key + ": " + header_entry.value + "\r\n";
    }

    // 内容相关头部（仅在用户未设置时添加）
    bool user_set_content_length = headers_.find("content-length") != headers_.end();
    bool user_set_transfer_encoding = headers_.find("transfer-encoding") != headers_.end();
    bool has_content = content_.has_value() && !content_->empty();
    if (has_content && !user_set_content_length) {
        request += "Content-Length: " + std::to_string(content_->size()) + "\r\n";
    } else if ((method_ == "POST" || method_ == "PUT") && !user_set_content_length && !user_set_transfer_encoding) {
        if (request_chunked_) {
            request += "Transfer-Encoding: chunked\r\n";
        } else {
            request += "Content-Length: 0\r\n";
        }
    }

    // 连接控制（仅在用户未设置时添加）
    if (headers_.find("connection") == headers_.end()) {
        if (keep_alive_) {
            request += "Connection: keep-alive\r\n";
        } else {
            request += "Connection: close\r\n";
        }
    }

    // 结束头部
    request += "\r\n";

    // 请求体
    if (has_content) {
        request += *content_;
    }

    return request;
}

bool HttpClient::Open(const std::string& method, const std::string& url) {
    if (!event_group_handle_) {
        last_error_ = ENOMEM;
        ESP_LOGE(TAG, "operation=open stage=event_group result=no_memory");
        return false;
    }
    if (cancelled_.load()) return false;
    method_ = method;
    url_ = url;
    
    if (!ParseUrl(url)) {
        return false;
    }

    // 检查是否可以复用现有连接
    bool can_reuse = IsConnectionReusable(host_, port_);
    
    if (can_reuse) {
        // 只重置请求状态，不关闭连接（不会清空 content_）
        ResetRequestState();
    } else {
        // 旧连接即使已被对端关掉，也要 join 接收任务，再换新的 Tcp 对象
        if (tcp_) {
            connected_ = false;
            write_cv_.notify_all();
            cv_.notify_all();
            tcp_->Disconnect();
        }
        
        // 重置所有状态（不会清空 content_）
        ResetRequestState();
        
        // 建立新的 TCP 连接
        if (protocol_ == "https") {
            tcp_ = network_->CreateSsl(connect_id_);
        } else {
            tcp_ = network_->CreateTcp(connect_id_);
        }

        if (!tcp_ || cancelled_.load()) return false;
        if (request_deadline_us_) {
            tcp_->SetRequestDeadline(request_deadline_us_);
        }

        if (!ca_pem_.empty() && !tcp_->SetCaCertificate(ca_pem_)) {
            last_error_ = ENOTSUP;
            return false;
        }

        // 设置 TCP 数据接收回调
        tcp_->OnStream([this](const std::string& data) {
            OnTcpData(data);
        });

        // 设置 TCP 断开连接回调
        tcp_->OnDisconnected([this]() {
            OnTcpDisconnected();
        });
        
        if (!tcp_->Connect(host_, port_)) {
            last_error_ = tcp_->GetLastError();
            ESP_LOGE(TAG, "TCP connection failed, code=0x%x", last_error_.load());
            return false;
        }
        
        connected_ = true;
    }
    
    if (cancelled_.load()) return false;
    request_chunked_ = (method_ == "POST" || method_ == "PUT") && !content_.has_value();

    // 构建并发送 HTTP 请求
    std::string http_request = BuildHttpRequest();
    if (tcp_->Send(http_request) <= 0) {
        ESP_LOGE(TAG, "Send HTTP request failed");
        connected_ = false;
        write_cv_.notify_all();
        cv_.notify_all();
        tcp_->Disconnect();
        return false;
    }

    // 发送完成后清空 content_ 和 headers_，避免下次请求误用
    content_ = std::nullopt;
    headers_.clear();

    return true;
}

void HttpClient::Cancel() {
    // Never reset/disconnect tcp_ concurrently with the owning worker.
    {
        std::lock_guard<std::mutex> lock(read_mutex_);
        cancelled_.store(true);
    }
    write_cv_.notify_all();
    // 先唤醒背压等待，再等待接收回调退出，避免反向持锁。
    {
        std::lock_guard<std::mutex> lock(mutex_);
    }
    cv_.notify_all();
    xEventGroupSetBits(event_group_handle_, EC801E_HTTP_EVENT_ERROR);
}

void HttpClient::Close() {
    connected_ = false;
    server_keep_alive_ = false;
    eof_ = true;
    write_cv_.notify_all();
    cv_.notify_all();
    if (tcp_) {
        // 必须 join：connected_ 为 false 只表示对端已关，接收任务可能还在回调里
        tcp_->Disconnect();
        tcp_.reset();  // 避免析构再 Disconnect 一次
        ESP_LOGI(TAG, "HTTP connection closed");
    }
}

void HttpClient::OnTcpData(const std::string& data) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (connection_error_.load() || cancelled_.load()) {
        return;
    }

    if (cancelled_.load()) return;
    if ((parse_state_ == ParseState::STATUS_LINE || parse_state_ == ParseState::HEADERS ||
         parse_state_ == ParseState::CHUNK_SIZE || parse_state_ == ParseState::CHUNK_TRAILER) &&
        (data.size() > 16384 || rx_buffer_.size() > 16384 - data.size())) {
        SetError();
        return;
    }
    rx_buffer_.append(data);
    ProcessReceivedData();
    cv_.notify_one();
}

void HttpClient::OnTcpDisconnected() {
    std::lock_guard<std::mutex> lock(mutex_);
    connected_ = false;
    server_keep_alive_ = false;  // 连接断开，重置 Keep-Alive 标志

    // 检查数据是否完整接收
    if (!cancelled_.load() && headers_received_ && !IsDataComplete()) {
        // 如果已接收头部但数据不完整，标记为连接错误
        connection_error_ = true;
        ESP_LOGE(TAG, "Connection closed prematurely, expected %u bytes but only received %u bytes",
                 content_length_, total_body_received_);
    } else {
        // 数据完整或还未开始接收响应体，正常结束
        eof_ = true;
    }

    cv_.notify_all();  // 通知所有等待的读取操作
}

void HttpClient::ProcessReceivedData() {
    while (!rx_buffer_.empty() && parse_state_ != ParseState::COMPLETE) {
        switch (parse_state_) {
            case ParseState::STATUS_LINE: {
                if (!HasCompleteLine(rx_buffer_)) return;  // 需要更多数据

                std::string line = GetNextLine(rx_buffer_);
                header_bytes_ += line.size() + 2;

                if (ParseStatusLine(line)) {
                    parse_state_ = ParseState::HEADERS;
                } else {
                    SetError();
                    return;
                }
                break;
            }

            case ParseState::HEADERS: {
                if (!HasCompleteLine(rx_buffer_)) return;  // 需要更多数据

                std::string line = GetNextLine(rx_buffer_);
                header_bytes_ += line.size() + 2;
                if (header_bytes_ > 16384) {
                    SetError();
                    return;
                }

                // 检查是否为空行（头部结束标记）
                // GetNextLine 已经移除了 \r，所以空行就是 empty()
                if (line.empty()) {
                    // 检查服务器是否支持 Keep-Alive
                    auto conn_it = response_headers_.find("connection");
                    if (conn_it != response_headers_.end()) {
                        std::string conn_value = conn_it->second.value;
                        std::transform(conn_value.begin(), conn_value.end(), conn_value.begin(), ::tolower);
                        if (conn_value.find("keep-alive") != std::string::npos) {
                            server_keep_alive_ = true;
                        } else if (conn_value.find("close") != std::string::npos) {
                            server_keep_alive_ = false;
                        }
                    }
                    
                    // 检查是否为 chunked 编码
                    auto it = response_headers_.find("transfer-encoding");
                    if (it != response_headers_.end() &&
                        it->second.value.find("chunked") != std::string::npos) {
                        response_chunked_ = true;
                        parse_state_ = ParseState::CHUNK_SIZE;
                    } else {
                        parse_state_ = ParseState::BODY;
                        auto cl_it = response_headers_.find("content-length");
                        if (cl_it != response_headers_.end()) {
                            char* endptr;
                            unsigned long length = strtoul(cl_it->second.value.c_str(), &endptr, 10);
                            if (endptr != cl_it->second.value.c_str() && *endptr == '\0') {
                                content_length_ = static_cast<size_t>(length);
                            } else {
                                ESP_LOGE(TAG, "Invalid Content-Length");
                                content_length_ = 0;
                            }
                        }
                    }
                    if (method_ == "HEAD" || status_code_ == 204 || status_code_ == 304) {
                        parse_state_ = ParseState::COMPLETE;
                        eof_ = true;
                    }
                    // 头部结束
                    headers_received_ = true;
                    xEventGroupSetBits(event_group_handle_, EC801E_HTTP_EVENT_HEADERS_RECEIVED);
                } else {
                    if (!ParseHeaderLine(line)) {
                        SetError();
                        return;
                    }
                }
                break;
            }

            case ParseState::BODY: {
                ParseRegularBody(rx_buffer_);
                break;
            }

            case ParseState::CHUNK_SIZE: {
                if (!HasCompleteLine(rx_buffer_)) return;  // 需要更多数据

                std::string line = GetNextLine(rx_buffer_);

                chunk_size_ = ParseChunkSize(line);
                if (connection_error_.load()) {
                    return;
                }
                chunk_received_ = 0;

                if (chunk_size_ == 0) {
                    parse_state_ = ParseState::CHUNK_TRAILER;
                } else {
                    parse_state_ = ParseState::CHUNK_DATA;
                }
                break;
            }

            case ParseState::CHUNK_DATA: {
                size_t available = std::min(rx_buffer_.size(), chunk_size_ - chunk_received_);
                if (available > 0) {
                    std::string chunk_data = rx_buffer_.substr(0, available);
                    AddBodyData(std::move(chunk_data));
                    total_body_received_ += available;
                    rx_buffer_.erase(0, available);
                    chunk_received_ += available;

                    if (chunk_received_ == chunk_size_) {
                        parse_state_ = ParseState::CHUNK_CRLF;
                    }
                }
                if (available == 0) return;  // 需要更多数据
                break;
            }

            case ParseState::CHUNK_CRLF: {
                if (rx_buffer_.size() < 2) {
                    return;
                }
                if (rx_buffer_.compare(0, 2, "\r\n") != 0) {
                    SetError();
                    return;
                }
                rx_buffer_.erase(0, 2);
                parse_state_ = ParseState::CHUNK_SIZE;
                break;
            }

            case ParseState::CHUNK_TRAILER: {
                if (!HasCompleteLine(rx_buffer_)) return;  // 需要更多数据

                std::string line = GetNextLine(rx_buffer_);

                if (line.empty()) {
                    parse_state_ = ParseState::COMPLETE;
                    eof_ = true;
                    xEventGroupSetBits(event_group_handle_, EC801E_HTTP_EVENT_COMPLETE);
                }
                // 忽略 trailer 头部
                break;
            }

            case ParseState::COMPLETE:
                return;
        }
    }

    // 检查是否完成（非 chunked 模式）
    if (parse_state_ == ParseState::BODY && !response_chunked_ &&
        content_length_ > 0 && total_body_received_ >= content_length_) {
        parse_state_ = ParseState::COMPLETE;
        eof_ = true;
        xEventGroupSetBits(event_group_handle_, EC801E_HTTP_EVENT_COMPLETE);
    }
}

bool HttpClient::ParseStatusLine(const std::string& line) {
    // HTTP/1.1 200 OK
    const char* whitespace = " \t\r\n\f\v";
    const size_t version = line.find_first_not_of(whitespace);
    if (version == std::string::npos) return false;
    const size_t end_version = line.find_first_of(whitespace, version);
    if (end_version == std::string::npos) return false;
    const size_t begin_status = line.find_first_not_of(whitespace, end_version);
    if (begin_status == std::string::npos) return false;
    const size_t end_status = line.find_first_of(whitespace, begin_status);
    const std::string status_str = line.substr(begin_status, end_status - begin_status);

    // 安全地解析状态码
    char* endptr;
    long status = strtol(status_str.c_str(), &endptr, 10);

    if (endptr == status_str.c_str() || *endptr != '\0' || status < 100 || status > 999) {
        ESP_LOGE(TAG, "Parse status code failed");
        return false;
    }

    status_code_ = static_cast<int>(status);
    return true;
}

bool HttpClient::ParseHeaderLine(const std::string& line) {
    size_t colon_pos = line.find(':');
    if (colon_pos == std::string::npos) {
        return false;
    }

    std::string key = line.substr(0, colon_pos);
    std::string value = line.substr(colon_pos + 1);

    // 去除前后空格
    key.erase(0, key.find_first_not_of(" \t"));
    key.erase(key.find_last_not_of(" \t") + 1);
    value.erase(0, value.find_first_not_of(" \t"));
    value.erase(value.find_last_not_of(" \t\r\n") + 1);

    // 转换为小写键名用于存储和查找，同时保存原始key
    std::string lower_key = key;
    std::transform(lower_key.begin(), lower_key.end(), lower_key.begin(), ::tolower);

    response_headers_[lower_key] = HeaderEntry(key, value);

    return true;
}

void HttpClient::ParseRegularBody(const std::string& data) {
    if (!data.empty()) {
        AddBodyData(data);  // 使用新的方法添加数据
        total_body_received_ += data.size();  // 累加接收的字节数
        rx_buffer_.clear();
    }
}

size_t HttpClient::ParseChunkSize(const std::string& chunk_size_line) {
    // 解析 chunk size（十六进制）
    std::string size_str = chunk_size_line;

    // 移除 CRLF 和任何扩展
    size_t semi_pos = size_str.find(';');
    if (semi_pos != std::string::npos) {
        size_str = size_str.substr(0, semi_pos);
    }

    size_str.erase(size_str.find_last_not_of(" \t\r\n") + 1);

    if (size_str.empty() || !std::isxdigit(static_cast<unsigned char>(size_str.front()))) {
        SetError();
        return 0;
    }
    // 安全地解析十六进制 chunk 大小
    char* endptr;
    errno = 0;
    unsigned long chunk_size = strtoul(size_str.c_str(), &endptr, 16);

    if (endptr == size_str.c_str() || *endptr != '\0' || errno == ERANGE) {
        SetError();
        return 0;
    }

    return static_cast<size_t>(chunk_size);
}

std::string HttpClient::GetNextLine(std::string& buffer) {
    size_t pos = buffer.find('\n');
    if (pos == std::string::npos) {
        return "";  // 没有完整的行
    }

    std::string line = buffer.substr(0, pos);
    buffer.erase(0, pos + 1);

    // 移除 CR
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }

    return line;
}

bool HttpClient::HasCompleteLine(const std::string& buffer) {
    return buffer.find('\n') != std::string::npos;
}

void HttpClient::SetError() {
    connection_error_ = true;
    last_error_ = EPROTO;
    cv_.notify_all();
    ESP_LOGE(TAG, "operation=parse result=invalid_response");
    xEventGroupSetBits(event_group_handle_, EC801E_HTTP_EVENT_ERROR);
}

int HttpClient::Read(char* buffer, size_t buffer_size) {
    if (cancelled_.load()) return -1;
    std::unique_lock<std::mutex> read_lock(read_mutex_);
    if (cancelled_.load()) return -1;

    // 如果连接异常断开，返回错误
    if (connection_error_) {
        return -1;
    }

    // 如果已经到达文件末尾且没有更多数据，返回0
    if (eof_ && body_chunks_.empty()) {
        return 0;
    }

    // 如果有数据可读，直接返回
    while (!body_chunks_.empty()) {
        auto& front_chunk = body_chunks_.front();
        size_t bytes_read = front_chunk.read(buffer, buffer_size);

        if (bytes_read > 0) {
            // 如果当前chunk已读完，移除它
            if (front_chunk.empty()) {
                body_chunks_.pop_front();
            }
            // 通知等待的写入操作
            write_cv_.notify_one();
            return static_cast<int>(bytes_read);
        }

        // 如果chunk为空，移除它并继续下一个
        body_chunks_.pop_front();
    }

    // 如果连接已断开，检查是否有错误
    if (!connected_) {
        if (connection_error_) {
            return -1;  // 连接异常断开
        }
        return 0;  // 正常结束
    }

    // 等待数据或连接关闭
    auto timeout = std::chrono::milliseconds(RemainingTimeoutMs());
    bool received = cv_.wait_for(read_lock, timeout, [this] {
        return cancelled_.load() || !body_chunks_.empty() || eof_ || !connected_ || connection_error_;
    });

    if (cancelled_.load()) return -1;
    if (!received) {
        last_error_ = ETIMEDOUT;
        ESP_LOGW(TAG, "operation=receive stage=body result=timeout");
        return -1;
    }

    // 再次检查连接错误状态
    if (connection_error_) {
        return -1;
    }

    // 再次检查是否有数据可读
    while (!body_chunks_.empty()) {
        auto& front_chunk = body_chunks_.front();
        size_t bytes_read = front_chunk.read(buffer, buffer_size);

        if (bytes_read > 0) {
            // 如果当前chunk已读完，移除它
            if (front_chunk.empty()) {
                body_chunks_.pop_front();
            }
            // 通知等待的写入操作
            write_cv_.notify_one();
            return static_cast<int>(bytes_read);
        }

        // 如果chunk为空，移除它并继续下一个
        body_chunks_.pop_front();
    }

    // 连接已关闭或到达EOF，返回0
    return 0;
}

int HttpClient::Write(const char* buffer, size_t buffer_size) {
    if (cancelled_.load()) return -1;
    if (!connected_) {
        ESP_LOGE(TAG, "Cannot write: connection closed");
        return -1;
    }

    if (request_chunked_) {
        // Chunked 模式
        if (buffer_size == 0) {
            // 发送结束 chunk
            std::string end_chunk = "0\r\n\r\n";
            return tcp_->Send(end_chunk) == int(end_chunk.size()) ? 0 : -1;
        }

        // 发送 chunk
        char header[sizeof(size_t) * 2 + 3];
        snprintf(header, sizeof(header), "%zx\r\n", buffer_size);
        std::string chunk_data(header);
        chunk_data.append(buffer, buffer_size);
        chunk_data += "\r\n";
        // 返回有效载荷长度，避免调用方把 chunk 帧头长度计入已写数据。
        return tcp_->Send(chunk_data) == int(chunk_data.size()) ? int(buffer_size) : -1;
    } else {
        // 非 Chunked 模式，直接发送原始数据
        if (buffer_size == 0) {
            return 0;  // 无数据需要发送
        }

        return tcp_->Send(std::string(buffer, buffer_size));
    }
}

int HttpClient::GetStatusCode() {
    if (cancelled_.load()) return -1;
    if (!headers_received_) {
        // 等待头部接收
        auto bits = xEventGroupWaitBits(event_group_handle_,
                                        EC801E_HTTP_EVENT_HEADERS_RECEIVED | EC801E_HTTP_EVENT_ERROR,
                                        pdFALSE, pdFALSE,
                                        pdMS_TO_TICKS(RemainingTimeoutMs()));

        if (bits & EC801E_HTTP_EVENT_ERROR) {
            return -1;
        }
        if (!(bits & EC801E_HTTP_EVENT_HEADERS_RECEIVED)) {
            last_error_ = ETIMEDOUT;
            ESP_LOGW(TAG, "operation=receive stage=headers result=timeout");
            return -1;
        }
    }

    return cancelled_.load() ? -1 : status_code_;
}

std::string HttpClient::GetResponseHeader(const std::string& key) const {
    // 转换为小写进行查找
    std::string lower_key = key;
    std::transform(lower_key.begin(), lower_key.end(), lower_key.begin(), ::tolower);
    
    auto it = response_headers_.find(lower_key);
    if (it != response_headers_.end()) {
        return it->second.value;
    }
    return "";
}

size_t HttpClient::GetBodyLength() {
    if (!headers_received_) {
        GetStatusCode();  // 这会等待头部接收
    }

    if (response_chunked_) {
        return 0;  // Chunked 模式下长度未知
    }

    return content_length_;
}

void HttpClient::AddBodyData(std::string data) {
    size_t offset = 0;
    while (offset < data.size()) {
        std::unique_lock<std::mutex> lock(read_mutex_);
        size_t queued = 0;
        const bool available = write_cv_.wait_for(lock, std::chrono::milliseconds(RemainingTimeoutMs()), [this, &queued]() {
            queued = 0;
            for (const auto& chunk : body_chunks_) {
                queued += chunk.available();
            }
            return cancelled_.load() || !connected_.load() || queued < max_body_chunks_size_;
        });
        if (cancelled_.load() || !connected_.load()) {
            return;
        }
        if (!available) {
            // 无总期限的流式请求允许消费者暂停；背压不等同于网络接收超时。
            if (!request_deadline_us_) continue;
            last_error_ = ETIMEDOUT;
            connection_error_.store(true);
            xEventGroupSetBits(event_group_handle_, EC801E_HTTP_EVENT_ERROR);
            cv_.notify_all();
            ESP_LOGW(TAG, "operation=receive stage=backpressure result=timeout");
            return;
        }
        const size_t length = std::min(data.size() - offset, max_body_chunks_size_ - queued);
        if (!offset && length == data.size()) {
            body_chunks_.emplace_back(std::move(data));
        } else {
            body_chunks_.emplace_back(std::string(data.data() + offset, length));
        }
        offset += length;
        lock.unlock();
        cv_.notify_one();
    }
}

std::string HttpClient::ReadAll() {
    // 完整响应接口只用于小型控制数据；大文件由 Read 分块处理。
    static constexpr size_t kMaxResponseBytes = 1024 * 1024;
    const int64_t deadline_us = esp_timer_get_time() + static_cast<int64_t>(RemainingTimeoutMs()) * 1000;
    std::string result;
    char buffer[2048];
    for (;;) {
        const int remaining_ms =
            static_cast<int>(std::max<int64_t>(0, (deadline_us - esp_timer_get_time()) / 1000));
        const int original_timeout = timeout_ms_;
        timeout_ms_ = std::min(original_timeout, remaining_ms);
        const int count = Read(buffer, sizeof(buffer));
        timeout_ms_ = original_timeout;
        if (count < 0) return "";
        if (count == 0) return result;
        if (static_cast<size_t>(count) > kMaxResponseBytes - result.size()) {
            ESP_LOGE(TAG, "operation=read_all result=response_limit limit=%u",
                     static_cast<unsigned>(kMaxResponseBytes));
            Cancel();
            return "";
        }
        try {
            result.append(buffer, count);
        } catch (const std::bad_alloc&) {
            ESP_LOGE(TAG, "operation=read_all result=no_memory");
            Cancel();
            return "";
        }
    }
}

bool HttpClient::IsDataComplete() const {
    if (method_ == "HEAD" || status_code_ == 204 || status_code_ == 304) {
        return true;
    }
    // 对于chunked编码，如果parse_state_是COMPLETE，说明接收完整
    if (response_chunked_) {
        return parse_state_ == ParseState::COMPLETE;
    }

    // 对于固定长度，检查是否接收了完整的content-length
    if (content_length_ > 0) {
        return total_body_received_ >= content_length_;
    }

    // 如果没有content-length且不是chunked，当连接关闭时认为完整
    // 这种情况通常用于HTTP/1.0或者content-length为0的响应
    return true;
}

int HttpClient::GetLastError() {
    const int error = last_error_.load();
    return error ? error : tcp_ ? tcp_->GetLastError() : 0;
}

void HttpClient::ResetRequestState() {
    // 重置请求状态，但保持连接
    status_code_ = -1;
    header_bytes_ = 0;
    last_error_ = 0;
    response_headers_.clear();
    {
        std::lock_guard<std::mutex> read_lock(read_mutex_);
        body_chunks_.clear();
    }
    body_offset_ = 0;
    content_length_ = 0;
    total_body_received_ = 0;
    eof_ = false;
    headers_received_ = false;
    response_chunked_ = false;
    request_chunked_ = false;  // 重置请求 chunked 标志
    connection_error_ = false;
    parse_state_ = ParseState::STATUS_LINE;
    chunk_size_ = 0;
    chunk_received_ = 0;
    rx_buffer_.clear();

    // 注意：不清除 content_ 和 headers_
    // content_ 会在 Open() 发送请求后清空
    // headers_ 由用户在每次请求前重新配置

    xEventGroupClearBits(event_group_handle_,
                         EC801E_HTTP_EVENT_HEADERS_RECEIVED |
                         EC801E_HTTP_EVENT_BODY_RECEIVED |
                         EC801E_HTTP_EVENT_ERROR |
                         EC801E_HTTP_EVENT_COMPLETE);
}
