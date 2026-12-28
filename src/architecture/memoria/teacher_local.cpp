// 本地 teacher：LibTorch TorchScript 模型 -> float 向量。
//
// 本地模型按 TorchScript .pt 加载。输入是 token id 序列，输出是向量。
//
// 注意：真实 tokenizer 不在本文件里——这里用"UTF-8 字节当 id"做演示，
// 接真实模型时要换成对应 tokenizer（如 bge 的 WordPiece / SentencePiece）。

#include <include/teacher.h>

#include <torch/script.h>
#include <torch/torch.h>

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace memoria {
namespace {

class LocalTeacher : public Teacher {
public:
    explicit LocalTeacher(const TeacherOptions& opt) {
        module_ = torch::jit::load(opt.local_model);
        module_.eval();

        // 探测输出维度：喂一条空序列。
        torch::NoGradGuard no_grad;
        std::vector<torch::jit::IValue> inputs;
        inputs.push_back(torch::zeros({1, 1}, torch::kLong));
        auto out = module_.forward(inputs);
        auto t = out.toTensor();
        if (t.dim() < 2) {
            throw std::runtime_error("local teacher output must have at least 2 dims");
        }
        dim_ = static_cast<int>(t.size(-1));
    }

    int dim() const override { return dim_; }

    bool embed(const std::string& text, std::vector<float>& vec, std::string& err) override {
        try {
            // 演示：UTF-8 字节当 token id（真实模型要换 tokenizer）。
            std::vector<int64_t> ids;
            ids.reserve(text.size());
            for (unsigned char c : text) ids.push_back(static_cast<int64_t>(c));
            if (ids.empty()) ids.push_back(0);

            torch::NoGradGuard no_grad;
            auto input = torch::from_blob(ids.data(),
                                          {static_cast<int64_t>(ids.size())},
                                          torch::kLong)
                             .clone()
                             .unsqueeze(0);
            std::vector<torch::jit::IValue> inputs;
            inputs.push_back(input);
            auto out = module_.forward(inputs);
            auto t = out.toTensor().to(torch::kCPU).contiguous().flatten();
            vec.assign(t.data_ptr<float>(), t.data_ptr<float>() + t.numel());
            return true;
        } catch (const std::exception& e) {
            err = std::string("local teacher embed failed: ") + e.what();
            return false;
        }
    }

private:
    torch::jit::script::Module module_;
    int dim_ = 0;
};

}  // namespace

std::unique_ptr<Teacher> make_local_teacher(const TeacherOptions& opt) {
    return std::make_unique<LocalTeacher>(opt);
}

std::unique_ptr<Teacher> make_teacher(const TeacherOptions& opt) {
    if (opt.kind == TeacherKind::kCloud) {
        return make_cloud_teacher(opt);
    }
    return make_local_teacher(opt);
}

}  // namespace memoria
