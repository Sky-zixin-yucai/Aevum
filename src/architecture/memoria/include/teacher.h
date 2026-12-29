// teacher 接口：文本 -> 向量。
//
// 两种实现：云端（HTTP embedding API）和本地（LibTorch TorchScript）。
// 不训练、不写权重、不进训练循环——只产向量。
//
// 定位见项目的分层：
//   - C++ 是应用工具，只负责把文本读成向量并落盘。
//   - 训练权重前向是 train.cu / lang.c 的事，C++ 不参与。

#pragma once

#include <memory>
#include <string>
#include <vector>

namespace memoria {

enum class TeacherKind { kCloud, kLocal };

struct TeacherOptions {
    TeacherKind kind = TeacherKind::kCloud;

    // 云端
    std::string endpoint;    // 例：https://dashscope.aliyuncs.com/compatible-mode/v1/embeddings
    std::string model;       // 例：text-embedding-v3
    std::string api_key;
    int timeout_ms = 30000;

    // 本地
    std::string local_model; // TorchScript .pt 路径
    int local_threads = 4;
};

class Teacher {
public:
    virtual ~Teacher() = default;
    virtual bool embed(const std::string& text, std::vector<float>& vec, std::string& err) = 0;
    virtual int dim() const = 0;

    // 批量入口。默认逐条走 embed()，云端覆写成一次请求多条，
    // 否则一个训练段几万个窗就是几万次往返。
    virtual bool embed_batch(const std::vector<std::string>& texts,
                             std::vector<std::vector<float>>& vecs,
                             std::string& err) {
        vecs.clear();
        vecs.reserve(texts.size());
        for (const auto& t : texts) {
            std::vector<float> v;
            if (!embed(t, v, err)) return false;
            vecs.push_back(std::move(v));
        }
        return true;
    }
};

std::unique_ptr<Teacher> make_cloud_teacher(const TeacherOptions& opt);
std::unique_ptr<Teacher> make_local_teacher(const TeacherOptions& opt);
std::unique_ptr<Teacher> make_teacher(const TeacherOptions& opt);

}  // namespace memoria
