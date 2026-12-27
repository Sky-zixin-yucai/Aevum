/*
 * byte-level BPE 编解码（GPT-2 形状）。
 * 只依赖一段 tokenizer.json 的内存镜像，调用方负责把文件读进来。
 */
#ifndef BPE_H
#define BPE_H

#ifdef __cplusplus
extern "C" {
#endif

/* 加载成功返回 0；-1 参数不对，-2 内存不足，-3 JSON 结构不认识。 */
int bpe_load(const char *json, unsigned long n);
int bpe_loaded(void);
int bpe_size(void);
int bpe_merges(void);

/* 返回写入 out 的 token 数；-1 表示输出缓冲不够。 */
int bpe_encode(const char *utf8, int n, unsigned short *out, int cap);

/* 返回写入 out 的字节数（原始 UTF-8 字节，不是重新编码）。 */
int bpe_decode(const unsigned short *ids, int n, char *out, int cap);

void bpe_free(void);
int bpe_class_dbg(unsigned int c);
int bpe_pair_dbg(unsigned short a, unsigned short b);

#ifdef __cplusplus
}
#endif

#endif
