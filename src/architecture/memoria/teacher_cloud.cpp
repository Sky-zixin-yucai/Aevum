// 云端 teacher：HTTP embedding API -> float 向量。
//
// 只做一件事：POST 一批文本，取回同数量的向量。
// 不碰权重、不进训练循环。WinHTTP + 手写 JSON（仓库里没有 JSON 库）。
//
// 批量是必需的：训练一段几万个窗，逐条往返要跑一小时以上。

#include <include/teacher.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <cstdio>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(lib, "winhttp.lib")

namespace memoria {
namespace {

std::wstring widen(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

// 把 JSON 字符串转义：引号、反斜杠、控制字符。
std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

// 响应里可能有多条 embedding：反复找 "embedding" 后紧跟的数组。
bool extract_all_embeddings(const std::string& body,
                            std::vector<std::vector<float>>& out,
                            std::string& err) {
    size_t pos = 0;
    for (;;) {
        auto key = body.find("\"embedding\"", pos);
        if (key == std::string::npos) break;
        auto lb = body.find('[', key);
        auto rb = body.find(']', lb);
        if (lb == std::string::npos || rb == std::string::npos || rb <= lb) {
            err = "bad embedding array";
            return false;
        }
        std::string arr = body.substr(lb + 1, rb - lb - 1);
        std::vector<float> v;
        std::stringstream ss(arr);
        std::string tok;
        while (std::getline(ss, tok, ',')) {
            if (tok.find_first_not_of(" \t\r\n") == std::string::npos) continue;
            try {
                v.push_back(std::stof(tok));
            } catch (...) {
                err = "bad float in embedding";
                return false;
            }
        }
        if (v.empty()) {
            err = "empty embedding";
            return false;
        }
        out.push_back(std::move(v));
        pos = rb + 1;
    }
    if (out.empty()) {
        err = "no embedding in response: " + body.substr(0, 300);
        return false;
    }
    return true;
}

class CloudTeacher : public Teacher {
public:
    explicit CloudTeacher(const TeacherOptions& opt) : opt_(opt) {}

    int dim() const override { return dim_; }

    bool embed(const std::string& text, std::vector<float>& vec, std::string& err) override {
        std::vector<std::string> one{text};
        std::vector<std::vector<float>> out;
        if (!embed_batch(one, out, err)) return false;
        vec = std::move(out.front());
        return true;
    }

    bool embed_batch(const std::vector<std::string>& texts,
                     std::vector<std::vector<float>>& vecs,
                     std::string& err) override {
        vecs.clear();
        if (texts.empty()) return true;

        std::string body = "{\"model\":\"" + json_escape(opt_.model) + "\",\"input\":[";
        for (size_t i = 0; i < texts.size(); ++i) {
            if (i) body += ',';
            body += '"';
            body += json_escape(texts[i]);
            body += '"';
        }
        body += "]}";

        std::string resp;
        if (!post(body, resp, err)) return false;
        if (!extract_all_embeddings(resp, vecs, err)) return false;
        if (vecs.size() != texts.size()) {
            err = "embedding count mismatch: asked " + std::to_string(texts.size()) +
                  ", got " + std::to_string(vecs.size());
            return false;
        }
        if (dim_ == 0) dim_ = static_cast<int>(vecs.front().size());
        return true;
    }

private:
    bool post(const std::string& body, std::string& resp, std::string& err) {
        std::wstring wurl = widen(opt_.endpoint);

        URL_COMPONENTS uc;
        memset(&uc, 0, sizeof(uc));
        uc.dwStructSize = sizeof(uc);
        wchar_t host[256] = {0};
        wchar_t path[1024] = {0};
        uc.lpszHostName = host;
        uc.dwHostNameLength = 255;
        uc.lpszUrlPath = path;
        uc.dwUrlPathLength = 1023;
        if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
            err = "WinHttpCrackUrl failed: " + opt_.endpoint;
            return false;
        }

        HINTERNET session = WinHttpOpen(L"memoria-teacher/1.0",
                                        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                        WINHTTP_NO_PROXY_NAME,
                                        WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session) { err = "WinHttpOpen failed"; return false; }

        HINTERNET conn = WinHttpConnect(session, host, uc.nPort, 0);
        if (!conn) {
            err = "WinHttpConnect failed";
            WinHttpCloseHandle(session);
            return false;
        }

        DWORD req_flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET req = WinHttpOpenRequest(conn, L"POST", path, NULL,
                                           WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           req_flags);
        if (!req) {
            err = "WinHttpOpenRequest failed";
            WinHttpCloseHandle(conn);
            WinHttpCloseHandle(session);
            return false;
        }

        if (opt_.timeout_ms > 0) {
            WinHttpSetTimeouts(req, opt_.timeout_ms, opt_.timeout_ms, opt_.timeout_ms, opt_.timeout_ms);
        }

        std::wstring headers = L"Content-Type: application/json\r\n";
        if (!opt_.api_key.empty()) {
            headers += L"Authorization: Bearer " + widen(opt_.api_key) + L"\r\n";
        }

        BOOL ok = WinHttpSendRequest(req,
                                     headers.c_str(), static_cast<DWORD>(-1L),
                                     static_cast<LPVOID>(const_cast<char*>(body.data())),
                                     static_cast<DWORD>(body.size()),
                                     static_cast<DWORD>(body.size()), 0);
        if (!ok) {
            err = "WinHttpSendRequest failed: " + std::to_string(GetLastError());
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(conn);
            WinHttpCloseHandle(session);
            return false;
        }

        ok = WinHttpReceiveResponse(req, NULL);
        if (!ok) {
            err = "WinHttpReceiveResponse failed: " + std::to_string(GetLastError());
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(conn);
            WinHttpCloseHandle(session);
            return false;
        }

        resp.clear();
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(req, &avail)) break;
            if (avail == 0) break;
            std::vector<char> buf(static_cast<size_t>(avail) + 1, '\0');
            DWORD got = 0;
            if (!WinHttpReadData(req, buf.data(), avail, &got)) break;
            resp.append(buf.data(), got);
        }

        DWORD status = 0;
        DWORD status_size = sizeof(status);
        WinHttpQueryHeaders(req,
                            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                            WINHTTP_NO_HEADER_INDEX);

        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        WinHttpCloseHandle(session);

        if (status != 200) {
            err = "HTTP " + std::to_string(status) + ": " + resp.substr(0, 300);
            return false;
        }
        return true;
    }

    TeacherOptions opt_;
    int dim_ = 0;
};

}  // namespace

std::unique_ptr<Teacher> make_cloud_teacher(const TeacherOptions& opt) {
    return std::make_unique<CloudTeacher>(opt);
}

}  // namespace memoria

#else

#include <stdexcept>

namespace memoria {
std::unique_ptr<Teacher> make_cloud_teacher(const TeacherOptions&) {
    throw std::runtime_error("cloud teacher requires Windows (WinHTTP)");
}
}  // namespace memoria

#endif
