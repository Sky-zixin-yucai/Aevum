#include <include/vector_store.h>

#include <cstdio>
#include <cstring>

namespace memoria {
namespace {

constexpr char kMagic[4] = {'T', 'E', 'A', 'C'};
constexpr uint32_t kVersion = 1;
constexpr uint32_t kFlagsF32 = 0;

}  // namespace

bool VectorStore::save(const std::string& path, std::string& err) const {
    FILE* f = fopen(path.c_str(), "wb");
    if (f == nullptr) {
        err = "open for write: " + path;
        return false;
    }

    const uint32_t count = static_cast<uint32_t>(rows.size());
    const uint32_t dim32 = static_cast<uint32_t>(dim);
    const uint32_t flags = kFlagsF32;

    if (fwrite(kMagic, 1, 4, f) != 4) { err = "write magic"; fclose(f); return false; }
    if (fwrite(&kVersion, 4, 1, f) != 1) { err = "write version"; fclose(f); return false; }
    if (fwrite(&count, 4, 1, f) != 1) { err = "write count"; fclose(f); return false; }
    if (fwrite(&dim32, 4, 1, f) != 1) { err = "write dim"; fclose(f); return false; }
    if (fwrite(&flags, 4, 1, f) != 1) { err = "write flags"; fclose(f); return false; }

    for (const auto& row : rows) {
        if (static_cast<int64_t>(row.size()) != dim) {
            err = "row dim mismatch";
            fclose(f);
            return false;
        }
        if (fwrite(row.data(), sizeof(float), dim32, f) != dim32) {
            err = "write row";
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return true;
}

bool VectorStore::load(const std::string& path, std::string& err) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) {
        err = "open for read: " + path;
        return false;
    }

    char magic[4];
    uint32_t version = 0;
    uint32_t count = 0;
    uint32_t dim32 = 0;
    uint32_t flags = 0;

    if (fread(magic, 1, 4, f) != 4 || std::memcmp(magic, kMagic, 4) != 0) {
        err = "bad magic";
        fclose(f);
        return false;
    }
    if (fread(&version, 4, 1, f) != 1 || version != kVersion) {
        err = "bad version";
        fclose(f);
        return false;
    }
    if (fread(&count, 4, 1, f) != 1) { err = "read count"; fclose(f); return false; }
    if (fread(&dim32, 4, 1, f) != 1) { err = "read dim"; fclose(f); return false; }
    if (fread(&flags, 4, 1, f) != 1) { err = "read flags"; fclose(f); return false; }
    if (flags != kFlagsF32) { err = "unsupported flags"; fclose(f); return false; }

    dim = static_cast<int64_t>(dim32);
    rows.assign(count, std::vector<float>(dim32));
    for (uint32_t i = 0; i < count; ++i) {
        if (fread(rows[i].data(), sizeof(float), dim32, f) != dim32) {
            err = "read row";
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return true;
}

}  // namespace memoria
