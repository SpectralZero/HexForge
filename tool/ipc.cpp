// ipc.cpp — JSON-RPC 2.0 named-pipe client (see ipc.hpp).
#include "ipc.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace hx {

// Matches the runtime's newline-delimited request limit (ADR-010).
static constexpr size_t kMaxRequestLine = 1024u * 1024u;

bool RuntimeClient::connect(uint32_t pid, std::string& err) {
    disconnect();
    std::string name = "\\\\.\\pipe\\umf-studio-" + std::to_string(pid);
    HANDLE h = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "no runtime pipe for pid " + std::to_string(pid) +
              " (is the runtime loaded there?)";
        return false;
    }
    pipe_ = h;
    rbuf_.clear();
    inbox_.clear();
    // Subscribe so the runtime streams log notifications to us.
    std::string ignored;
    call("subscribe", "null", ignored);
    return true;
}

void RuntimeClient::disconnect() {
    if (pipe_ != INVALID_HANDLE_VALUE) {
        CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
    }
    rbuf_.clear();
    inbox_.clear();
}

bool RuntimeClient::read_available() {
    if (pipe_ == INVALID_HANDLE_VALUE) return false;
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(pipe_, nullptr, 0, nullptr, &avail, nullptr)) {
            disconnect();
            return false;
        }
        if (avail == 0) return true;
        char chunk[4096];
        DWORD toread = avail < sizeof(chunk) ? avail : (DWORD)sizeof(chunk);
        DWORD got = 0;
        if (!ReadFile(pipe_, chunk, toread, &got, nullptr) || got == 0) {
            disconnect();
            return false;
        }
        rbuf_.append(chunk, got);
    }
}

void RuntimeClient::process_lines() {
    size_t pos;
    while ((pos = rbuf_.find('\n')) != std::string::npos) {
        std::string line = rbuf_.substr(0, pos);
        rbuf_.erase(0, pos + 1);
        if (line.empty()) continue;

        bool has_result = line.find("\"result\"") != std::string::npos;
        bool has_error = line.find("\"error\"") != std::string::npos;
        size_t idpos = line.find("\"id\":");
        if ((has_result || has_error) && idpos != std::string::npos) {
            uint64_t id = strtoull(line.c_str() + idpos + 5, nullptr, 10);
            /* Keep every reply until its owner collects it. Dropping replies we
             * are not synchronously waiting for is what made an async call
             * unusable: the answer arrived and was thrown away. */
            inbox_[id] = line;
        } else if (line.find("\"method\":\"log\"") != std::string::npos) {
            // Extract the "msg" for readability, keep raw otherwise.
            size_t m = line.find("\"msg\":\"");
            if (m != std::string::npos) {
                m += 7;
                std::string msg;
                for (size_t i = m; i < line.size(); i++) {
                    if (line[i] == '\\' && i + 1 < line.size()) {
                        char c = line[++i];
                        msg += (c == 'n') ? '\n' : (c == 't') ? '\t' : c;
                    } else if (line[i] == '"') {
                        break;
                    } else {
                        msg += line[i];
                    }
                }
                logs_.push_back(msg);
            } else {
                logs_.push_back(line);
            }
            if (logs_.size() > 2000) logs_.erase(logs_.begin(), logs_.begin() + (logs_.size() - 2000));
        }
    }
}

bool RuntimeClient::send_request(uint64_t id, const std::string& method,
                                 const std::string& paramsJson, std::string& err) {
    if (pipe_ == INVALID_HANDLE_VALUE) {
        err = "not connected to a runtime";
        return false;
    }
    // Build the whole request without a fixed stack buffer: evalLua carries an
    // arbitrary script, and a silent snprintf truncation used to cut large files
    // mid-chunk (and then write past the buffer using the untruncated length).
    std::string req = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                      ",\"method\":\"" + method + "\",\"params\":" +
                      (paramsJson.empty() ? "null" : paramsJson) + "}\n";
    if (req.size() > kMaxRequestLine) {
        err = "request exceeds the 1 MiB IPC line limit";
        return false;
    }
    DWORD written = 0;
    const DWORD toWrite = static_cast<DWORD>(req.size());
    if (!WriteFile(pipe_, req.data(), toWrite, &written, nullptr) || written != toWrite) {
        disconnect();
        err = "pipe write failed";
        return false;
    }
    return true;
}

std::string RuntimeClient::call(const std::string& method, const std::string& paramsJson,
                                std::string& err) {
    uint64_t id = next_id_++;
    if (!send_request(id, method, paramsJson, err)) return "";

    const ULONGLONG start = GetTickCount64();
    for (;;) {
        pump();
        auto it = inbox_.find(id);
        if (it != inbox_.end()) {
            std::string line = it->second;
            inbox_.erase(it);
            return line;
        }
        if (!connected()) {
            err = "runtime pipe disconnected";
            return "";
        }
        if (GetTickCount64() - start > 5000) {
            err = "rpc timeout";
            return "";
        }
        Sleep(2);
    }
}

uint64_t RuntimeClient::request(const std::string& method, const std::string& paramsJson,
                                std::string& err) {
    uint64_t id = next_id_++;
    if (!send_request(id, method, paramsJson, err)) return 0;
    return id;
}

bool RuntimeClient::take_result(uint64_t id, std::string& response) {
    if (!id) return false;
    pump();
    auto it = inbox_.find(id);
    if (it == inbox_.end()) return false;
    response = it->second;
    inbox_.erase(it);
    return true;
}

int RuntimeClient::pump() {
    size_t before = logs_.size();
    read_available();
    process_lines();
    return (int)(logs_.size() - before);
}

} // namespace hx
