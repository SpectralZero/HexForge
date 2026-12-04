// ipc.hpp — minimal JSON-RPC 2.0 client for the umf_runtime named pipe.
//
// The runtime (once injected) listens on \\.\pipe\umf-studio-<pid> and speaks
// newline-delimited JSON. This client issues requests and drains `log`
// notifications that the runtime streams to subscribers.
#pragma once

#include <windows.h>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace hx {

class RuntimeClient {
public:
    ~RuntimeClient() { disconnect(); }

    bool connect(uint32_t pid, std::string& err);
    void disconnect();
    bool connected() const { return pipe_ != INVALID_HANDLE_VALUE; }

    // Issue a request and wait (up to ~5s) for its response line. Returns the
    // raw JSON response, or "" on timeout/error (err set).
    std::string call(const std::string& method, const std::string& paramsJson, std::string& err);

    // Issue a request and return immediately (id 0 on failure). Use
    // take_result() to collect the response later, so a long-running request
    // such as a whole-process Lua scan never blocks the UI or times out.
    uint64_t request(const std::string& method, const std::string& paramsJson,
                     std::string& err);

    // Return true and fill `response` once the request's reply has arrived.
    // Calls pump() first, so the UI can simply poll once per frame.
    bool take_result(uint64_t id, std::string& response);

    // Drain any pending notifications into the log buffer. Returns new count.
    int pump();

    const std::vector<std::string>& logs() const { return logs_; }
    void clear_logs() { logs_.clear(); }

private:
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    uint64_t next_id_ = 1;
    std::string rbuf_;
    std::vector<std::string> logs_;
    std::map<uint64_t, std::string> inbox_;   // response id → raw JSON line

    bool read_available();
    bool send_request(uint64_t id, const std::string& method,
                      const std::string& paramsJson, std::string& err);
    void process_lines();
};

} // namespace hx
