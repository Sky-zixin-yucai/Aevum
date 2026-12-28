// teacher.f32 存储：二进制 float32，一行一条向量。
//
// 格式：
//   [4]  magic  "TEAC"
//   [4]  version = 1
//   [4]  count
//   [4]  dim
//   [4]  flags  (0 = float32)
//   [count * dim] float32
//
// 存的是"每句一条"的向量，训练脚本按窗号取第几条。
// 这样向量文件一次生成、可重复读、可断点续训，不与训练节奏绑死。

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace memoria {

struct VectorStore {
    int64_t dim = 0;
    std::vector<std::vector<float>> rows;

    bool save(const std::string& path, std::string& err) const;
    bool load(const std::string& path, std::string& err);
};

}  // namespace memoria
